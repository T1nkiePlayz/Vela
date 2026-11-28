#include "daemonlink.h"

#include "app_paths.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>

DaemonLink::DaemonLink(QObject *parent)
    : QObject(parent)
    , m_socket(new QLocalSocket(this))
{
    connect(m_socket, &QLocalSocket::readyRead, this, &DaemonLink::onReadyRead);
    connect(m_socket, &QLocalSocket::connected, this, [this]() { m_retry.stop(); });
    connect(m_socket, &QLocalSocket::disconnected, this, [this]() {
        m_status = QStringLiteral("Background sync stopped");
        m_busy = false;
        emit statusChanged();
        m_retry.start();
    });
    m_retry.setInterval(1000);
    connect(&m_retry, &QTimer::timeout, this, &DaemonLink::connectToDaemon);
    connectToDaemon();
}

DaemonLink::~DaemonLink() = default;

void DaemonLink::connectToDaemon()
{
    if (m_socket->state() != QLocalSocket::UnconnectedState) {
        return;
    }
    m_socket->connectToServer(AppPaths::daemonSocketPath());
    if (m_socket->waitForConnected(150)) {
        return;
    }
    // No daemon yet: start one next to this executable, then keep retrying.
    if (!m_spawned || !m_retry.isActive()) {
        m_spawned = true;
        QProcess::startDetached(QDir(QCoreApplication::applicationDirPath())
                                    .filePath(QStringLiteral("veladaemon")), {});
    }
    m_retry.start();
}

void DaemonLink::send(const QJsonObject &message)
{
    if (m_socket->state() == QLocalSocket::ConnectedState) {
        m_socket->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    }
}

void DaemonLink::syncNow()
{
    send({{QStringLiteral("op"), QStringLiteral("syncNow")}});
}

void DaemonLink::fetchFullBody(const QString &messageId, const QString &accountId,
                               const QString &remoteId)
{
    if (m_socket->state() != QLocalSocket::ConnectedState) {
        emit fullBodyFetched(messageId, {}, QStringLiteral("Background sync is not running."));
        return;
    }
    send({{QStringLiteral("op"), QStringLiteral("fetchBody")},
          {QStringLiteral("messageId"), messageId},
          {QStringLiteral("accountId"), accountId},
          {QStringLiteral("remoteId"), remoteId}});
}

void DaemonLink::cancelAccountSync(const QString &accountId)
{
    send({{QStringLiteral("op"), QStringLiteral("cancelAccount")},
          {QStringLiteral("accountId"), accountId}});
}

void DaemonLink::pruneAccountTokens()
{
    send({{QStringLiteral("op"), QStringLiteral("prune")}});
}

void DaemonLink::onReadyRead()
{
    while (m_socket->canReadLine()) {
        const QJsonObject msg = QJsonDocument::fromJson(m_socket->readLine()).object();
        const QString ev = msg.value(QStringLiteral("ev")).toString();
        if (ev == QLatin1String("status")) {
            m_status = msg.value(QStringLiteral("status")).toString();
            m_busy = msg.value(QStringLiteral("busy")).toBool();
            emit statusChanged();
        } else if (ev == QLatin1String("messagesUpdated")) {
            emit messagesUpdated();
        } else if (ev == QLatin1String("body")) {
            emit fullBodyFetched(msg.value(QStringLiteral("messageId")).toString(),
                                 msg.value(QStringLiteral("text")).toString(),
                                 msg.value(QStringLiteral("error")).toString());
        }
    }
}
