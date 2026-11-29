#pragma once

#include "synccontroller.h"

#include <QObject>
#include <QTimer>

class QLocalSocket;

// UI side of the daemon channel. Mirrors the parts of SyncManager the UI uses.
class DaemonLink final : public QObject, public SyncController
{
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(int checkIntervalSeconds READ checkIntervalSeconds WRITE setCheckIntervalSeconds
                   NOTIFY settingsChanged)
    Q_PROPERTY(int undoSendSeconds READ undoSendSeconds WRITE setUndoSendSeconds NOTIFY settingsChanged)
    Q_PROPERTY(bool autostartEnabled READ autostartEnabled WRITE setAutostartEnabled NOTIFY settingsChanged)

public:
    explicit DaemonLink(QObject *parent = nullptr);
    ~DaemonLink() override;

    QString status() const { return m_status; }
    bool busy() const { return m_busy; }

    int checkIntervalSeconds() const;
    void setCheckIntervalSeconds(int seconds);
    int undoSendSeconds() const;
    void setUndoSendSeconds(int seconds);
    bool autostartEnabled() const;
    void setAutostartEnabled(bool enabled);

    Q_INVOKABLE void syncNow();
    // Asks the daemon to exit (blocks briefly so the request is flushed before we quit).
    void quitDaemon();
    Q_INVOKABLE void rescheduleSend(const QString &outboxId, double sendAtMs);
    // Mirrors a local draft into the PurelyMail Drafts folder (remove=true deletes the server copy).
    Q_INVOKABLE void pushDraft(const QString &accountId, const QString &draftId, const QString &from,
                               const QString &to, const QString &cc, const QString &bcc,
                               const QString &subject, const QString &body, const QString &html,
                               bool remove = false);
    void removeServerDraft(const QString &draftId, const QString &accountId);
    void flushActions();
    void fetchFullBody(const QString &messageId, const QString &accountId, const QString &remoteId);
    Q_INVOKABLE void undoSend(const QString &outboxId);
    Q_INVOKABLE void saveAttachment(const QString &messageId, const QString &accountId,
                                    const QString &remoteId, const QString &attachmentId,
                                    const QString &fileName);
    void cancelAccountSync(const QString &accountId) override;
    void pruneAccountTokens();
    // Recipient fields accept comma/semicolon separated addresses. The daemon
    // validates, queues durably and sends; progress arrives via mailSendStateChanged.
    Q_INVOKABLE void sendMail(const QString &accountId, const QString &from, const QString &to,
                              const QString &cc, const QString &bcc, const QString &subject,
                              const QString &body, const QStringList &attachments = {},
                              const QString &html = {}, double sendAtMs = 0,
                              const QString &inReplyTo = {}, const QString &references = {});

signals:
    void openMessageRequested(const QString &messageId);
    void attachmentSaved(const QString &messageId, const QString &attachmentId,
                         const QString &path, const QString &error);
    void settingsChanged();
    void statusChanged();
    void messagesUpdated();
    void mailSendStateChanged(const QString &id, const QString &state, const QString &error);
    void fullBodyFetched(const QString &messageId, const QString &plainText, const QString &error,
                         const QString &insights = {});

private:
    void connectToDaemon();
    void send(const QJsonObject &message);
    void onReadyRead();

    QLocalSocket *m_socket;
    QTimer m_retry;
    QString m_status = QStringLiteral("Starting background sync…");
    bool m_busy = false;
    bool m_spawned = false;
};
