#include "daemonserver.h"

#include "app_paths.h"
#include "syncmanager.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>

namespace {
QByteArray encode(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}
}

DaemonServer::DaemonServer(SyncManager *sync, QObject *parent)
    : QObject(parent)
    , m_sync(sync)
    , m_server(new QLocalServer(this))
{
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    connect(m_server, &QLocalServer::newConnection, this, &DaemonServer::onConnection);
    connect(m_sync, &SyncManager::statusChanged, this, [this]() { sendStatus(); });
    connect(m_sync, &SyncManager::messagesUpdated, this, [this]() {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("messagesUpdated")}}));
    });
    connect(m_sync, &SyncManager::fullBodyFetched, this,
            [this](const QString &id, const QString &text, const QString &error) {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("body")},
                          {QStringLiteral("messageId"), id},
                          {QStringLiteral("text"), text},
                          {QStringLiteral("error"), error}}));
    });
}

bool DaemonServer::listen(QString *error)
{
    const QString path = AppPaths::daemonSocketPath();
    // Another live daemon?
    QLocalSocket probe;
    probe.connectToServer(path);
    if (probe.waitForConnected(200)) {
        if (error) {
            *error = QStringLiteral("Vela daemon is already running");
        }
        return false;
    }
    QLocalServer::removeServer(path);
    if (!m_server->listen(path)) {
        if (error) {
            *error = m_server->errorString();
        }
        return false;
    }
    return true;
}

void DaemonServer::onConnection()
{
    while (QLocalSocket *socket = m_server->nextPendingConnection()) {
        m_clients.append(socket);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket]() { onReadyRead(socket); });
        connect(socket, &QLocalSocket::disconnected, this, [this, socket]() {
            m_clients.removeOne(socket);
            socket->deleteLater();
        });
        sendStatus(socket);
    }
}

void DaemonServer::onReadyRead(QLocalSocket *socket)
{
    while (socket->canReadLine()) {
        const QByteArray line = socket->readLine();
        if (line.size() > 65536) {
            continue;
        }
        const QJsonObject msg = QJsonDocument::fromJson(line).object();
        const QString op = msg.value(QStringLiteral("op")).toString();
        if (op == QLatin1String("syncNow")) {
            m_sync->syncNow();
        } else if (op == QLatin1String("fetchBody")) {
            m_sync->fetchFullBody(msg.value(QStringLiteral("messageId")).toString(),
                                  msg.value(QStringLiteral("accountId")).toString(),
                                  msg.value(QStringLiteral("remoteId")).toString());
        } else if (op == QLatin1String("cancelAccount")) {
            m_sync->cancelAccountSync(msg.value(QStringLiteral("accountId")).toString());
        } else if (op == QLatin1String("prune")) {
            m_sync->pruneAccountTokens();
        } else if (op == QLatin1String("quit")) {
            emit quitRequested();
        }
    }
}

void DaemonServer::broadcast(const QByteArray &line)
{
    for (QLocalSocket *client : std::as_const(m_clients)) {
        client->write(line);
    }
}

void DaemonServer::sendStatus(QLocalSocket *socket)
{
    const QByteArray line = encode({{QStringLiteral("ev"), QStringLiteral("status")},
                                    {QStringLiteral("status"), m_sync->status()},
                                    {QStringLiteral("busy"), m_sync->busy()}});
    if (socket) {
        socket->write(line);
    } else {
        broadcast(line);
    }
}
