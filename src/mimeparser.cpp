#include "mimeparser.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringDecoder>

namespace MimeParser {
namespace {

constexpr int kMaxDepth = 8;
constexpr int kMaxParts = 200;

struct Headers {
    QHash<QString, QString> values;
    qsizetype bodyStart = 0;
};

Headers parseHeaders(const QByteArray &raw)
{
    Headers h;
    qsizetype pos = 0;
    QString name;
    QString value;
    auto commit = [&]() {
        if (!name.isEmpty() && !h.values.contains(name)) {
            h.values.insert(name, value.trimmed());
        }
        name.clear();
        value.clear();
    };
    while (pos <= raw.size()) {
        qsizetype eol = raw.indexOf('\n', pos);
        if (eol < 0) {
            eol = raw.size();
        }
        QByteArray line = raw.mid(pos, eol - pos);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        pos = eol + 1;
        if (line.isEmpty()) {
            break;
        }
        if (line.startsWith(' ') || line.startsWith('\t')) {
            value += u' ' + QString::fromLatin1(line).trimmed();
            continue;
        }
        commit();
        const qsizetype colon = line.indexOf(':');
        if (colon > 0) {
            name = QString::fromLatin1(line.left(colon)).trimmed().toLower();
            value = QString::fromLatin1(line.mid(colon + 1));
        }
    }
    commit();
    h.bodyStart = std::min<qsizetype>(pos, raw.size());
    return h;
}

struct ContentType {
    QString type = QStringLiteral("text/plain");
    QString charset = QStringLiteral("utf-8");
    QString boundary;
};

QString param(const QString &header, const QString &name)
{
    const QRegularExpression re(QStringLiteral("(?:^|;)\\s*%1\\s*=\\s*(?:\"([^\"]*)\"|([^;\\s]*))").arg(name),
                                QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(header);
    return m.hasMatch() ? (m.captured(1).isEmpty() ? m.captured(2) : m.captured(1)) : QString{};
}

ContentType parseContentType(const QString &header)
{
    ContentType ct;
    if (header.isEmpty()) {
        return ct;
    }
    ct.type = header.section(u';', 0, 0).trimmed().toLower();
    const QString charset = param(header, QStringLiteral("charset"));
    if (!charset.isEmpty()) {
        ct.charset = charset;
    }
    ct.boundary = param(header, QStringLiteral("boundary"));
    return ct;
}

QString decodeText(const QByteArray &bytes, const QString &charset)
{
    QStringDecoder decoder(charset.toLatin1().constData());
    if (!decoder.isValid()) {
        return QString::fromUtf8(bytes);
    }
    return decoder.decode(bytes);
}

QByteArray decodeBody(const QByteArray &body, const QString &encoding)
{
    const QString e = encoding.trimmed().toLower();
    if (e == QLatin1String("base64")) {
        return QByteArray::fromBase64(body, QByteArray::Base64Encoding | QByteArray::IgnoreBase64DecodingErrors);
    }
    if (e == QLatin1String("quoted-printable")) {
        return decodeQuotedPrintable(body);
    }
    return body;
}

QString walk(const QByteArray &raw, int depth, int *partsLeft)
{
    if (depth > kMaxDepth || --(*partsLeft) < 0) {
        return {};
    }
    const Headers h = parseHeaders(raw);
    const ContentType ct = parseContentType(h.values.value(QStringLiteral("content-type")));
    const QByteArray body = raw.mid(h.bodyStart);
    const QString disposition = h.values.value(QStringLiteral("content-disposition")).toLower();
    if (disposition.startsWith(QLatin1String("attachment"))) {
        return {};
    }
    if (ct.type.startsWith(QLatin1String("multipart/")) && !ct.boundary.isEmpty()) {
        const QByteArray delim = "--" + ct.boundary.toLatin1();
        QList<QByteArray> parts;
        qsizetype pos = body.indexOf(delim);
        while (pos >= 0) {
            const qsizetype lineEnd = body.indexOf('\n', pos);
            if (lineEnd < 0 || body.mid(pos + delim.size(), 2) == "--") {
                break;
            }
            const qsizetype next = body.indexOf("\n" + delim, lineEnd);
            if (next < 0) {
                parts << body.mid(lineEnd + 1);
                break;
            }
            qsizetype end = next;
            if (end > lineEnd && body.at(end - 1) == '\r') {
                --end;
            }
            parts << body.mid(lineEnd + 1, end - lineEnd - 1);
            pos = next + 1;
        }
        if (ct.type == QLatin1String("multipart/alternative")) {
            QString html;
            for (const QByteArray &part : parts) {
                const Headers ph = parseHeaders(part);
                const QString type = parseContentType(ph.values.value(QStringLiteral("content-type"))).type;
                const QString text = walk(part, depth + 1, partsLeft);
                if (text.trimmed().isEmpty()) {
                    continue;
                }
                if (type == QLatin1String("text/html")) {
                    html = text;
                } else if (type != QLatin1String("text/enriched")) {
                    return text;
                }
            }
            return html;
        }
        QStringList texts;
        for (const QByteArray &part : parts) {
            const QString text = walk(part, depth + 1, partsLeft);
            if (!text.trimmed().isEmpty()) {
                texts << text;
            }
        }
        return texts.join(QStringLiteral("\n\n"));
    }
    if (ct.type == QLatin1String("text/plain")) {
        return decodeText(decodeBody(body, h.values.value(QStringLiteral("content-transfer-encoding"))), ct.charset);
    }
    if (ct.type == QLatin1String("text/html")) {
        return htmlToText(decodeText(
            decodeBody(body, h.values.value(QStringLiteral("content-transfer-encoding"))), ct.charset));
    }
    return {};
}

} // namespace

QByteArray decodeQuotedPrintable(const QByteArray &input)
{
    QByteArray out;
    out.reserve(input.size());
    for (qsizetype i = 0; i < input.size(); ++i) {
        const char c = input.at(i);
        if (c != '=') {
            out += c;
            continue;
        }
        if (i + 1 < input.size() && (input.at(i + 1) == '\n' || input.at(i + 1) == '\r')) {
            i += (input.at(i + 1) == '\r' && i + 2 < input.size() && input.at(i + 2) == '\n') ? 2 : 1;
            continue; // soft line break
        }
        bool ok = false;
        const int v = i + 2 < input.size() ? input.mid(i + 1, 2).toInt(&ok, 16) : 0;
        if (ok) {
            out += char(v);
            i += 2;
        } else {
            out += c;
        }
    }
    return out;
}

QString htmlToText(const QString &htmlIn)
{
    QString html = htmlIn;
    static const QRegularExpression dropBlocks(
        QStringLiteral("<(script|style|head)\\b[^>]*>.*?</\\1\\s*>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression breaks(
        QStringLiteral("<\\s*(br|/p|/div|/tr|/li|/h[1-6]|/table|/blockquote)\\b[^>]*>"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    html.remove(dropBlocks);
    html.replace(breaks, QStringLiteral("\n"));
    html.remove(tags);
    static const QRegularExpression entity(QStringLiteral("&(#x?[0-9A-Fa-f]+|[A-Za-z]+);"));
    QString out;
    qsizetype last = 0;
    auto it = entity.globalMatch(html);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        last = m.capturedEnd();
        const QString name = m.captured(1);
        QString rep;
        if (name.startsWith(u'#')) {
            bool ok = false;
            const uint cp = name.startsWith(QLatin1String("#x")) || name.startsWith(QLatin1String("#X"))
                ? name.mid(2).toUInt(&ok, 16) : name.mid(1).toUInt(&ok);
            if (ok && cp > 0 && cp <= 0x10FFFF) {
                rep = QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1);
            }
        } else if (name == QLatin1String("amp")) {
            rep = QStringLiteral("&");
        } else if (name == QLatin1String("lt")) {
            rep = QStringLiteral("<");
        } else if (name == QLatin1String("gt")) {
            rep = QStringLiteral(">");
        } else if (name == QLatin1String("quot")) {
            rep = QStringLiteral("\"");
        } else if (name == QLatin1String("apos")) {
            rep = QStringLiteral("'");
        } else if (name == QLatin1String("nbsp")) {
            rep = QStringLiteral(" ");
        }
        out += rep.isEmpty() ? m.captured(0) : rep;
    }
    out += html.mid(last);
    static const QRegularExpression blankRuns(QStringLiteral("[ \\t]*\\n(?:[ \\t]*\\n){2,}"));
    out.replace(blankRuns, QStringLiteral("\n\n"));
    return out.trimmed();
}

QString plainTextBody(const QByteArray &rawMessage)
{
    int partsLeft = kMaxParts;
    return walk(rawMessage, 0, &partsLeft).trimmed();
}

} // namespace MimeParser
