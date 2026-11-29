#include "composeformatter.h"

#include <QQuickTextDocument>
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
