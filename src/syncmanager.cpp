#include "syncmanager.h"
#include <QRegularExpression>

#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QUrl>

#include "credentialvault.h"
#include "mailstore.h"
#include "rulebook.h"
#include <QLocale>
#include "mimebuilder.h"

#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QDir>
#include <QRunnable>
#include <QUuid>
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
    if (m_store) {
        m_store->recoverInterruptedSends();
    }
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

void SyncManager::setReconciliationIntervalMs(int ms)
{
    m_timer.setInterval(std::clamp(ms, 15'000, 3'600'000));
}

void SyncManager::cancelAccountSync(const QString &accountId)
{
    const auto cancellation = m_cancellationTokens.constFind(accountId);
    if (cancellation != m_cancellationTokens.cend()) {
        cancellation.value()->store(true, std::memory_order_relaxed);
    }
    for (auto it = m_activeBodyRequests.begin(); it != m_activeBodyRequests.end(); ++it) {
        if (it->accountId == accountId && it->cancellation) {
            it->cancellation->store(true, std::memory_order_relaxed);
        }
    }
}

void SyncManager::fetchFullBody(const QString &messageId,
                                const QString &accountId,
                                const QString &remoteId)
{
    if (m_activeBodyRequests.contains(messageId)) {
        return;
    }
    if (!m_store || !m_credentialVault) {
        emit fullBodyFetched(messageId, {},
                             QStringLiteral("Mail storage or the desktop keyring is unavailable."));
        return;
    }

    QList<MailAccount> accounts;
    QString error;
    if (!m_store->loadAccounts(&accounts, &error)) {
        emit fullBodyFetched(messageId, {},
                             QStringLiteral("Cannot load mail account: %1").arg(error));
        return;
    }
    const auto accountIt = std::find_if(accounts.cbegin(), accounts.cend(),
                                        [&accountId](const MailAccount &account) {
        return account.id == accountId && account.enabled;
    });
    if (accountIt == accounts.cend()) {
        emit fullBodyFetched(messageId, {},
                             QStringLiteral("This message's account is no longer available."));
        return;
    }
    const MailAccount account = *accountIt;
    if (remoteId.trimmed().isEmpty()) {
        emit fullBodyFetched(messageId, {},
                             QStringLiteral("This message has no provider message ID."));
        return;
    }

    const SyncCancellationToken cancellation = std::make_shared<std::atomic_bool>(false);
    m_activeBodyRequests.insert(messageId, ActiveBodyRequest{accountId, cancellation});
    const CachedAccessToken cachedToken = m_gmailAccessTokens.value(accountId);
    CredentialVault *vault = m_credentialVault;
    QPointer<SyncManager> self(this);
    const GmailSyncEndpoints endpoints = m_gmailEndpoints;
    const PurelyMailSyncEndpoints imapEndpoints = m_purelyMailEndpoints;
    m_workerPool.start(QRunnable::create(
        [self, vault, account, messageId, remoteId, cachedToken, endpoints, imapEndpoints, cancellation]() {
            MailFullBodyResult result;
            QString refreshToken;
            bool found = false;
            QString credentialError;
            if (account.provider == MailProvider::PurelyMail) {
                if (!vault->load(account.id, CredentialVault::purelyMailPasswordKind(), &refreshToken,
                                 &found, &credentialError) || !found || refreshToken.isEmpty()) {
                    result.error = QStringLiteral("PurelyMail password is not available in the desktop keyring.");
                } else {
                    result = PurelyMailImapClient(imapEndpoints).fetchPlainTextBody(
                        account, refreshToken, remoteId, cancellation);
                }
            } else if (cancellation->load(std::memory_order_relaxed)) {
                result.error = QStringLiteral("Message retrieval cancelled because the account is being removed.");
            } else if (!vault->load(account.id, gmailCredentialKind(account), &refreshToken,
                                    &found, &credentialError)
                       || !found || refreshToken.isEmpty()) {
                result.error = credentialError.isEmpty()
                    ? QStringLiteral("Gmail refresh token is not available in the desktop keyring.")
                    : QStringLiteral("Cannot read the Gmail credential: %1").arg(credentialError);
            } else if (cancellation->load(std::memory_order_relaxed)) {
                result.error = QStringLiteral("Message retrieval cancelled because the account is being removed.");
            } else {
                const bool cacheMatches = cachedToken.clientId
                    == (account.oauthCredentialClientId.isEmpty()
                            ? account.oauthClientId : account.oauthCredentialClientId);
                result = GmailSyncClient(endpoints).fetchPlainTextBody(
                    account, refreshToken, remoteId,
                    cacheMatches ? cachedToken.value : QString{},
                    cacheMatches ? cachedToken.expiresAt : QDateTime{},
                    cancellation);
            }
            refreshToken.clear();

            if (!self) {
                return;
            }
            QMetaObject::invokeMethod(self, [self, messageId, account, result, cancellation]() {
                if (self) {
                    self->completeBodyFetch(messageId, account, result, cancellation);
                }
            }, Qt::QueuedConnection);
        }));
}

namespace {
QString safeAttachmentName(const QString &raw)
{
    QString name = QFileInfo(raw.trimmed()).fileName();
    for (QChar &c : name) {
        if (c.unicode() < 0x20 || c == QLatin1Char('/') || c == QLatin1Char('\\') || c == QLatin1Char(':')) {
            c = QLatin1Char('_');
        }
    }
    while (name.startsWith(QLatin1Char('.'))) {
        name.remove(0, 1);
    }
    name = name.left(120);
    return name.isEmpty() ? QStringLiteral("attachment") : name;
}

// Writes into Downloads without ever overwriting; returns the final path.
QString saveAttachmentFile(const QByteArray &data, const QString &fileName, QString *error)
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dir.isEmpty()) {
        dir = QDir::homePath();
    }
    QDir().mkpath(dir);
    const QFileInfo info(safeAttachmentName(fileName));
    for (int n = 0; n < 1000; ++n) {
        const QString candidate = n == 0
            ? info.fileName()
            : QStringLiteral("%1 (%2)%3").arg(info.completeBaseName()).arg(n)
                  .arg(info.suffix().isEmpty() ? QString{} : QLatin1Char('.') + info.suffix());
        const QString path = QDir(dir).filePath(candidate);
        QFile file(path);
        // NewOnly fails if the file exists, so existing files are never replaced.
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            if (file.exists()) {
                continue;
            }
            *error = QStringLiteral("Cannot write %1: %2").arg(path, file.errorString());
            return {};
        }
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (file.write(data) != data.size() || !file.flush()) {
            *error = QStringLiteral("Cannot write %1: %2").arg(path, file.errorString());
            file.close();
            file.remove();
            return {};
        }
        return path;
    }
    *error = QStringLiteral("Cannot pick a free file name in %1.").arg(dir);
    return {};
}
} // namespace

