#include "composeformatter.h"

#include <QQuickTextDocument>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextList>
#include <QUrl>

namespace {
QTextCursor cursorFor(QQuickTextDocument *document, int start, int end)
{
    QTextCursor cursor(document->textDocument());
    cursor.setPosition(qBound(0, start, document->textDocument()->characterCount() - 1));
    cursor.setPosition(qBound(0, end, document->textDocument()->characterCount() - 1), QTextCursor::KeepAnchor);
    return cursor;
}

QString escaped(QString text)
{
    text = text.toHtmlEscaped();
    text.replace(QChar(0x2028), QStringLiteral("<br>"));
    text.remove(QChar::ObjectReplacementCharacter);
    return text;
}

bool safeLink(const QString &url)
{
    const QUrl parsed(url, QUrl::StrictMode);
    return parsed.isValid()
        && (parsed.scheme() == QLatin1String("http") || parsed.scheme() == QLatin1String("https")
            || parsed.scheme() == QLatin1String("mailto"));
}

template<typename Apply>
void mergeFormat(QQuickTextDocument *document, int start, int end, Apply apply)
{
    if (!document || !document->textDocument()) {
        return;
    }
    QTextCursor cursor = cursorFor(document, start, end);
    QTextCharFormat format;
    apply(cursor, &format);
    if (!cursor.hasSelection()) {
        cursor.mergeCharFormat(format); // affects text typed next
    } else {
        cursor.mergeCharFormat(format);
    }
}
}

QString ComposeFormatter::toHtml(const QTextDocument &document)
{
    QString out;
    bool inList = false;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const bool listed = block.textList() != nullptr;
        if (listed && !inList) {
            out += QStringLiteral("<ul>");
        } else if (!listed && inList) {
            out += QStringLiteral("</ul>");
        }
        inList = listed;
        QString inner;
        for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid()) {
                continue;
            }
            const QTextCharFormat format = fragment.charFormat();
            QString piece = escaped(fragment.text());
            if (piece.isEmpty()) {
                continue;
            }
            if (format.fontWeight() >= QFont::DemiBold) {
                piece = QStringLiteral("<b>") + piece + QStringLiteral("</b>");
            }
            if (format.fontItalic()) {
                piece = QStringLiteral("<i>") + piece + QStringLiteral("</i>");
            }
            if (format.fontUnderline() && !format.isAnchor()) {
                piece = QStringLiteral("<u>") + piece + QStringLiteral("</u>");
            }
            if (format.isAnchor() && safeLink(format.anchorHref())) {
                piece = QStringLiteral("<a href=\"") + format.anchorHref().toHtmlEscaped()
                    + QStringLiteral("\">") + piece + QStringLiteral("</a>");
            }
            inner += piece;
        }
        if (listed) {
            out += QStringLiteral("<li>") + inner + QStringLiteral("</li>");
        } else {
            out += QStringLiteral("<div>") + (inner.isEmpty() ? QStringLiteral("<br>") : inner)
                + QStringLiteral("</div>");
        }
    }
    if (inList) {
        out += QStringLiteral("</ul>");
    }
    return out;
}

