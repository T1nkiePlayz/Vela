#include "htmlsanitizer.h"

#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>

namespace HtmlSanitizer {
namespace {

constexpr qsizetype kMaxOutput = 2 * 1024 * 1024;
constexpr qsizetype kMaxInput = 4 * 1024 * 1024;
constexpr int kMaxDepth = 100;

const QSet<QString> &allowed()
{
    static const QSet<QString> tags{
        "a", "b", "strong", "i", "em", "u", "s", "strike", "small", "big", "sub", "sup", "code", "pre",
        "p", "div", "span", "br", "hr", "blockquote", "ul", "ol", "li", "h1", "h2", "h3", "h4", "h5", "h6",
        "table", "thead", "tbody", "tfoot", "tr", "td", "th", "center", "font"};
    return tags;
}

const QSet<QString> &voidTags()
{
    static const QSet<QString> tags{"br", "hr"};
    return tags;
}

// Content of these is discarded entirely.
const QSet<QString> &dropWithContent()
{
    static const QSet<QString> tags{"script", "style", "head", "title", "iframe", "object", "embed", "svg",
                                    "math", "form", "template", "noscript", "applet", "audio", "video",
                                    "canvas", "select", "textarea", "button", "frameset"};
    return tags;
}

QString escape(const QString &s)
{
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        if (c == u'<') {
            out += QStringLiteral("&lt;");
        } else if (c == u'>') {
            out += QStringLiteral("&gt;");
        } else if (c == u'&') {
            out += QStringLiteral("&amp;");
        } else if (c == u'"') {
            out += QStringLiteral("&quot;");
        } else if (c.unicode() >= 0x20 || c == u'\n' || c == u'\t') {
            out += c;
        }
    }
    return out;
}

QString decodeEntitiesMinimal(const QString &s)
{
    QString r = s;
    r.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    r.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    r.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return r;
}

QString safeHref(const QString &raw)
{
    QString v = decodeEntitiesMinimal(raw).trimmed();
    QString stripped;
    for (const QChar c : v) { // browsers ignore control chars/whitespace inside schemes
        if (c.unicode() > 0x20 && c.unicode() != 0x7f) {
            stripped += c;
        }
    }
    const QUrl url(stripped, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")
                           && scheme != QLatin1String("mailto"))) {
        return {};
    }
    if (scheme != QLatin1String("mailto") && url.host().isEmpty()) {
        return {};
    }
    return stripped.left(2048);
}

// Returns a validated CSS colour or an empty string. Only literal forms are
// accepted (no url(), var(), expression() or anything parenthesised but rgb()).
QString safeColor(const QString &raw)
{
    static const QRegularExpression re(QStringLiteral(
        "^(#[0-9a-fA-F]{3}|#[0-9a-fA-F]{6}|[a-zA-Z]{3,20}|rgb\\(\\s*\\d{1,3}\\s*,\\s*\\d{1,3}\\s*,\\s*\\d{1,3}\\s*\\))$"));
    const QString v = raw.trimmed();
    return re.match(v).hasMatch() ? v.toLower() : QString{};
}

// Rebuilds a style string from an allowlist of harmless declarations.
QString safeStyle(const QString &raw, bool boxTag)
{
    QString out;
    for (const QString &decl : decodeEntitiesMinimal(raw).left(2000).split(u';', Qt::SkipEmptyParts)) {
        const qsizetype colon = decl.indexOf(u':');
        if (colon <= 0) {
            continue;
        }
        const QString prop = decl.left(colon).trimmed().toLower();
        QString val = decl.mid(colon + 1).trimmed().toLower();
        val.remove(QStringLiteral("!important"));
        val = val.trimmed();
        if (prop == QLatin1String("color")) {
            const QString c = safeColor(val);
            if (!c.isEmpty()) {
                out += QStringLiteral("color:") + c + u';';
            }
        } else if (prop == QLatin1String("background-color") || prop == QLatin1String("background")) {
            const QString c = safeColor(val);
            if (boxTag && !c.isEmpty()) {
                out += QStringLiteral("background-color:") + c + u';';
            }
        } else if (prop == QLatin1String("font-weight")) {
            if (val == QLatin1String("bold") || val == QLatin1String("normal") || val == QLatin1String("600")
                || val == QLatin1String("700") || val == QLatin1String("800") || val == QLatin1String("400")) {
                out += QStringLiteral("font-weight:") + val + u';';
            }
        } else if (prop == QLatin1String("font-style")) {
            if (val == QLatin1String("italic") || val == QLatin1String("normal")) {
                out += QStringLiteral("font-style:") + val + u';';
            }
        } else if (prop == QLatin1String("text-decoration")) {
            if (val == QLatin1String("underline") || val == QLatin1String("line-through")
                || val == QLatin1String("none")) {
                out += QStringLiteral("text-decoration:") + val + u';';
            }
        } else if (prop == QLatin1String("text-align")) {
            if (val == QLatin1String("left") || val == QLatin1String("right") || val == QLatin1String("center")) {
                out += QStringLiteral("text-align:") + val + u';';
            }
        } else if (prop == QLatin1String("font-size")) {
            static const QRegularExpression size(QStringLiteral("^(\\d{1,2})(px|pt)$"));
            const auto m = size.match(val);
            if (m.hasMatch() && m.captured(1).toInt() >= 8 && m.captured(1).toInt() <= 48) {
                out += QStringLiteral("font-size:") + val + u';';
            }
        }
    }
    return out;
}

