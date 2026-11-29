#include "mimeparser.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUrl>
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

QList<QByteArray> splitParts(const QByteArray &body, const QString &boundary)
{
    QList<QByteArray> parts;
    const QByteArray delim = "--" + boundary.toLatin1();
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
    return parts;
}

QString findHtml(const QByteArray &raw, int depth, int *partsLeft)
{
    if (depth > kMaxDepth || --(*partsLeft) < 0) {
        return {};
    }
    const Headers h = parseHeaders(raw);
    const ContentType ct = parseContentType(h.values.value(QStringLiteral("content-type")));
    if (h.values.value(QStringLiteral("content-disposition")).toLower().startsWith(QLatin1String("attachment"))) {
        return {};
    }
    if (ct.type.startsWith(QLatin1String("multipart/")) && !ct.boundary.isEmpty()) {
        const QList<QByteArray> parts = splitParts(raw.mid(h.bodyStart), ct.boundary);
        for (const QByteArray &part : parts) {
            const QString html = findHtml(part, depth + 1, partsLeft);
            if (!html.isEmpty()) {
                return html;
            }
        }
        return {};
    }
    if (ct.type == QLatin1String("text/html")) {
        return decodeText(decodeBody(raw.mid(h.bodyStart),
                                     h.values.value(QStringLiteral("content-transfer-encoding"))), ct.charset);
    }
    return {};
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
        const QList<QByteArray> parts = splitParts(body, ct.boundary);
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

struct Insights {
    QJsonArray attachments;
    QJsonArray links;
    QSet<QString> seenLinks;
    int trackers = 0;
    QStringList warnings;
    int nextId = 0;
    int wantId = -1;
    QByteArray wanted;
    bool found = false;
};

QString domainOf(const QString &address)
{
    const qsizetype at = address.lastIndexOf(u'@');
    QString d = at >= 0 ? address.mid(at + 1) : address;
    d = d.section(u'>', 0, 0).trimmed().toLower();
    return d;
}

QString registrable(const QString &host)
{
    const QStringList labels = host.toLower().split(u'.', Qt::SkipEmptyParts);
    return labels.size() <= 2 ? labels.join(u'.') : labels.mid(labels.size() - 2).join(u'.');
}

void addLink(Insights &in, const QString &url, const QString &anchorText)
{
    if (in.links.size() >= 25 || in.seenLinks.contains(url)) {
        return;
    }
    const QUrl u(url, QUrl::StrictMode);
    const QString scheme = u.scheme().toLower();
    if (!u.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        return;
    }
    in.seenLinks.insert(url);
    bool deceptive = false;
    static const QRegularExpression looksLikeUrl(
        QStringLiteral("^\\s*(?:https?://)?([a-z0-9-]+(?:\\.[a-z0-9-]+)+)(?:[/?#]\\S*)?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = looksLikeUrl.match(anchorText);
    if (m.hasMatch() && registrable(m.captured(1)) != registrable(u.host())) {
        deceptive = true;
        in.warnings << QStringLiteral("A link says \"%1\" but goes to %2.")
                           .arg(m.captured(1).left(60), u.host().left(60));
    }
    if (u.host().startsWith(QLatin1String("xn--")) || u.host().contains(QLatin1String(".xn--"))) {
        deceptive = true;
        in.warnings << QStringLiteral("A link uses an internationalized (punycode) domain: %1.").arg(u.host().left(60));
    }
    in.links.append(QJsonObject{{QStringLiteral("host"), u.host()},
                                {QStringLiteral("url"), url.left(300)},
                                {QStringLiteral("deceptive"), deceptive}});
}

void scanText(Insights &in, const QString &text, bool html)
{
    static const QRegularExpression anchor(
        QStringLiteral("<a\\b[^>]*?href\\s*=\\s*[\"']([^\"']+)[\"'][^>]*>(.*?)</a>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression bare(QStringLiteral("https?://[^\\s<>\"')\\]]+"),
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression img(QStringLiteral("<img\\b[^>]*>"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tag(QStringLiteral("<[^>]*>"));
    if (html) {
        auto it = anchor.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            addLink(in, m.captured(1).trimmed(), QString(m.captured(2)).remove(tag).trimmed());
        }
        auto im = img.globalMatch(text);
        while (im.hasNext()) {
            const QString t = im.next().captured(0).toLower();
            const bool tiny = t.contains(QRegularExpression(QStringLiteral("(?:width|height)\\s*=\\s*[\"']?[01](?:px)?[\"' />]")));
            if (tiny && t.contains(QLatin1String("http"))) {
                ++in.trackers;
            }
        }
    } else {
        auto it = bare.globalMatch(text);
        while (it.hasNext()) {
            addLink(in, it.next().captured(0), {});
        }
    }
}

void collect(const QByteArray &raw, int depth, int *partsLeft, Insights &in)
{
    if (depth > kMaxDepth || --(*partsLeft) < 0) {
        return;
    }
    const Headers h = parseHeaders(raw);
    const ContentType ct = parseContentType(h.values.value(QStringLiteral("content-type")));
    const QByteArray body = raw.mid(h.bodyStart);
    const QString disposition = h.values.value(QStringLiteral("content-disposition"));
    if (ct.type.startsWith(QLatin1String("multipart/")) && !ct.boundary.isEmpty()) {
        const QByteArray delim = "--" + ct.boundary.toLatin1();
        qsizetype pos = body.indexOf(delim);
        while (pos >= 0) {
            const qsizetype lineEnd = body.indexOf('\n', pos);
            if (lineEnd < 0 || body.mid(pos + delim.size(), 2) == "--") {
                break;
            }
            const qsizetype next = body.indexOf("\n" + delim, lineEnd);
            collect(next < 0 ? body.mid(lineEnd + 1) : body.mid(lineEnd + 1, next - lineEnd - 1),
                    depth + 1, partsLeft, in);
            if (next < 0) {
                break;
            }
            pos = next + 1;
        }
        return;
    }
    const bool isText = ct.type == QLatin1String("text/plain") || ct.type == QLatin1String("text/html");
    if (disposition.toLower().startsWith(QLatin1String("attachment")) || !isText) {
        QString name = param(disposition, QStringLiteral("filename"));
        if (name.isEmpty()) {
            name = param(h.values.value(QStringLiteral("content-type")), QStringLiteral("name"));
        }
        const int attachmentId = name.isEmpty() ? -1 : in.nextId++;
        if (attachmentId >= 0 && attachmentId == in.wantId) {
            in.wanted = decodeBody(body, h.values.value(QStringLiteral("content-transfer-encoding")));
            in.found = true;
        }
        if (!name.isEmpty() && in.attachments.size() < 50) {
            qint64 size = body.size();
            if (h.values.value(QStringLiteral("content-transfer-encoding")).trimmed().toLower()
                == QLatin1String("base64")) {
                size = size * 3 / 4;
            }
            in.attachments.append(QJsonObject{{QStringLiteral("name"), name.left(200)},
                                              {QStringLiteral("type"), ct.type},
                                              {QStringLiteral("size"), size},
                                              {QStringLiteral("id"), QString::number(attachmentId)}});
            static const QRegularExpression risky(
                QStringLiteral("\\.(exe|scr|bat|cmd|com|pif|js|jse|vbs|wsf|msi|jar|lnk|hta|iso|img)$"),
                QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression doubleExt(
                QStringLiteral("\\.(pdf|docx?|xlsx?|jpe?g|png|txt)\\.(exe|scr|bat|cmd|js|vbs|lnk|jar)$"),
                QRegularExpression::CaseInsensitiveOption);
            if (doubleExt.match(name).hasMatch()) {
                in.warnings << QStringLiteral("Attachment \"%1\" hides an executable extension.").arg(name.left(60));
            } else if (risky.match(name).hasMatch()) {
                in.warnings << QStringLiteral("Attachment \"%1\" is an executable or script file type.").arg(name.left(60));
            }
        }
        return;
    }
    scanText(in, decodeText(decodeBody(body, h.values.value(QStringLiteral("content-transfer-encoding"))), ct.charset),
             ct.type == QLatin1String("text/html"));
}

} // namespace

QString inspectJson(const QByteArray &raw)
{
    Insights in;
    const Headers h = parseHeaders(raw);
    QJsonObject auth;
    const QString ar = h.values.value(QStringLiteral("authentication-results"));
    for (const char *mech : {"spf", "dkim", "dmarc"}) {
        const QRegularExpression re(QStringLiteral("\\b%1\\s*=\\s*([a-z]+)").arg(QLatin1String(mech)),
                                    QRegularExpression::CaseInsensitiveOption);
        const auto m = re.match(ar);
        if (m.hasMatch()) {
            const QString v = m.captured(1).toLower();
            auth.insert(QLatin1String(mech), v);
            if (v == QLatin1String("fail") || v == QLatin1String("softfail")) {
                in.warnings << QStringLiteral("%1 check %2: the sender may be forged.")
                                   .arg(QString::fromLatin1(mech).toUpper(), v);
            }
        }
    }
    const QString fromDomain = registrable(domainOf(h.values.value(QStringLiteral("from"))));
    const QString replyDomain = registrable(domainOf(h.values.value(QStringLiteral("reply-to"))));
    const bool mismatch = !replyDomain.isEmpty() && !fromDomain.isEmpty() && replyDomain != fromDomain;
    if (mismatch) {
        in.warnings << QStringLiteral("Replies go to %1, not the sender's domain %2.").arg(replyDomain, fromDomain);
    }
    QString unsubscribe;
    static const QRegularExpression angle(QStringLiteral("<([^>]+)>"));
    auto it = angle.globalMatch(h.values.value(QStringLiteral("list-unsubscribe")));
    while (it.hasNext()) {
        const QString v = it.next().captured(1).trimmed();
        if (v.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
            unsubscribe = v;
            break;
        }
        if (unsubscribe.isEmpty() && v.startsWith(QLatin1String("mailto:"), Qt::CaseInsensitive)) {
            unsubscribe = v;
        }
    }
    int partsLeft = kMaxParts;
    collect(raw, 0, &partsLeft, in);
    if (in.trackers > 0) {
        in.warnings << QStringLiteral("%1 tracking pixel(s) would report when you open this message.").arg(in.trackers);
    }
    in.warnings.removeDuplicates();
    while (in.warnings.size() > 8) {
        in.warnings.removeLast();
    }
    QJsonObject o{{QStringLiteral("auth"), auth},
                  {QStringLiteral("replyToMismatch"), mismatch},
                  {QStringLiteral("unsubscribe"), unsubscribe.left(500)},
                  {QStringLiteral("attachments"), in.attachments},
                  {QStringLiteral("links"), in.links},
                  {QStringLiteral("trackers"), in.trackers},
                  {QStringLiteral("warnings"), QJsonArray::fromStringList(in.warnings)}};
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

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

bool attachmentData(const QByteArray &rawMessage, const QString &id, QByteArray *data)
{
    bool ok = false;
    const int want = id.toInt(&ok);
    if (!ok || want < 0) {
        return false;
    }
    Insights in;
    in.wantId = want;
    int partsLeft = kMaxParts;
    collect(rawMessage, 0, &partsLeft, in);
    if (in.found) {
        *data = in.wanted;
    }
    return in.found;
}

QString htmlPart(const QByteArray &rawMessage)
{
    int partsLeft = kMaxParts;
    return findHtml(rawMessage, 0, &partsLeft);
}

QString plainTextBody(const QByteArray &rawMessage)
{
    int partsLeft = kMaxParts;
    return walk(rawMessage, 0, &partsLeft).trimmed();
}

} // namespace MimeParser
