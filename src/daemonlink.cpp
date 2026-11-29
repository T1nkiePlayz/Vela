#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>
#include "daemonlink.h"

#include <QUuid>

#include <QRegularExpression>

#include <QJsonArray>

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

void DaemonLink::quitDaemon()
{
    send({{QStringLiteral("op"), QStringLiteral("quit")}});
    m_socket->flush();
    m_socket->waitForBytesWritten(500);
}

void DaemonLink::pushDraft(const QString &accountId, const QString &draftId, const QString &from,
                           const QString &to, const QString &cc, const QString &bcc,
                           const QString &subject, const QString &body, const QString &html, bool remove)
{
    auto split = [](const QString &text) {
        QJsonArray array;
        for (const QString &part : text.split(QRegularExpression(QStringLiteral("[,;\\n]")), Qt::SkipEmptyParts)) {
            array.append(part.trimmed());
        }
        return array;
    };
    send({{QStringLiteral("op"), QStringLiteral("draft")}, {QStringLiteral("accountId"), accountId},
          {QStringLiteral("draftId"), draftId}, {QStringLiteral("from"), from},
          {QStringLiteral("to"), split(to)}, {QStringLiteral("cc"), split(cc)},
          {QStringLiteral("subject"), subject}, {QStringLiteral("body"), body},
          {QStringLiteral("html"), html}, {QStringLiteral("remove"), remove}});
}

void DaemonLink::removeServerDraft(const QString &draftId, const QString &accountId)
{
    pushDraft(accountId, draftId, {}, {}, {}, {}, {}, {}, {}, true);
}

void DaemonLink::syncNow()
{
    send({{QStringLiteral("op"), QStringLiteral("syncNow")}});
}

void DaemonLink::sendMail(const QString &accountId, const QString &from, const QString &to,
                          const QString &cc, const QString &bcc, const QString &subject,
                          const QString &body, const QStringList &attachments, const QString &html, double sendAtMs,
                          const QString &inReplyTo, const QString &references)
{
    auto split = [](const QString &text) {
        QJsonArray array;
        for (const QString &part : text.split(QRegularExpression(QStringLiteral("[,;\\n]")),
                                              Qt::SkipEmptyParts)) {
            array.append(part.trimmed());
        }
        return array;
    };
    const QString ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (m_socket->state() != QLocalSocket::ConnectedState) {
        emit mailSendStateChanged(ref, QStringLiteral("failed"),
                                  QStringLiteral("Background service is not running."));
        return;
    }
    send({{QStringLiteral("op"), QStringLiteral("send")},
          {QStringLiteral("clientRef"), ref},
          {QStringLiteral("accountId"), accountId},
          {QStringLiteral("from"), from},
          {QStringLiteral("to"), split(to)},
          {QStringLiteral("cc"), split(cc)},
          {QStringLiteral("bcc"), split(bcc)},
          {QStringLiteral("subject"), subject},
          {QStringLiteral("body"), body},
          {QStringLiteral("html"), html},
          {QStringLiteral("sendAt"), qint64(sendAtMs)},
          {QStringLiteral("inReplyTo"), inReplyTo},
          {QStringLiteral("references"), references},
          {QStringLiteral("attachments"), QJsonArray::fromStringList(attachments)}});
}

void DaemonLink::flushActions()
{
    send({{QStringLiteral("op"), QStringLiteral("flushActions")}});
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

void DaemonLink::saveAttachment(const QString &messageId, const QString &accountId,
                                const QString &remoteId, const QString &attachmentId,
                                const QString &fileName)
{
    if (m_socket->state() != QLocalSocket::ConnectedState) {
        emit attachmentSaved(messageId, attachmentId, {}, QStringLiteral("Background sync is not running."));
        return;
    }
    send({{QStringLiteral("op"), QStringLiteral("fetchAttachment")},
          {QStringLiteral("messageId"), messageId},
          {QStringLiteral("accountId"), accountId},
          {QStringLiteral("remoteId"), remoteId},
          {QStringLiteral("attachmentId"), attachmentId},
          {QStringLiteral("fileName"), fileName}});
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
        } else if (ev == QLatin1String("sendState")) {
            emit mailSendStateChanged(msg.value(QStringLiteral("id")).toString(),
                                      msg.value(QStringLiteral("state")).toString(),
                                      msg.value(QStringLiteral("error")).toString());
        } else if (ev == QLatin1String("sendQueued")) {
            emit mailSendStateChanged(msg.value(QStringLiteral("id")).toString(),
                                      QStringLiteral("queued"), {});
        } else if (ev == QLatin1String("openMessage")) {
            emit openMessageRequested(msg.value(QStringLiteral("messageId")).toString());
        } else if (ev == QLatin1String("messagesUpdated")) {
            emit messagesUpdated();
        } else if (ev == QLatin1String("attachment")) {
            emit attachmentSaved(msg.value(QStringLiteral("messageId")).toString(),
                                 msg.value(QStringLiteral("attachmentId")).toString(),
                                 msg.value(QStringLiteral("path")).toString(),
                                 msg.value(QStringLiteral("error")).toString());
        } else if (ev == QLatin1String("body")) {
            emit fullBodyFetched(msg.value(QStringLiteral("messageId")).toString(),
                                 msg.value(QStringLiteral("text")).toString(),
                                 msg.value(QStringLiteral("error")).toString(),
                                 msg.value(QStringLiteral("insights")).toString());
        }
    }
}

int DaemonLink::checkIntervalSeconds() const
{
    return QSettings().value(QStringLiteral("sync/intervalSeconds"), 60).toInt();
}

void DaemonLink::setCheckIntervalSeconds(int seconds)
{
    seconds = std::clamp(seconds, 15, 3600);
    QSettings().setValue(QStringLiteral("sync/intervalSeconds"), seconds);
    send({{QStringLiteral("op"), QStringLiteral("setInterval")}, {QStringLiteral("seconds"), seconds}});
    emit settingsChanged();
}

int DaemonLink::undoSendSeconds() const
{
    return QSettings().value(QStringLiteral("send/undoSeconds"), 10).toInt();
}

void DaemonLink::setUndoSendSeconds(int seconds)
{
    QSettings().setValue(QStringLiteral("send/undoSeconds"), std::clamp(seconds, 0, 60));
    emit settingsChanged();
}

void DaemonLink::rescheduleSend(const QString &outboxId, double sendAtMs)
{
    send({{QStringLiteral("op"), QStringLiteral("rescheduleSend")}, {QStringLiteral("id"), outboxId},
          {QStringLiteral("at"), sendAtMs}});
}

void DaemonLink::undoSend(const QString &outboxId)
{
    send({{QStringLiteral("op"), QStringLiteral("cancelSend")}, {QStringLiteral("id"), outboxId}});
}

bool DaemonLink::autostartEnabled() const
{
    return QFile::exists(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                         + QStringLiteral("/systemd/user/vela-daemon.service"));
}

void DaemonLink::setAutostartEnabled(bool enabled)
{
    QProcess::execute(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("veladaemon")),
                      {enabled ? QStringLiteral("--install-autostart") : QStringLiteral("--remove-autostart")});
    emit settingsChanged();
}