bool isNameChar(QChar c) { return c.isLetterOrNumber() || c == u'-' || c == u':' || c == u'_'; }

} // namespace

namespace {
Result sanitizeImpl(const QString &input, bool allowImages)
{
    Result result;
    const QString in = input.size() > kMaxInput ? input.left(kMaxInput) : input;
    result.truncated = input.size() > kMaxInput;
    QString out;
    QStringList stack;
    QString skipUntil; // inside a dropped element
    int skipDepth = 0;
    const qsizetype n = in.size();
    qsizetype i = 0;

    auto closeAll = [&]() {
        while (!stack.isEmpty()) {
            out += QStringLiteral("</") + stack.takeLast() + u'>';
        }
    };

    while (i < n) {
        if (out.size() > kMaxOutput) {
            result.truncated = true;
            break;
        }
        if (in.at(i) != u'<') {
            const qsizetype next = in.indexOf(u'<', i);
            const qsizetype end = next < 0 ? n : next;
            if (skipUntil.isEmpty()) {
                const QString text = in.mid(i, end - i);
                // Keep well-formed entities, escape the rest.
                QString piece;
                qsizetype k = 0;
                while (k < text.size()) {
                    if (text.at(k) == u'&') {
                        const qsizetype semi = text.indexOf(u';', k);
                        if (semi > k && semi - k <= 10) {
                            bool ok = true;
                            for (qsizetype m = k + 1; m < semi; ++m) {
                                ok = ok && (text.at(m).isLetterOrNumber() || text.at(m) == u'#');
                            }
                            if (ok) {
                                piece += text.mid(k, semi - k + 1);
                                k = semi + 1;
                                continue;
                            }
                        }
                    }
                    piece += escape(text.mid(k, 1));
                    ++k;
                }
                out += piece;
            }
            i = end;
            continue;
        }
        if (in.mid(i, 4) == QLatin1String("<!--")) {
            const qsizetype e = in.indexOf(QLatin1String("-->"), i + 4);
            i = e < 0 ? n : e + 3;
            continue;
        }
        if (i + 1 < n && (in.at(i + 1) == u'!' || in.at(i + 1) == u'?')) {
            const qsizetype e = in.indexOf(u'>', i);
            i = e < 0 ? n : e + 1;
            continue;
        }
        qsizetype j = i + 1;
        const bool closing = j < n && in.at(j) == u'/';
        if (closing) {
            ++j;
        }
        const qsizetype nameStart = j;
        while (j < n && isNameChar(in.at(j))) {
            ++j;
        }
        if (j == nameStart) { // stray "<"
            if (skipUntil.isEmpty()) {
                out += QStringLiteral("&lt;");
            }
            ++i;
            continue;
        }
        const QString name = in.mid(nameStart, j - nameStart).toLower();
        // Attributes.
        QString href;
        QString imgSrc;
        QString imgSize;
        QString rawStyle;
        QString attrColor;
        QString attrBg;
        QString attrAlign;
        bool selfClose = false;
        while (j < n && in.at(j) != u'>') {
            if (in.at(j).isSpace()) {
                ++j;
                continue;
            }
            if (in.at(j) == u'/') {
                selfClose = true;
                ++j;
                continue;
            }
            selfClose = false;
            const qsizetype aStart = j;
            while (j < n && !in.at(j).isSpace() && in.at(j) != u'=' && in.at(j) != u'>' && in.at(j) != u'/') {
                ++j;
            }
            const QString attr = in.mid(aStart, j - aStart).toLower();
            while (j < n && in.at(j).isSpace()) {
                ++j;
            }
            QString value;
            if (j < n && in.at(j) == u'=') {
                ++j;
                while (j < n && in.at(j).isSpace()) {
                    ++j;
                }
                if (j < n && (in.at(j) == u'"' || in.at(j) == u'\'')) {
                    const QChar q = in.at(j++);
                    const qsizetype e = in.indexOf(q, j);
                    value = in.mid(j, (e < 0 ? n : e) - j);
                    j = e < 0 ? n : e + 1;
                } else {
                    const qsizetype vs = j;
                    while (j < n && !in.at(j).isSpace() && in.at(j) != u'>') {
                        ++j;
                    }
                    value = in.mid(vs, j - vs);
                }
            }
            if (attr == QLatin1String("style")) {
                rawStyle = value;
            } else if (attr == QLatin1String("color") && name == QLatin1String("font")) {
                attrColor = safeColor(value);
            } else if (attr == QLatin1String("bgcolor")) {
                attrBg = safeColor(value);
            } else if (attr == QLatin1String("align")) {
                const QString a = value.trimmed().toLower();
                if (a == QLatin1String("left") || a == QLatin1String("right") || a == QLatin1String("center")) {
                    attrAlign = a;
                }
            }
            if (name == QLatin1String("a") && attr == QLatin1String("href")) {
                href = safeHref(value);
            } else if (name == QLatin1String("img")) {
                if (attr == QLatin1String("src")) {
                    imgSrc = safeHref(value);
                } else if ((attr == QLatin1String("width") || attr == QLatin1String("height"))
                           && !value.isEmpty() && value.size() <= 4 && value.toInt() > 0) {
                    imgSize += QLatin1Char(' ') + attr + QStringLiteral("=\"") + QString::number(value.toInt())
                        + QLatin1Char('"');
                }
            }
        }
        i = j < n ? j + 1 : n;

        if (!skipUntil.isEmpty()) {
            if (name == skipUntil) {
                if (closing) {
                    if (--skipDepth <= 0) {
                        skipUntil.clear();
                    }
                } else if (!selfClose) {
                    ++skipDepth;
                }
            }
            continue;
        }
        if (!closing && dropWithContent().contains(name)) {
            if (!selfClose) {
                skipUntil = name;
                skipDepth = 1;
            }
            continue;
        }
        if (name == QLatin1String("img") || name == QLatin1String("picture") || name == QLatin1String("source")) {
            if (!closing && name == QLatin1String("img")) {
                if (allowImages && imgSrc.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
                    out += QStringLiteral("<img src=\"") + escape(imgSrc) + QLatin1Char('"') + imgSize
                        + QLatin1Char('>');
                } else {
                    ++result.blockedImages;
                }
            }
            continue;
        }
        if (!allowed().contains(name)) {
            continue; // unknown tag: drop the tag, keep its text
        }
        if (closing) {
            const qsizetype pos = stack.lastIndexOf(name);
            if (pos < 0) {
                continue;
            }
            while (stack.size() > pos) {
                out += QStringLiteral("</") + stack.takeLast() + u'>';
            }
            continue;
        }
        if (voidTags().contains(name)) {
            out += QLatin1Char('<') + name + QStringLiteral(">");
            continue;
        }
        if (stack.size() >= kMaxDepth) {
            continue;
        }
        const bool box = name == QLatin1String("td") || name == QLatin1String("th")
            || name == QLatin1String("table") || name == QLatin1String("div") || name == QLatin1String("p")
            || name == QLatin1String("span");
        QString style = safeStyle(rawStyle, box);
        if (!attrColor.isEmpty()) {
            style += QStringLiteral("color:") + attrColor + u';';
        }
        if (box && !attrBg.isEmpty()) {
            style += QStringLiteral("background-color:") + attrBg + u';';
        }
        if (!attrAlign.isEmpty()) {
            style += QStringLiteral("text-align:") + attrAlign + u';';
        }
        const QString styleAttr = style.isEmpty() ? QString{}
                                                  : QStringLiteral(" style=\"") + style + QLatin1Char('"');
        if (name == QLatin1String("a")) {
            out += href.isEmpty() ? QStringLiteral("<a") + styleAttr + u'>'
                                  : QStringLiteral("<a href=\"") + escape(href) + QLatin1Char('"') + styleAttr
                                        + u'>';
        } else {
            out += QLatin1Char('<') + name + styleAttr + u'>';
        }
        stack << name;
    }
    closeAll();
    result.html = out;
    return result;
}
} // namespace

Result sanitize(const QString &input)
{
    Result result = sanitizeImpl(input, false);
    if (result.blockedImages > 0) {
        result.htmlWithImages = sanitizeImpl(input, true).html;
    }
    return result;
}

} // namespace HtmlSanitizer
