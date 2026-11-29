#include "mimebuilder.h"

#include <QLocale>
#include <QRegularExpression>
#include <QUuid>

namespace MimeBuilder {
namespace {

bool isAscii(const QString &s)
{
    for (const QChar c : s) {
        if (c.unicode() > 0x7e || (c.unicode() < 0x20 && c != u'\t')) {
            return false;
        }
    }
    return true;
}

bool hasControl(const QString &s)
{
    for (const QChar c : s) {
        if (c.unicode() < 0x20 && c != u'\t') {
            return true;
        }
        if (c == u' ' || c == u' ') {
            return true;
        }
    }
    return false;
}

QByteArray wrap76(const QByteArray &base64)
{
    QByteArray out;
    for (qsizetype i = 0; i < base64.size(); i += 76) {
        out += base64.mid(i, 76) + "\r\n";
    }
    return out;
}

QByteArray normalizeCrlf(QString text)
{
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    text.replace(u'\n', QStringLiteral("\r\n"));
    return text.toUtf8();
}

bool shortLines(const QByteArray &data)
{
    qsizetype start = 0;
    while (start < data.size()) {
        qsizetype end = data.indexOf("\r\n", start);
        if (end < 0) {
            end = data.size();
        }
        if (end - start > 900) {
            return false;
        }
        start = end + 2;
    }
    return true;
}

QByteArray bodyPart(const QString &contentType, const QString &text)
{
    const QByteArray raw = normalizeCrlf(text);
    QByteArray part = "Content-Type: " + contentType.toLatin1() + "; charset=utf-8\r\n";
    if (isAscii(QString::fromUtf8(raw).remove(QStringLiteral("\r\n"))) && shortLines(raw)) {
        part += "Content-Transfer-Encoding: 7bit\r\n\r\n" + raw;
    } else {
        part += "Content-Transfer-Encoding: base64\r\n\r\n" + wrap76(raw.toBase64());
    }
    return part;
}

QString formatAddress(const QString &name, const QString &address)
{
    if (name.trimmed().isEmpty()) {
        return address;
    }
    QString encoded;
    if (isAscii(name)) {
        QString escaped = name.trimmed();
        escaped.replace(u'\\', QStringLiteral("\\\\"));
        escaped.replace(u'"', QStringLiteral("\\\""));
        encoded = u'"' + escaped + u'"';
    } else {
        encoded = encodeHeaderWord(name.trimmed());
    }
    return encoded + QStringLiteral(" <") + address + u'>';
}

QString extractAddress(const QString &entry)
{
    const qsizetype lt = entry.lastIndexOf(u'<');
    const qsizetype gt = entry.lastIndexOf(u'>');
    if (lt >= 0 && gt > lt) {
        return entry.mid(lt + 1, gt - lt - 1).trimmed();
    }
    return entry.trimmed();
}

} // namespace

bool validAddress(const QString &address)
{
    static const QRegularExpression pattern(
        QStringLiteral("^[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]+@[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?"
                       "(?:\\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)+$"));
    return address.size() <= 254 && pattern.match(address).hasMatch();
}

QString encodeHeaderWord(const QString &text)
{
    if (isAscii(text)) {
        return text;
    }
    // RFC 2047 B-encoding, split so each encoded word stays under 75 chars.
    QStringList words;
    QString chunk;
    auto flush = [&]() {
        if (!chunk.isEmpty()) {
            words << QStringLiteral("=?UTF-8?B?") + QString::fromLatin1(chunk.toUtf8().toBase64())
                         + QStringLiteral("?=");
            chunk.clear();
        }
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        QString next = chunk + text.at(i);
        if (text.at(i).isHighSurrogate() && i + 1 < text.size()) {
            next += text.at(++i);
        }
        if (next.toUtf8().size() > 36) {
            flush();
            next = next.right(next.size() - chunk.size());
        }
        chunk = next;
    }
    flush();
    return words.join(QStringLiteral("\r\n "));
}

QStringList envelopeRecipients(const OutgoingMessage &m)
{
    QStringList out;
    for (const QStringList *list : {&m.to, &m.cc, &m.bcc}) {
        for (const QString &entry : *list) {
            const QString address = extractAddress(entry);
            if (!out.contains(address, Qt::CaseInsensitive)) {
                out << address;
            }
        }
    }
    return out;
}

QByteArray build(OutgoingMessage m, QString *error, QString *messageIdOut)
{
    auto fail = [&](const QString &message) {
        if (error) {
            *error = message;
        }
        return QByteArray{};
    };
    if (!validAddress(m.fromAddress)) {
        return fail(QStringLiteral("The sender address is invalid."));
    }
    if (m.to.isEmpty() && m.cc.isEmpty() && m.bcc.isEmpty()) {
        return fail(QStringLiteral("The message has no recipients."));
    }
    for (const QString &entry : envelopeRecipients(m)) {
        if (!validAddress(entry)) {
            return fail(QStringLiteral("Invalid recipient address: %1").arg(entry));
        }
    }
    for (const QStringList *list : {&m.to, &m.cc}) {
        for (const QString &entry : *list) {
            if (hasControl(entry) || entry.contains(u',')) {
                return fail(QStringLiteral("Invalid recipient address: %1").arg(entry));
            }
        }
    }
    if (hasControl(m.subject) || hasControl(m.fromName) || hasControl(m.inReplyTo)
        || hasControl(m.references) || hasControl(m.messageId)) {
        return fail(QStringLiteral("Message headers contain control characters."));
    }
    if (m.plainText.isEmpty() && m.html.isEmpty()) {
        return fail(QStringLiteral("The message body is empty."));
    }
    if (!m.date.isValid()) {
        m.date = QDateTime::currentDateTimeUtc();
    }
    if (m.messageId.isEmpty()) {
        const QString domain = m.fromAddress.mid(m.fromAddress.indexOf(u'@') + 1);
        m.messageId = QStringLiteral("<%1@%2>")
            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces), domain);
    }
    if (messageIdOut) {
        *messageIdOut = m.messageId;
    }

    auto addressList = [](const QStringList &list) {
        QStringList out;
        for (const QString &entry : list) {
            const QString address = extractAddress(entry);
            const QString name = entry.contains(u'<')
                ? entry.left(entry.lastIndexOf(u'<')).trimmed().remove(u'"') : QString{};
            out << formatAddress(name, address);
        }
        return out.join(QStringLiteral(",\r\n "));
    };

    QByteArray out;
    out += "Date: " + QLocale::c().toString(m.date.toUTC(), QStringLiteral("ddd, dd MMM yyyy HH:mm:ss"))
               .toLatin1() + " +0000\r\n";
    out += "From: " + formatAddress(m.fromName, m.fromAddress).toUtf8() + "\r\n";
    if (!m.to.isEmpty()) {
        out += "To: " + addressList(m.to).toUtf8() + "\r\n";
    }
    if (!m.cc.isEmpty()) {
        out += "Cc: " + addressList(m.cc).toUtf8() + "\r\n";
    }
    out += "Subject: " + encodeHeaderWord(m.subject).toUtf8() + "\r\n";
    out += "Message-ID: " + m.messageId.toUtf8() + "\r\n";
    if (!m.inReplyTo.isEmpty()) {
        out += "In-Reply-To: " + m.inReplyTo.toUtf8() + "\r\n";
    }
    if (!m.references.isEmpty()) {
        out += "References: " + m.references.toUtf8() + "\r\n";
    }
    out += "MIME-Version: 1.0\r\n";
    QByteArray body;
    if (m.html.isEmpty()) {
        body += bodyPart(QStringLiteral("text/plain"), m.plainText);
    } else {
        const QByteArray boundary = "vela-" + QUuid::createUuid().toByteArray(QUuid::Id128);
        body += "Content-Type: multipart/alternative; boundary=\"" + boundary + "\"\r\n\r\n";
        const QString plain = m.plainText.isEmpty() ? m.html : m.plainText;
        body += "--" + boundary + "\r\n" + bodyPart(QStringLiteral("text/plain"), plain) + "\r\n";
        body += "--" + boundary + "\r\n" + bodyPart(QStringLiteral("text/html"), m.html) + "\r\n";
        body += "--" + boundary + "--\r\n";
    }
    if (m.attachments.isEmpty()) {
        out += body;
    } else {
        const QByteArray mixed = "vela-m-" + QUuid::createUuid().toByteArray(QUuid::Id128);
        out += "Content-Type: multipart/mixed; boundary=\"" + mixed + "\"\r\n\r\n";
        out += "--" + mixed + "\r\n" + body;
        if (!body.endsWith("\r\n")) {
            out += "\r\n";
        }
        for (const OutgoingAttachment &att : std::as_const(m.attachments)) {
            QString name = att.name;
            name.remove(QRegularExpression(QStringLiteral("[\\x00-\\x1f\"\\\\/]")));
            if (name.isEmpty()) {
                name = QStringLiteral("attachment");
            }
            QString type = att.mimeType.toLower();
            static const QRegularExpression okType(QStringLiteral("^[a-z0-9.+-]+/[a-z0-9.+-]+$"));
            if (!okType.match(type).hasMatch()) {
                type = QStringLiteral("application/octet-stream");
            }
            const QByteArray encName = encodeHeaderWord(name).toUtf8();
            out += "--" + mixed + "\r\nContent-Type: " + type.toLatin1() + "; name=\"" + encName + "\"\r\n"
                   "Content-Disposition: attachment; filename=\"" + encName + "\"\r\n"
                   "Content-Transfer-Encoding: base64\r\n\r\n";
            const QByteArray b64 = att.data.toBase64();
            for (qsizetype i = 0; i < b64.size(); i += 76) {
                out += b64.mid(i, 76) + "\r\n";
            }
        }
        out += "--" + mixed + "--\r\n";
    }
    if (!out.endsWith("\r\n")) {
        out += "\r\n";
    }
    return out;
}

} // namespace MimeBuilder
