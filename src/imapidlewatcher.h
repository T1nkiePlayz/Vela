#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>
#include <memory>

class CredentialVault;
class MailStore;

// Holds one IMAP IDLE session on INBOX and emits mailPushed() when the server
// reports new messages. Event-driven (no thread); reconnects with backoff.
class ImapIdleWatcher final : public QObject
{
    Q_OBJECT
public:
    ImapIdleWatcher(const QUrl &url, const QString &user, const QString &password,
                    QObject *parent = nullptr);
    void start();
    void stop();
    bool idling() const { return m_state == State::Idling; }
    void setRenewIntervalMs(int ms) { m_renew.setInterval(ms); }

signals:
    void mailPushed();
    void idleStarted();

private:
    enum class State { Closed, Greeting, Login, Select, Idle, Idling, Renewing };
    void connectNow();
    void onReadyRead();
    void handleLine(const QByteArray &line);
    void send(const QByteArray &command);
    void fail();
    void scheduleReconnect();
    static QByteArray quote(const QString &value);

    QUrl m_url;
    QString m_user;
    QString m_password;
    std::unique_ptr<QSslSocket> m_socket;
    QByteArray m_buffer;
    QTimer m_renew;
    QTimer m_reconnect;
    State m_state = State::Closed;
    int m_tag = 0;
    int m_backoffMs = 5'000;
    int m_exists = -1;
    bool m_stopped = true;
};

// Starts a watcher per enabled PurelyMail account and triggers a sync on push.
class IdleCoordinator final : public QObject
{
    Q_OBJECT
public:
    IdleCoordinator(MailStore *store, CredentialVault *vault, const QUrl &imapUrl,
                    QObject *parent = nullptr);
    // Starts watchers for accounts not yet watched.
    void refresh();

signals:
    void syncRequested();

private:
    MailStore *m_store;
    CredentialVault *m_vault;
    QUrl m_url;
    QHash<QString, ImapIdleWatcher *> m_watchers;
    QTimer m_debounce;
};
