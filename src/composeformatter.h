#pragma once

#include <QObject>

class QQuickTextDocument;
class QTextDocument;

// Rich-text helper for the compose editor: toolbar formatting and serialising the
// editor document to minimal, safe HTML (b/i/u/a/ul/li/div only) plus plain text.
class ComposeFormatter final : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    static QString toHtml(const QTextDocument &document);
    static QString toPlain(const QTextDocument &document);
    // Inverse of toHtml for the small tag set it emits (div, ul/li, b, i, u, a, br).
    static void fromHtml(QTextDocument *document, const QString &html);

    Q_INVOKABLE QString html(QQuickTextDocument *document) const;
    Q_INVOKABLE QString plain(QQuickTextDocument *document) const;
    Q_INVOKABLE void setHtml(QQuickTextDocument *document, const QString &html) const;
    Q_INVOKABLE void setPlain(QQuickTextDocument *document, const QString &text) const;
    Q_INVOKABLE void toggleBold(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE void toggleItalic(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE void toggleUnderline(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE void toggleList(QQuickTextDocument *document, int cursor) const;
    // Only http(s) and mailto links are accepted. Returns false otherwise.
    Q_INVOKABLE bool setLink(QQuickTextDocument *document, int start, int end, const QString &url) const;
};
