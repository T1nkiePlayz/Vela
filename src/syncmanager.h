#pragma once

#include "mailaccount.h"
#include "syncclient.h"

#include <QObject>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

class CredentialVault;
class MailStore;

class SyncManager final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)

public:
    static constexpr int ReconciliationIntervalMs = 60'000;

    SyncManager(MailStore *store,
                CredentialVault *credentialVault,
                GmailSyncEndpoints gmailEndpoints = {},
                PurelyMailSyncEndpoints purelyMailEndpoints = {},
                QObject *parent = nullptr);
    ~SyncManager() override;

    QString status() const;
    bool busy() const;
    int reconciliationIntervalMs() const;
    Q_INVOKABLE void syncNow();
    void cancelAccountSync(const QString &accountId);
    void pruneAccountTokens();

signals:
    void statusChanged();
    void messagesUpdated();

private:
    struct CachedAccessToken {
        QString clientId;
        QString value;
        QDateTime expiresAt;
    };

    void completeAccountSync(const MailAccount &account, const MailSyncBatch &batch);
    void setStatus(const QString &status);

    MailStore *m_store = nullptr;
    CredentialVault *m_credentialVault = nullptr;
    GmailSyncEndpoints m_gmailEndpoints;
    PurelyMailSyncEndpoints m_purelyMailEndpoints;
    QTimer m_timer;
    QThreadPool m_workerPool;
    QSet<QString> m_activeAccounts;
    QHash<QString, SyncCancellationToken> m_cancellationTokens;
    QHash<QString, CachedAccessToken> m_gmailAccessTokens;
    QStringList m_errors;
    QString m_status = QStringLiteral("Waiting for mail sync");
    int m_totalAccounts = 0;
    int m_completedAccounts = 0;
    int m_syncedMessages = 0;
};