void ComposeFormatter::fromHtml(QTextDocument *document, const QString &html)
{
    document->clear();
    QTextCursor cursor(document);
    static const QRegularExpression token(QStringLiteral(R"re(<(/?)([a-zA-Z]+)([^>]*)>|([^<]+))re"));
    static const QRegularExpression hrefPattern(QStringLiteral(R"re(href="([^"]*)")re"));
    const auto unescape = [](QString text) {
        text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
        text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
        text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
        text.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
        text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
        return text;
    };
    bool bold = false;
    bool italic = false;
    bool underline = false;
    QString href;
    bool started = false;
    QTextList *list = nullptr;
    auto openBlock = [&](bool listItem, bool listStart) {
        if (started) {
            cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
        }
        started = true;
        if (listItem) {
            if (listStart || !list) {
                QTextListFormat format;
                format.setStyle(QTextListFormat::ListDisc);
                list = cursor.createList(format);
            } else {
                list->add(cursor.block());
            }
        }
    };
    bool firstItem = false;
    auto globalMatch = token.globalMatch(html);
    while (globalMatch.hasNext()) {
        const QRegularExpressionMatch match = globalMatch.next();
        if (match.capturedStart(4) >= 0) {
            const QString text = unescape(match.captured(4));
            QTextCharFormat format;
            format.setFontWeight(bold ? QFont::Bold : QFont::Normal);
            format.setFontItalic(italic);
            format.setFontUnderline(underline || !href.isEmpty());
            if (!href.isEmpty()) {
                format.setAnchor(true);
                format.setAnchorHref(href);
            }
            if (!started) {
                openBlock(false, false);
            }
            cursor.insertText(text, format);
            continue;
        }
        const bool closing = !match.captured(1).isEmpty();
        const QString tag = match.captured(2).toLower();
        if (tag == QLatin1String("b")) {
            bold = !closing;
        } else if (tag == QLatin1String("i")) {
            italic = !closing;
        } else if (tag == QLatin1String("u")) {
            underline = !closing;
        } else if (tag == QLatin1String("a")) {
            href = closing ? QString() : unescape(hrefPattern.match(match.captured(3)).captured(1));
        } else if (tag == QLatin1String("ul")) {
            list = nullptr;
            firstItem = !closing;
        } else if (tag == QLatin1String("div") && !closing) {
            openBlock(false, false);
        } else if (tag == QLatin1String("li") && !closing) {
            openBlock(true, firstItem);
            firstItem = false;
        } else if (tag == QLatin1String("br") && cursor.block().length() > 1) {
            cursor.insertText(QString(QChar::LineSeparator));
        }
    }
}

QString ComposeFormatter::toPlain(const QTextDocument &document)
{
    QString text = document.toPlainText();
    text.replace(QChar(0x2028), u'\n');
    text.remove(QChar::ObjectReplacementCharacter);
    return text;
}

QString ComposeFormatter::html(QQuickTextDocument *document) const
{
    return document && document->textDocument() ? toHtml(*document->textDocument()) : QString();
}

QString ComposeFormatter::plain(QQuickTextDocument *document) const
{
    return document && document->textDocument() ? toPlain(*document->textDocument()) : QString();
}

void ComposeFormatter::setHtml(QQuickTextDocument *document, const QString &html) const
{
    if (document && document->textDocument()) {
        fromHtml(document->textDocument(), html);
    }
}

void ComposeFormatter::setPlain(QQuickTextDocument *document, const QString &text) const
{
    if (document && document->textDocument()) {
        document->textDocument()->setPlainText(text);
    }
}

void ComposeFormatter::toggleBold(QQuickTextDocument *document, int start, int end) const
{
    mergeFormat(document, start, end, [](QTextCursor &cursor, QTextCharFormat *format) {
        format->setFontWeight(cursor.charFormat().fontWeight() >= QFont::DemiBold ? QFont::Normal : QFont::Bold);
    });
}

void ComposeFormatter::toggleItalic(QQuickTextDocument *document, int start, int end) const
{
    mergeFormat(document, start, end, [](QTextCursor &cursor, QTextCharFormat *format) {
        format->setFontItalic(!cursor.charFormat().fontItalic());
    });
}

void ComposeFormatter::toggleUnderline(QQuickTextDocument *document, int start, int end) const
{
    mergeFormat(document, start, end, [](QTextCursor &cursor, QTextCharFormat *format) {
        format->setFontUnderline(!cursor.charFormat().fontUnderline());
    });
}

void ComposeFormatter::toggleList(QQuickTextDocument *document, int cursorPosition) const
{
    if (!document || !document->textDocument()) {
        return;
    }
    QTextCursor cursor(document->textDocument());
    cursor.setPosition(qBound(0, cursorPosition, document->textDocument()->characterCount() - 1));
    if (QTextList *list = cursor.currentList()) {
        list->remove(cursor.block());
        QTextBlockFormat plainBlock = cursor.blockFormat();
        plainBlock.setIndent(0);
        cursor.setBlockFormat(plainBlock);
    } else {
        cursor.createList(QTextListFormat::ListDisc);
    }
}

bool ComposeFormatter::setLink(QQuickTextDocument *document, int start, int end, const QString &url) const
{
    const QString trimmed = url.trimmed();
    if (!document || !document->textDocument() || !safeLink(trimmed)) {
        return false;
    }
    QTextCursor cursor = cursorFor(document, start, end);
    if (!cursor.hasSelection()) {
        return false;
    }
    QTextCharFormat format;
    format.setAnchor(true);
    format.setAnchorHref(trimmed);
    format.setFontUnderline(true);
    cursor.mergeCharFormat(format);
    return true;
}