void SyncManager::fetchAttachment(const QString &messageId, const QString &accountId,
                                  const QString &remoteId, const QString &attachmentId,
                                  const QString &fileName)
{
    const QString key = messageId + QLatin1Char('\n') + attachmentId;
    auto fail = [&](const QString &message) {
        emit attachmentSaved(messageId, attachmentId, {}, message);
    };
    if (m_activeAttachments.contains(key)) {
        return;
    }
    QList<MailAccount> accounts;
    QString error;
    if (!m_store || !m_credentialVault || !m_store->loadAccounts(&accounts, &error)) {
        fail(QStringLiteral("Mail storage or the desktop keyring is unavailable."));
        return;
    }
    const auto it = std::find_if(accounts.cbegin(), accounts.cend(), [&](const MailAccount &a) {
        return a.id == accountId && a.enabled;
    });
    if (it == accounts.cend() || remoteId.trimmed().isEmpty() || attachmentId.isEmpty()) {
        fail(QStringLiteral("This attachment's account or message is no longer available."));
        return;
    }
    const MailAccount account = *it;
    m_activeAttachments.insert(key);
    CredentialVault *vault = m_credentialVault;
    QPointer<SyncManager> self(this);
    const GmailSyncEndpoints endpoints = m_gmailEndpoints;
    const PurelyMailSyncEndpoints imapEndpoints = m_purelyMailEndpoints;
    m_workerPool.start(QRunnable::create(
        [self, vault, account, messageId, remoteId, attachmentId, fileName, key, endpoints, imapEndpoints]() {
            constexpr qsizetype kMaxAttachmentBytes = 25 * 1024 * 1024;
            MailAttachmentResult result;
            QString secret;
            bool found = false;
            QString credentialError;
            const bool imap = account.provider == MailProvider::PurelyMail;
            const QString kind = imap ? CredentialVault::purelyMailPasswordKind() : gmailCredentialKind(account);
            if (!vault->load(account.id, kind, &secret, &found, &credentialError) || !found || secret.isEmpty()) {
                result.error = QStringLiteral("The account credential is not available in the desktop keyring.");
            } else if (imap) {
                result = PurelyMailImapClient(imapEndpoints).fetchAttachment(account, secret, remoteId, attachmentId);
            } else {
                result = GmailSyncClient(endpoints).fetchAttachment(account, secret, remoteId, attachmentId);
            }
            secret.clear();
            QString path;
            if (result.succeeded && result.data.size() > kMaxAttachmentBytes) {
                result.error = QStringLiteral("Attachment is larger than the 25 MB limit.");
                result.succeeded = false;
            }
            if (result.succeeded) {
                path = saveAttachmentFile(result.data, fileName, &result.error);
            }
            if (!self) {
                return;
            }
            const QString err = path.isEmpty() ? (result.error.isEmpty() ? QStringLiteral("Download failed.") : result.error)
                                               : QString{};
            QMetaObject::invokeMethod(self, [self, messageId, attachmentId, key, path, err]() {
                if (!self) {
                    return;
                }
                self->m_activeAttachments.remove(key);
                emit self->attachmentSaved(messageId, attachmentId, path, err);
            }, Qt::QueuedConnection);
        }));
}

