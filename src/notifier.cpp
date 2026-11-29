#include "notifier.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QVariantMap>

Notifier::Notifier(QObject *parent)
    : QObject(parent)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        const QString service = QStringLiteral("org.freedesktop.Notifications");
        const QString path = QStringLiteral("/org/freedesktop/Notifications");
        bus.connect(service, path, service, QStringLiteral("ActionInvoked"), this,
                    SLOT(onActionInvoked(quint32, QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationClosed"), this,
                    SLOT(onClosed(quint32, quint32)));
    }
}

void Notifier::onActionInvoked(quint32 id, const QString &action)
{
    if (id != 0 && id == m_lastId && action == QLatin1String("default")) {
        emit activated(m_lastMessageId);
    }
}

void Notifier::onClosed(quint32 id, quint32)
{
    if (id == m_lastId) {
        m_lastId = 0; // a closed popup cannot be replaced; start a fresh one next time
    }
}

QString Notifier::sanitize(const QString &text, int maxLength)
{
    QString out;
    out.reserve(qMin<qsizetype>(text.size(), maxLength));
    for (const QChar c : text) {
        if (out.size() >= maxLength) {
            out += QChar(0x2026);
            break;
        }
        if (c == u'&') {
            out += QStringLiteral("&amp;");
        } else if (c == u'<') {
            out += QStringLiteral("&lt;");
        } else if (c == u'>') {
            out += QStringLiteral("&gt;");
        } else if (c.isPrint() || c == u' ') {
            out += c;
        } else if (c == u'\n' || c == u'\t') {
            out += u' ';
        }
    }
    return out.simplified();
}

void Notifier::notifyNewMail(const QString &title, const QString &body, const QString &messageId)
{
    m_lastMessageId = messageId;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    // replaces_id lets a burst update one popup instead of stacking.
    call << QStringLiteral("Vela") << m_lastId << QStringLiteral("mail-unread")
         << sanitize(title, 80) << sanitize(body, 200)
         << QStringList{QStringLiteral("default"), QStringLiteral("Open")}
         << QVariantMap{{QStringLiteral("category"), QStringLiteral("email.arrived")},
                        {QStringLiteral("desktop-entry"), QStringLiteral("vela")}}
         << int(8000);
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        const QDBusPendingReply<quint32> reply = *w;
        if (reply.isValid()) {
            m_lastId = reply.value();
        }
        w->deleteLater();
    });
}
