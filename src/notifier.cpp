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

void Notifier::notifyNewMail(const QString &title, const QString &body)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    // replaces_id lets a burst update one popup instead of stacking.
    call << QStringLiteral("Vela") << m_lastId << QStringLiteral("mail-unread")
         << sanitize(title, 80) << sanitize(body, 200) << QStringList{}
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
