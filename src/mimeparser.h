#pragma once

#include <QByteArray>
#include <QString>

namespace MimeParser {

// Extracts a human-readable plain-text body from a raw RFC 5322 message.
// Prefers text/plain (also inside multipart/alternative), falls back to a
// text rendering of text/html. HTML is never rendered or executed. Attachments
// are skipped. Returns an empty string when no text part exists.
QString plainTextBody(const QByteArray &rawMessage);

// Security/provenance analysis of a raw message, as compact JSON:
// {auth:{spf,dkim,dmarc}, replyToMismatch, unsubscribe, attachments:[{name,type,size}],
//  links:[{host,url,deceptive}], trackers, warnings:[...]}. Nothing is fetched or rendered.
QString inspectJson(const QByteArray &rawMessage);

// First text/html part, decoded to Unicode (untrusted; must be sanitized before display).
QString htmlPart(const QByteArray &rawMessage);

// Decoded bytes of the attachment with the id reported by inspectJson.
bool attachmentData(const QByteArray &rawMessage, const QString &id, QByteArray *data);

QString htmlToText(const QString &html);
QByteArray decodeQuotedPrintable(const QByteArray &input);

}
