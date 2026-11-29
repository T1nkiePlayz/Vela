#include "imapidlewatcher.h"

#include "credentialvault.h"
#include "mailstore.h"

#include <algorithm>

ImapIdleWatcher::ImapIdleWatcher(const QUrl &url, const QString &user, const QString &password,
                                 QObject *parent)
    : QObject(parent), m_url(url), m_user(user), m_password(password)
{
    // RFC 2177: servers may drop idle clients after 30 min; renew well before.
    m_renew.setInterval(25 * 60 * 1000);
    m_renew.setSingleShot(true);
    m_reconnect.setSingleShot(true);
    connect(&m_renew, &QTimer::timeout, this, [this]() {
        if (m_state == State::Idling) {
            m_state = State::Renewing;
            m_socket->write("DONE\r\n");
        }
    });
    connect(&m_reconnect, &QTimer::timeout, this, &ImapIdleWatcher::connectNow);
}

QByteArray ImapIdleWatcher::quote(const QString &value)
{
    QByteArray out = value.toUtf8();
    out.replace('\\', "\\\\");
    out.replace('"', "\\\"");
    return '"' + out + '"';
}

void ImapIdleWatcher::start()
{
    m_stopped = false;
    connectNow();
}

void ImapIdleWatcher::stop()
{
    m_stopped = true;
    m_renew.stop();
    m_reconnect.stop();
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.reset();
    }
    m_state = State::Closed;
}

void ImapIdleWatcher::connectNow()
{
    if (m_stopped || m_user.contains(QLatin1Char('\n')) || m_user.contains(QLatin1Char('\r'))
        || m_password.contains(QLatin1Char('\n')) || m_password.contains(QLatin1Char('\r'))) {
        return;
    }
    m_socket.reset(new QSslSocket);
    m_buffer.clear();
    m_exists = -1;
    m_state = State::Greeting;
    connect(m_socket.get(), &QSslSocket::readyRead, this, &ImapIdleWatcher::onReadyRead);
    connect(m_socket.get(), &QAbstractSocket::errorOccurred, this, &ImapIdleWatcher::fail);
    connect(m_socket.get(), &QAbstractSocket::disconnected, this, &ImapIdleWatcher::fail);
    const bool tls = m_url.scheme() == QLatin1String("imaps");
    const quint16 port = quint16(m_url.port(tls ? 993 : 143));
    m_socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
    if (tls) {
        m_socket->connectToHostEncrypted(m_url.host(), port);
    } else {
        m_socket->connectToHost(m_url.host(), port);
    }
}

void ImapIdleWatcher::send(const QByteArray &command)
{
    ++m_tag;
    m_socket->write("w" + QByteArray::number(m_tag) + ' ' + command + "\r\n");
}

void ImapIdleWatcher::onReadyRead()
{
    m_buffer += m_socket->readAll();
    while (m_socket) {
        const qsizetype eol = m_buffer.indexOf("\r\n");
        if (eol < 0) {
            break;
        }
        const QByteArray line = m_buffer.left(eol);
        m_buffer.remove(0, eol + 2);
        handleLine(line);
    }
    if (m_buffer.size() > 1 << 16) {
        fail();
    }
}

void ImapIdleWatcher::handleLine(const QByteArray &line)
{
    const bool tagged = line.startsWith('w');
    const bool ok = tagged && line.contains(" OK");
    switch (m_state) {
    case State::Greeting:
        if (!line.startsWith("* OK") && !line.startsWith("* PREAUTH")) {
            fail();
            return;
        }
        m_state = State::Login;
        send("LOGIN " + quote(m_user) + ' ' + quote(m_password));
        break;
    case State::Login:
        if (tagged) {
            if (!ok) {
                fail();
                return;
            }
            m_state = State::Select;
            send("EXAMINE INBOX");
        }
        break;
    case State::Select:
        if (line.startsWith("* ") && line.endsWith(" EXISTS")) {
            m_exists = line.mid(2, line.size() - 9).toInt();
        } else if (tagged) {
            if (!ok) {
                fail();
                return;
            }
            m_state = State::Idle;
            send("IDLE");
        }
        break;
    case State::Idle:
        if (line.startsWith("+")) {
            m_state = State::Idling;
            m_backoffMs = 5'000;
            m_renew.start();
            emit idleStarted();
        } else if (tagged) {
            // Server lacks IDLE: back off hard rather than hammering.
            m_backoffMs = 5 * 60 * 1000;
            fail();
        }
        break;
    case State::Idling:
        if (line.startsWith("* ") && line.endsWith(" EXISTS")) {
            const int count = line.mid(2, line.size() - 9).toInt();
            if (count > m_exists) {
                emit mailPushed();
            }
            m_exists = count;
        } else if (line.startsWith("* BYE")) {
            fail();
        }
        break;
    case State::Renewing:
        if (tagged) {
            if (!ok) {
                fail();
                return;
            }
            m_state = State::Idle;
            send("IDLE");
        }
        break;
    case State::Closed:
        break;
    }
}

void ImapIdleWatcher::fail()
{
    if (m_state == State::Closed || m_stopped) {
        return;
    }
    m_renew.stop();
    m_state = State::Closed;
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket.release()->deleteLater();
    }
    scheduleReconnect();
}

void ImapIdleWatcher::scheduleReconnect()
{
    m_reconnect.start(m_backoffMs);
    m_backoffMs = std::min(m_backoffMs * 2, 5 * 60 * 1000);
}

IdleCoordinator::IdleCoordinator(MailStore *store, CredentialVault *vault, const QUrl &imapUrl,
                                 QObject *parent)
    : QObject(parent), m_store(store), m_vault(vault), m_url(imapUrl)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(1000);
    connect(&m_debounce, &QTimer::timeout, this, &IdleCoordinator::syncRequested);
}

void IdleCoordinator::refresh()
{
    QList<MailAccount> accounts;
    if (!m_store || !m_vault || !m_store->loadAccounts(&accounts)) {
        return;
    }
    for (const MailAccount &account : std::as_const(accounts)) {
        if (!account.enabled || account.provider != MailProvider::PurelyMail
            || m_watchers.contains(account.id)) {
            continue;
        }
        QString password;
        bool found = false;
        if (!m_vault->load(account.id, CredentialVault::purelyMailPasswordKind(), &password,
                           &found, nullptr) || !found || password.isEmpty()) {
            continue;
        }
        auto *watcher = new ImapIdleWatcher(m_url, account.email, password, this);
        connect(watcher, &ImapIdleWatcher::mailPushed, &m_debounce,
                qOverload<>(&QTimer::start));
        m_watchers.insert(account.id, watcher);
        watcher->start();
    }
}
