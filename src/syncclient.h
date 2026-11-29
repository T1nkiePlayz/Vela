#pragma once

#include "mailaccount.h"
#include "mailstore.h"
#include "smtpclient.h"

#include <QDateTime>
#include <QList>
#include <QUrl>
#include <QVariantMap>

#include <atomic>
#include <memory>

using SyncCancellationToken = std::shared_ptr<std::atomic_bool>;

struct MailSyncBatch {
    QList<QVariantMap> messages;
    MailSyncState state;
    QString error;
    QString accessToken;
    QDateTime accessTokenExpiresAt;
    bool succeeded = false;
    QStringList removedRemoteIds;   // deleted on the server (Gmail history)
    QSet<QString> serverUids;       // every UID currently in the IMAP inbox
    bool hasServerUids = false;
    // IMAP non-inbox folders: remote-id prefix (S/A/T/J) -> every id currently on the server.
    QMap<QString, QSet<QString>> folderServerIds;
    QList<QVariantMap> contacts;    // {address, name} from Google People
    bool contactsFetched = false;
};

struct MailFullBodyResult {
    QString plainText;
    QString insights; // JSON from MimeParser::inspectJson (PurelyMail only for now)
    QString error;
    QString accessToken;
    QDateTime accessTokenExpiresAt;
    bool succeeded = false;
};

struct MailAttachmentResult {
    QByteArray data;
    QString error;
    bool succeeded = false;
};

struct MailActionItem {
    qint64 seq = 0;
    QString remoteId;
    QString kind; // read | star | archive | trash
    bool value = false;
};

struct MailActionResult {
    QList<qint64> done;   // applied (or permanently moot), to be removed from the queue
    QList<qint64> failed; // retry later
    QString error;
    QString accessToken;
    QDateTime accessTokenExpiresAt;
};

struct MailSendResult {
    SmtpResult::Outcome outcome = SmtpResult::Outcome::Temporary;
    QString error;
    QString remoteId;
    QString accessToken;
    QDateTime accessTokenExpiresAt;
};

struct GmailSyncEndpoints {
    QUrl tokenUrl{QStringLiteral("https://oauth2.googleapis.com/token")};
    QUrl apiBaseUrl{QStringLiteral("https://gmail.googleapis.com/gmail/v1")};
    QUrl peopleBaseUrl{QStringLiteral("https://people.googleapis.com/v1")};
};

struct PurelyMailSyncEndpoints {
    QUrl imapUrl{QStringLiteral("imaps://imap.purelymail.com:993/INBOX")};
    QUrl smtpUrl{QStringLiteral("smtps://smtp.purelymail.com:465")};
};

class GmailSyncClient final
{
public:
    explicit GmailSyncClient(GmailSyncEndpoints endpoints = {});

    MailSyncBatch sync(const MailAccount &account,
                       const QString &refreshToken,
                       const MailSyncState &state,
                       const QString &cachedAccessToken = {},
                       const QDateTime &cachedAccessTokenExpiresAt = {},
                       SyncCancellationToken cancellation = {},
                       bool wantContacts = false) const;
    MailFullBodyResult fetchPlainTextBody(const MailAccount &account,
                                          const QString &refreshToken,
                                          const QString &remoteId,
                                          const QString &cachedAccessToken = {},
                                          const QDateTime &cachedAccessTokenExpiresAt = {},
                                          SyncCancellationToken cancellation = {}) const;
    MailAttachmentResult fetchAttachment(const MailAccount &account, const QString &refreshToken,
                                         const QString &remoteId, const QString &attachmentId,
                                         SyncCancellationToken cancellation = {}) const;
    MailActionResult applyActions(const MailAccount &account, const QString &refreshToken,
                                  const QList<MailActionItem> &items,
                                  const QString &cachedAccessToken = {},
                                  const QDateTime &cachedAccessTokenExpiresAt = {},
                                  SyncCancellationToken cancellation = {}) const;

    MailSendResult send(const MailAccount &account,
                        const QString &refreshToken,
                        const QByteArray &rfc822,
                        const QString &cachedAccessToken = {},
                        const QDateTime &cachedAccessTokenExpiresAt = {},
                        SyncCancellationToken cancellation = {}) const;

private:
    GmailSyncEndpoints m_endpoints;
};

class PurelyMailImapClient final
{
public:
    explicit PurelyMailImapClient(PurelyMailSyncEndpoints endpoints = {});

    MailSyncBatch sync(const MailAccount &account,
                       const QString &password,
                       const MailSyncState &state,
                       SyncCancellationToken cancellation = {}) const;
    // Fetches up to 512 KiB of the raw message by UID and extracts its text.
    MailFullBodyResult fetchPlainTextBody(const MailAccount &account,
                                          const QString &password,
                                          const QString &remoteId,
                                          SyncCancellationToken cancellation = {}) const;
    // attachmentId is the part id reported in the message insights.
    MailAttachmentResult fetchAttachment(const MailAccount &account, const QString &password,
                                         const QString &remoteId, const QString &attachmentId,
                                         SyncCancellationToken cancellation = {}) const;
    MailActionResult applyActions(const MailAccount &account, const QString &password,
                                  const QList<MailActionItem> &items,
                                  SyncCancellationToken cancellation = {}) const;
    // Files a raw RFC 822 message in the named mailbox (e.g. "Sent") as seen. Empty error on success.
    QString appendMessage(const MailAccount &account, const QString &password,
                          const QString &mailbox, const QByteArray &rfc822,
                          SyncCancellationToken cancellation = {}) const;
    // Mirrors a draft into the server's Drafts folder: removes any copy carrying messageIdHeader,
    // then files rfc822 with \\Draft (an empty rfc822 only removes). Empty error on success.
    QString replaceDraft(const MailAccount &account, const QString &password,
                         const QString &messageIdHeader, const QByteArray &rfc822,
                         SyncCancellationToken cancellation = {}) const;

private:
    PurelyMailSyncEndpoints m_endpoints;
};
