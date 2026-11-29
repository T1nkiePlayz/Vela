#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>

class QLocalServer;
class QLocalSocket;
class SyncManager;

// Daemon side of the UI <-> daemon channel: newline-delimited JSON over a
// per-user local socket.
class DaemonServer final : public QObject
{
    Q_OBJECT

public:
    explicit DaemonServer(SyncManager *sync, QObject *parent = nullptr);
    // Returns false if another daemon already owns the socket.
    bool listen(QString *error = nullptr);

    // Notification clicked: tell connected UIs to show the message, or start one.
    void requestOpen(const QString &messageId);

signals:
    void quitRequested();

private:
    void onConnection();
    void onReadyRead(QLocalSocket *socket);
    void broadcast(const QByteArray &line);
    void sendStatus(QLocalSocket *socket = nullptr);

    SyncManager *m_sync;
    QLocalServer *m_server;
    QList<QLocalSocket *> m_clients;
};
