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
};

struct MailFullBodyResult {
    QString plainText;
    QString insights; // JSON from MimeParser::inspectJson (PurelyMail only for now)
    QString error;
    QString accessToken;
    QDateTime accessTokenExpiresAt;
    bool succeeded = false;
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
                       SyncCancellationToken cancellation = {}) const;
    MailFullBodyResult fetchPlainTextBody(const MailAccount &account,
                                          const QString &refreshToken,
                                          const QString &remoteId,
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

private:
    PurelyMailSyncEndpoints m_endpoints;
};
