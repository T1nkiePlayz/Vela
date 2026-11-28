#pragma once

#include "mailaccount.h"

#include <QObject>
#include <QHash>
#include <QSet>
#include <QVariantList>
#include <QThreadPool>

class CredentialVault;
class GmailOAuthSession;
class MailStore;
class SyncController;

class AccountManager final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList accounts READ accounts NOTIFY accountsChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
    Q_PROPERTY(bool gmailAuthorizationInProgress READ gmailAuthorizationInProgress
               NOTIFY accountsChanged)

public:
    AccountManager(MailStore *store, CredentialVault *credentialVault, QObject *parent = nullptr);
    ~AccountManager() override;

    QVariantList accounts() const;
    QString lastError() const;
    bool gmailAuthorizationInProgress() const;
    QString initializationError() const;
    void setSyncManager(SyncController *syncManager);

    Q_INVOKABLE QString addAccount(const QString &provider,
                                   const QString &email,
                                   const QString &displayName,
                                   const QString &oauthClientId = {});
    Q_INVOKABLE bool removeAccount(const QString &accountId);
    Q_INVOKABLE bool addSenderIdentity(const QString &accountId, const QString &email);
    Q_INVOKABLE bool savePurelyMailPassword(const QString &accountId, const QString &password);
    Q_INVOKABLE bool removeSenderIdentity(const QString &accountId, const QString &email);
    Q_INVOKABLE bool setDefaultFrom(const QString &accountId, const QString &email);
    Q_INVOKABLE bool authorizeGmail(const QString &accountId, const QString &clientId);
    Q_INVOKABLE void cancelGmailAuthorization(const QString &accountId);
    Q_INVOKABLE void refreshAuthorizationStatus();
    Q_INVOKABLE void clearError();

signals:
    void accountsChanged();
    void lastErrorChanged();
    void authorizationStatusCheckFinished();

private:
    bool loadAccounts();
    bool saveAccount(int index);
    int indexForId(const QString &accountId) const;
    void setError(const QString &error);

    MailStore *m_store = nullptr;
    CredentialVault *m_credentialVault = nullptr;
    SyncController *m_syncManager = nullptr;
    GmailOAuthSession *m_gmailOAuth = nullptr;
    QList<MailAccount> m_accounts;
    QSet<QString> m_authorizedAccounts;
    QHash<QString, QString> m_authorizationStatuses;
    QHash<QString, QString> m_previousAuthorizationStatuses;
    QString m_pendingAuthorizationAccountId;
    QString m_pendingAuthorizationClientId;
    bool m_statusLookupInProgress = false;
    QString m_lastError;
    QString m_initializationError;
    QThreadPool m_statusLookupPool;
};
