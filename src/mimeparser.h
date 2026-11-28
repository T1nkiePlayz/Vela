#pragma once

#include <QByteArray>
#include <QString>

namespace MimeParser {

// Extracts a human-readable plain-text body from a raw RFC 5322 message.
// Prefers text/plain (also inside multipart/alternative), falls back to a
// text rendering of text/html. HTML is never rendered or executed. Attachments
// are skipped. Returns an empty string when no text part exists.
QString plainTextBody(const QByteArray &rawMessage);

QString htmlToText(const QString &html);
QByteArray decodeQuotedPrintable(const QByteArray &input);

}
