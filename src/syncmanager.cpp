#include "syncmanager.h"

#include "credentialvault.h"
#include "mailstore.h"

#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QDateTime>

#include <algorithm>
#include <utility>

namespace {

QString gmailCredentialKind(const MailAccount &account)
{
    return account.oauthCredentialClientId.isEmpty()
        ? CredentialVault::legacyGmailRefreshTokenKind()
        : CredentialVault::gmailRefreshTokenKind(account.oauthCredentialClientId);
}

} // namespace

SyncManager::SyncManager(MailStore *store,
                         CredentialVault *credentialVault,
                         GmailSyncEndpoints gmailEndpoints,
                         PurelyMailSyncEndpoints purelyMailEndpoints,
                         QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_credentialVault(credentialVault)
    , m_gmailEndpoints(std::move(gmailEndpoints))
    , m_purelyMailEndpoints(std::move(purelyMailEndpoints))
{
    m_workerPool.setMaxThreadCount(3);
    m_timer.setInterval(ReconciliationIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, &SyncManager::syncNow);
    m_timer.start();
    QTimer::singleShot(0, this, &SyncManager::syncNow);
}

SyncManager::~SyncManager()
{
    m_timer.stop();
    m_workerPool.waitForDone();
}

QString SyncManager::status() const
{
    return m_status;
}

bool SyncManager::busy() const
{
    return !m_activeAccounts.isEmpty();
}

int SyncManager::reconciliationIntervalMs() const
{
    return m_timer.interval();
}

void SyncManager::cancelAccountSync(const QString &accountId)
{
    const auto cancellation = m_cancellationTokens.constFind(accountId);
    if (cancellation != m_cancellationTokens.cend()) {
        cancellation.value()->store(true, std::memory_order_relaxed);
    }
}

void SyncManager::pruneAccountTokens()
{
    QList<MailAccount> accounts;
    QString error;
    if (!m_store || !m_store->loadAccounts(&accounts, &error)) {
        m_gmailAccessTokens.clear();
        return;
    }

    QHash<QString, QString> configuredClients;
    for (const MailAccount &account : accounts) {
        if (account.enabled && account.provider == MailProvider::Gmail) {
            configuredClients.insert(
                account.id, account.oauthCredentialClientId.isEmpty()
                    ? account.oauthClientId : account.oauthCredentialClientId);
        }
    }
    for (auto it = m_gmailAccessTokens.begin(); it != m_gmailAccessTokens.end();) {
        if (!configuredClients.contains(it.key())
            || configuredClients.value(it.key()) != it->clientId) {
            it = m_gmailAccessTokens.erase(it);
        } else {
            ++it;
        }
    }
}

void SyncManager::syncNow()
{
    if (busy()) {
        return;
    }
    if (!m_store) {
        setStatus(QStringLiteral("Mail storage is unavailable"));
        return;
    }

    QList<MailAccount> accounts;
    QString error;
    if (!m_store->loadAccounts(&accounts, &error)) {
        setStatus(QStringLiteral("Cannot load accounts: %1").arg(error));
        return;
    }
    accounts.erase(std::remove_if(accounts.begin(), accounts.end(), [](const MailAccount &account) {
        return !account.enabled;
    }), accounts.end());
    if (accounts.isEmpty()) {
        setStatus(QStringLiteral("No accounts configured"));
        return;
    }

    m_errors.clear();
    m_totalAccounts = accounts.size();
    m_completedAccounts = 0;
    m_syncedMessages = 0;
    m_activeAccounts.clear();
    pruneAccountTokens();
    for (const MailAccount &account : accounts) {
        MailSyncState state;
        if (!m_store->loadSyncState(account.id, &state, &error)) {
            m_errors.append(QStringLiteral("%1: %2").arg(account.email, error));
            ++m_completedAccounts;
            continue;
        }
        m_activeAccounts.insert(account.id);
        const auto cancellation = std::make_shared<std::atomic_bool>(false);
        m_cancellationTokens.insert(account.id, cancellation);
        CredentialVault *vault = m_credentialVault;
        QPointer<SyncManager> self(this);
        const GmailSyncEndpoints gmailEndpoints = m_gmailEndpoints;
        const PurelyMailSyncEndpoints imapEndpoints = m_purelyMailEndpoints;
        const CachedAccessToken cachedToken = m_gmailAccessTokens.value(account.id);
        m_workerPool.start(QRunnable::create(
            [self, vault, account, state, gmailEndpoints, imapEndpoints, cachedToken,
             cancellation]() {
                MailSyncBatch batch;
                if (cancellation->load(std::memory_order_relaxed)) {
                    batch.error = QStringLiteral("Sync cancelled because the account is being removed.");
                } else if (!vault) {
                    batch.error = QStringLiteral("The desktop keyring is unavailable.");
                } else {
                    QString secret;
                    bool found = false;
                    QString credentialError;
                    if (account.provider == MailProvider::Gmail) {
                        const QString kind = gmailCredentialKind(account);
                        if (!vault->load(account.id, kind, &secret, &found, &credentialError)
                            || !found || secret.isEmpty()) {
                            batch.error = credentialError.isEmpty()
                                ? QStringLiteral("Gmail refresh token is not available in the desktop keyring.")
                                : QStringLiteral("Cannot read the Gmail credential: %1").arg(credentialError);
                        } else {
                            const QString clientId = account.oauthCredentialClientId.isEmpty()
                                ? account.oauthClientId : account.oauthCredentialClientId;
                            const bool cacheMatches = cachedToken.clientId == clientId;
                            if (cancellation->load(std::memory_order_relaxed)) {
                                batch.error = QStringLiteral(
                                    "Sync cancelled because the account is being removed.");
                            } else {
                                batch = GmailSyncClient(gmailEndpoints).sync(
                                    account, secret, state,
                                    cacheMatches ? cachedToken.value : QString{},
                                    cacheMatches ? cachedToken.expiresAt : QDateTime{},
                                    cancellation);
                            }
                        }
                    } else {
                        if (!vault->load(account.id, CredentialVault::purelyMailPasswordKind(),
                                         &secret, &found, &credentialError)
                            || !found || secret.isEmpty()) {
                            batch.error = credentialError.isEmpty()
                                ? QStringLiteral("PurelyMail password is not available in the desktop keyring.")
                                : QStringLiteral("Cannot read the PurelyMail credential: %1")
                                      .arg(credentialError);
                        } else {
                            if (cancellation->load(std::memory_order_relaxed)) {
                                batch.error = QStringLiteral(
                                    "Sync cancelled because the account is being removed.");
                            } else {
                                batch = PurelyMailImapClient(imapEndpoints).sync(
                                    account, secret, state, cancellation);
                            }
                        }
                    }
                    secret.clear();
                }

                if (!self) {
                    return;
                }
                QMetaObject::invokeMethod(self, [self, account, batch]() {
                    if (self) {
                        self->completeAccountSync(account, batch);
                    }
                }, Qt::QueuedConnection);
            }));
    }

    if (m_activeAccounts.isEmpty()) {
        setStatus(m_errors.isEmpty()
            ? QStringLiteral("Sync complete; no account changes")
            : QStringLiteral("Sync failed: %1").arg(m_errors.join(QStringLiteral("; "))));
    } else {
        setStatus(QStringLiteral("Syncing %1 account(s)…").arg(m_activeAccounts.size()));
    }
}

void SyncManager::completeAccountSync(const MailAccount &account, const MailSyncBatch &batch)
{
    if (!m_activeAccounts.remove(account.id)) {
        return;
    }
    const SyncCancellationToken cancellation = m_cancellationTokens.take(account.id);
    if (cancellation && cancellation->load(std::memory_order_relaxed)) {
        ++m_completedAccounts;
        if (!m_activeAccounts.isEmpty()) {
            setStatus(QStringLiteral("Syncing account %1 of %2…")
                          .arg(m_completedAccounts + m_activeAccounts.size())
                          .arg(m_totalAccounts));
        } else {
            setStatus(m_errors.isEmpty()
                ? QStringLiteral("Sync complete; no account changes")
                : QStringLiteral("Sync finished with errors: %1").arg(m_errors.join(QStringLiteral("; "))));
        }
        return;
    }
    QString error;
    if (!batch.succeeded) {
        m_errors.append(QStringLiteral("%1: %2").arg(account.email, batch.error));
    } else if (!m_store
               || !m_store->applySyncBatch(account.id, batch.messages, batch.state, &error)) {
        m_errors.append(QStringLiteral("%1: %2")
                             .arg(account.email,
                                  error.isEmpty()
                                      ? QStringLiteral("Could not save synchronized mail.")
                                      : error));
    } else {
        m_syncedMessages += batch.messages.size();
        if (!batch.messages.isEmpty()) {
            emit messagesUpdated();
        }
    }
    if (account.provider == MailProvider::Gmail) {
        pruneAccountTokens();
        const QString clientId = account.oauthCredentialClientId.isEmpty()
            ? account.oauthClientId : account.oauthCredentialClientId;
        QList<MailAccount> configuredAccounts;
        QString lookupError;
        const bool canCacheToken = m_store
            && m_store->loadAccounts(&configuredAccounts, &lookupError)
            && std::any_of(configuredAccounts.cbegin(), configuredAccounts.cend(),
                           [&account, &clientId](const MailAccount &configured) {
                const QString configuredClientId = configured.oauthCredentialClientId.isEmpty()
                    ? configured.oauthClientId : configured.oauthCredentialClientId;
                return configured.id == account.id && configured.enabled
                    && configured.provider == MailProvider::Gmail
                    && configuredClientId == clientId;
            });
        if (!batch.accessToken.isEmpty() && canCacheToken) {
            m_gmailAccessTokens.insert(account.id,
                                       CachedAccessToken{clientId, batch.accessToken,
                                                         batch.accessTokenExpiresAt});
        } else {
            m_gmailAccessTokens.remove(account.id);
        }
    }
    ++m_completedAccounts;

    if (!m_activeAccounts.isEmpty()) {
        setStatus(QStringLiteral("Syncing account %1 of %2…")
                      .arg(m_completedAccounts + m_activeAccounts.size())
                      .arg(m_totalAccounts));
        return;
    }
    if (m_errors.isEmpty()) {
        setStatus(QStringLiteral("Sync complete · %1 message(s) processed").arg(m_syncedMessages));
    } else {
        setStatus(QStringLiteral("Sync finished with errors: %1")
                      .arg(m_errors.join(QStringLiteral("; "))));
    }
}

void SyncManager::setStatus(const QString &status)
{
    if (m_status == status) {
        return;
    }
    m_status = status;
    emit statusChanged();
}
