#include <QHash>
#include <QTimer>
#pragma once

#include <QAbstractListModel>
#include <QVariantMap>
#include <QSet>
#include <QVector>

class MailStore;

class MailModel final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QString folder READ folder NOTIFY folderChanged)
    Q_PROPERTY(QString searchText READ searchText NOTIFY searchTextChanged)
    Q_PROPERTY(QVariantMap selectedMessage READ selectedMessage NOTIFY selectedMessageChanged)
    Q_PROPERTY(int unreadCount READ unreadCount NOTIFY unreadCountChanged)
    Q_PROPERTY(int visibleCount READ rowCount NOTIFY visibleCountChanged)

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        FromRole,
        AddressRole,
        InitialsRole,
        SubjectRole,
        PreviewRole,
        BodyRole,
        TimeRole,
        UnreadRole,
        StarredRole,
        AvatarColorRole,
        FolderRole,
        ThreadCountRole,
        ThreadKeyRole
    };
    Q_ENUM(Role)

    explicit MailModel(MailStore *store = nullptr, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString folder() const;
    QString searchText() const;
    QString initializationError() const;
    QVariantMap selectedMessage() const;
    int unreadCount() const;
    Q_INVOKABLE int unreadForFolder(const QString &folder) const;

    Q_INVOKABLE QVariantList suggestContacts(const QString &text) const;
    Q_INVOKABLE void setFolder(const QString &folder);
    Q_INVOKABLE void setSearchText(const QString &text);
    Q_INVOKABLE void selectMessage(const QString &id);
    Q_INVOKABLE void openMessage(const QString &id);
    // Jump to a message from outside the list (notification click): inbox, selected, read.
    Q_INVOKABLE void showMessage(const QString &id);
    Q_INVOKABLE void retryFullBody(const QString &id);
    void completeFullBodyFetch(const QString &messageId,
                               const QString &plainText,
                               const QString &error,
                               const QString &insights = {});
    // Conversation: every non-trash, non-draft message sharing the normalized subject
    // (and account), oldest first. Each map has messageId, sender, address, initials,
    // avatarColor, time, preview, unread, messageFolder, current.
    Q_INVOKABLE QVariantList threadMessages(const QString &id) const;
    Q_INVOKABLE void archiveThread(const QString &id);
    Q_INVOKABLE void trashThread(const QString &id);
    Q_INVOKABLE void toggleStar(const QString &id);
    Q_INVOKABLE void toggleRead(const QString &id);
    Q_INVOKABLE void archive(const QString &id);
    // {available, https, mailto, oneClick} parsed from the List-Unsubscribe header.
    Q_INVOKABLE QVariantMap unsubscribeInfo(const QString &id) const;
    // Hides an inbox message until untilMs (epoch ms); 0 un-snoozes. Local only.
    Q_INVOKABLE void snooze(const QString &id, double untilMs);
    Q_INVOKABLE void moveToTrash(const QString &id);
    Q_INVOKABLE void sendMessage(const QString &to, const QString &subject, const QString &body);
    Q_INVOKABLE void reload();
    // Local drafts: shown in the Drafts folder, reopened by the compose window.
    // draft keys: id (optional), accountId, to, cc, bcc, subject, plain, html. Returns the draft id.
    Q_INVOKABLE QString saveDraft(const QVariantMap &draft);
    Q_INVOKABLE QVariantMap loadDraft(const QString &id) const;
    Q_INVOKABLE void deleteDraft(const QString &id);
    // Scheduled (future-dated, still queued) sends, persisted in the outbox across restarts.
    Q_INVOKABLE QVariantList scheduledSends() const;

signals:
    void draftDeleted(const QString &draftId, const QString &accountId);
    void folderChanged();
    void searchTextChanged();
    void selectedMessageChanged();
    void unreadCountChanged();
    void visibleCountChanged();
    void storageError(const QString &message);
    void actionQueued();
    void fullBodyRequested(const QString &messageId,
                           const QString &accountId,
                           const QString &remoteId);

private:
    struct Message {
        QString id;
        QString from;
        QString address;
        QString initials;
        QString subject;
        QString preview;
        QString body;
        QString time;
        QString folder;
        QString avatarColor;
        bool unread = false;
        bool starred = false;
        QString accountId;
        QString remoteId;
        QString receivedAt;
        QString fullBody{};
        bool fullBodyLoaded = false;
        bool bodyLoading = false;
        QString bodyError{};
        QString storedThread{};
    };

    static QString threadKey(const Message &message);
public:
    Q_INVOKABLE void muteThread(const QString &id);
    Q_INVOKABLE void unmuteThread(const QString &id);
    Q_INVOKABLE bool isThreadMuted(const QString &id) const;
    Q_INVOKABLE QVariantMap replyHeaders(const QString &id) const;
private:
    QStringList threadInboxIds(const QString &id) const;
    bool matches(const Message &message) const;
    void rebuildVisibleRows();
    int indexForId(const QString &id) const;
    QVariantMap toVariantMap(const Message &message) const;
    Message fromVariantMap(const QVariantMap &message) const;
    void requestFullBody(const QString &id);
    bool persistMessage(int index);
    void queueAction(const Message &message, const QString &kind, bool value);
    void moveToFolder(const QString &id, const QString &folder, const QString &kind);

    bool isSnoozed(const Message &message) const;
    void armSnoozeTimer();
    void wakeSnoozed();

    QHash<QString, qint64> m_snoozes;
    QTimer m_snoozeTimer;
    MailStore *m_store = nullptr;
    QVector<Message> m_messages;
    QVector<int> m_visibleRows;
    QVector<int> m_threadCounts;
    QVector<bool> m_threadUnread;
    QString m_folder = QStringLiteral("inbox");
    QString m_searchText;
    QString m_selectedId;
    QString m_initializationError;
    QSet<QString> m_fullBodySupportedAccounts;
};