QString SyncManager::sendMessage(const QVariantMap &draft, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return QString{};
    };
    if (!m_store || !m_credentialVault) {
        return fail(QStringLiteral("Mail storage or the desktop keyring is unavailable."));
    }
    QList<MailAccount> accounts;
    QString loadError;
    if (!m_store->loadAccounts(&accounts, &loadError)) {
        return fail(loadError);
    }
    const QString accountId = draft.value(QStringLiteral("accountId")).toString();
    const auto it = std::find_if(accounts.cbegin(), accounts.cend(),
                                 [&](const MailAccount &a) { return a.id == accountId && a.enabled; });
    if (it == accounts.cend()) {
        return fail(QStringLiteral("The sending account is not available."));
    }
    OutgoingMessage message;
    message.fromAddress = draft.value(QStringLiteral("from")).toString().trimmed();
    if (message.fromAddress.isEmpty()) {
        message.fromAddress = it->defaultFrom.isEmpty() ? it->email : it->defaultFrom;
    }
    if (message.fromAddress.compare(it->email, Qt::CaseInsensitive) != 0
        && !it->fromIdentities.contains(message.fromAddress, Qt::CaseInsensitive)) {
        return fail(QStringLiteral("That sender address is not configured for this account."));
    }
    message.fromName = draft.value(QStringLiteral("fromName")).toString().isEmpty()
        ? it->displayName : draft.value(QStringLiteral("fromName")).toString();
    message.to = draft.value(QStringLiteral("to")).toStringList();
    message.cc = draft.value(QStringLiteral("cc")).toStringList();
    message.bcc = draft.value(QStringLiteral("bcc")).toStringList();
    message.subject = draft.value(QStringLiteral("subject")).toString();
    message.plainText = draft.value(QStringLiteral("body")).toString();
    message.html = draft.value(QStringLiteral("html")).toString();
    message.inReplyTo = draft.value(QStringLiteral("inReplyTo")).toString();
    message.references = draft.value(QStringLiteral("references")).toString();
    qint64 attachedBytes = 0;
    for (const QString &rawPath : draft.value(QStringLiteral("attachments")).toStringList()) {
        const QUrl asUrl(rawPath);
        const QString path = asUrl.isLocalFile() ? asUrl.toLocalFile() : rawPath;
        const QFileInfo info(path);
        if (!info.isFile() || !info.isReadable()) {
            return fail(QStringLiteral("Cannot read attachment: %1").arg(info.fileName()));
        }
        attachedBytes += info.size();
        if (attachedBytes > 15 * 1024 * 1024) {
            return fail(QStringLiteral("Attachments are limited to 15 MB in total."));
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return fail(QStringLiteral("Cannot read attachment: %1").arg(info.fileName()));
        }
        message.attachments.append({info.fileName(),
                                    QMimeDatabase().mimeTypeForFile(info).name(),
                                    file.readAll()});
    }
    QString messageId;
    QString buildError;
    const QByteArray rfc822 = MimeBuilder::build(message, &buildError, &messageId);
    if (rfc822.isEmpty()) {
        return fail(buildError);
    }
    if (rfc822.size() > 20 * 1024 * 1024) {
        return fail(QStringLiteral("The message is too large to send."));
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    // Send later: an absolute time, at most a year out. Anything in the past just sends.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    qint64 sendAt = draft.value(QStringLiteral("sendAt")).toLongLong();
    if (sendAt <= nowMs || sendAt > nowMs + 366LL * 24 * 3600 * 1000) {
        sendAt = 0;
    }
    QString storeError;
    if (!m_store->enqueueOutbox({{QStringLiteral("id"), id},
                                 {QStringLiteral("accountId"), accountId},
                                 {QStringLiteral("messageId"), messageId},
                                 {QStringLiteral("recipients"), MimeBuilder::envelopeRecipients(message)},
                                 {QStringLiteral("envelopeFrom"), message.fromAddress},
                                 {QStringLiteral("subject"), message.subject},
                                 {QStringLiteral("sendAt"), sendAt},
                                 {QStringLiteral("rfc822"), rfc822}},
                                &storeError)) {
        return fail(storeError);
    }
    if (it->provider == MailProvider::PurelyMail) {
        // PurelyMail does not file sent mail itself; keep a local copy once delivery succeeds.
        const QString toLine = message.to.join(QStringLiteral(", "));
        const QString plain = message.plainText.isEmpty() ? message.html : message.plainText;
        m_sentCopies.insert(id, QVariantMap{
            {QStringLiteral("messageId"), QStringLiteral("sent:%1").arg(id)},
            {QStringLiteral("accountId"), accountId},
            {QStringLiteral("remoteId"), QString{}},
            {QStringLiteral("receivedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {QStringLiteral("sender"), message.to.value(0)},
            {QStringLiteral("address"), toLine},
            {QStringLiteral("initials"), QStringLiteral("\u2197")},
            {QStringLiteral("subject"), message.subject},
            {QStringLiteral("preview"), plain.left(160).simplified()},
            {QStringLiteral("body"), plain.left(160).simplified()},
            {QStringLiteral("fullBody"), plain},
            {QStringLiteral("fullBodyLoaded"), true},
            {QStringLiteral("time"), QLocale().toString(QDateTime::currentDateTime(), QLocale::ShortFormat)},
            {QStringLiteral("messageFolder"), QStringLiteral("sent")},
            {QStringLiteral("avatarColor"), QStringLiteral("#8b79e8")},
            {QStringLiteral("unread"), false},
            {QStringLiteral("starred"), false}});
    }
    emit sendStateChanged(id, QStringLiteral("queued"), {});
    QSettings().sync();
    const int delaySeconds = std::clamp(QSettings().value(QStringLiteral("send/undoSeconds"), 10).toInt(), 0, 60);
    const qint64 delayMs = std::max<qint64>(delaySeconds * 1000LL, sendAt > 0 ? sendAt - nowMs : 0);
    scheduleSend(id, delayMs);
    return id;
}

void SyncManager::scheduleSend(const QString &id, qint64 delayMs)
{
    if (delayMs <= 0) {
        startSend(id);
        return;
    }
    if (m_delayedSends.contains(id)) {
        return;
    }
    m_delayedSends.insert(id);
    QPointer<SyncManager> self(this);
    // Timers cap at ~24 days; re-arm in chunks so far-future sends still fire.
    const int chunk = int(std::min<qint64>(delayMs, 24LL * 3600 * 1000));
    QTimer::singleShot(chunk, this, [self, id, delayMs, chunk]() {
        if (!self) {
            return;
        }
        self->m_delayedSends.remove(id);
        if (delayMs > chunk) {
            self->scheduleSend(id, delayMs - chunk);
        } else {
            // A reschedule may have moved the send time since this timer was armed.
            const qint64 at = self->m_store ? self->m_store->outboxSendAt(id) : 0;
            const qint64 wait = at > 0 ? at - QDateTime::currentMSecsSinceEpoch() : 0;
            if (wait > 1000) {
                self->scheduleSend(id, wait);
            } else {
                self->startSend(id);
            }
        }
    });
}

bool SyncManager::rescheduleSend(const QString &outboxId, qint64 sendAtMs)
{
    if (m_activeSends.contains(outboxId) || !m_store || !m_store->rescheduleQueuedOutbox(outboxId, sendAtMs)) {
        return false;
    }
    m_delayedSends.remove(outboxId);
    scheduleSend(outboxId, std::max<qint64>(0, sendAtMs - QDateTime::currentMSecsSinceEpoch()));
    emit sendStateChanged(outboxId, QStringLiteral("queued"), {});
    return true;
}

bool SyncManager::cancelSend(const QString &outboxId)
{
    if (m_activeSends.contains(outboxId) || !m_store || !m_store->cancelQueuedOutbox(outboxId)) {
        return false;
    }
    m_delayedSends.remove(outboxId);
    emit sendStateChanged(outboxId, QStringLiteral("cancelled"), {});
    return true;
}

void SyncManager::retryQueuedSends()
{
    if (!m_store) {
        return;
    }
    for (const QString &id : m_store->outboxIdsInState(QStringLiteral("queued"))) {
        if (!m_delayedSends.contains(id)) {
            const qint64 sendAt = m_store->outboxSendAt(id);
            scheduleSend(id, sendAt > 0 ? sendAt - QDateTime::currentMSecsSinceEpoch() : 0);
        }
    }
}

void SyncManager::flushActions()
{
    if (!m_store || !m_credentialVault) {
        return;
    }
    const QStringList pendingAccounts = m_store->accountsWithActions();
    if (pendingAccounts.isEmpty()) {
        return;
    }
    QList<MailAccount> accounts;
    m_store->loadAccounts(&accounts);
    for (const QString &accountId : pendingAccounts) {
        if (m_activeActionAccounts.contains(accountId)) {
            continue;
        }
        const auto it = std::find_if(accounts.cbegin(), accounts.cend(),
                                     [&](const MailAccount &a) { return a.id == accountId && a.enabled; });
        const QList<QVariantMap> rows = m_store->loadActions(accountId);
        if (it == accounts.cend()) {
            for (const QVariantMap &row : rows) {
                m_store->removeAction(row.value(QStringLiteral("seq")).toLongLong());
            }
            continue;
        }
        QList<MailActionItem> items;
        for (const QVariantMap &row : rows) {
            items.append({row.value(QStringLiteral("seq")).toLongLong(),
                          row.value(QStringLiteral("remoteId")).toString(),
                          row.value(QStringLiteral("kind")).toString(),
                          row.value(QStringLiteral("value")).toBool()});
        }
        if (items.isEmpty()) {
            continue;
        }
        const MailAccount account = *it;
        m_activeActionAccounts.insert(accountId);
        const SyncCancellationToken cancellation = std::make_shared<std::atomic_bool>(false);
        const CachedAccessToken cachedToken = m_gmailAccessTokens.value(accountId);
        CredentialVault *vault = m_credentialVault;
        QPointer<SyncManager> self(this);
        const GmailSyncEndpoints gmail = m_gmailEndpoints;
        const PurelyMailSyncEndpoints purely = m_purelyMailEndpoints;
        m_workerPool.start(QRunnable::create(
            [self, vault, account, items, cachedToken, gmail, purely, cancellation]() {
                MailActionResult result;
                QString secret;
                bool found = false;
                QString credentialError;
                const bool isGmail = account.provider == MailProvider::Gmail;
                const QString kind = isGmail ? gmailCredentialKind(account)
                                             : CredentialVault::purelyMailPasswordKind();
                if (!vault->load(account.id, kind, &secret, &found, &credentialError) || !found
                    || secret.isEmpty()) {
                    result.error = QStringLiteral("The account credential is not available in the desktop keyring.");
                    for (const MailActionItem &item : items) {
                        result.failed << item.seq;
                    }
                } else if (isGmail) {
                    const bool cacheMatches = cachedToken.clientId
                        == (account.oauthCredentialClientId.isEmpty()
                                ? account.oauthClientId : account.oauthCredentialClientId);
                    result = GmailSyncClient(gmail).applyActions(
                        account, secret, items, cacheMatches ? cachedToken.value : QString{},
                        cacheMatches ? cachedToken.expiresAt : QDateTime{}, cancellation);
                } else {
                    result = PurelyMailImapClient(purely).applyActions(account, secret, items, cancellation);
                }
                secret.clear();
                if (!self) {
                    return;
                }
                QMetaObject::invokeMethod(self, [self, account, result]() {
                    if (self) {
                        self->completeActions(account, result);
                    }
                }, Qt::QueuedConnection);
            }));
    }
}

void SyncManager::completeActions(const MailAccount &account, const MailActionResult &result)
{
    m_activeActionAccounts.remove(account.id);
    if (account.provider == MailProvider::Gmail && !result.accessToken.isEmpty()) {
        m_gmailAccessTokens.insert(account.id, CachedAccessToken{
            account.oauthCredentialClientId.isEmpty() ? account.oauthClientId : account.oauthCredentialClientId,
            result.accessToken, result.accessTokenExpiresAt});
    }
    if (m_store) {
        for (const qint64 seq : result.done) {
            m_store->removeAction(seq);
        }
        for (const qint64 seq : result.failed) {
            m_store->failAction(seq);
        }
    }
    emit actionsApplied();
}

void SyncManager::startSend(const QString &outboxId)
{
    if (m_activeSends.contains(outboxId) || !m_store || !m_credentialVault) {
        return;
    }
    QVariantMap item;
    if (!m_store->loadOutbox(outboxId, &item) || item.value(QStringLiteral("state")).toString() != QLatin1String("queued")) {
        return;
    }
    QList<MailAccount> accounts;
    m_store->loadAccounts(&accounts);
    const QString accountId = item.value(QStringLiteral("accountId")).toString();
    const auto it = std::find_if(accounts.cbegin(), accounts.cend(),
                                 [&](const MailAccount &a) { return a.id == accountId && a.enabled; });
    if (it == accounts.cend()) {
        m_store->setOutboxState(outboxId, QStringLiteral("failed"),
                                QStringLiteral("The sending account was removed."));
        emit sendStateChanged(outboxId, QStringLiteral("failed"), QStringLiteral("The sending account was removed."));
        return;
    }
    const MailAccount account = *it;
    if (item.value(QStringLiteral("attempts")).toInt() >= 6) {
        const QString text = QStringLiteral("Gave up after repeated temporary failures.");
        m_store->setOutboxState(outboxId, QStringLiteral("failed"), text);
        emit sendStateChanged(outboxId, QStringLiteral("failed"), text);
        return;
    }
    m_activeSends.insert(outboxId);
    m_store->setOutboxState(outboxId, QStringLiteral("sending"), {}, {}, true);
    emit sendStateChanged(outboxId, QStringLiteral("sending"), {});

    const SyncCancellationToken cancellation = std::make_shared<std::atomic_bool>(false);
    const CachedAccessToken cachedToken = m_gmailAccessTokens.value(accountId);
    CredentialVault *vault = m_credentialVault;
    QPointer<SyncManager> self(this);
    const GmailSyncEndpoints gmail = m_gmailEndpoints;
    const PurelyMailSyncEndpoints purely = m_purelyMailEndpoints;
    const QByteArray rfc822 = item.value(QStringLiteral("rfc822")).toByteArray();
    const QStringList recipients = item.value(QStringLiteral("recipients")).toStringList();
    const QString envelopeFrom = item.value(QStringLiteral("envelopeFrom")).toString();
    m_workerPool.start(QRunnable::create(
        [self, vault, account, outboxId, rfc822, recipients, envelopeFrom, cachedToken, gmail, purely,
         cancellation]() {
            MailSendResult result;
            result.outcome = SmtpResult::Outcome::Temporary;
            QString secret;
            bool found = false;
            QString credentialError;
            const bool isGmail = account.provider == MailProvider::Gmail;
            const QString kind = isGmail ? gmailCredentialKind(account)
                                         : CredentialVault::purelyMailPasswordKind();
            if (!vault->load(account.id, kind, &secret, &found, &credentialError) || !found
                || secret.isEmpty()) {
                result.outcome = SmtpResult::Outcome::Rejected;
                result.error = credentialError.isEmpty()
                    ? QStringLiteral("The account credential is not available in the desktop keyring.")
                    : QStringLiteral("Cannot read the account credential: %1").arg(credentialError);
            } else if (isGmail) {
                const bool cacheMatches = cachedToken.clientId
                    == (account.oauthCredentialClientId.isEmpty()
                            ? account.oauthClientId : account.oauthCredentialClientId);
                result = GmailSyncClient(gmail).send(
                    account, secret, rfc822, cacheMatches ? cachedToken.value : QString{},
                    cacheMatches ? cachedToken.expiresAt : QDateTime{}, cancellation);
            } else {
                SmtpEndpoint endpoint;
                endpoint.url = purely.smtpUrl;
                const SmtpResult smtp = SmtpClient(endpoint).send(
                    account.email, secret, envelopeFrom, recipients, rfc822, cancellation);
                result.outcome = smtp.outcome;
                result.error = smtp.error;
                if (smtp.outcome == SmtpResult::Outcome::Sent) {
                    // File a server-side Sent copy; failure only means the local copy stays local.
                    PurelyMailSyncEndpoints imapOnly = purely;
                    PurelyMailImapClient(imapOnly).appendMessage(
                        account, secret, QStringLiteral("sent"), rfc822, cancellation);
                }
            }
            secret.clear();
            if (!self) {
                return;
            }
            QMetaObject::invokeMethod(self, [self, outboxId, result, account]() {
                if (self) {
                    self->completeSend(outboxId, result, account);
                }
            }, Qt::QueuedConnection);
        }));
}

void SyncManager::syncDraft(const QVariantMap &draft)
{
    if (!m_store || !m_credentialVault) {
        return;
    }
    QList<MailAccount> accounts;
    if (!m_store->loadAccounts(&accounts, nullptr)) {
        return;
    }
    const QString accountId = draft.value(QStringLiteral("accountId")).toString();
    const auto it = std::find_if(accounts.cbegin(), accounts.cend(), [&](const MailAccount &a) {
        return a.id == accountId && a.enabled && a.provider == MailProvider::PurelyMail;
    });
    const QString draftId = draft.value(QStringLiteral("draftId")).toString();
    if (it == accounts.cend() || draftId.isEmpty()) {
        return; // Gmail drafts stay local
    }
    const QString header = QStringLiteral("<%1@vela.draft>").arg(QString(draftId).remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9-]"))));
    QByteArray rfc822;
    if (!draft.value(QStringLiteral("remove")).toBool()) {
        OutgoingMessage message;
        message.fromAddress = draft.value(QStringLiteral("from")).toString().trimmed();
        if (message.fromAddress.isEmpty()) {
            message.fromAddress = it->defaultFrom.isEmpty() ? it->email : it->defaultFrom;
        }
        message.fromName = it->displayName;
        message.to = draft.value(QStringLiteral("to")).toStringList();
        message.cc = draft.value(QStringLiteral("cc")).toStringList();
        message.subject = draft.value(QStringLiteral("subject")).toString();
        message.plainText = draft.value(QStringLiteral("body")).toString();
        message.html = draft.value(QStringLiteral("html")).toString();
        message.messageId = header;
        QString buildError;
        rfc822 = MimeBuilder::build(message, &buildError);
        if (rfc822.isEmpty()) {
            return;
        }
    }
    const MailAccount account = *it;
    CredentialVault *vault = m_credentialVault;
    const PurelyMailSyncEndpoints purely = m_purelyMailEndpoints;
    m_workerPool.start(QRunnable::create([vault, account, header, rfc822, purely]() {
        QString secret;
        bool found = false;
        QString credentialError;
        if (vault->load(account.id, CredentialVault::purelyMailPasswordKind(), &secret, &found, &credentialError)
            && found && !secret.isEmpty()) {
            PurelyMailImapClient(purely).replaceDraft(account, secret, header, rfc822);
        }
        secret.clear();
    }));
}

void SyncManager::completeSend(const QString &outboxId, const MailSendResult &result,
                               const MailAccount &account)
{
    using Outcome = SmtpResult::Outcome;
    m_activeSends.remove(outboxId);
    if (!result.accessToken.isEmpty() && account.provider == MailProvider::Gmail) {
        m_gmailAccessTokens.insert(account.id, CachedAccessToken{
            account.oauthCredentialClientId.isEmpty() ? account.oauthClientId : account.oauthCredentialClientId,
            result.accessToken, result.accessTokenExpiresAt});
    }
    QString state;
    switch (result.outcome) {
    case Outcome::Sent: state = QStringLiteral("sent"); break;
    case Outcome::Rejected: state = QStringLiteral("failed"); break;
    case Outcome::Uncertain: state = QStringLiteral("uncertain"); break;
    case Outcome::Temporary: state = QStringLiteral("queued"); break;
    }
    if (m_store) {
        m_store->setOutboxState(outboxId, state, result.error, result.remoteId);
    }
    if (state != QLatin1String("queued")) {
        const QVariantMap copy = m_sentCopies.take(outboxId);
        if (state == QLatin1String("sent") && !copy.isEmpty() && m_store
            && m_store->addLocalMessage(copy)) {
            emit messagesUpdated();
        }
    }
    emit sendStateChanged(outboxId, state, result.error);
}

void SyncManager::completeBodyFetch(const QString &messageId,
                                    const MailAccount &account,
                                    const MailFullBodyResult &result,
                                    const SyncCancellationToken &cancellation)
{
    const auto request = m_activeBodyRequests.find(messageId);
    if (request == m_activeBodyRequests.end() || request->accountId != account.id
        || request->cancellation != cancellation) {
        return;
    }
    m_activeBodyRequests.erase(request);
    if (cancellation->load(std::memory_order_relaxed)) {
        return;
    }

    QList<MailAccount> accounts;
    QString error;
    if (!m_store || !m_store->loadAccounts(&accounts, &error)) {
        emit fullBodyFetched(messageId, {},
                             error.isEmpty() ? QStringLiteral("Mail storage is unavailable.")
                                             : QStringLiteral("Cannot verify the account: %1").arg(error));
        return;
    }
    const QString clientId = account.oauthCredentialClientId.isEmpty()
        ? account.oauthClientId : account.oauthCredentialClientId;
    const bool accountStillConfigured = std::any_of(
        accounts.cbegin(), accounts.cend(), [&account, &clientId](const MailAccount &configured) {
            const QString configuredClientId = configured.oauthCredentialClientId.isEmpty()
                ? configured.oauthClientId : configured.oauthCredentialClientId;
            return configured.id == account.id && configured.enabled
                && configured.provider == MailProvider::Gmail
                && configuredClientId == clientId;
        });
    if (!accountStillConfigured) {
        return;
    }
    if (!result.accessToken.isEmpty()) {
        m_gmailAccessTokens.insert(account.id,
                                   CachedAccessToken{clientId, result.accessToken,
                                                     result.accessTokenExpiresAt});
    }
    emit fullBodyFetched(messageId, result.plainText, result.error, result.insights);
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
    retryQueuedSends();
    flushActions();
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
                                QSettings contactSettings;
                                const bool wantContacts =
                                    contactSettings.value(QStringLiteral("contacts/google"), true).toBool()
                                    && QDateTime::currentMSecsSinceEpoch()
                                           - contactSettings.value(
                                                 QStringLiteral("contacts/last/") + account.id, 0).toLongLong()
                                        > 24LL * 3600 * 1000;
                                batch = GmailSyncClient(gmailEndpoints).sync(
                                    account, secret, state,
                                    cacheMatches ? cachedToken.value : QString{},
                                    cacheMatches ? cachedToken.expiresAt : QDateTime{},
                                    cancellation, wantContacts);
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

void SyncManager::completeAccountSync(const MailAccount &account, const MailSyncBatch &syncResult)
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
    MailSyncBatch batch = syncResult;
    QString error;
    // Never notify on an account's first sync: that is history, not new mail.
    QStringList fresh;
    QString freshId;
    // Rules run once, on messages this device has never seen, before they are saved.
    struct RuleAction { QString remoteId; QString kind; bool value; };
    QList<RuleAction> ruleActions;
    if (batch.succeeded && m_store) {
        // Replies to a muted conversation skip the inbox.
        for (QVariantMap &m : batch.messages) {
            if (m.value(QStringLiteral("messageFolder")).toString() != QLatin1String("inbox")
                || m_store->hasMessage(m.value(QStringLiteral("messageId")).toString())) {
                continue;
            }
            QString key = m_store->computeThreadKey(m);
            if (key.isEmpty()) {
                key = MailStore::subjectThreadKey(account.id, m.value(QStringLiteral("subject")).toString());
            }
            if (m_store->isThreadMuted(account.id, key)) {
                m.insert(QStringLiteral("messageFolder"), QStringLiteral("archive"));
                m.insert(QStringLiteral("unread"), false);
                ruleActions.append({m.value(QStringLiteral("remoteId")).toString(), QStringLiteral("archive"), true});
            }
        }
        const QVariantList rules = RuleBook::load();
        if (!rules.isEmpty()) {
            for (QVariantMap &m : batch.messages) {
                if (m.value(QStringLiteral("messageFolder")).toString() != QLatin1String("inbox")
                    || m_store->hasMessage(m.value(QStringLiteral("messageId")).toString())) {
                    continue;
                }
                const RuleBook::Outcome o = RuleBook::evaluate(rules, m);
                const QString remoteId = m.value(QStringLiteral("remoteId")).toString();
                if (o.markRead) {
                    m.insert(QStringLiteral("unread"), false);
                    ruleActions.append({remoteId, QStringLiteral("read"), true});
                }
                if (o.star) {
                    m.insert(QStringLiteral("starred"), true);
                    ruleActions.append({remoteId, QStringLiteral("star"), true});
                }
                if (o.archive || o.trash) {
                    m.insert(QStringLiteral("messageFolder"), o.trash ? QStringLiteral("trash") : QStringLiteral("archive"));
                    m.insert(QStringLiteral("unread"), false);
                    ruleActions.append({remoteId, o.trash ? QStringLiteral("trash") : QStringLiteral("archive"), true});
                }
            }
        }
    }
    if (batch.succeeded && m_store && m_store->messageCountForAccount(account.id) > 0) {
        for (const QVariantMap &m : batch.messages) {
            if (m.value(QStringLiteral("unread")).toBool()
                && m.value(QStringLiteral("messageFolder")).toString() == QLatin1String("inbox")
                && !m_store->hasMessage(m.value(QStringLiteral("messageId")).toString())) {
                if (freshId.isEmpty()) {
                    freshId = m.value(QStringLiteral("messageId")).toString();
                }
                fresh << m.value(QStringLiteral("sender")).toString() + QStringLiteral(": ")
                             + m.value(QStringLiteral("subject")).toString();
            }
        }
    }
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
        int removedCount = 0;
        if (!batch.removedRemoteIds.isEmpty()) {
            removedCount += m_store->removeRemoteMessages(account.id, batch.removedRemoteIds);
        }
        if (batch.hasServerUids) {
            removedCount += m_store->pruneInboxMissing(account.id, batch.serverUids);
        }
        if (account.provider == MailProvider::PurelyMail) {
            for (auto it = batch.folderServerIds.cbegin(); it != batch.folderServerIds.cend(); ++it) {
                removedCount += m_store->pruneFolderMissing(account.id, it.key(), it.value());
            }
            QMap<QString, QList<QPair<QString, QString>>> moved;
            for (const QVariantMap &m : batch.messages) {
                const QString folder = m.value(QStringLiteral("messageFolder")).toString();
                if (folder == QLatin1String("archive") || folder == QLatin1String("trash")
                    || folder == QLatin1String("junk")) {
                    moved[folder].append({m.value(QStringLiteral("subject")).toString(),
                                          m.value(QStringLiteral("address")).toString()});
                }
            }
            for (auto it = moved.cbegin(); it != moved.cend(); ++it) {
                removedCount += m_store->dropMovedCopies(account.id, it.key(), it.value());
            }
            QStringList sentSubjects;
            for (const QVariantMap &m : batch.messages) {
                if (m.value(QStringLiteral("messageFolder")).toString() == QLatin1String("sent")) {
                    sentSubjects << m.value(QStringLiteral("subject")).toString();
                }
            }
            if (!sentSubjects.isEmpty()) {
                removedCount += m_store->dropLocalSentCopies(account.id, sentSubjects);
            }
        }
        if (batch.contactsFetched && m_store->saveContacts(batch.contacts)) {
            QSettings().setValue(QStringLiteral("contacts/last/") + account.id,
                                 qint64(QDateTime::currentMSecsSinceEpoch()));
        }
        if (removedCount > 0) {
            emit messagesUpdated();
        }
        for (const RuleAction &a : ruleActions) {
            m_store->enqueueAction(account.id, a.remoteId, a.kind, a.value);
        }
        if (!ruleActions.isEmpty()) {
            flushActions();
        }
        if (!fresh.isEmpty()) {
            emit newMailArrived(fresh.size() == 1 ? fresh.first()
                                                  : tr("%1 new messages").arg(fresh.size()),
                                fresh.size() == 1 ? account.email : fresh.mid(0, 3).join(u'\n'),
                                int(fresh.size()), freshId);
        }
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
