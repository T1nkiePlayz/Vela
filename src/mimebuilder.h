#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

struct OutgoingAttachment {
    QString name;
    QString mimeType;
    QByteArray data;
};

struct OutgoingMessage {
    QString fromAddress;
    QString fromName;
    QStringList to;
    QStringList cc;
    QStringList bcc;   // used for the envelope only, never written to headers
    QString subject;
    QString plainText;
    QString html;      // optional; produces multipart/alternative
    QString inReplyTo; // optional Message-ID, with angle brackets
    QString references;
    QString messageId; // generated when empty
    QDateTime date;    // now when invalid
    QList<OutgoingAttachment> attachments;
};

namespace MimeBuilder {

bool validAddress(const QString &address);
// Builds an RFC 5322 message with CRLF line endings. Returns empty and sets
// *error for invalid addresses or header-injection attempts.
QByteArray build(OutgoingMessage message, QString *error, QString *messageIdOut = nullptr);
QStringList envelopeRecipients(const OutgoingMessage &message);
QString encodeHeaderWord(const QString &text);

}
