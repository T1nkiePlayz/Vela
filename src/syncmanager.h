#pragma once

#include "mailaccount.h"
#include "synccontroller.h"
#include "syncclient.h"

#include <QObject>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QVariantMap>
#include <QTimer>

class CredentialVault;
class MailStore;

class SyncManager final : public QObject, public SyncController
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
    // Clamped to 15 s .. 1 h.
    void setReconciliationIntervalMs(int ms);
    Q_INVOKABLE void syncNow();
    void fetchFullBody(const QString &messageId, const QString &accountId, const QString &remoteId);
    void cancelAccountSync(const QString &accountId) override;
    void pruneAccountTokens();
    // Downloads one attachment into the user's Downloads folder. Never opens it.
    void fetchAttachment(const QString &messageId, const QString &accountId,
                         const QString &remoteId, const QString &attachmentId,
                         const QString &fileName);
    // Validates, builds the MIME message, queues it durably and starts sending.
    // Returns the outbox id, or an empty string with *error set.
    QString sendMessage(const QVariantMap &draft, QString *error);
    // Mirrors (or with remove=true deletes) a local draft in a PurelyMail Drafts folder, best effort.
    void syncDraft(const QVariantMap &draft);
    void retryQueuedSends();
    // Undo send: succeeds only while the message is still inside its delay window.
    bool cancelSend(const QString &outboxId);
    bool rescheduleSend(const QString &outboxId, qint64 sendAtMs);
    // Pushes queued read/star/archive/trash changes to the providers.
    void flushActions();

signals:
    void statusChanged();
    void messagesUpdated();
    void sendStateChanged(const QString &outboxId, const QString &state, const QString &error);
    // Emitted once per sync batch for unread messages never seen before (never on an account's first sync).
    void newMailArrived(const QString &title, const QString &body, int count,
                        const QString &messageId = {});
    void actionsApplied();
    void attachmentSaved(const QString &messageId, const QString &attachmentId,
                         const QString &path, const QString &error);
    void fullBodyFetched(const QString &messageId, const QString &plainText, const QString &error,
                         const QString &insights = {});

private:
    void completeActions(const MailAccount &account, const MailActionResult &result);
    struct CachedAccessToken {
        QString clientId;
        QString value;
        QDateTime expiresAt;
    };

    struct ActiveBodyRequest {
        QString accountId;
        SyncCancellationToken cancellation;
    };

    QHash<QString, QVariantMap> m_sentCopies;
    void scheduleSend(const QString &id, qint64 delayMs);
    void completeAccountSync(const MailAccount &account, const MailSyncBatch &batch);
    void completeBodyFetch(const QString &messageId,
                           const MailAccount &account,
                           const MailFullBodyResult &result,
                           const SyncCancellationToken &cancellation);
    void startSend(const QString &outboxId);
    void completeSend(const QString &outboxId, const MailSendResult &result, const MailAccount &account);
    void setStatus(const QString &status);

    MailStore *m_store = nullptr;
    CredentialVault *m_credentialVault = nullptr;
    GmailSyncEndpoints m_gmailEndpoints;
    PurelyMailSyncEndpoints m_purelyMailEndpoints;
    QTimer m_timer;
    QThreadPool m_workerPool;
    QSet<QString> m_activeAccounts;
    QSet<QString> m_activeSends;
    QSet<QString> m_delayedSends;
    QSet<QString> m_activeAttachments;
    QSet<QString> m_activeActionAccounts;
    QHash<QString, SyncCancellationToken> m_cancellationTokens;
    QHash<QString, ActiveBodyRequest> m_activeBodyRequests;
    QHash<QString, CachedAccessToken> m_gmailAccessTokens;
    QStringList m_errors;
    QString m_status = QStringLiteral("Waiting for mail sync");
    int m_totalAccounts = 0;
    int m_completedAccounts = 0;
    int m_syncedMessages = 0;
};
