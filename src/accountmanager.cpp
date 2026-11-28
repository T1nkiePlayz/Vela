#include "accountmanager.h"

#include "credentialvault.h"
#include "gmailoauthsession.h"
#include "mailstore.h"
#include "syncmanager.h"

#include <QDesktopServices>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>
#include <QUrl>
#include <QUuid>
#include <QStringList>

#include <algorithm>
#include <iterator>

namespace {

QString providerName(MailProvider provider)
{
    switch (provider) {
    case MailProvider::Gmail:
        return QStringLiteral("gmail");
    case MailProvider::PurelyMail:
        return QStringLiteral("purelymail");
    }
    return {};
}

QString activeGmailCredentialKind(const MailAccount &account)
{
    return account.oauthCredentialClientId.isEmpty()
               ? CredentialVault::legacyGmailRefreshTokenKind()
               : CredentialVault::gmailRefreshTokenKind(account.oauthCredentialClientId);
}

} // namespace

AccountManager::AccountManager(MailStore *store,
                               CredentialVault *credentialVault,
                               QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_credentialVault(credentialVault)
    , m_gmailOAuth(new GmailOAuthSession(credentialVault, this))
{
    if (!loadAccounts()) {
        m_initializationError = m_lastError;
    }

    connect(m_gmailOAuth, &GmailOAuthSession::authorizationUrlReady,
            this, [this](const QUrl &url) {
        if (!QDesktopServices::openUrl(url)) {
            const QString accountId = m_pendingAuthorizationAccountId;
            m_gmailOAuth->cancel();
            if (!accountId.isEmpty()) {
                QString previousStatus = m_previousAuthorizationStatuses.take(accountId);
                if (previousStatus.isEmpty()) {
                    previousStatus = QStringLiteral("not-authorized");
                }
                m_authorizationStatuses.insert(accountId, previousStatus);
                m_pendingAuthorizationAccountId.clear();
                m_pendingAuthorizationClientId.clear();
                emit accountsChanged();
            }
            setError(QStringLiteral("Could not open the system browser for Gmail authorization."));
        }
    });
    connect(m_gmailOAuth, &GmailOAuthSession::accountAuthorized,
            this, [this](const QString &accountId) {
        const int index = indexForId(accountId);
        const QString newClientId = m_pendingAuthorizationClientId;
        if (accountId != m_pendingAuthorizationAccountId || index < 0 || newClientId.isEmpty()) {
            setError(QStringLiteral("Gmail authorization completed without a matching pending account."));
            return;
        }

        MailAccount &account = m_accounts[index];
        const QString previousClientId = account.oauthClientId;
        const QString previousCredentialClientId = account.oauthCredentialClientId;
        const QString previousCredentialKind = activeGmailCredentialKind(account);
        const QString newCredentialKind = CredentialVault::gmailRefreshTokenKind(newClientId);
        const bool configurationChanged = account.oauthClientId != newClientId
            || account.oauthCredentialClientId != newClientId;
        if (configurationChanged) {
            account.oauthClientId = newClientId;
            account.oauthCredentialClientId = newClientId;
            QString error;
            if (!m_store || !m_store->saveAccount(account, &error)) {
                account.oauthClientId = previousClientId;
                account.oauthCredentialClientId = previousCredentialClientId;

                QString cleanupError;
                if (previousCredentialKind != newCredentialKind
                    && (!m_credentialVault
                        || !m_credentialVault->remove(accountId, newCredentialKind,
                                                      &cleanupError))) {
                    if (cleanupError.isEmpty()) {
                        cleanupError = QStringLiteral("the staged credential could not be removed");
                    }
                }

                QString previousStatus = m_previousAuthorizationStatuses.take(accountId);
                if (previousStatus.isEmpty()) {
                    previousStatus = QStringLiteral("not-authorized");
                }
                m_authorizationStatuses.insert(accountId, previousStatus);
                m_pendingAuthorizationAccountId.clear();
                m_pendingAuthorizationClientId.clear();
                const QString saveError = error.isEmpty()
                    ? QStringLiteral("The local account configuration could not be saved.")
                    : error;
                setError(cleanupError.isEmpty()
                             ? QStringLiteral("Gmail authorization succeeded, but Vela could not save the client configuration: %1")
                                   .arg(saveError)
                             : QStringLiteral("Gmail authorization succeeded, but Vela could not save the client configuration (%1); %2.")
                                   .arg(saveError, cleanupError));
                emit accountsChanged();
                return;
            }
        }

        QString cleanupWarning;
        if (previousCredentialKind != newCredentialKind && m_credentialVault
            && !m_credentialVault->remove(accountId, previousCredentialKind, &cleanupWarning)) {
            if (cleanupWarning.isEmpty()) {
                cleanupWarning = QStringLiteral("an older Gmail credential could not be removed from the keyring");
            } else {
                cleanupWarning = QStringLiteral("an older Gmail credential could not be removed from the keyring: %1")
                                     .arg(cleanupWarning);
            }
        }
        m_authorizedAccounts.insert(accountId);
        m_authorizationStatuses.insert(accountId, QStringLiteral("authorized"));
        m_previousAuthorizationStatuses.remove(accountId);
        m_pendingAuthorizationAccountId.clear();
        m_pendingAuthorizationClientId.clear();
        if (cleanupWarning.isEmpty()) {
            clearError();
        } else {
            setError(QStringLiteral("Gmail is authorized, but %1.").arg(cleanupWarning));
        }
        emit accountsChanged();
    });
    connect(m_gmailOAuth, &GmailOAuthSession::authorizationFailed,
            this, [this](const QString &message) {
        QString cleanupError;
        if (!m_pendingAuthorizationAccountId.isEmpty()) {
            const QString accountId = m_pendingAuthorizationAccountId;
            const int index = indexForId(accountId);
            if (index >= 0 && m_credentialVault) {
                const QString pendingCredentialKind =
                    CredentialVault::gmailRefreshTokenKind(m_pendingAuthorizationClientId);
                if (activeGmailCredentialKind(m_accounts.at(index)) != pendingCredentialKind) {
                    if (!m_credentialVault->remove(accountId, pendingCredentialKind, &cleanupError)) {
                        if (cleanupError.isEmpty()) {
                            cleanupError = QStringLiteral("the staged credential could not be removed");
                        } else {
                            cleanupError = QStringLiteral("the staged credential could not be removed: %1")
                                               .arg(cleanupError);
                        }
                    }
                }
            }
            m_authorizationStatuses.insert(
                accountId,
                m_previousAuthorizationStatuses.take(accountId));
            if (m_authorizationStatuses.value(accountId).isEmpty()) {
                m_authorizationStatuses.insert(accountId, QStringLiteral("not-authorized"));
            }
            m_pendingAuthorizationAccountId.clear();
            m_pendingAuthorizationClientId.clear();
        }
        if (cleanupError.isEmpty()) {
            setError(message);
        } else {
            setError(QStringLiteral("%1 Additionally, %2.").arg(message, cleanupError));
        }
        emit accountsChanged();
    });
}

AccountManager::~AccountManager()
{
    m_statusLookupPool.waitForDone();
}

QVariantList AccountManager::accounts() const
{
    QVariantList result;
    for (const MailAccount &account : m_accounts) {
        result.append(QVariantMap{
            {QStringLiteral("id"), account.id},
            {QStringLiteral("provider"), providerName(account.provider)},
            {QStringLiteral("email"), account.email},
            {QStringLiteral("displayName"), account.displayName},
            {QStringLiteral("oauthClientId"), account.oauthClientId},
            {QStringLiteral("enabled"), account.enabled},
            {QStringLiteral("fromIdentities"), account.fromIdentities},
            {QStringLiteral("defaultFrom"), account.defaultFrom},
            {QStringLiteral("authorized"), m_authorizedAccounts.contains(account.id)},
            {QStringLiteral("authorizationStatus"),
             m_authorizationStatuses.value(account.id, QStringLiteral("unchecked"))}
        });
    }
    return result;
}

QString AccountManager::lastError() const
{
    return m_lastError;
}

bool AccountManager::gmailAuthorizationInProgress() const
{
    return !m_pendingAuthorizationAccountId.isEmpty();
}

QString AccountManager::initializationError() const
{
    return m_initializationError;
}

void AccountManager::setSyncManager(SyncController *syncManager)
{
    m_syncManager = syncManager;
}

QString AccountManager::addAccount(const QString &provider,
                                   const QString &email,
                                   const QString &displayName,
                                   const QString &oauthClientId)
{
    const QString normalizedProvider = provider.trimmed().toLower();
    const QString normalizedEmail = email.trimmed();
    MailProvider mailProvider;
    if (normalizedProvider == QStringLiteral("gmail")) {
        mailProvider = MailProvider::Gmail;
    } else if (normalizedProvider == QStringLiteral("purelymail")) {
        mailProvider = MailProvider::PurelyMail;
    } else {
        setError(QStringLiteral("Choose Gmail or PurelyMail."));
        return {};
    }
    if (!normalizedEmail.contains(u'@') || normalizedEmail.startsWith(u'@')
        || normalizedEmail.endsWith(u'@')) {
        setError(QStringLiteral("Enter a valid email address."));
        return {};
    }
    for (const MailAccount &account : m_accounts) {
        if (account.provider == mailProvider
            && account.email.compare(normalizedEmail, Qt::CaseInsensitive) == 0) {
            setError(QStringLiteral("That account is already configured."));
            return {};
        }
    }

    MailAccount account;
    account.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    account.provider = mailProvider;
    account.email = normalizedEmail;
    account.displayName = displayName.trimmed();
    if (mailProvider == MailProvider::Gmail) {
        account.oauthClientId = oauthClientId.trimmed();
    }
    account.fromIdentities = {normalizedEmail};
    account.defaultFrom = normalizedEmail;

    QString error;
    if (!m_store || !m_store->saveAccount(account, &error)) {
        setError(error.isEmpty() ? QStringLiteral("Cannot save the account.") : error);
        return {};
    }
    m_accounts.append(account);
    if (mailProvider == MailProvider::Gmail) {
        m_authorizationStatuses.insert(account.id, QStringLiteral("unchecked"));
    }
    clearError();
    emit accountsChanged();
    return account.id;
}

bool AccountManager::removeAccount(const QString &accountId)
{
    const int index = indexForId(accountId);
    if (index < 0) {
        setError(QStringLiteral("The account no longer exists."));
        return false;
    }
    if (accountId == m_pendingAuthorizationAccountId) {
        setError(QStringLiteral("Cancel the active Gmail authorization before removing this account."));
        return false;
    }
    if (m_syncManager) {
        m_syncManager->cancelAccountSync(accountId);
    }
    const MailAccount account = m_accounts.at(index);
    QString error;
    if (!m_store || !m_store->removeAccount(account.id, &error)) {
        setError(error.isEmpty() ? QStringLiteral("Cannot remove the account.") : error);
        return false;
    }
    if (!m_credentialVault) {
        QString restoreError;
        if (!m_store->saveAccount(account, &restoreError)) {
            setError(QStringLiteral("Cannot access the secure store, and the account could not be restored: %1")
                         .arg(restoreError));
            return false;
        }
        setError(QStringLiteral("Cannot remove this account without access to the secure credential store."));
        return false;
    }
    if (!m_credentialVault->removeAllForAccount(account.id, &error)) {
        const QString cleanupError = error.isEmpty()
                                         ? QStringLiteral("the secure store rejected credential removal")
                                         : error;
        QString restoreError;
        if (!m_store->saveAccount(account, &restoreError)) {
            setError(QStringLiteral("Cannot remove account credentials (%1), and the account could not be restored (%2).")
                         .arg(cleanupError, restoreError));
            return false;
        }
        setError(QStringLiteral("Cannot remove the account credentials from the secure store: %1")
                     .arg(cleanupError));
        return false;
    }
    m_accounts.removeAt(index);
    m_authorizedAccounts.remove(account.id);
    m_authorizationStatuses.remove(account.id);
    clearError();
    emit accountsChanged();
    return true;
}

bool AccountManager::savePurelyMailPassword(const QString &accountId, const QString &password)
{
    const int index = indexForId(accountId);
    if (index < 0 || m_accounts.at(index).provider != MailProvider::PurelyMail) {
        setError(QStringLiteral("Select a configured PurelyMail account first."));
        return false;
    }
    if (password.isEmpty()) {
        setError(QStringLiteral("Enter the PurelyMail mailbox password or app password."));
        return false;
    }
    if (!m_credentialVault) {
        setError(QStringLiteral("The desktop keyring is unavailable; the password was not saved."));
        return false;
    }
    QString error;
    if (!m_credentialVault->store(accountId, CredentialVault::purelyMailPasswordKind(),
                                  password, &error)) {
        setError(error.isEmpty()
                     ? QStringLiteral("Could not save the PurelyMail password to the desktop keyring.")
                     : QStringLiteral("Could not save the PurelyMail password: %1").arg(error));
        return false;
    }
    clearError();
    emit accountsChanged();
    return true;
}

bool AccountManager::addSenderIdentity(const QString &accountId, const QString &email)
{
    const int index = indexForId(accountId);
    const QString normalizedEmail = email.trimmed();
    if (index < 0 || !normalizedEmail.contains(u'@')
        || normalizedEmail.startsWith(u'@') || normalizedEmail.endsWith(u'@')) {
        setError(QStringLiteral("Choose an account and enter a valid sender address."));
        return false;
    }
    MailAccount &account = m_accounts[index];
    for (const QString &identity : account.fromIdentities) {
        if (identity.compare(normalizedEmail, Qt::CaseInsensitive) == 0) {
            setError(QStringLiteral("That sender identity is already configured."));
            return false;
        }
    }
    account.fromIdentities.append(normalizedEmail);
    if (!saveAccount(index)) {
        account.fromIdentities.removeLast();
        return false;
    }
    return true;
}

bool AccountManager::removeSenderIdentity(const QString &accountId, const QString &email)
{
    const int index = indexForId(accountId);
    if (index < 0) {
        setError(QStringLiteral("The account no longer exists."));
        return false;
    }
    MailAccount &account = m_accounts[index];
    const auto identity = std::find_if(account.fromIdentities.begin(),
                                       account.fromIdentities.end(),
                                       [&email](const QString &candidate) {
        return candidate.compare(email, Qt::CaseInsensitive) == 0;
    });
    if (identity == account.fromIdentities.end()
        || identity->compare(account.email, Qt::CaseInsensitive) == 0) {
        setError(QStringLiteral("The primary account address cannot be removed."));
        return false;
    }
    const int position = static_cast<int>(std::distance(account.fromIdentities.begin(), identity));
    const QString removedIdentity = *identity;
    account.fromIdentities.removeAt(position);
    const QString previousDefault = account.defaultFrom;
    if (previousDefault.compare(removedIdentity, Qt::CaseInsensitive) == 0) {
        account.defaultFrom = account.email;
    }
    if (!saveAccount(index)) {
        account.fromIdentities.insert(position, removedIdentity);
        account.defaultFrom = previousDefault;
        return false;
    }
    return true;
}

bool AccountManager::setDefaultFrom(const QString &accountId, const QString &email)
{
    const int index = indexForId(accountId);
    if (index < 0) {
        setError(QStringLiteral("The account no longer exists."));
        return false;
    }
    MailAccount &account = m_accounts[index];
    const auto identity = std::find_if(account.fromIdentities.cbegin(),
                                       account.fromIdentities.cend(),
                                       [&email](const QString &candidate) {
        return candidate.compare(email, Qt::CaseInsensitive) == 0;
    });
    if (identity == account.fromIdentities.cend()) {
        setError(QStringLiteral("Choose a sender identity configured for this account."));
        return false;
    }
    const QString previousDefault = account.defaultFrom;
    account.defaultFrom = *identity;
    if (!saveAccount(index)) {
        account.defaultFrom = previousDefault;
        return false;
    }
    return true;
}

bool AccountManager::authorizeGmail(const QString &accountId, const QString &clientId)
{
    if (gmailAuthorizationInProgress()) {
        setError(QStringLiteral("A Gmail authorization is already active. Cancel it before starting another."));
        return false;
    }

    const int index = indexForId(accountId);
    if (index < 0 || m_accounts.at(index).provider != MailProvider::Gmail) {
        setError(QStringLiteral("Select a configured Gmail account first."));
        return false;
    }
    MailAccount &account = m_accounts[index];
    const QString requestedClientId = clientId.trimmed();
    const QString authorizationClientId = requestedClientId.isEmpty()
                                              ? account.oauthClientId.trimmed()
                                              : requestedClientId;
    if (authorizationClientId.isEmpty()) {
        setError(QStringLiteral("Enter a Google OAuth desktop client ID first."));
        return false;
    }

    const QString previousStatus = m_authorizationStatuses.value(accountId, QStringLiteral("unchecked"));
    m_previousAuthorizationStatuses.insert(accountId, previousStatus);
    m_pendingAuthorizationAccountId = accountId;
    m_pendingAuthorizationClientId = authorizationClientId;
    m_authorizationStatuses.insert(accountId, QStringLiteral("authorizing"));
    clearError();
    emit accountsChanged();
    QString error;
    if (!m_gmailOAuth->startAuthorization(accountId, account.email,
                                          authorizationClientId, &error)) {
        m_previousAuthorizationStatuses.remove(accountId);
        m_pendingAuthorizationAccountId.clear();
        m_pendingAuthorizationClientId.clear();
        m_authorizationStatuses.insert(accountId, previousStatus);
        emit accountsChanged();
        setError(error);
        return false;
    }
    return true;
}

void AccountManager::cancelGmailAuthorization(const QString &accountId)
{
    if (accountId != m_pendingAuthorizationAccountId) {
        return;
    }
    m_gmailOAuth->cancel();
    m_authorizationStatuses.insert(
        accountId,
        m_previousAuthorizationStatuses.take(accountId));
    if (m_authorizationStatuses.value(accountId).isEmpty()) {
        m_authorizationStatuses.insert(accountId, QStringLiteral("not-authorized"));
    }
    m_pendingAuthorizationAccountId.clear();
    m_pendingAuthorizationClientId.clear();
    clearError();
    emit accountsChanged();
}

void AccountManager::refreshAuthorizationStatus()
{
    if (m_statusLookupInProgress) {
        return;
    }

    QList<MailAccount> gmailAccounts;
    for (const MailAccount &account : m_accounts) {
        if (account.provider == MailProvider::Gmail) {
            if (account.id == m_pendingAuthorizationAccountId) {
                continue;
            }
            gmailAccounts.append(account);
        }
    }
    if (gmailAccounts.isEmpty()) {
        emit authorizationStatusCheckFinished();
        return;
    }
    if (!m_credentialVault) {
        for (const MailAccount &account : gmailAccounts) {
            m_authorizedAccounts.remove(account.id);
            m_authorizationStatuses.insert(account.id, QStringLiteral("unavailable"));
        }
        setError(QStringLiteral("Cannot check Gmail authorization: the desktop keyring is unavailable."));
        emit accountsChanged();
        emit authorizationStatusCheckFinished();
        return;
    }

    m_statusLookupInProgress = true;
    for (const MailAccount &account : gmailAccounts) {
        m_authorizationStatuses.insert(account.id, QStringLiteral("checking"));
    }
    emit accountsChanged();

    CredentialVault *credentialVault = m_credentialVault;
    QPointer<AccountManager> self(this);
    m_statusLookupPool.start(QRunnable::create([self, credentialVault, gmailAccounts]() {
        struct LookupResult {
            QString accountId;
            bool succeeded = false;
            bool found = false;
            QString error;
        };
        QList<LookupResult> results;
        results.reserve(gmailAccounts.size());
        for (const MailAccount &account : gmailAccounts) {
            LookupResult result;
            result.accountId = account.id;
            QString refreshToken;
            result.succeeded = credentialVault->load(
                account.id, activeGmailCredentialKind(account),
                &refreshToken, &result.found, &result.error);
            result.found = result.found && !refreshToken.isEmpty();
            refreshToken.clear();
            results.append(result);
        }

        if (!self) {
            return;
        }
        QMetaObject::invokeMethod(self, [self, results]() {
            if (!self) {
                return;
            }
            self->m_statusLookupInProgress = false;
            QStringList errors;
            for (const LookupResult &result : results) {
                const QString currentStatus =
                    self->m_authorizationStatuses.value(result.accountId);
                if (currentStatus == QStringLiteral("authorizing")
                    || currentStatus == QStringLiteral("authorized")) {
                    continue;
                }
                if (!result.succeeded) {
                    self->m_authorizedAccounts.remove(result.accountId);
                    self->m_authorizationStatuses.insert(result.accountId,
                                                         QStringLiteral("unavailable"));
                    errors.append(result.error.isEmpty()
                                      ? QStringLiteral("A Gmail keyring lookup failed.")
                                      : result.error);
                    continue;
                }
                if (result.found) {
                    self->m_authorizedAccounts.insert(result.accountId);
                    self->m_authorizationStatuses.insert(result.accountId,
                                                         QStringLiteral("authorized"));
                } else {
                    self->m_authorizedAccounts.remove(result.accountId);
                    self->m_authorizationStatuses.insert(result.accountId,
                                                         QStringLiteral("not-authorized"));
                }
            }
            if (errors.isEmpty()) {
                self->clearError();
            } else {
                self->setError(QStringLiteral("Could not check Gmail authorization in the desktop keyring: %1")
                                   .arg(errors.join(QStringLiteral("; "))));
            }
            emit self->accountsChanged();
            emit self->authorizationStatusCheckFinished();
        }, Qt::QueuedConnection);
    }));
}

void AccountManager::clearError()
{
    setError({});
}

bool AccountManager::loadAccounts()
{
    if (!m_store) {
        setError(QStringLiteral("The local mail database is not available."));
        return false;
    }
    QString error;
    if (!m_store->loadAccounts(&m_accounts, &error)) {
        setError(error);
        return false;
    }
    m_authorizedAccounts.clear();
    m_authorizationStatuses.clear();
    for (const MailAccount &account : m_accounts) {
        if (account.provider == MailProvider::Gmail) {
            m_authorizationStatuses.insert(account.id, QStringLiteral("unchecked"));
        }
    }
    return true;
}

bool AccountManager::saveAccount(int index)
{
    QString error;
    if (!m_store || !m_store->saveAccount(m_accounts.at(index), &error)) {
        setError(error.isEmpty() ? QStringLiteral("Cannot save account settings.") : error);
        return false;
    }
    clearError();
    emit accountsChanged();
    return true;
}

int AccountManager::indexForId(const QString &accountId) const
{
    for (qsizetype i = 0; i < m_accounts.size(); ++i) {
        if (m_accounts.at(i).id == accountId) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void AccountManager::setError(const QString &error)
{
    if (m_lastError == error) {
        return;
    }
    m_lastError = error;
    emit lastErrorChanged();
}
