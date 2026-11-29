#pragma once

#include <QObject>
#include <QString>

// Desktop notifications through org.freedesktop.Notifications. Fire-and-forget:
// when no notification daemon is present the call fails silently.
class Notifier : public QObject
{
    Q_OBJECT
public:
    explicit Notifier(QObject *parent = nullptr);
    // Plain text only; markup characters are escaped and lengths are bounded.
    void notifyNewMail(const QString &title, const QString &body, const QString &messageId = {});
    static QString sanitize(const QString &text, int maxLength);

signals:
    // The user clicked the notification; messageId may be empty.
    void activated(const QString &messageId);

private slots:
    void onActionInvoked(quint32 id, const QString &action);
    void onClosed(quint32 id, quint32 reason);

private:
    quint32 m_lastId = 0;
    QString m_lastMessageId;
};
