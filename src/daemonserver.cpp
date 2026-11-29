#include <QSettings>
#include "daemonserver.h"

#include "app_paths.h"
#include "syncmanager.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>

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
    connect(m_sync, &SyncManager::sendStateChanged, this,
            [this](const QString &id, const QString &state, const QString &error) {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("sendState")},
                          {QStringLiteral("id"), id},
                          {QStringLiteral("state"), state},
                          {QStringLiteral("error"), error}}));
    });
    connect(m_sync, &SyncManager::attachmentSaved, this,
            [this](const QString &id, const QString &attId, const QString &path, const QString &error) {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("attachment")},
                          {QStringLiteral("messageId"), id},
                          {QStringLiteral("attachmentId"), attId},
                          {QStringLiteral("path"), path},
                          {QStringLiteral("error"), error}}));
    });
    connect(m_sync, &SyncManager::messagesUpdated, this, [this]() {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("messagesUpdated")}}));
    });
    connect(m_sync, &SyncManager::fullBodyFetched, this,
            [this](const QString &id, const QString &text, const QString &error, const QString &insights) {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("body")},
                          {QStringLiteral("messageId"), id},
                          {QStringLiteral("text"), text},
                          {QStringLiteral("insights"), insights},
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
        if (line.size() > 32 * 1024 * 1024) {
            continue;
        }
        const QJsonObject msg = QJsonDocument::fromJson(line).object();
        const QString op = msg.value(QStringLiteral("op")).toString();
        if (op == QLatin1String("syncNow")) {
            m_sync->syncNow();
        } else if (op == QLatin1String("setInterval")) {
            const int seconds = msg.value(QStringLiteral("seconds")).toInt(60);
            m_sync->setReconciliationIntervalMs(seconds * 1000);
            QSettings().setValue(QStringLiteral("sync/intervalSeconds"), seconds);
        } else if (op == QLatin1String("flushActions")) {
            m_sync->flushActions();
        } else if (op == QLatin1String("fetchBody")) {
            m_sync->fetchFullBody(msg.value(QStringLiteral("messageId")).toString(),
                                  msg.value(QStringLiteral("accountId")).toString(),
                                  msg.value(QStringLiteral("remoteId")).toString());
        } else if (op == QLatin1String("rescheduleSend")) {
            m_sync->rescheduleSend(msg.value(QStringLiteral("id")).toString(),
                                   qint64(msg.value(QStringLiteral("at")).toDouble()));
        } else if (op == QLatin1String("cancelSend")) {
            m_sync->cancelSend(msg.value(QStringLiteral("id")).toString());
        } else if (op == QLatin1String("fetchAttachment")) {
            m_sync->fetchAttachment(msg.value(QStringLiteral("messageId")).toString(),
                                    msg.value(QStringLiteral("accountId")).toString(),
                                    msg.value(QStringLiteral("remoteId")).toString(),
                                    msg.value(QStringLiteral("attachmentId")).toString(),
                                    msg.value(QStringLiteral("fileName")).toString());
        } else if (op == QLatin1String("send")) {
            QString sendError;
            const QString outboxId = m_sync->sendMessage(msg.toVariantMap(), &sendError);
            if (outboxId.isEmpty()) {
                socket->write(encode({{QStringLiteral("ev"), QStringLiteral("sendState")},
                                      {QStringLiteral("clientRef"), msg.value(QStringLiteral("clientRef"))},
                                      {QStringLiteral("id"), QString{}},
                                      {QStringLiteral("state"), QStringLiteral("failed")},
                                      {QStringLiteral("error"), sendError}}));
            } else {
                socket->write(encode({{QStringLiteral("ev"), QStringLiteral("sendQueued")},
                                      {QStringLiteral("clientRef"), msg.value(QStringLiteral("clientRef"))},
                                      {QStringLiteral("id"), outboxId}}));
            }
        } else if (op == QLatin1String("draft")) {
            m_sync->syncDraft(msg.toVariantMap());
        } else if (op == QLatin1String("cancelAccount")) {
            m_sync->cancelAccountSync(msg.value(QStringLiteral("accountId")).toString());
        } else if (op == QLatin1String("prune")) {
            m_sync->pruneAccountTokens();
        } else if (op == QLatin1String("quit")) {
            emit quitRequested();
        }
    }
}

void DaemonServer::requestOpen(const QString &messageId)
{
    if (!m_clients.isEmpty()) {
        broadcast(encode({{QStringLiteral("ev"), QStringLiteral("openMessage")},
                          {QStringLiteral("messageId"), messageId}}));
        return;
    }
    QStringList args;
    if (!messageId.isEmpty()) {
        args << QStringLiteral("--open") << messageId;
    }
    QProcess::startDetached(QCoreApplication::applicationDirPath() + QStringLiteral("/vela"), args);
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
