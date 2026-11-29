#pragma once

#include "mailaccount.h"

#include <QList>
#include <QSqlDatabase>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QVariantMap>

// Per-folder IMAP position for the non-inbox folders (keys: sent, archive, trash, junk).
struct FolderCursor {
    QString cursor;
    QString validity;
};

struct MailSyncState {
    QString cursor;
    QString uidValidity;
    QMap<QString, FolderCursor> folders;
    // Folders whose UIDVALIDITY changed: their cached server messages are dropped when the
    // batch is applied (keys as above plus "inbox").
    QStringList resetFolders;
};

class MailStore final
{
public:
    MailStore() = default;
    ~MailStore();

    MailStore(const MailStore &) = delete;
    MailStore &operator=(const MailStore &) = delete;

    bool open(const QString &databasePath, QString *error = nullptr);
    // Most frequent correspondents whose name or address contains the text.
    QVariantList suggestContacts(const QString &text, int limit = 6) const;
    bool loadMessages(QList<QVariantMap> *messages, QString *error = nullptr) const;
    // Saves a message at the top of the list (used for local Sent copies).
    bool addLocalMessage(const QVariantMap &message, QString *error = nullptr);
    // Deletes a message that exists only locally (no remote id), e.g. a draft.
    // Snooze: local-only "hide until" times (epoch ms); until <= 0 clears.
    QHash<QString, qint64> loadSnoozes() const;
    bool setSnooze(const QString &messageId, qint64 untilMs);
    // List-Unsubscribe header (value, post) saved at sync time.
    QVariantMap unsubscribeFor(const QString &messageId) const;
    // Mirror server-side deletions; return rows removed.
    int removeRemoteMessages(const QString &accountId, const QStringList &remoteIds);
    int pruneInboxMissing(const QString &accountId, const QSet<QString> &serverIds);
    bool saveContacts(const QList<QVariantMap> &contacts);
    bool deleteLocalMessage(const QString &messageId);
    bool saveMessages(const QList<QVariantMap> &messages, QString *error = nullptr);
    bool saveMessage(const QVariantMap &message, int sortOrder, QString *error = nullptr);
    bool saveFullBody(const QString &messageId,
                      const QString &accountId,
                      const QString &remoteId,
                      const QString &fullBody,
                      QString *error = nullptr);
    bool saveInsights(const QString &messageId, const QString &json);
    QString loadInsights(const QString &messageId) const;
    bool loadAccounts(QList<MailAccount> *accounts, QString *error = nullptr) const;
    bool saveAccount(const MailAccount &account, QString *error = nullptr);
    bool removeAccount(const QString &accountId, QString *error = nullptr);
    // Durable queue of provider-side changes (read/star/archive/trash); latest per (message, kind) wins.
    bool enqueueAction(const QString &accountId, const QString &remoteId, const QString &kind, bool value);
    QList<QVariantMap> loadActions(const QString &accountId) const;
    QStringList accountsWithActions() const;
    void removeAction(qint64 seq);
    void failAction(qint64 seq); // counts an attempt; drops the action after the 5th
    int messageCountForAccount(const QString &accountId) const;
    bool hasMessage(const QString &messageId) const;
    // Removes one local-only Sent copy per subject once the server copy was pulled. Returns rows removed.
    int dropLocalSentCopies(const QString &accountId, const QStringList &subjects);
    // Removes cached server messages of one IMAP folder (by remote-id prefix) that are no longer
    // on the server. Returns rows removed.
    int pruneFolderMissing(const QString &accountId, const QString &prefix, const QSet<QString> &serverIds);
    // Drops local rows that a server-side move has replaced: same subject+address in the target
    // folder with a stale inbox-style remote id. Returns rows removed.
    int dropMovedCopies(const QString &accountId, const QString &folder,
                        const QList<QPair<QString, QString>> &subjectAddress);
    bool loadSyncState(const QString &accountId, MailSyncState *state, QString *error = nullptr) const;
    bool applySyncBatch(const QString &accountId,
                        const QList<QVariantMap> &messages,
                        const MailSyncState &state,
                        QString *error = nullptr);
    bool enqueueOutbox(const QVariantMap &item, QString *error = nullptr);
    bool loadOutbox(const QString &id, QVariantMap *item, QString *error = nullptr) const;
    QStringList outboxIdsInState(const QString &state) const;
    bool setOutboxState(const QString &id, const QString &state, const QString &errorText,
                        const QString &remoteId = {}, bool countAttempt = false,
                        QString *error = nullptr);
    // Epoch milliseconds a queued message is scheduled for (0 = as soon as the undo window ends).
    qint64 outboxSendAt(const QString &id) const;
    // Cancels a message that has not started sending. False if it already left the queue.
    // Queued messages with a future send time: {id, subject, at (ms since epoch), recipients}.
    QList<QVariantMap> scheduledOutbox() const;
    // Thread keys: Gmail threadId, else Message-ID/References/In-Reply-To links to cached
    // messages, else the normalized subject (also the key for messages cached before v15).
    static QString subjectThreadKey(const QString &accountId, const QString &subject);
    QString computeThreadKey(const QVariantMap &message) const;
    // {inReplyTo, references} to use when replying to a cached message.
    QVariantMap replyHeaders(const QString &messageId) const;
    bool muteThread(const QString &accountId, const QString &threadKey);
    bool unmuteThread(const QString &accountId, const QString &threadKey);
    bool isThreadMuted(const QString &accountId, const QString &threadKey) const;
    bool rescheduleQueuedOutbox(const QString &id, qint64 sendAtMs);
    bool cancelQueuedOutbox(const QString &id);
    bool recoverInterruptedSends(QString *error = nullptr);
    bool removePreviewMessages(QString *error = nullptr);

private:
    void saveThreadLinks(const QVariantMap &message);
    bool initializeSchema(QString *error);
    bool insertOrUpdateMessage(const QVariantMap &message, int sortOrder, QString *error);

    QString m_connectionName;
    QSqlDatabase m_database;
};
