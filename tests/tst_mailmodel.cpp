#include "accountmanager.h"
#include "app_paths.h"
#include "credentialvault.h"
#include "gmailidentityverifier.h"
#include "gmailoauthsession.h"
#include "htmlsanitizer.h"
#include "trustedsenders.h"
#include "rulebook.h"
#include "composeformatter.h"
#include <QTextCursor>
#include <QTextDocument>
#include "imapidlewatcher.h"
#include "mailmodel.h"
#include "mailstore.h"
#include "syncclient.h"
#include "syncmanager.h"
#include "mimebuilder.h"
#include "mimeparser.h"
#include "smtpclient.h"

#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QSettings>
#include <QSignalSpy>
#include <QHostAddress>
#include <QHash>
#include <QUrlQuery>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <algorithm>
#include <thread>
#include <utility>

class FakeCredentialVault final : public CredentialVault
{
public:
    QHash<QString, QString> credentials;
    bool removeSucceeds = true;
    bool loadSucceeds = true;
    QString loadError = QStringLiteral("Simulated keyring failure.");
    std::atomic_int loadCalls = 0;
    std::atomic<QThread *> lastLoadThread = nullptr;
    bool store(const QString &accountId, const QString &kind, const QString &secret, QString *) override
    {
        credentials.insert(accountId + u'/' + kind, secret);
        return true;
    }
    bool load(const QString &accountId, const QString &kind, QString *secret, bool *found,
              QString *error) override
    {
        loadCalls.fetch_add(1);
        lastLoadThread.store(QThread::currentThread());
        if (!loadSucceeds) {
            if (error) {
                *error = loadError;
            }
            return false;
        }
        const auto it = credentials.constFind(accountId + u'/' + kind);
        *found = it != credentials.cend();
        *secret = *found ? it.value() : QString{};
        return true;
    }
    bool remove(const QString &accountId, const QString &kind, QString *error) override
    {
        if (!removeSucceeds && error) {
            *error = QStringLiteral("Simulated keyring failure.");
        }
        if (removeSucceeds) {
            credentials.remove(accountId + u'/' + kind);
        }
        return removeSucceeds;
    }
    bool removeAllForAccount(const QString &accountId, QString *error) override
    {
        if (!removeSucceeds) {
            if (error) {
                *error = QStringLiteral("Simulated keyring failure.");
            }
            return false;
        }
        const QString prefix = accountId + u'/';
        for (auto it = credentials.begin(); it != credentials.end();) {
            if (it.key().startsWith(prefix)) {
                it = credentials.erase(it);
            } else {
                ++it;
            }
        }
        return true;
    }
};

class MockOAuthServer final : public QObject
{
public:
    explicit MockOAuthServer(QString userEmail, bool emailVerified = true)
        : m_userEmail(std::move(userEmail))
        , m_emailVerified(emailVerified)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    const QByteArray request = socket->readAll();
                    const QList<QByteArray> lines = request.split('\n');
                    const QByteArray path = lines.value(0).split(' ').value(1);
                    for (const QByteArray &line : lines) {
                        if (line.trimmed().startsWith("Authorization:")) {
                            m_authorizationHeader = QString::fromUtf8(line.trimmed().mid(14)).trimmed();
                        }
                    }

                    QByteArray body;
                    if (path.startsWith("/token")) {
                        body = R"({"access_token":"fixture-access-token","expires_in":3600,"id_token":"fixture-id-token","refresh_token":"fixture-refresh-token","token_type":"Bearer"})";
                    } else if (path.startsWith("/userinfo")) {
                        body = QStringLiteral("{\"email\":\"%1\",\"email_verified\":%2}")
                                   .arg(m_userEmail, m_emailVerified ? QStringLiteral("true")
                                                                    : QStringLiteral("false"))
                                   .toUtf8();
                    } else {
                        body = R"({"error":"not found"})";
                    }
                    const QByteArray response = QByteArrayLiteral("HTTP/1.1 200 OK\r\n")
                        + QByteArrayLiteral("Content-Type: application/json\r\n")
                        + QByteArrayLiteral("Connection: close\r\nContent-Length: ")
                        + QByteArray::number(body.size())
                        + QByteArrayLiteral("\r\n\r\n") + body;
                    socket->write(response);
                    socket->waitForBytesWritten(1000);
                    socket->disconnectFromHost();
                    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                });
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_server.isListening(); }
    QString authorizationHeader() const { return m_authorizationHeader; }
    QUrl url(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2")
                        .arg(m_server.serverPort())
                        .arg(path));
    }

private:
    QTcpServer m_server;
    QString m_userEmail;
    bool m_emailVerified = true;
    QString m_authorizationHeader;
};

class MockGmailServer final : public QObject
{
public:
    struct Request {
        QByteArray firstLine;
        QByteArray method;
        QByteArray path;
        QByteArray body;
        QByteArray authorization;
    };

    MockGmailServer()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    QByteArray buffer = socket->property("requestBuffer").toByteArray();
                    buffer += socket->readAll();
                    const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
                    if (headerEnd < 0) {
                        socket->setProperty("requestBuffer", buffer);
                        return;
                    }
                    const QByteArray header = buffer.left(headerEnd);
                    const QList<QByteArray> lines = header.split('\n');
                    const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
                    qsizetype contentLength = 0;
                    QByteArray authorization;
                    for (const QByteArray &line : lines) {
                        const QByteArray normalized = line.trimmed();
                        if (normalized.toLower().startsWith("content-length:")) {
                            contentLength = normalized.mid(normalized.indexOf(':') + 1).trimmed().toLongLong();
                        } else if (normalized.toLower().startsWith("authorization:")) {
                            authorization = normalized.mid(normalized.indexOf(':') + 1).trimmed();
                        }
                    }
                    if (buffer.size() < headerEnd + 4 + contentLength) {
                        socket->setProperty("requestBuffer", buffer);
                        return;
                    }

                    Request request;
                    request.firstLine = lines.value(0).trimmed();
                    request.method = requestLine.value(0);
                    request.path = requestLine.value(1);
                    request.body = buffer.mid(headerEnd + 4, contentLength);
                    request.authorization = authorization;
                    socket->setProperty("requestBuffer", QByteArray{});
                    m_requests.append(request);

                    int status = 200;
                    QByteArray responseBody;
                    if (m_rejectFirstApiRequest && !m_rejectedApiRequest
                        && request.path.startsWith("/gmail/v1/")) {
                        status = 401;
                        m_rejectedApiRequest = true;
                        responseBody = R"({"error":"unauthorized"})";
                    } else {
                        if (m_blockInitialList
                            && request.path.startsWith("/gmail/v1/users/me/messages?")) {
                            m_initialListBlocked = true;
                            return;
                        }
                        if (m_blockFullMessage
                            && request.path.contains("format=full")) {
                            m_fullMessageBlocked = true;
                            return;
                        }
                        responseBody = responseFor(request);
                    }
                    const QByteArray response = QByteArrayLiteral("HTTP/1.1 ")
                        + QByteArray::number(status)
                        + (status == 200 ? QByteArrayLiteral(" OK\r\n")
                                         : QByteArrayLiteral(" Unauthorized\r\n"))
                        + QByteArrayLiteral("Content-Type: application/json\r\n")
                        + QByteArrayLiteral("Connection: close\r\nContent-Length: ")
                        + QByteArray::number(responseBody.size())
                        + QByteArrayLiteral("\r\n\r\n") + responseBody;
                    socket->write(response);
                    socket->disconnectFromHost();
                });
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_server.isListening(); }
    void rejectFirstApiRequest() { m_rejectFirstApiRequest = true; }
    void simulateMessageDuringInitialEnumeration()
    {
        m_injectMessageDuringInitialEnumeration = true;
    }
    void setFullMessageResponse(const QByteArray &response)
    {
        m_fullMessageResponse = response;
    }
    void returnLargeFinalHistoryPage() { m_largeFinalHistoryPage = true; }
    void blockInitialList() { m_blockInitialList = true; }
    void blockFullMessage() { m_blockFullMessage = true; }
    bool initialListBlocked() const { return m_initialListBlocked; }
    bool fullMessageBlocked() const { return m_fullMessageBlocked; }
    QList<Request> requests() const { return m_requests; }
    QUrl url(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2")
                        .arg(m_server.serverPort()).arg(path));
    }

private:
    QByteArray responseFor(const Request &request)
    {
        if (request.path.startsWith("/token")) {
            return R"({"access_token":"fixture-access-token","expires_in":3600,"token_type":"Bearer"})";
        }
        if (request.path.startsWith("/gmail/v1/users/me/messages/")) {
            if (request.path.contains("format=full") && !m_fullMessageResponse.isEmpty()) {
                return m_fullMessageResponse;
            }
            const QString id = QString::fromUtf8(request.path.mid(
                QByteArrayLiteral("/gmail/v1/users/me/messages/").size())).section('?', 0, 0);
            return QStringLiteral(
                "{\"id\":\"%1\",\"snippet\":\"Fixture preview %1\","
                "\"internalDate\":\"1760000000000\",\"labelIds\":[\"INBOX\",\"UNREAD\"],"
                "\"payload\":{\"headers\":[{\"name\":\"From\",\"value\":\"Test Sender <sender@example.test>\"},"
                "{\"name\":\"Subject\",\"value\":\"Fixture subject %1\"},"
                "{\"name\":\"Date\",\"value\":\"Thu, 09 Oct 2025 08:53:20 +0000\"}]}}")
                .arg(id).toUtf8();
        }
        if (request.path.startsWith("/gmail/v1/users/me/history")) {
            if (m_largeFinalHistoryPage
                && request.path.contains("startHistoryId=100")) {
                QJsonArray records;
                for (int i = 1; i <= 51; ++i) {
                    const QString id = QStringLiteral("bulk-%1").arg(i);
                    const QJsonArray added{
                        QJsonObject{{QStringLiteral("message"),
                                     QJsonObject{{QStringLiteral("id"), id}}}}
                    };
                    records.append(QJsonObject{
                        {QStringLiteral("id"), QString::number(100 + i)},
                        {QStringLiteral("messagesAdded"), added}
                    });
                }
                return QJsonDocument(QJsonObject{
                    {QStringLiteral("history"), records},
                    {QStringLiteral("historyId"), QStringLiteral("200")}
                }).toJson(QJsonDocument::Compact);
            }
            if (m_largeFinalHistoryPage
                && request.path.contains("startHistoryId=200")) {
                return QByteArrayLiteral(R"({"history":[],"historyId":"201"})");
            }
            const QByteArray addedMessage = m_messageArrivedDuringInitialEnumeration
                ? QByteArrayLiteral(R"([{"id":"101","messagesAdded":[{"message":{"id":"m2"}}]}])")
                : QByteArrayLiteral("[]");
            return QByteArrayLiteral("{\"history\":")
                + addedMessage + QByteArrayLiteral(",\"historyId\":\"101\"}");
        }
        if (request.path.startsWith("/gmail/v1/users/me/profile")) {
            ++m_profileCalls;
            return m_profileCalls == 1 ? QByteArrayLiteral(R"({"historyId":"100"})")
                                       : QByteArrayLiteral(R"({"historyId":"101"})");
        }
        if (request.path.startsWith("/gmail/v1/users/me/messages")) {
            const QByteArray response = QByteArrayLiteral(R"({"messages":[{"id":"m1"}]})");
            if (m_injectMessageDuringInitialEnumeration) {
                m_messageArrivedDuringInitialEnumeration = true;
            }
            return response;
        }
        return R"({"error":"not found"})";
    }

    QTcpServer m_server;
    QList<Request> m_requests;
    int m_profileCalls = 0;
    bool m_injectMessageDuringInitialEnumeration = false;
    bool m_messageArrivedDuringInitialEnumeration = false;
    bool m_largeFinalHistoryPage = false;
    bool m_blockInitialList = false;
    bool m_initialListBlocked = false;
    bool m_blockFullMessage = false;
    bool m_fullMessageBlocked = false;
    QByteArray m_fullMessageResponse;
    bool m_rejectFirstApiRequest = false;
    bool m_rejectedApiRequest = false;
};

class MockImapServer final : public QObject
{
public:
    MockImapServer()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                socket->write("* OK mock IMAP ready\r\n");
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    QByteArray buffer = socket->property("imapBuffer").toByteArray();
                    buffer += socket->readAll();
                    while (true) {
                        const int literal = socket->property("appendLen").toInt();
                        if (literal > 0) {
                            if (buffer.size() < literal + 2) {
                                break;
                            }
                            m_appended = buffer.left(literal);
                            buffer.remove(0, literal + 2);
                            socket->setProperty("appendLen", 0);
                            socket->write(socket->property("appendTag").toByteArray() + " OK appended\r\n");
                            continue;
                        }
                        const qsizetype lineEnd = buffer.indexOf("\r\n");
                        if (lineEnd < 0) {
                            break;
                        }
                        const QByteArray line = buffer.left(lineEnd);
                        buffer.remove(0, lineEnd + 2);
                        handleCommand(socket, line);
                    }
                    socket->setProperty("imapBuffer", buffer);
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_server.isListening(); }
    void setUidNext(quint64 uidNext) { m_uidNext = uidNext; }
    QUrl url() const
    {
        return QUrl(QStringLiteral("imap://127.0.0.1:%1/INBOX").arg(m_server.serverPort()));
    }
    QList<QByteArray> commands() const { return m_commands; }
    void setHasSent(bool v) { m_hasSent = v; }
    void setSentValidity(int v) { m_sentValidity = v; }
    void setListReply(const QByteArray &reply) { m_listReply = reply; }
    void addFolder(const QString &name, int validity, const QList<quint64> &uids)
    {
        m_extra.insert(name, qMakePair(validity, uids));
    }
    QByteArray appended() const { return m_appended; }
    QByteArray appendMailbox() const { return m_appendMailbox; }
    void pushExists(int count)
    {
        if (m_idleSocket) {
            m_idleSocket->write("* " + QByteArray::number(count) + " EXISTS\r\n");
            m_idleSocket->flush();
        }
    }

private:
    QTcpSocket *m_idleSocket = nullptr;
    QByteArray m_idleTag;
    void handleCommand(QTcpSocket *socket, const QByteArray &line)
    {
        const QList<QByteArray> pieces = line.split(' ');
        const QByteArray tag = pieces.value(0);
        const QByteArray command = pieces.value(1).toUpper();
        const QByteArray arguments = line.mid(tag.size() + command.size() + 2);
        m_commands.append(line);
        if (command == "CAPABILITY") {
            socket->write("* CAPABILITY IMAP4rev1\r\n" + tag + " OK capability\r\n");
        } else if (command == "LOGIN") {
            socket->write(tag + " OK logged in\r\n");
        } else if (command == "APPEND") {
            const qsizetype open = arguments.lastIndexOf('{');
            socket->setProperty("appendLen", arguments.mid(open + 1, arguments.size() - open - 2).toInt());
            socket->setProperty("appendTag", tag);
            m_appendMailbox = arguments.left(arguments.indexOf(' '));
            socket->write("+ go ahead\r\n");
        } else if (command == "LIST") {
            socket->write(m_listReply + tag + " OK list completed\r\n");
        } else if ((command == "SELECT" || command == "EXAMINE") && m_extra.contains(unquoted(arguments))) {
            const QString name = unquoted(arguments);
            const auto &folder = m_extra.value(name);
            socket->setProperty("mbox", name);
            socket->write("* " + QByteArray::number(folder.second.size()) + " EXISTS\r\n* OK [UIDVALIDITY "
                          + QByteArray::number(folder.first) + "] valid\r\n* OK [UIDNEXT "
                          + QByteArray::number(folder.second.isEmpty() ? 1 : folder.second.last() + 1)
                          + "] next\r\n" + tag + " OK selected\r\n");
        } else if ((command == "SELECT" || command == "EXAMINE") && arguments.contains("Sent")) {
            socket->setProperty("mbox", QStringLiteral("Sent"));
            if (!m_hasSent) {
                socket->write(tag + " NO [NONEXISTENT] no such mailbox\r\n");
            } else {
                socket->write("* 1 EXISTS\r\n* OK [UIDVALIDITY " + QByteArray::number(m_sentValidity)
                              + "] valid\r\n* OK [UIDNEXT 6] next\r\n" + tag + " OK selected\r\n");
            }
        } else if ((command == "SELECT" || command == "EXAMINE") && unquoted(arguments).toUpper() != QLatin1String("INBOX")) {
            socket->write(tag + " NO [NONEXISTENT] no such mailbox\r\n");
        } else if (command == "SELECT" || command == "EXAMINE") {
            socket->setProperty("mbox", QStringLiteral("INBOX"));
            const QByteArray uidNext = QByteArray::number(m_uidNext);
            socket->write("* 3 EXISTS\r\n* OK [UIDVALIDITY 321] valid\r\n* OK [UIDNEXT "
                          + uidNext + "] next\r\n" + tag + " OK selected\r\n");
        } else if (command == "UID" && arguments.toUpper().contains("BODY.PEEK[]")) {
            const QByteArray message =
                "From: a@example.test\r\nSubject: s\r\nMIME-Version: 1.0\r\n"
                "Content-Type: multipart/alternative; boundary=\"b1\"\r\n\r\n"
                "--b1\r\nContent-Type: text/plain; charset=iso-8859-1\r\n"
                "Content-Transfer-Encoding: quoted-printable\r\n\r\nCaf=E9 plain\r\n"
                "--b1\r\nContent-Type: text/html\r\n\r\n<b>html</b>\r\n--b1--\r\n";
            socket->write("* 1 FETCH (UID " + arguments.split(' ').value(1) + " BODY[]<0> {"
                          + QByteArray::number(message.size()) + "}\r\n" + message + ")\r\n"
                          + tag + " OK fetch completed\r\n");
        } else if (command == "UID" && arguments.toUpper().startsWith("FETCH")
                   && m_extra.contains(socket->property("mbox").toString())) {
            const QString name = socket->property("mbox").toString();
            QByteArray out;
            int index = 0;
            for (const quint64 uidValue : m_extra.value(name).second) {
                ++index;
                const QByteArray uid = QByteArray::number(uidValue);
                const QByteArray header = "From: Folder Sender <folder@example.test>\r\nSubject: " + name.toUtf8()
                    + " fixture " + uid + "\r\nDate: Thu, 09 Oct 2025 08:53:20 +0000\r\n\r\n";
                const QByteArray body = "Folder body " + uid;
                out += "* " + QByteArray::number(index) + " FETCH (UID " + uid
                       + " FLAGS () BODY[HEADER.FIELDS (FROM SUBJECT DATE)] {"
                       + QByteArray::number(header.size()) + "}\r\n" + header
                       + " BODY[TEXT]<0> {" + QByteArray::number(body.size()) + "}\r\n" + body + ")\r\n";
            }
            socket->write(out + tag + " OK fetch completed\r\n");
        } else if (command == "UID" && arguments.toUpper().startsWith("FETCH")
                   && socket->property("mbox").toString() == QLatin1String("Sent")) {
            const QByteArray header = "From: Me <me@example.test>\r\nTo: Rita Recipient <rita@example.test>\r\n"
                "Subject: Sent fixture\r\nDate: Thu, 09 Oct 2025 08:53:20 +0000\r\n\r\n";
            const QByteArray body = "Sent body";
            socket->write("* 1 FETCH (UID 5 FLAGS (\\Seen) BODY[HEADER.FIELDS (FROM TO SUBJECT DATE)] {"
                          + QByteArray::number(header.size()) + "}\r\n" + header
                          + " BODY[TEXT]<0> {" + QByteArray::number(body.size()) + "}\r\n" + body
                          + ")\r\n" + tag + " OK fetch completed\r\n");
        } else if (command == "UID" && arguments.toUpper().startsWith("FETCH")) {
            const QList<QByteArray> bounds = arguments.split(' ').value(1).split(':');
            const quint64 start = bounds.value(0).toULongLong();
            const quint64 end = bounds.value(1).toULongLong();
            QByteArray out;
            int index = 0;
            for (const quint64 uidValue : {100, 101, 104, 106}) {
                ++index;
                if (uidValue < start || uidValue > end) {
                    continue;
                }
                const QByteArray uid = QByteArray::number(uidValue);
                const QByteArray header = "From: Fixture Sender <sender@example.test>\r\n"
                    "Subject: IMAP fixture " + uid + "\r\n"
                    "Date: Thu, 09 Oct 2025 08:53:20 +0000\r\n\r\n";
                const QByteArray body = "Fixture body preview " + uid;
                out += "* " + QByteArray::number(index) + " FETCH (UID " + uid + " FLAGS (\\Seen) "
                       "BODY[HEADER.FIELDS (FROM SUBJECT DATE)] {"
                       + QByteArray::number(header.size()) + "}\r\n" + header
                       + " BODY[TEXT]<0> {" + QByteArray::number(body.size()) + "}\r\n" + body
                       + ")\r\n";
            }
            socket->write(out + tag + " OK fetch completed\r\n");
        } else if (command == "UID" && arguments.toUpper().startsWith("SEARCH")) {
            const QString mbox = socket->property("mbox").toString();
            QByteArray ids = "100 101 104 106";
            if (m_extra.contains(mbox)) {
                ids.clear();
                for (const quint64 uid : m_extra.value(mbox).second) {
                    ids += (ids.isEmpty() ? "" : " ") + QByteArray::number(uid);
                }
            } else if (mbox == QLatin1String("Sent")) {
                ids = "5";
            }
            socket->write("* SEARCH " + ids + "\r\n" + tag + " OK search completed\r\n");
        } else if (command == "IDLE") {
            m_idleSocket = socket;
            m_idleTag = tag;
            socket->write("+ idling\r\n");
        } else if (line.toUpper() == "DONE") {
            if (m_idleSocket) {
                m_idleSocket->write(m_idleTag + " OK idle terminated\r\n");
            }
        } else if (command == "LOGOUT") {
            socket->write("* BYE\r\n" + tag + " OK logout\r\n");
        } else {
            socket->write(tag + " OK completed\r\n");
        }
        socket->flush();
    }

    static QString unquoted(const QByteArray &arguments)
    {
        QString name = QString::fromUtf8(arguments.trimmed());
        if (name.startsWith(QLatin1Char('"')) && name.endsWith(QLatin1Char('"')) && name.size() >= 2) {
            name = name.mid(1, name.size() - 2);
        }
        return name;
    }

    QTcpServer m_server;
    QList<QByteArray> m_commands;
    quint64 m_uidNext = 106;
    bool m_hasSent = false;
    int m_sentValidity = 777;
    QByteArray m_listReply;
    QMap<QString, QPair<int, QList<quint64>>> m_extra;
    QByteArray m_appended;
    QByteArray m_appendMailbox;
};

class MockSmtpServer final : public QObject
{
public:
    enum class Mode { Accept, RejectRecipient, DropAfterData };

    explicit MockSmtpServer(Mode mode = Mode::Accept) : m_mode(mode)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                socket->write("220 mock ESMTP\r\n");
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { onData(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_server.isListening(); }
    QUrl url() const { return QUrl(QStringLiteral("smtp://127.0.0.1:%1").arg(m_server.serverPort())); }
    QList<QByteArray> commands() const { return m_commands; }
    QByteArray data() const { return m_data; }

private:
    void onData(QTcpSocket *socket)
    {
        QByteArray buffer = socket->property("buf").toByteArray() + socket->readAll();
        while (true) {
            if (socket->property("inData").toBool()) {
                const qsizetype end = buffer.indexOf("\r\n.\r\n");
                if (end < 0) {
                    break;
                }
                m_data = buffer.left(end + 2);
                buffer.remove(0, end + 5);
                socket->setProperty("inData", false);
                if (m_mode == Mode::DropAfterData) {
                    socket->disconnectFromHost();
                    return;
                }
                socket->write("250 2.0.0 queued\r\n");
                continue;
            }
            const qsizetype eol = buffer.indexOf("\r\n");
            if (eol < 0) {
                break;
            }
            const QByteArray line = buffer.left(eol);
            buffer.remove(0, eol + 2);
            m_commands.append(line);
            const QByteArray upper = line.toUpper();
            if (upper.startsWith("EHLO")) {
                socket->write("250-mock\r\n250-PIPELINING\r\n250-8BITMIME\r\n250 AUTH PLAIN\r\n");
            } else if (upper.startsWith("AUTH PLAIN")) {
                socket->write("235 2.7.0 ok\r\n");
            } else if (upper.startsWith("RCPT") && m_mode == Mode::RejectRecipient) {
                socket->write("550 5.1.1 no such user\r\n");
            } else if (upper == "DATA") {
                socket->write("354 go ahead\r\n");
                socket->setProperty("inData", true);
            } else if (upper == "QUIT") {
                socket->write("221 bye\r\n");
            } else {
                socket->write("250 ok\r\n");
            }
        }
        socket->setProperty("buf", buffer);
    }

    QTcpServer m_server;
    Mode m_mode;
    QList<QByteArray> m_commands;
    QByteArray m_data;
};

bool waitForWorker(std::atomic_bool &finished, std::thread &worker, int timeoutMs = 10'000)
{
    QElapsedTimer timer;
    timer.start();
    while (!finished.load() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        QThread::msleep(5);
    }
    const bool completed = finished.load();
    worker.join();
    return completed;
}

class DesktopUrlCapture final : public QObject
{
    Q_OBJECT

public:
    int calls = 0;
    QUrl lastUrl;

public slots:
    void handleUrl(const QUrl &url)
    {
        ++calls;
        lastUrl = url;
    }
};

class ScopedHttpsUrlHandler final
{
public:
    explicit ScopedHttpsUrlHandler(DesktopUrlCapture *capture)
    {
        QDesktopServices::setUrlHandler(QStringLiteral("https"), capture,
                                        "handleUrl");
    }

    ~ScopedHttpsUrlHandler()
    {
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    }
};

bool deliverOAuthCallback(const QUrl &authorizationUrl)
{
    const QUrlQuery parameters(authorizationUrl);
    const QUrl redirect(parameters.queryItemValue(QStringLiteral("redirect_uri")));
    const QString state = parameters.queryItemValue(QStringLiteral("state"));
    if (!redirect.isValid() || redirect.port() <= 0 || state.isEmpty()) {
        return false;
    }

    QUrlQuery callbackQuery;
    callbackQuery.addQueryItem(QStringLiteral("code"), QStringLiteral("fixture-code"));
    callbackQuery.addQueryItem(QStringLiteral("state"), state);
    const QByteArray request = QByteArrayLiteral("GET ")
        + redirect.path().toUtf8() + QByteArrayLiteral("?")
        + callbackQuery.query(QUrl::FullyEncoded).toUtf8()
        + QByteArrayLiteral(" HTTP/1.1\r\nHost: ")
        + redirect.authority().toUtf8()
        + QByteArrayLiteral("\r\nConnection: close\r\n\r\n");

    QTcpSocket callback;
    callback.connectToHost(redirect.host(), redirect.port());
    if (!callback.waitForConnected(1000)) {
        return false;
    }
    return callback.write(request) == request.size() && callback.flush();
}

class MailModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void composeFormatterEmitsOnlySafeMinimalHtml()
    {
        QTextDocument doc;
        QTextCursor c(&doc);
        QTextCharFormat bold;
        bold.setFontWeight(QFont::Bold);
        c.insertText("a<b>&", bold);
        c.insertText(" plain", QTextCharFormat());
        QTextCharFormat link;
        link.setAnchor(true);
        link.setAnchorHref("javascript:alert(1)");
        c.insertText(" bad", link);
        link.setAnchorHref("https://example.com/?a=1&b=2");
        c.insertText(" ok", link);
        c.insertBlock();
        c.createList(QTextListFormat::ListDisc);
        c.insertText("item", QTextCharFormat());
        const QString html = ComposeFormatter::toHtml(doc);
        QVERIFY(html.contains("<b>a&lt;b&gt;&amp;</b> plain"));
        QVERIFY(!html.contains("javascript"));
        QVERIFY(html.contains("<a href=\"https://example.com/?a=1&amp;b=2\">"));
        QVERIFY(html.contains("<ul><li>item</li></ul>"));
        QVERIFY(!html.contains("style"));
        QCOMPARE(ComposeFormatter::toPlain(doc), QString("a<b>& plain bad ok\nitem"));
    }

    void composeHtmlRoundTrips()
    {
        QTextDocument doc;
        QTextCursor c(&doc);
        QTextCharFormat bold;
        bold.setFontWeight(QFont::Bold);
        c.insertText("a<b>&", bold);
        c.insertText(" plain", QTextCharFormat());
        QTextCharFormat link;
        link.setAnchor(true);
        link.setAnchorHref("https://example.com/?a=1&b=2");
        c.insertText(" ok", link);
        c.insertBlock();
        c.createList(QTextListFormat::ListDisc);
        c.insertText("item", QTextCharFormat());
        const QString html = ComposeFormatter::toHtml(doc);
        QTextDocument restored;
        ComposeFormatter::fromHtml(&restored, html);
        QCOMPARE(ComposeFormatter::toHtml(restored), html);
        QCOMPARE(ComposeFormatter::toPlain(restored), ComposeFormatter::toPlain(doc));
    }

    void headerThreadingMuteAndScheduledOutbox()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("acct");
        account.email = QStringLiteral("me@example.test");
        account.provider = MailProvider::PurelyMail;
        account.enabled = true;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        auto make = [](const QString &remote, const QString &subject, const QString &rfc, const QString &refs) {
            return QVariantMap{{QStringLiteral("messageId"), QStringLiteral("m:") + remote},
                               {QStringLiteral("accountId"), QStringLiteral("acct")},
                               {QStringLiteral("remoteId"), remote},
                               {QStringLiteral("sender"), QStringLiteral("S")},
                               {QStringLiteral("address"), QStringLiteral("s@example.test")},
                               {QStringLiteral("subject"), subject},
                               {QStringLiteral("initials"), QStringLiteral("S")},
                               {QStringLiteral("preview"), QStringLiteral("-")}, {QStringLiteral("body"), QStringLiteral("-")},
                               {QStringLiteral("fullBody"), QStringLiteral("-")}, {QStringLiteral("time"), QStringLiteral("-")},
                               {QStringLiteral("receivedAt"), QStringLiteral("2026-01-01T00:00:00.000Z")},
                               {QStringLiteral("avatarColor"), QStringLiteral("#fff")},
                               {QStringLiteral("messageFolder"), QStringLiteral("inbox")},
                               {QStringLiteral("rfcId"), rfc}, {QStringLiteral("references"), refs}};
        };
        // The reply changed its subject entirely; headers still tie it to the original.
        QVERIFY2(store.applySyncBatch(QStringLiteral("acct"),
                     {make(QStringLiteral("1"), QStringLiteral("Lunch?"), QStringLiteral("<a@x>"), {}),
                      make(QStringLiteral("2"), QStringLiteral("Totally different"), QStringLiteral("<b@x>"), QStringLiteral("<a@x>"))},
                     {}, &error), qPrintable(error));
        QVERIFY2(store.applySyncBatch(QStringLiteral("acct"),
                     {make(QStringLiteral("3"), QStringLiteral("Re: Totally different"), QStringLiteral("<c@x>"), QStringLiteral("<a@x> <b@x>"))},
                     {}, &error), qPrintable(error));
        MailModel model(&store);
        model.setFolder(QStringLiteral("inbox"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0, 0), MailModel::ThreadCountRole).toInt(), 3);
        const QVariantMap headers = model.replyHeaders(QStringLiteral("m:3"));
        QCOMPARE(headers.value(QStringLiteral("inReplyTo")).toString(), QStringLiteral("<c@x>"));
        QVERIFY(headers.value(QStringLiteral("references")).toString().startsWith(QStringLiteral("<a@x> <b@x>")));
        model.muteThread(QStringLiteral("m:1"));
        QVERIFY(store.isThreadMuted(QStringLiteral("acct"), store.computeThreadKey(make(QStringLiteral("4"), QStringLiteral("x"), QStringLiteral("<d@x>"), QStringLiteral("<c@x>")))));
        QVERIFY(model.isThreadMuted(QStringLiteral("m:2")));
        model.unmuteThread(QStringLiteral("m:2"));
        QVERIFY(!model.isThreadMuted(QStringLiteral("m:1")));
        QVERIFY(model.scheduledSends().isEmpty());
        QVERIFY(!store.rescheduleQueuedOutbox(QStringLiteral("missing"), 1));
    }

    void rulesMatchCaseInsensitivelyAndTrashBeatsArchive()
    {
        const QVariantList rules = {
            QVariantMap{{"field", "from"}, {"text", "NEWS@shop"}, {"action", "archive"}},
            QVariantMap{{"field", "subject"}, {"text", "invoice"}, {"action", "star"}},
            QVariantMap{{"field", "any"}, {"text", "spam-word"}, {"action", "trash"}},
            QVariantMap{{"field", "from"}, {"text", "shop"}, {"action", "read"}, {"enabled", false}}};
        const QVariantMap news{{"sender", "Shop"}, {"address", "news@shop.example"},
                               {"subject", "Weekly Invoice"}, {"preview", "hello spam-word"}};
        const RuleBook::Outcome hit = RuleBook::evaluate(rules, news);
        QVERIFY(hit.star);
        QVERIFY(hit.trash);
        QVERIFY(!hit.archive); // trash wins
        QVERIFY(!hit.markRead); // disabled rule ignored
        const RuleBook::Outcome miss = RuleBook::evaluate(
            rules, {{"sender", "Ann"}, {"address", "ann@x.example"}, {"subject", "hi"}, {"preview", ""}});
        QVERIFY(!miss.any());
    }

    void rulesSupportMultipleConditionsAndActions()
    {
        const QVariantMap msg{{"sender", "Shop"}, {"address", "news@shop.example"},
                              {"subject", "Weekly Invoice"}, {"preview", "total due"}};
        auto cond = [](const char *f, const char *op, const char *t) {
            return QVariantMap{{"field", f}, {"op", op}, {"text", t}};
        };
        // ALL: both must hold; two actions fire.
        QVariantList rules = {QVariantMap{{"match", "all"},
                                          {"conditions", QVariantList{cond("from", "contains", "shop"),
                                                                      cond("subject", "starts", "weekly")}},
                                          {"actions", QStringList{"read", "star"}}}};
        RuleBook::Outcome o = RuleBook::evaluate(rules, msg);
        QVERIFY(o.markRead && o.star && !o.archive);
        // ALL fails when one condition is negated and violated.
        rules = {QVariantMap{{"match", "all"},
                             {"conditions", QVariantList{cond("from", "contains", "shop"),
                                                         cond("body", "not", "total")}},
                             {"actions", QStringList{"trash"}}}};
        QVERIFY(!RuleBook::evaluate(rules, msg).any());
        // ANY: one is enough; "is" is exact.
        rules = {QVariantMap{{"match", "any"},
                             {"conditions", QVariantList{cond("subject", "is", "weekly"),
                                                         cond("body", "contains", "DUE")}},
                             {"actions", QStringList{"archive"}}}};
        QVERIFY(RuleBook::evaluate(rules, msg).archive);
        QVERIFY(!RuleBook::evaluate({QVariantMap{{"conditions", QVariantList{cond("subject", "is", "weekly")}},
                                                 {"actions", QStringList{"archive"}}}}, msg).any());
        // Invalid rules never match; addRule validates.
        QVERIFY(RuleBook::normalize({{"conditions", QVariantList{cond("bogus", "contains", "x")}},
                                     {"actions", QStringList{"read"}}}).isEmpty());
    }

    void applicationPathsUseXdgRoots()
    {
        QCOMPARE(AppPaths::configDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation))
                     .filePath(QStringLiteral("vela")));
        QCOMPARE(AppPaths::dataDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                     .filePath(QStringLiteral("vela")));
        QCOMPARE(AppPaths::cacheDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation))
                     .filePath(QStringLiteral("vela")));
    }

    void draftsSaveReloadAndDelete()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailModel model(&store);
        const QString id = model.saveDraft({{QStringLiteral("accountId"), QStringLiteral("a")},
                                            {QStringLiteral("to"), QStringLiteral("x@example.test")},
                                            {QStringLiteral("cc"), QStringLiteral("c@example.test")},
                                            {QStringLiteral("subject"), QStringLiteral("Hello")},
                                            {QStringLiteral("plain"), QStringLiteral("body one")},
                                            {QStringLiteral("html"), QStringLiteral("<b>body one</b>")}});
        QVERIFY(id.startsWith(QStringLiteral("draft:")));
        QCOMPARE(model.loadDraft(id).value(QStringLiteral("cc")).toString(), QStringLiteral("c@example.test"));
        QCOMPARE(model.saveDraft({{QStringLiteral("id"), id}, {QStringLiteral("to"), QStringLiteral("x@example.test")},
                                  {QStringLiteral("subject"), QStringLiteral("Hello 2")},
                                  {QStringLiteral("plain"), QStringLiteral("two")}}), id);
        const QVariantMap again = model.loadDraft(id);
        QCOMPARE(again.value(QStringLiteral("subject")).toString(), QStringLiteral("Hello 2"));
        QCOMPARE(again.value(QStringLiteral("plain")).toString(), QStringLiteral("two"));
        model.setFolder(QStringLiteral("drafts"));
        const int withDraft = model.rowCount();
        QVERIFY(withDraft >= 1);
        model.deleteDraft(id);
        QCOMPARE(model.rowCount(), withDraft - 1);
        QVERIFY(model.loadDraft(id).isEmpty());
    }

    void snoozeHidesFromInboxUntilDue()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailModel model(&store);
        const int before = model.rowCount();
        QVERIFY(before > 0);
        const QString id = model.data(model.index(0), MailModel::IdRole).toString();
        model.snooze(id, QDateTime::currentMSecsSinceEpoch() + 3600000);
        QCOMPARE(model.rowCount(), before - 1);
        model.setFolder(QStringLiteral("snoozed"));
        QCOMPARE(model.rowCount(), 1);
        model.snooze(id, 0);
        QCOMPARE(model.rowCount(), 0);
        model.setFolder(QStringLiteral("inbox"));
        QCOMPARE(model.rowCount(), before);
    }

    void removalContactsAndUnsubscribeStorage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("acct");
        account.email = QStringLiteral("me@example.test");
        account.provider = MailProvider::PurelyMail;
        account.enabled = true;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        auto make = [](const QString &remote, const QString &folder) {
            return QVariantMap{{QStringLiteral("messageId"), QStringLiteral("m:") + remote},
                               {QStringLiteral("accountId"), QStringLiteral("acct")},
                               {QStringLiteral("remoteId"), remote},
                               {QStringLiteral("sender"), QStringLiteral("S")},
                               {QStringLiteral("address"), QStringLiteral("s@example.test")},
                               {QStringLiteral("subject"), QStringLiteral("x")},
                               {QStringLiteral("initials"), QStringLiteral("S")},
                               {QStringLiteral("preview"), QStringLiteral("-")}, {QStringLiteral("body"), QStringLiteral("-")},
                               {QStringLiteral("fullBody"), QStringLiteral("-")}, {QStringLiteral("time"), QStringLiteral("-")},
                               {QStringLiteral("receivedAt"), QStringLiteral("-")}, {QStringLiteral("avatarColor"), QStringLiteral("#fff")},
                               {QStringLiteral("messageFolder"), folder},
                               {QStringLiteral("listUnsubscribe"),
                                QStringLiteral("<https://u.example.test/x>, <mailto:u@example.test>")},
                               {QStringLiteral("listUnsubscribePost"), QStringLiteral("List-Unsubscribe=One-Click")}};
        };
        QVERIFY2(store.applySyncBatch(QStringLiteral("acct"),
                     {make(QStringLiteral("1"), QStringLiteral("inbox")), make(QStringLiteral("2"), QStringLiteral("inbox")),
                      make(QStringLiteral("3"), QStringLiteral("archive"))}, {}, &error), qPrintable(error));
        QCOMPARE(store.unsubscribeFor(QStringLiteral("m:1")).value(QStringLiteral("post")).toString(),
                 QStringLiteral("List-Unsubscribe=One-Click"));
        MailModel model(&store);
        const QVariantMap info = model.unsubscribeInfo(QStringLiteral("m:1"));
        QCOMPARE(info.value(QStringLiteral("https")).toString(), QStringLiteral("https://u.example.test/x"));
        QVERIFY(info.value(QStringLiteral("oneClick")).toBool());
        // Server only still has UID 1: inbox message 2 goes; archived 3 stays.
        QCOMPARE(store.pruneInboxMissing(QStringLiteral("acct"), {QStringLiteral("1")}), 1);
        QVERIFY(store.hasMessage(QStringLiteral("m:1")));
        QVERIFY(!store.hasMessage(QStringLiteral("m:2")));
        QVERIFY(store.hasMessage(QStringLiteral("m:3")));
        QCOMPARE(store.removeRemoteMessages(QStringLiteral("acct"), {QStringLiteral("3")}), 1);
        QVERIFY(store.saveContacts({{{QStringLiteral("address"), QStringLiteral("Zed@Example.test")},
                                     {QStringLiteral("name"), QStringLiteral("Zed Person")}}}));
        QCOMPARE(store.suggestContacts(QStringLiteral("zed")).value(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Zed Person"));
    }

    void conversationsCollapseBySubject()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("acct");
        account.email = QStringLiteral("me@example.test");
        account.provider = MailProvider::PurelyMail;
        account.enabled = true;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        auto make = [](const QString &remote, const QString &subject, const QString &folder) {
            return QVariantMap{{QStringLiteral("messageId"), QStringLiteral("t:") + remote},
                               {QStringLiteral("accountId"), QStringLiteral("acct")},
                               {QStringLiteral("remoteId"), remote},
                               {QStringLiteral("sender"), QStringLiteral("S")},
                               {QStringLiteral("address"), QStringLiteral("s@example.test")},
                               {QStringLiteral("subject"), subject},
                               {QStringLiteral("initials"), QStringLiteral("S")},
                               {QStringLiteral("preview"), QStringLiteral("-")}, {QStringLiteral("body"), QStringLiteral("-")},
                               {QStringLiteral("fullBody"), QStringLiteral("-")}, {QStringLiteral("time"), QStringLiteral("-")},
                               {QStringLiteral("receivedAt"), QStringLiteral("-")}, {QStringLiteral("avatarColor"), QStringLiteral("#fff")},
                               {QStringLiteral("messageFolder"), folder}};
        };
        QVERIFY2(store.applySyncBatch(QStringLiteral("acct"),
                     {make(QStringLiteral("1"), QStringLiteral("Zebra plan"), QStringLiteral("inbox")),
                      make(QStringLiteral("2"), QStringLiteral("Re: Zebra plan"), QStringLiteral("inbox")),
                      make(QStringLiteral("3"), QStringLiteral("RE: re: zebra  plan"), QStringLiteral("sent"))}, {}, &error),
                 qPrintable(error));
        MailModel model(&store);
        const int rows = model.rowCount();
        int zebra = 0;
        for (int i = 0; i < rows; ++i) {
            if (model.data(model.index(i), MailModel::SubjectRole).toString().toLower().contains(QStringLiteral("zebra"))) {
                ++zebra;
                QCOMPARE(model.data(model.index(i), MailModel::ThreadCountRole).toInt(), 2);
            }
        }
        QCOMPARE(zebra, 1);
        QCOMPARE(model.threadMessages(QStringLiteral("t:1")).size(), 3);
        model.archiveThread(QStringLiteral("t:1"));
        QCOMPARE(model.rowCount(), rows - 1);
    }

    void startsWithInboxMessages()
    {
        MailModel model;
        QCOMPARE(model.folder(), QStringLiteral("inbox"));
        QCOMPARE(model.rowCount(), 6);
        QCOMPARE(model.unreadCount(), 3);
    }

    void searchFiltersCurrentFolder()
    {
        MailModel model;
        model.setSearchText(QStringLiteral("dashboard"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                 QStringLiteral("A first look at the new workspace"));

        model.setFolder(QStringLiteral("sent"));
        QCOMPARE(model.rowCount(), 0);
    }

    void openingMessageMarksItRead()
    {
        MailModel model;
        QSignalSpy unreadChanged(&model, &MailModel::unreadCountChanged);

        model.openMessage(QStringLiteral("maya-launch"));

        QCOMPARE(model.unreadCount(), 2);
        QCOMPARE(model.selectedMessage().value(QStringLiteral("messageId")).toString(),
                 QStringLiteral("maya-launch"));
        QVERIFY(!model.selectedMessage().value(QStringLiteral("unread")).toBool());
        QCOMPARE(unreadChanged.size(), 1);
    }

    void starringMovesMessageIntoStarredFolder()
    {
        MailModel model;
        model.setFolder(QStringLiteral("starred"));
        QCOMPARE(model.rowCount(), 2);

        model.toggleStar(QStringLiteral("maya-launch"));

        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.unreadForFolder(QStringLiteral("starred")), 0);
        QVERIFY(!model.selectedMessage().value(QStringLiteral("starred")).toBool());
    }

    void sendingAddsMessageToSentFolder()
    {
        MailModel model;
        model.sendMessage(QStringLiteral("friend@example.com"),
                          QStringLiteral("Hello"),
                          QStringLiteral("A note from Vela."));
        QCOMPARE(model.rowCount(), 6);
        QCOMPARE(model.folder(), QStringLiteral("inbox"));

        model.setFolder(QStringLiteral("sent"));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                 QStringLiteral("Hello"));

        model.sendMessage(QStringLiteral(""), QStringLiteral("Missing recipient"),
                          QStringLiteral("This should not be added."));
        QCOMPARE(model.rowCount(), 2);
    }

    void mailStateAndLocalSentMessagesSurviveRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailModel model(&store);
            QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));

            model.openMessage(QStringLiteral("maya-launch"));
            model.toggleStar(QStringLiteral("maya-launch"));
            model.sendMessage(QStringLiteral("friend@example.test"),
                              QStringLiteral("Saved locally"),
                              QStringLiteral("This stays on this device."));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailModel model(&store);
            QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));

            QCOMPARE(model.unreadCount(), 2);
            QVERIFY(!model.selectedMessage().value(QStringLiteral("unread")).toBool());
            QVERIFY(!model.selectedMessage().value(QStringLiteral("starred")).toBool());
            model.setFolder(QStringLiteral("sent"));
            QCOMPARE(model.rowCount(), 2);
            QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                     QStringLiteral("Saved locally"));
        }
    }

    void configuredAccountsDoNotSeedSampleMessages()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error),
                 qPrintable(error));
        MailModel model(&store);
        QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));
        QCOMPARE(model.rowCount(), 6);

        MailAccount account;
        account.id = QStringLiteral("configured-gmail");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        model.reload();
        QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));
        QCOMPARE(model.rowCount(), 0);
    }

    void syncStateAndMessagesPersistAtomically()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        MailAccount account;
        account.id = QStringLiteral("sync-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");

        QVariantMap remoteMessage{
            {QStringLiteral("messageId"), QStringLiteral("gmail:sync-account:m1")},
            {QStringLiteral("accountId"), account.id},
            {QStringLiteral("remoteId"), QStringLiteral("m1")},
            {QStringLiteral("receivedAt"), QStringLiteral("2025-10-09T08:53:20Z")},
            {QStringLiteral("sender"), QStringLiteral("Sender")},
            {QStringLiteral("address"), QStringLiteral("sender@example.test")},
            {QStringLiteral("initials"), QStringLiteral("S")},
            {QStringLiteral("subject"), QStringLiteral("First subject")},
            {QStringLiteral("preview"), QStringLiteral("Preview")},
            {QStringLiteral("body"), QStringLiteral("Preview")},
            {QStringLiteral("time"), QStringLiteral("8:53 AM")},
            {QStringLiteral("messageFolder"), QStringLiteral("inbox")},
            {QStringLiteral("avatarColor"), QStringLiteral("#8b79e8")},
            {QStringLiteral("unread"), true},
            {QStringLiteral("starred"), false}
        };
        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
            MailSyncState emptyState;
            QVERIFY2(store.loadSyncState(account.id, &emptyState, &error), qPrintable(error));
            QVERIFY(emptyState.cursor.isEmpty());
            QVERIFY(emptyState.uidValidity.isEmpty());

            MailSyncState firstState{QStringLiteral("100"), {}};
            QVERIFY2(store.applySyncBatch(account.id, {remoteMessage}, firstState, &error),
                     qPrintable(error));
            const QString fullBody = QStringLiteral("A message body fetched on demand.");
            QVERIFY2(store.saveFullBody(QStringLiteral("gmail:sync-account:m1"), account.id,
                                        QStringLiteral("m1"), fullBody, &error),
                     qPrintable(error));
            QList<QVariantMap> messages;
            QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
            QCOMPARE(messages.size(), 1);
            QCOMPARE(messages.first().value(QStringLiteral("remoteId")).toString(),
                     QStringLiteral("m1"));
            QCOMPARE(messages.first().value(QStringLiteral("fullBody")).toString(), fullBody);
            QVERIFY(messages.first().value(QStringLiteral("fullBodyLoaded")).toBool());

            QVariantMap localState = messages.first();
            localState.insert(QStringLiteral("unread"), false);
            localState.insert(QStringLiteral("starred"), true);
            QVERIFY2(store.saveMessage(localState, 0, &error), qPrintable(error));

            remoteMessage.insert(QStringLiteral("subject"), QStringLiteral("Updated subject"));
            remoteMessage.insert(QStringLiteral("unread"), true);
            remoteMessage.insert(QStringLiteral("starred"), false);
            MailSyncState secondState{QStringLiteral("101"), {}};
            QVERIFY2(store.applySyncBatch(account.id, {remoteMessage}, secondState, &error),
                     qPrintable(error));
            QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
            QCOMPARE(messages.first().value(QStringLiteral("fullBody")).toString(), fullBody);
            QVERIFY(messages.first().value(QStringLiteral("fullBodyLoaded")).toBool());
            MailSyncState savedState;
            QVERIFY2(store.loadSyncState(account.id, &savedState, &error), qPrintable(error));
            QCOMPARE(savedState.cursor, QStringLiteral("101"));

            QVariantMap invalidMessage = remoteMessage;
            invalidMessage.insert(QStringLiteral("accountId"), QStringLiteral("wrong-account"));
            QVERIFY(!store.applySyncBatch(account.id, {invalidMessage},
                                           MailSyncState{QStringLiteral("102"), {}}, &error));
            QVERIFY2(store.loadSyncState(account.id, &savedState, &error), qPrintable(error));
            QCOMPARE(savedState.cursor, QStringLiteral("101"));
            QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
            QCOMPARE(messages.first().value(QStringLiteral("subject")).toString(),
                     QStringLiteral("Updated subject"));
            QVERIFY(!messages.first().value(QStringLiteral("unread")).toBool());
            QVERIFY(messages.first().value(QStringLiteral("starred")).toBool());
        }
        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailSyncState savedState;
            QVERIFY2(store.loadSyncState(account.id, &savedState, &error), qPrintable(error));
            QCOMPARE(savedState.cursor, QStringLiteral("101"));
            QList<QVariantMap> messages;
            QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
            QCOMPARE(messages.size(), 1);
            QVERIFY(messages.first().value(QStringLiteral("starred")).toBool());
            QCOMPARE(messages.first().value(QStringLiteral("fullBody")).toString(),
                     QStringLiteral("A message body fetched on demand."));
            QVERIFY(messages.first().value(QStringLiteral("fullBodyLoaded")).toBool());
            QVERIFY2(store.removeAccount(account.id, &error), qPrintable(error));
            QVERIFY2(store.loadSyncState(account.id, &savedState, &error), qPrintable(error));
            QVERIFY(savedState.cursor.isEmpty());
            QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
            QCOMPARE(messages.size(), 1);
        }
    }

    void gmailFullBodyFetchUsesPlainTextAndDoesNotRenderHtml()
    {
        MockGmailServer server;
        QVERIFY(server.isListening());
        GmailSyncEndpoints endpoints;
        endpoints.tokenUrl = server.url(QStringLiteral("/token"));
        endpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        MailAccount account;
        account.id = QStringLiteral("body-fetch-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        account.oauthCredentialClientId = account.oauthClientId;

        const QByteArray plainText = QByteArrayLiteral("first line\r\nsecond line <tag>");
        const QByteArray encodedPlainText =
            plainText.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        server.setFullMessageResponse(QJsonDocument(QJsonObject{
            {QStringLiteral("payload"), QJsonObject{
                 {QStringLiteral("mimeType"), QStringLiteral("multipart/alternative")},
                 {QStringLiteral("parts"), QJsonArray{
                      QJsonObject{
                          {QStringLiteral("mimeType"), QStringLiteral("text/html")},
                          {QStringLiteral("body"), QJsonObject{
                               {QStringLiteral("data"), QStringLiteral("PGI+bm90IHJlbmRlcmVkPC9iPg")}}}},
                      QJsonObject{
                          {QStringLiteral("mimeType"), QStringLiteral("text/plain")},
                          {QStringLiteral("body"), QJsonObject{
                               {QStringLiteral("data"), QString::fromLatin1(encodedPlainText)}}}}
                  }}
             }}
        }).toJson(QJsonDocument::Compact));

        GmailSyncClient client(endpoints);
        MailFullBodyResult plainResult;
        std::atomic_bool plainFinished = false;
        std::thread plainWorker([&]() {
            plainResult = client.fetchPlainTextBody(
                account, QStringLiteral("fixture-refresh-token"), QStringLiteral("message-1"));
            plainFinished.store(true);
        });
        QVERIFY(waitForWorker(plainFinished, plainWorker));
        QVERIFY2(plainResult.succeeded, qPrintable(plainResult.error));
        QCOMPARE(plainResult.plainText, QStringLiteral("first line\nsecond line <tag>"));
        const auto firstRequests = server.requests();
        const auto firstBodyRequest = std::find_if(
            firstRequests.cbegin(), firstRequests.cend(), [](const auto &request) {
                return request.path.contains("format=full");
            });
        QVERIFY(firstBodyRequest != firstRequests.cend());
        QCOMPARE(firstBodyRequest->authorization, QByteArrayLiteral("Bearer fixture-access-token"));

        server.setFullMessageResponse(QJsonDocument(QJsonObject{
            {QStringLiteral("payload"), QJsonObject{
                 {QStringLiteral("mimeType"), QStringLiteral("text/html")},
                 {QStringLiteral("body"), QJsonObject{
                      {QStringLiteral("data"), QStringLiteral("PGI+c2VjcmV0PC9iPg")}}}
             }}
        }).toJson(QJsonDocument::Compact));
        MailFullBodyResult htmlResult;
        std::atomic_bool htmlFinished = false;
        std::thread htmlWorker([&]() {
            htmlResult = client.fetchPlainTextBody(
                account, QStringLiteral("fixture-refresh-token"), QStringLiteral("message-2"));
            htmlFinished.store(true);
        });
        QVERIFY(waitForWorker(htmlFinished, htmlWorker));
        QVERIFY2(htmlResult.succeeded, qPrintable(htmlResult.error));
        QCOMPARE(htmlResult.plainText, QStringLiteral("secret"));
        QVERIFY(htmlResult.insights.contains(QStringLiteral("<b>secret</b>")));
    }

    void gmailSyncRefreshesAndUsesIncrementalHistory()
    {
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.simulateMessageDuringInitialEnumeration();
        GmailSyncEndpoints endpoints;
        endpoints.tokenUrl = server.url(QStringLiteral("/token"));
        endpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        GmailSyncClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("gmail-sync-test");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");

        MailSyncBatch initialBatch;
        std::atomic_bool initialFinished = false;
        std::thread initialWorker([&]() {
            initialBatch = client.sync(account, QStringLiteral("fixture-refresh-token"), {});
            initialFinished.store(true);
        });
        QVERIFY(waitForWorker(initialFinished, initialWorker));
        QVERIFY2(initialBatch.succeeded,
                 qPrintable(QStringLiteral("%1; mock requests: %2")
                                .arg(initialBatch.error)
                                .arg(server.requests().size())));
        QCOMPARE(initialBatch.messages.size(), 1);
        QCOMPARE(initialBatch.messages.first().value(QStringLiteral("remoteId")).toString(),
                 QStringLiteral("m1"));
        QCOMPARE(initialBatch.messages.first().value(QStringLiteral("address")).toString(),
                 QStringLiteral("sender@example.test"));
        QCOMPARE(initialBatch.state.cursor, QStringLiteral("100"));

        MailSyncBatch incrementalBatch;
        std::atomic_bool incrementalFinished = false;
        std::thread incrementalWorker([&]() {
            incrementalBatch = client.sync(account, QStringLiteral("fixture-refresh-token"),
                                           initialBatch.state, initialBatch.accessToken,
                                           initialBatch.accessTokenExpiresAt);
            incrementalFinished.store(true);
        });
        QVERIFY(waitForWorker(incrementalFinished, incrementalWorker));
        QVERIFY2(incrementalBatch.succeeded, qPrintable(incrementalBatch.error));
        QCOMPARE(incrementalBatch.messages.size(), 1);
        QCOMPARE(incrementalBatch.messages.first().value(QStringLiteral("remoteId")).toString(),
                 QStringLiteral("m2"));
        QCOMPARE(incrementalBatch.state.cursor, QStringLiteral("101"));

        const QList<MockGmailServer::Request> requests = server.requests();
        QVERIFY(requests.size() >= 6);
        QVERIFY(requests.first().path.startsWith("/token"));
        QVERIFY(requests.first().body.contains("refresh_token=fixture-refresh-token"));
        QVERIFY(requests.first().body.contains("client_id=desktop-client.apps.googleusercontent.com"));
        QVERIFY(!requests.first().body.contains("client_secret"));
        bool sawHistory = false;
        bool sawAuthorizedApiCall = false;
        for (const MockGmailServer::Request &request : requests) {
            if (request.path.startsWith("/gmail/v1/users/me/history")) {
                sawHistory = true;
            }
            if (request.path.startsWith("/gmail/v1/")) {
                sawAuthorizedApiCall = sawAuthorizedApiCall
                    || request.authorization == "Bearer fixture-access-token";
            }
        }
        QVERIFY(sawHistory);
        QVERIFY(sawAuthorizedApiCall);
        const auto profileRequest = std::find_if(requests.cbegin(), requests.cend(), [](const auto &request) {
            return request.path.startsWith("/gmail/v1/users/me/profile");
        });
        const auto initialListRequest = std::find_if(requests.cbegin(), requests.cend(), [](const auto &request) {
            return request.path.startsWith("/gmail/v1/users/me/messages?");
        });
        QVERIFY(profileRequest != requests.cend());
        QVERIFY(initialListRequest != requests.cend());
        QVERIFY(profileRequest < initialListRequest);
        QCOMPARE(std::count_if(requests.cbegin(), requests.cend(), [](const auto &request) {
            return request.path.startsWith("/token");
        }), 1);

        MockGmailServer refreshServer;
        refreshServer.rejectFirstApiRequest();
        GmailSyncEndpoints refreshEndpoints;
        refreshEndpoints.tokenUrl = refreshServer.url(QStringLiteral("/token"));
        refreshEndpoints.apiBaseUrl = refreshServer.url(QStringLiteral("/gmail/v1"));
        MailSyncBatch refreshedBatch;
        std::atomic_bool refreshFinished = false;
        std::thread refreshWorker([&]() {
            refreshedBatch = GmailSyncClient(refreshEndpoints).sync(
                account, QStringLiteral("fixture-refresh-token"), {});
            refreshFinished.store(true);
        });
        QVERIFY(waitForWorker(refreshFinished, refreshWorker));
        QVERIFY2(refreshedBatch.succeeded, qPrintable(refreshedBatch.error));
        const QList<MockGmailServer::Request> refreshRequests = refreshServer.requests();
        QCOMPARE(std::count_if(refreshRequests.cbegin(), refreshRequests.cend(), [](const auto &request) {
            return request.path.startsWith("/token");
        }), 2);

        GmailSyncEndpoints insecureEndpoints = endpoints;
        insecureEndpoints.tokenUrl = QUrl(QStringLiteral("http://accounts.example.test/token"));
        const MailSyncBatch insecureBatch =
            GmailSyncClient(insecureEndpoints).sync(account, QStringLiteral("fixture-token"), {});
        QVERIFY(!insecureBatch.succeeded);
        QVERIFY(insecureBatch.error.contains(QStringLiteral("HTTPS")));
    }

    void gmailInitialSyncWatermarkCoversMessageArrivingDuringEnumeration()
    {
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.simulateMessageDuringInitialEnumeration();
        GmailSyncEndpoints endpoints;
        endpoints.tokenUrl = server.url(QStringLiteral("/token"));
        endpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        GmailSyncClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("gmail-watermark-test");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");

        MailSyncBatch initialBatch;
        std::atomic_bool initialFinished = false;
        std::thread initialWorker([&]() {
            initialBatch = client.sync(account, QStringLiteral("fixture-refresh-token"), {});
            initialFinished.store(true);
        });
        QVERIFY(waitForWorker(initialFinished, initialWorker));
        QVERIFY2(initialBatch.succeeded, qPrintable(initialBatch.error));
        QCOMPARE(initialBatch.state.cursor, QStringLiteral("100"));
        QCOMPARE(initialBatch.messages.size(), 1);
        QCOMPARE(initialBatch.messages.first().value(QStringLiteral("remoteId")).toString(),
                 QStringLiteral("m1"));

        const QList<MockGmailServer::Request> initialRequests = server.requests();
        const auto profileRequest = std::find_if(
            initialRequests.cbegin(), initialRequests.cend(), [](const auto &request) {
                return request.path.startsWith("/gmail/v1/users/me/profile");
            });
        const auto listRequest = std::find_if(
            initialRequests.cbegin(), initialRequests.cend(), [](const auto &request) {
                return request.path.startsWith("/gmail/v1/users/me/messages?");
            });
        QVERIFY(profileRequest != initialRequests.cend());
        QVERIFY(listRequest != initialRequests.cend());
        QVERIFY(profileRequest < listRequest);
        QCOMPARE(profileRequest->method, QByteArrayLiteral("GET"));
        QCOMPARE(listRequest->method, QByteArrayLiteral("GET"));

        MailSyncBatch nextBatch;
        std::atomic_bool nextFinished = false;
        std::thread nextWorker([&]() {
            nextBatch = client.sync(account, QStringLiteral("fixture-refresh-token"),
                                    initialBatch.state, initialBatch.accessToken,
                                    initialBatch.accessTokenExpiresAt);
            nextFinished.store(true);
        });
        QVERIFY(waitForWorker(nextFinished, nextWorker));
        QVERIFY2(nextBatch.succeeded, qPrintable(nextBatch.error));
        QCOMPARE(nextBatch.messages.size(), 1);
        QCOMPARE(nextBatch.messages.first().value(QStringLiteral("remoteId")).toString(),
                 QStringLiteral("m2"));
        QCOMPARE(nextBatch.state.cursor, QStringLiteral("101"));
    }

    void gmailFinalHistoryWatermarkWaitsForPendingMessageIds()
    {
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.returnLargeFinalHistoryPage();
        GmailSyncEndpoints endpoints;
        endpoints.tokenUrl = server.url(QStringLiteral("/token"));
        endpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        GmailSyncClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("gmail-pending-cursor-test");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");

        MailSyncBatch initialBatch;
        std::atomic_bool initialFinished = false;
        std::thread initialWorker([&]() {
            initialBatch = client.sync(account, QStringLiteral("fixture-refresh-token"), {});
            initialFinished.store(true);
        });
        QVERIFY(waitForWorker(initialFinished, initialWorker));
        QVERIFY2(initialBatch.succeeded, qPrintable(initialBatch.error));

        MailSyncBatch historyBatch;
        std::atomic_bool historyFinished = false;
        std::thread historyWorker([&]() {
            historyBatch = client.sync(account, QStringLiteral("fixture-refresh-token"),
                                       initialBatch.state, initialBatch.accessToken,
                                       initialBatch.accessTokenExpiresAt);
            historyFinished.store(true);
        });
        QVERIFY(waitForWorker(historyFinished, historyWorker));
        QVERIFY2(historyBatch.succeeded, qPrintable(historyBatch.error));
        QCOMPARE(historyBatch.messages.size(), 50);
        const QJsonObject pendingCursor =
            QJsonDocument::fromJson(historyBatch.state.cursor.toUtf8()).object();
        QCOMPARE(pendingCursor.value(QStringLiteral("historyId")).toString(),
                 QStringLiteral("100"));
        QCOMPARE(pendingCursor.value(QStringLiteral("pendingHistoryId")).toString(),
                 QStringLiteral("200"));
        QCOMPARE(pendingCursor.value(QStringLiteral("pendingIds")).toArray().size(), 1);

        MailSyncBatch pendingBatch;
        std::atomic_bool pendingFinished = false;
        std::thread pendingWorker([&]() {
            pendingBatch = client.sync(account, QStringLiteral("fixture-refresh-token"),
                                       historyBatch.state, historyBatch.accessToken,
                                       historyBatch.accessTokenExpiresAt);
            pendingFinished.store(true);
        });
        QVERIFY(waitForWorker(pendingFinished, pendingWorker));
        QVERIFY2(pendingBatch.succeeded, qPrintable(pendingBatch.error));
        QCOMPARE(pendingBatch.messages.size(), 1);
        QCOMPARE(pendingBatch.state.cursor, QStringLiteral("200"));

        MailSyncBatch nextBatch;
        std::atomic_bool nextFinished = false;
        std::thread nextWorker([&]() {
            nextBatch = client.sync(account, QStringLiteral("fixture-refresh-token"),
                                    pendingBatch.state, pendingBatch.accessToken,
                                    pendingBatch.accessTokenExpiresAt);
            nextFinished.store(true);
        });
        QVERIFY(waitForWorker(nextFinished, nextWorker));
        QVERIFY2(nextBatch.succeeded, qPrintable(nextBatch.error));
        QVERIFY(nextBatch.messages.isEmpty());
        QCOMPARE(nextBatch.state.cursor, QStringLiteral("201"));

        QStringList historyPaths;
        for (const MockGmailServer::Request &request : server.requests()) {
            if (request.path.startsWith("/gmail/v1/users/me/history")) {
                historyPaths.append(QString::fromUtf8(request.path));
            }
        }
        QCOMPARE(historyPaths.size(), 2);
        QVERIFY(historyPaths.at(0).contains(QStringLiteral("startHistoryId=100")));
        QVERIFY(historyPaths.at(1).contains(QStringLiteral("startHistoryId=200")));
    }

    void purelyMailPullsSentAndAppendsCopies()
    {
        MockImapServer server;
        QVERIFY(server.isListening());
        server.setHasSent(true);
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        PurelyMailImapClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("sent-test");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("me@example.test");

        MailSyncBatch batch;
        std::atomic_bool finished = false;
        std::thread worker([&]() {
            batch = client.sync(account, QStringLiteral("pw"), {});
            finished.store(true);
        });
        QVERIFY(waitForWorker(finished, worker));
        QVERIFY2(batch.succeeded, qPrintable(batch.error));
        QCOMPARE(batch.messages.size(), 4); // 3 inbox + 1 sent
        const QVariantMap sent = batch.messages.last();
        QCOMPARE(sent.value(QStringLiteral("remoteId")).toString(), QStringLiteral("S5"));
        QCOMPARE(sent.value(QStringLiteral("messageFolder")).toString(), QStringLiteral("sent"));
        QCOMPARE(sent.value(QStringLiteral("address")).toString(), QStringLiteral("rita@example.test"));
        QVERIFY(!sent.value(QStringLiteral("unread")).toBool());
        QCOMPARE(batch.state.folders.value(QStringLiteral("sent")).cursor, QStringLiteral("5"));
        QCOMPARE(batch.state.folders.value(QStringLiteral("sent")).validity, QStringLiteral("777"));

        QString appendError = QStringLiteral("unset");
        std::atomic_bool appended = false;
        std::thread appender([&]() {
            appendError = client.appendMessage(account, QStringLiteral("pw"), QStringLiteral("Sent"),
                                               QByteArrayLiteral("Subject: hi\r\n\r\nbody"));
            appended.store(true);
        });
        QVERIFY(waitForWorker(appended, appender));
        QVERIFY2(appendError.isEmpty(), qPrintable(appendError));
        QCOMPARE(server.appended(), QByteArrayLiteral("Subject: hi\r\n\r\nbody"));

        // Local-only copy is dropped once the server copy is pulled.
        QTemporaryDir directory;
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(store.addLocalMessage(QVariantMap{
            {QStringLiteral("messageId"), QStringLiteral("sent:x")}, {QStringLiteral("accountId"), account.id},
            {QStringLiteral("remoteId"), QString{}}, {QStringLiteral("receivedAt"), QStringLiteral("-")},
            {QStringLiteral("sender"), QStringLiteral("R")}, {QStringLiteral("address"), QStringLiteral("r@x.test")},
            {QStringLiteral("initials"), QStringLiteral("R")}, {QStringLiteral("subject"), QStringLiteral("Sent fixture")},
            {QStringLiteral("preview"), QStringLiteral("-")}, {QStringLiteral("body"), QStringLiteral("-")},
            {QStringLiteral("fullBody"), QStringLiteral("-")}, {QStringLiteral("time"), QStringLiteral("-")},
            {QStringLiteral("avatarColor"), QStringLiteral("#fff")}, {QStringLiteral("messageFolder"), QStringLiteral("sent")}}));
        QCOMPARE(store.dropLocalSentCopies(account.id, {QStringLiteral("Sent fixture")}), 1);
        QCOMPARE(store.dropLocalSentCopies(account.id, {QStringLiteral("Sent fixture")}), 0);
    }

    void purelyMailPullsArchiveTrashJunkWithSpecialUseNames()
    {
        MockImapServer server;
        QVERIFY(server.isListening());
        server.setListReply(
            "* LIST (\\HasNoChildren) \"/\" \"INBOX\"\r\n"
            "* LIST (\\HasNoChildren \\Archive) \"/\" \"Old Stuff\"\r\n"
            "* LIST (\\HasNoChildren \\Trash) \"/\" \"Deleted Items\"\r\n"
            "* LIST (\\HasNoChildren \\Junk) \"/\" \"Spam Box\"\r\n");
        server.addFolder(QStringLiteral("Old Stuff"), 11, {10});
        server.addFolder(QStringLiteral("Deleted Items"), 12, {20, 21});
        server.addFolder(QStringLiteral("Spam Box"), 13, {30});
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        PurelyMailImapClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("folders-test");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("folders@example.test");

        MailSyncBatch batch;
        std::atomic_bool finished = false;
        std::thread worker([&]() {
            batch = client.sync(account, QStringLiteral("pw"), {});
            finished.store(true);
        });
        QVERIFY(waitForWorker(finished, worker));
        QVERIFY2(batch.succeeded, qPrintable(batch.error));
        QMap<QString, QString> folderById;
        QMap<QString, bool> unreadById;
        for (const QVariantMap &m : std::as_const(batch.messages)) {
            folderById.insert(m.value(QStringLiteral("remoteId")).toString(),
                              m.value(QStringLiteral("messageFolder")).toString());
            unreadById.insert(m.value(QStringLiteral("remoteId")).toString(), m.value(QStringLiteral("unread")).toBool());
        }
        QCOMPARE(folderById.value(QStringLiteral("A10")), QStringLiteral("archive"));
        QCOMPARE(folderById.value(QStringLiteral("T20")), QStringLiteral("trash"));
        QCOMPARE(folderById.value(QStringLiteral("T21")), QStringLiteral("trash"));
        QCOMPARE(folderById.value(QStringLiteral("J30")), QStringLiteral("junk"));
        QVERIFY(!unreadById.value(QStringLiteral("T20")));
        QVERIFY(!unreadById.value(QStringLiteral("J30")));
        QCOMPARE(batch.state.folders.value(QStringLiteral("trash")).validity, QStringLiteral("12"));
        QCOMPARE(batch.state.folders.value(QStringLiteral("trash")).cursor, QStringLiteral("21"));
        QCOMPARE(batch.state.folders.value(QStringLiteral("junk")).validity, QStringLiteral("13"));
        QVERIFY(batch.folderServerIds.value(QStringLiteral("T")).contains(QStringLiteral("T20")));
    }

    void purelyMailUidValidityChangeResetsFolderAndStorePrunes()
    {
        MockImapServer server;
        QVERIFY(server.isListening());
        server.setHasSent(true);
        server.setSentValidity(900);
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        PurelyMailImapClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("validity-test");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("validity@example.test");

        MailSyncState previous;
        previous.folders.insert(QStringLiteral("sent"), FolderCursor{QStringLiteral("5"), QStringLiteral("777")});
        MailSyncBatch batch;
        std::atomic_bool finished = false;
        std::thread worker([&]() {
            batch = client.sync(account, QStringLiteral("pw"), previous);
            finished.store(true);
        });
        QVERIFY(waitForWorker(finished, worker));
        QVERIFY2(batch.succeeded, qPrintable(batch.error));
        QVERIFY(batch.state.resetFolders.contains(QStringLiteral("sent")));
        QCOMPARE(batch.state.folders.value(QStringLiteral("sent")).validity, QStringLiteral("900"));
        bool sawSent = false;
        for (const QVariantMap &m : std::as_const(batch.messages)) {
            sawSent = sawSent || m.value(QStringLiteral("remoteId")).toString() == QLatin1String("S5");
        }
        QVERIFY(sawSent);

        // Applying the batch drops the stale cached Sent rows before inserting the new ones.
        QTemporaryDir directory;
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVariantMap stale = batch.messages.last();
        stale.insert(QStringLiteral("remoteId"), QStringLiteral("S99"));
        stale.insert(QStringLiteral("messageId"), QStringLiteral("purelymail:validity-test:S99"));
        MailSyncState seed;
        seed.folders.insert(QStringLiteral("sent"), FolderCursor{QStringLiteral("99"), QStringLiteral("777")});
        QVERIFY2(store.applySyncBatch(account.id, {stale}, seed, &error), qPrintable(error));
        QVERIFY2(store.applySyncBatch(account.id, batch.messages, batch.state, &error), qPrintable(error));
        QList<QVariantMap> loaded;
        QVERIFY(store.loadMessages(&loaded, &error));
        for (const QVariantMap &m : std::as_const(loaded)) {
            QVERIFY(m.value(QStringLiteral("remoteId")).toString() != QLatin1String("S99"));
        }
        MailSyncState reloaded;
        QVERIFY(store.loadSyncState(account.id, &reloaded, &error));
        QCOMPARE(reloaded.folders.value(QStringLiteral("sent")).validity, QStringLiteral("900"));
    }

    void purelyMailSyncUsesTlsEndpointAndIncrementalUids()
    {
        MockImapServer server;
        QVERIFY(server.isListening());
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        PurelyMailImapClient client(endpoints);
        MailAccount account;
        account.id = QStringLiteral("purelymail-sync-test");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("owner@example.test");

        MailSyncBatch initialBatch;
        std::atomic_bool initialFinished = false;
        std::thread initialWorker([&]() {
            initialBatch = client.sync(account, QStringLiteral("fixture-app-password"), {});
            initialFinished.store(true);
        });
        QVERIFY(waitForWorker(initialFinished, initialWorker));
        QVERIFY2(initialBatch.succeeded, qPrintable(initialBatch.error));
        QCOMPARE(initialBatch.messages.size(), 3);
        QCOMPARE(initialBatch.messages.first().value(QStringLiteral("subject")).toString(),
                 QStringLiteral("IMAP fixture 100"));
        QCOMPARE(initialBatch.messages.first().value(QStringLiteral("preview")).toString(),
                 QStringLiteral("Fixture body preview 100"));
        QCOMPARE(initialBatch.state.cursor, QStringLiteral("105"));
        QCOMPARE(initialBatch.state.uidValidity, QStringLiteral("321"));

        server.setUidNext(108);
        MailSyncBatch nextBatch;
        std::atomic_bool nextFinished = false;
        std::thread nextWorker([&]() {
            nextBatch = client.sync(account, QStringLiteral("fixture-app-password"),
                                    initialBatch.state);
            nextFinished.store(true);
        });
        QVERIFY(waitForWorker(nextFinished, nextWorker));
        QVERIFY2(nextBatch.succeeded, qPrintable(nextBatch.error));
        QCOMPARE(nextBatch.messages.size(), 1);
        QCOMPARE(nextBatch.messages.first().value(QStringLiteral("remoteId")).toString(),
                 QStringLiteral("106"));
        QCOMPARE(nextBatch.state.cursor, QStringLiteral("107"));
        QVERIFY(server.commands().join(QByteArrayLiteral("\n")).contains("UID FETCH 106:155"));

        PurelyMailSyncEndpoints insecure;
        insecure.imapUrl = QUrl(QStringLiteral("imap://imap.purelymail.com:143/INBOX"));
        const MailSyncBatch insecureBatch =
            PurelyMailImapClient(insecure).sync(account, QStringLiteral("fixture-password"), {});
        QVERIFY(!insecureBatch.succeeded);
        QVERIFY(insecureBatch.error.contains(QStringLiteral("TLS")));
    }

    void mimeParserExtractsTextAndPurelyMailFetchesFullBody()
    {
        const QByteArray html =
            "Content-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\n"
            + QByteArray("<style>x{}</style><p>Hi &amp; bye</p><script>evil()</script><p>two</p>").toBase64();
        QCOMPARE(MimeParser::plainTextBody(html), QStringLiteral("Hi & bye\ntwo"));
        QCOMPARE(MimeParser::decodeQuotedPrintable("a=3Db=\r\nc"), QByteArray("a=bc"));

        MockImapServer server;
        QVERIFY(server.isListening());
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        MailAccount account;
        account.id = QStringLiteral("acct");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("me@example.test");
        MailFullBodyResult result;
        std::atomic_bool finished = false;
        std::thread worker([&]() {
            result = PurelyMailImapClient(endpoints).fetchPlainTextBody(
                account, QStringLiteral("pw"), QStringLiteral("104"));
            finished.store(true);
        });
        QVERIFY(waitForWorker(finished, worker));
        QVERIFY2(result.succeeded, qPrintable(result.error));
        QCOMPARE(result.plainText, QStringLiteral("Café plain"));
    }

    void htmlSanitizerKeepsOnlySafeInlineStyle()
    {
        const auto r = HtmlSanitizer::sanitize(QStringLiteral(
            "<td style=\"background:#ff0000;color:RED;position:fixed;background-image:url(http://x/y)\" bgcolor=\"#00ff00\">a</td>"
            "<span style=\"color:expression(alert(1));font-weight:bold;font-size:14px\">b</span>"
            "<font color=\"#123456\" onclick=\"x()\">c</font><p align=\"center\">d</p>"));
        QVERIFY(r.html.contains("color:red;"));
        QVERIFY(r.html.contains("background-color:#ff0000;"));
        QVERIFY(r.html.contains("font-weight:bold;"));
        QVERIFY(r.html.contains("font-size:14px;"));
        QVERIFY(r.html.contains("color:#123456;"));
        QVERIFY(r.html.contains("text-align:center;"));
        QVERIFY(!r.html.contains("position"));
        QVERIFY(!r.html.contains("url("));
        QVERIFY(!r.html.contains("expression"));
        QVERIFY(!r.html.contains("onclick"));
    }

    void htmlSanitizerStripsActiveContentAndKeepsStructure()
    {
        const auto r = HtmlSanitizer::sanitize(QStringLiteral(
            "<html><head><title>x</title><style>p{}</style></head><body onload=alert(1)>"
            "<script>alert(1)</script><p style=\"x\">Hi <b>there</b> &amp; <i>you</i></p>"
            "<img src=\"https://t.example/p.gif\"><a href=\"javascript:alert(1)\">bad</a>"
            "<a href=\" JaVa\tscript:alert(1)\">bad2</a>"
            "<a href=\"https://ok.example/x\" onclick=\"x()\">good</a>"
            "<iframe src=//evil></iframe><form><input></form>1 < 2<!-- c --><u>open"));
        QVERIFY(!r.html.contains(QStringLiteral("script"), Qt::CaseInsensitive));
        QVERIFY(!r.html.contains(QStringLiteral("alert")));
        QVERIFY(!r.html.contains(QStringLiteral("onclick")));
        QVERIFY(!r.html.contains(QStringLiteral("<img")));
        QVERIFY(!r.html.contains(QStringLiteral("style")));
        QVERIFY(!r.html.contains(QStringLiteral("iframe")));
        QVERIFY(r.html.contains(QStringLiteral("<b>there</b>")));
        QVERIFY(r.html.contains(QStringLiteral("&amp;")));
        QVERIFY(r.html.contains(QStringLiteral("<a href=\"https://ok.example/x\">good</a>")));
        QVERIFY(r.html.contains(QStringLiteral("1 &lt; 2")));
        QVERIFY(r.html.endsWith(QStringLiteral("<u>open</u>")));
        QCOMPARE(r.blockedImages, 1);
        QVERIFY(r.htmlWithImages.contains(QStringLiteral("<img src=\"https://t.example/p.gif\">")));
        QVERIFY(!r.html.contains(QStringLiteral("<img")));
        const auto http = HtmlSanitizer::sanitize(QStringLiteral("<img src=\"http://x.example/a.png\" onerror=x>"));
        QVERIFY(!http.htmlWithImages.contains(QStringLiteral("<img")));
        TrustedSenders trust;
        QVERIFY(trust.isTrusted(QStringLiteral("Bob <bob@mail.github.com>")));
        QVERIFY(!trust.isTrusted(QStringLiteral("a@notgithub.com")));
        QVERIFY(!trust.isTrusted(QStringLiteral("a@github.com.evil.test")));
        QCOMPARE(MimeParser::htmlPart("Content-Type: multipart/alternative; boundary=\"b\"\r\n\r\n"
                                      "--b\r\nContent-Type: text/plain\r\n\r\nplain\r\n"
                                      "--b\r\nContent-Type: text/html\r\n\r\n<b>h</b>\r\n--b--\r\n"),
                 QStringLiteral("<b>h</b>"));
    }

    void imapIdleWatcherReportsPushedMailAndRenews()
    {
        MockImapServer imap;
        QVERIFY(imap.isListening());
        ImapIdleWatcher watcher(imap.url(), QStringLiteral("user@example.test"),
                                QStringLiteral("p\"w"));
        QSignalSpy started(&watcher, &ImapIdleWatcher::idleStarted);
        QSignalSpy pushed(&watcher, &ImapIdleWatcher::mailPushed);
        watcher.setRenewIntervalMs(150);
        watcher.start();
        QTRY_VERIFY_WITH_TIMEOUT(started.count() >= 1, 5000);
        imap.pushExists(3); // not newer than the 3 reported at EXAMINE
        QTest::qWait(50);
        QCOMPARE(pushed.count(), 0);
        imap.pushExists(4);
        QTRY_COMPARE_WITH_TIMEOUT(pushed.count(), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(started.count() >= 2, 3000); // renewed via DONE
        bool sawQuotedLogin = false;
        for (const QByteArray &command : imap.commands()) {
            sawQuotedLogin = sawQuotedLogin || command.contains("LOGIN \"user@example.test\" \"p\\\"w\"");
        }
        QVERIFY(sawQuotedLogin);
        watcher.stop();
    }

    void actionQueueCoalescesAndPurelyMailAppliesActions()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        QVERIFY(store.enqueueAction(QStringLiteral("a"), QStringLiteral("104"), QStringLiteral("star"), true));
        QVERIFY(store.enqueueAction(QStringLiteral("a"), QStringLiteral("104"), QStringLiteral("star"), false));
        QVERIFY(store.enqueueAction(QStringLiteral("a"), QStringLiteral("104"), QStringLiteral("read"), true));
        QVERIFY(store.enqueueAction(QStringLiteral("a"), QStringLiteral("106"), QStringLiteral("trash"), true));
        const QList<QVariantMap> rows = store.loadActions(QStringLiteral("a"));
        QCOMPARE(rows.size(), 3); // the two star toggles collapsed into the latest
        QCOMPARE(store.accountsWithActions(), QStringList{QStringLiteral("a")});

        MockImapServer server;
        QVERIFY(server.isListening());
        PurelyMailSyncEndpoints endpoints;
        endpoints.imapUrl = server.url();
        MailAccount account;
        account.id = QStringLiteral("a");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("me@example.test");
        QList<MailActionItem> items;
        for (const QVariantMap &row : rows) {
            items.append({row.value("seq").toLongLong(), row.value("remoteId").toString(),
                          row.value("kind").toString(), row.value("value").toBool()});
        }
        MailActionResult result;
        std::atomic_bool finished = false;
        std::thread worker([&]() {
            result = PurelyMailImapClient(endpoints).applyActions(account, QStringLiteral("pw"), items);
            finished.store(true);
        });
        QVERIFY(waitForWorker(finished, worker));
        QCOMPARE(result.done.size(), 3);
        QVERIFY(result.failed.isEmpty());
        const QString sent = QString::fromLatin1(server.commands().join('\n'));
        QVERIFY(sent.contains(QStringLiteral("SELECT INBOX")));
        QVERIFY(sent.contains(QStringLiteral("UID STORE 104 -FLAGS.SILENT (\\Flagged)")));
        QVERIFY(sent.contains(QStringLiteral("UID STORE 104 +FLAGS.SILENT (\\Seen)")));
        QVERIFY(sent.contains(QStringLiteral("UID MOVE 106 \"Trash\"")));
        for (const qint64 seq : result.done) {
            store.removeAction(seq);
        }
        QVERIFY(store.accountsWithActions().isEmpty());
    }

    void inspectFlagsDeceptiveMessage()
    {
        const QByteArray raw =
            "From: Bank <alerts@bank.example>\r\nReply-To: crook@evil.test\r\n"
            "Authentication-Results: mx; spf=fail; dkim=pass; dmarc=fail\r\n"
            "List-Unsubscribe: <mailto:u@x.test>, <https://x.test/u>\r\n"
            "Content-Type: multipart/mixed; boundary=\"m\"\r\n\r\n"
            "--m\r\nContent-Type: text/html\r\n\r\n"
            "<a href=\"https://evil.test/login\">https://bank.example/login</a>"
            "<img src=\"https://t.test/p.gif\" width=\"1\" height=\"1\">\r\n"
            "--m\r\nContent-Type: application/octet-stream; name=\"invoice.pdf.exe\"\r\n"
            "Content-Disposition: attachment; filename=\"invoice.pdf.exe\"\r\n"
            "Content-Transfer-Encoding: base64\r\n\r\nAAAA\r\n--m--\r\n";
        const QJsonObject o = QJsonDocument::fromJson(MimeParser::inspectJson(raw).toUtf8()).object();
        QCOMPARE(o.value("auth").toObject().value("spf").toString(), QStringLiteral("fail"));
        QVERIFY(o.value("replyToMismatch").toBool());
        QCOMPARE(o.value("unsubscribe").toString(), QStringLiteral("https://x.test/u"));
        QCOMPARE(o.value("trackers").toInt(), 1);
        QCOMPARE(o.value("attachments").toArray().size(), 1);
        QVERIFY(o.value("links").toArray().at(0).toObject().value("deceptive").toBool());
        QVERIFY(o.value("warnings").toArray().size() >= 5);
        QVERIFY(QJsonDocument::fromJson(MimeParser::inspectJson("Subject: x\r\n\r\nhi").toUtf8())
                    .object().value("warnings").toArray().isEmpty());
    }

    void attachmentsRoundTripThroughBuilderAndParser()
    {
        OutgoingMessage m;
        m.fromAddress = "a@example.com";
        m.to = {"b@example.com"};
        m.subject = "files";
        m.plainText = "see attached";
        QByteArray payload;
        for (int i = 0; i < 5000; ++i) {
            payload.append(char(i % 251));
        }
        m.attachments.append({"report.bin", "application/octet-stream", payload});
        QString error;
        const QByteArray raw = MimeBuilder::build(m, &error);
        QVERIFY2(!raw.isEmpty(), qPrintable(error));
        QVERIFY(raw.contains("multipart/mixed"));
        const QJsonObject insights = QJsonDocument::fromJson(MimeParser::inspectJson(raw).toUtf8()).object();
        const QJsonArray atts = insights.value("attachments").toArray();
        QCOMPARE(atts.size(), 1);
        QCOMPARE(atts.at(0).toObject().value("name").toString(), QString("report.bin"));
        QByteArray out;
        QVERIFY(MimeParser::attachmentData(raw, atts.at(0).toObject().value("id").toString(), &out));
        QCOMPARE(out, payload);
        QVERIFY(!MimeParser::attachmentData(raw, "nope", &out));
    }

    void mimeBuilderEncodesAndRejectsInjection()
    {
        OutgoingMessage m;
        m.fromAddress = QStringLiteral("me@example.test");
        m.fromName = QStringLiteral("Zoë");
        m.to = {QStringLiteral("Ann <ann@example.test>")};
        m.bcc = {QStringLiteral("secret@example.test")};
        m.subject = QStringLiteral("Héllo");
        m.plainText = QStringLiteral(".dot line\nsecond");
        QString error;
        const QByteArray raw = MimeBuilder::build(m, &error);
        QVERIFY2(!raw.isEmpty(), qPrintable(error));
        QVERIFY(raw.contains("Subject: =?UTF-8?B?"));
        QVERIFY(!raw.contains("secret@example.test"));
        QVERIFY(raw.contains("To: \"Ann\" <ann@example.test>"));
        QCOMPARE(MimeBuilder::envelopeRecipients(m),
                 (QStringList{QStringLiteral("ann@example.test"), QStringLiteral("secret@example.test")}));

        OutgoingMessage bad = m;
        bad.subject = QStringLiteral("x\r\nBcc: evil@example.test");
        QVERIFY(MimeBuilder::build(bad, &error).isEmpty());
        bad = m;
        bad.to = {QStringLiteral("a@example.test\r\nRCPT TO:<x@example.test>")};
        QVERIFY(MimeBuilder::build(bad, &error).isEmpty());
        QCOMPARE(SmtpClient::dotStuff("a\r\n.b\r\n"), QByteArray("a\r\n..b\r\n.\r\n"));
    }

    void smtpClientSendsPipelinedAndClassifiesOutcomes()
    {
        OutgoingMessage m;
        m.fromAddress = QStringLiteral("me@example.test");
        m.to = {QStringLiteral("ann@example.test"), QStringLiteral("bob@example.test")};
        m.subject = QStringLiteral("Hi");
        m.plainText = QStringLiteral(".leading dot");
        QString error;
        const QByteArray raw = MimeBuilder::build(m, &error);
        QVERIFY(!raw.isEmpty());

        auto run = [&](MockSmtpServer &server) {
            SmtpEndpoint endpoint;
            endpoint.url = server.url();
            SmtpResult result;
            std::atomic_bool finished = false;
            std::thread worker([&]() {
                result = SmtpClient(endpoint, 10'000).send(
                    QStringLiteral("me@example.test"), QStringLiteral("pw"),
                    QStringLiteral("me@example.test"), MimeBuilder::envelopeRecipients(m), raw);
                finished.store(true);
            });
            const bool ok = waitForWorker(finished, worker);
            Q_ASSERT(ok);
            return result;
        };

        MockSmtpServer accept;
        QVERIFY(accept.isListening());
        const SmtpResult sent = run(accept);
        QVERIFY2(sent.outcome == SmtpResult::Outcome::Sent, qPrintable(sent.error));
        QVERIFY(accept.data().contains("\r\n..leading dot"));
        QVERIFY(accept.commands().contains("RCPT TO:<bob@example.test>"));

        MockSmtpServer reject(MockSmtpServer::Mode::RejectRecipient);
        QCOMPARE(run(reject).outcome, SmtpResult::Outcome::Rejected);

        MockSmtpServer drop(MockSmtpServer::Mode::DropAfterData);
        QCOMPARE(run(drop).outcome, SmtpResult::Outcome::Uncertain);
    }

    void syncReconciliationIntervalStaysWithinBound()
    {
        SyncManager manager(nullptr, nullptr);
        QCOMPARE(manager.reconciliationIntervalMs(), 60'000);
        QVERIFY(manager.reconciliationIntervalMs() <= 120'000);
    }

    void syncManagerPersistsProviderResultsAndReusesAccessToken()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.simulateMessageDuringInitialEnumeration();
        const QString cachedBody = QStringLiteral("Full Gmail body cached locally.");
        server.setFullMessageResponse(QJsonDocument(QJsonObject{
            {QStringLiteral("payload"), QJsonObject{
                 {QStringLiteral("mimeType"), QStringLiteral("text/plain")},
                 {QStringLiteral("body"), QJsonObject{
                      {QStringLiteral("data"),
                       QString::fromLatin1(cachedBody.toUtf8().toBase64(
                           QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals))}}}
             }}
        }).toJson(QJsonDocument::Compact));
        GmailSyncEndpoints gmailEndpoints;
        gmailEndpoints.tokenUrl = server.url(QStringLiteral("/token"));
        gmailEndpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error),
                 qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("sync-manager-gmail");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        account.oauthCredentialClientId = account.oauthClientId;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(vault.store(account.id,
                            CredentialVault::gmailRefreshTokenKind(account.oauthClientId),
                            QStringLiteral("fixture-refresh-token"), &error));

        MailModel model(&store);
        QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));
        SyncManager manager(&store, &vault, gmailEndpoints);
        connect(&manager, &SyncManager::messagesUpdated, &model, &MailModel::reload);
        connect(&model, &MailModel::fullBodyRequested,
                &manager, &SyncManager::fetchFullBody);
        connect(&manager, &SyncManager::fullBodyFetched,
                &model, &MailModel::completeFullBodyFetch);

        QSignalSpy newMail(&manager, &SyncManager::newMailArrived);
        manager.syncNow();
        QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 10'000);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(newMail.count(), 0); // first sync of an account is history, never a notification
        QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                 QStringLiteral("Fixture subject m1"));

        model.openMessage(QStringLiteral("gmail:sync-manager-gmail:m1"));
        QTRY_VERIFY_WITH_TIMEOUT(
            model.selectedMessage().value(QStringLiteral("fullBodyLoaded")).toBool(), 10'000);
        QCOMPARE(model.selectedMessage().value(QStringLiteral("fullBody")).toString(), cachedBody);

        manager.syncNow();
        QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 10'000);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(newMail.count(), 1); // exactly one notification for the one unseen unread message
        QCOMPARE(newMail.at(0).at(2).toInt(), 1);
        QVERIFY(newMail.at(0).at(0).toString().contains(QStringLiteral("Fixture subject m2")));
        QCOMPARE(model.selectedMessage().value(QStringLiteral("fullBody")).toString(), cachedBody);
        QVERIFY(model.selectedMessage().value(QStringLiteral("fullBodyLoaded")).toBool());
        QList<QVariantMap> storedMessages;
        QVERIFY2(store.loadMessages(&storedMessages, &error), qPrintable(error));
        const auto cachedMessage = std::find_if(
            storedMessages.cbegin(), storedMessages.cend(), [](const QVariantMap &message) {
                return message.value(QStringLiteral("remoteId")).toString()
                    == QStringLiteral("m1");
            });
        QVERIFY(cachedMessage != storedMessages.cend());
        QCOMPARE(cachedMessage->value(QStringLiteral("fullBody")).toString(), cachedBody);
        QVERIFY(cachedMessage->value(QStringLiteral("fullBodyLoaded")).toBool());
        const QList<MockGmailServer::Request> requests = server.requests();
        QCOMPARE(std::count_if(requests.cbegin(), requests.cend(), [](const auto &request) {
            return request.path.startsWith("/token");
        }), 1);
    }

    void removingAccountCancelsBlockedSyncBeforeMoreRequestsOrResults()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.blockInitialList();
        GmailSyncEndpoints gmailEndpoints;
        gmailEndpoints.tokenUrl = server.url(QStringLiteral("/token"));
        gmailEndpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error),
                 qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("cancelled-sync-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        account.oauthCredentialClientId = account.oauthClientId;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(vault.store(account.id,
                            CredentialVault::gmailRefreshTokenKind(account.oauthClientId),
                            QStringLiteral("fixture-refresh-token"), &error));

        AccountManager accountManager(&store, &vault);
        SyncManager syncManager(&store, &vault, gmailEndpoints);
        accountManager.setSyncManager(&syncManager);
        syncManager.syncNow();
        QTRY_VERIFY_WITH_TIMEOUT(server.initialListBlocked(), 5'000);
        const QList<MockGmailServer::Request> requestsAtCancellation = server.requests();
        QVERIFY(requestsAtCancellation.size() >= 3);
        QCOMPARE(std::count_if(requestsAtCancellation.cbegin(), requestsAtCancellation.cend(),
                               [](const auto &request) {
            return request.path.startsWith("/gmail/v1/users/me/messages?");
        }), 1);
        QVERIFY(std::none_of(requestsAtCancellation.cbegin(), requestsAtCancellation.cend(),
                             [](const auto &request) {
            return request.path.startsWith("/gmail/v1/users/me/messages/");
        }));

        QVERIFY2(accountManager.removeAccount(account.id), qPrintable(accountManager.lastError()));
        QTRY_VERIFY_WITH_TIMEOUT(!syncManager.busy(), 5'000);

        QList<QVariantMap> messages;
        QVERIFY2(store.loadMessages(&messages, &error), qPrintable(error));
        QVERIFY(messages.isEmpty());
        const QList<MockGmailServer::Request> requestsAfterCancellation = server.requests();
        QStringList pathsAfterCancellation;
        for (const MockGmailServer::Request &request : requestsAfterCancellation) {
            pathsAfterCancellation.append(
                QStringLiteral("line=%1 path=%2")
                    .arg(QString::fromUtf8(request.firstLine),
                         request.path.isEmpty() ? QStringLiteral("<empty>")
                                                : QString::fromUtf8(request.path)));
        }
        QVERIFY2(requestsAfterCancellation.size() == requestsAtCancellation.size(),
                 qPrintable(QStringLiteral("Before: %1; after: %2; paths: %3")
                                .arg(requestsAtCancellation.size())
                                .arg(requestsAfterCancellation.size())
                                .arg(pathsAfterCancellation.join(u'\n'))));
    }

    void removingAccountCancelsBlockedFullBodyFetch()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MockGmailServer server;
        QVERIFY(server.isListening());
        server.blockFullMessage();
        GmailSyncEndpoints gmailEndpoints;
        gmailEndpoints.tokenUrl = server.url(QStringLiteral("/token"));
        gmailEndpoints.apiBaseUrl = server.url(QStringLiteral("/gmail/v1"));
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error),
                 qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("cancelled-body-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        account.oauthCredentialClientId = account.oauthClientId;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(vault.store(account.id,
                            CredentialVault::gmailRefreshTokenKind(account.oauthClientId),
                            QStringLiteral("fixture-refresh-token"), &error));
        const QVariantMap message{
            {QStringLiteral("messageId"), QStringLiteral("gmail:cancelled-body-account:m1")},
            {QStringLiteral("accountId"), account.id},
            {QStringLiteral("remoteId"), QStringLiteral("m1")},
            {QStringLiteral("sender"), QStringLiteral("Sender")},
            {QStringLiteral("address"), QStringLiteral("sender@example.test")},
            {QStringLiteral("initials"), QStringLiteral("S")},
            {QStringLiteral("subject"), QStringLiteral("Fixture")},
            {QStringLiteral("preview"), QStringLiteral("Preview")},
            {QStringLiteral("body"), QStringLiteral("Preview")},
            {QStringLiteral("time"), QStringLiteral("8:53 AM")},
            {QStringLiteral("messageFolder"), QStringLiteral("inbox")},
            {QStringLiteral("avatarColor"), QStringLiteral("#8b79e8")},
            {QStringLiteral("unread"), false},
            {QStringLiteral("starred"), false}
        };
        QVERIFY2(store.applySyncBatch(account.id, {message}, {}, &error), qPrintable(error));

        MailModel model(&store);
        AccountManager accountManager(&store, &vault);
        SyncManager syncManager(&store, &vault, gmailEndpoints);
        accountManager.setSyncManager(&syncManager);
        connect(&accountManager, &AccountManager::accountsChanged,
                &model, &MailModel::reload);
        connect(&model, &MailModel::fullBodyRequested,
                &syncManager, &SyncManager::fetchFullBody);
        QSignalSpy bodyFetched(&syncManager, &SyncManager::fullBodyFetched);

        model.openMessage(QStringLiteral("gmail:cancelled-body-account:m1"));
        QTRY_VERIFY_WITH_TIMEOUT(server.fullMessageBlocked(), 5'000);
        QVERIFY(model.selectedMessage().value(QStringLiteral("bodyLoading")).toBool());
        const int requestCountAtCancellation = server.requests().size();
        QVERIFY(requestCountAtCancellation >= 2);

        QVERIFY2(accountManager.removeAccount(account.id), qPrintable(accountManager.lastError()));
        QTest::qWait(300);
        QCOMPARE(bodyFetched.size(), 0);
        QCOMPARE(server.requests().size(), requestCountAtCancellation);
        QVERIFY(!model.selectedMessage().value(QStringLiteral("fullBodyLoaded")).toBool());
        QVERIFY(!model.selectedMessage().value(QStringLiteral("bodyLoading")).toBool());
        QList<QVariantMap> cachedMessages;
        QVERIFY2(store.loadMessages(&cachedMessages, &error), qPrintable(error));
        QCOMPARE(cachedMessages.size(), 1);
        QVERIFY(!cachedMessages.first().value(QStringLiteral("fullBodyLoaded")).toBool());
    }

    void purelyMailPasswordIsStoredAndRemovedThroughVault()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error),
                 qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString accountId = manager.addAccount(
            QStringLiteral("purelymail"), QStringLiteral("owner@example.test"), QString{});
        QVERIFY2(!accountId.isEmpty(), qPrintable(manager.lastError()));

        QVERIFY(manager.savePurelyMailPassword(accountId, QStringLiteral("fixture-app-password")));
        const QString key = accountId + u'/' + CredentialVault::purelyMailPasswordKind();
        QCOMPARE(vault.credentials.value(key), QStringLiteral("fixture-app-password"));

        QVERIFY(manager.removeAccount(accountId));
        QVERIFY(!vault.credentials.contains(key));
    }

    void undoSendCancelsInsideDelayWindowAndSendsAfter()
    {
        QSettings().setValue(QStringLiteral("send/undoSeconds"), 1);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString accountId = manager.addAccount(QStringLiteral("purelymail"),
                                                     QStringLiteral("owner@example.test"), QString{});
        QVERIFY(manager.savePurelyMailPassword(accountId, QStringLiteral("pw")));
        MockSmtpServer smtp;
        PurelyMailSyncEndpoints endpoints;
        endpoints.smtpUrl = smtp.url();
        SyncManager sync(&store, &vault, {}, endpoints);
        QSignalSpy states(&sync, &SyncManager::sendStateChanged);
        auto draft = [&](const QString &subject) {
            return QVariantMap{{"accountId", accountId}, {"from", "owner@example.test"},
                               {"to", "friend@example.test"}, {"subject", subject}, {"body", "hello"}};
        };
        const QString first = sync.sendMessage(draft("cancel me"), &error);
        QVERIFY2(!first.isEmpty(), qPrintable(error));
        QVERIFY(sync.cancelSend(first));
        QVERIFY(!sync.cancelSend(first));
        QTest::qWait(1500);
        QVERIFY(smtp.commands().isEmpty());

        const QString second = sync.sendMessage(draft("send me"), &error);
        QVERIFY(!second.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!smtp.commands().isEmpty(), 5'000);
        QSettings().remove(QStringLiteral("send/undoSeconds"));
    }

    void sendLaterWaitsForScheduledTimeAndIncludesCcBcc()
    {
        QSettings().setValue(QStringLiteral("send/undoSeconds"), 0);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString accountId = manager.addAccount(QStringLiteral("purelymail"),
                                                     QStringLiteral("owner@example.test"), QString{});
        QVERIFY(manager.savePurelyMailPassword(accountId, QStringLiteral("pw")));
        MockSmtpServer smtp;
        PurelyMailSyncEndpoints endpoints;
        endpoints.smtpUrl = smtp.url();
        SyncManager sync(&store, &vault, {}, endpoints);
        const qint64 when = QDateTime::currentMSecsSinceEpoch() + 2500;
        const QString id = sync.sendMessage(
            QVariantMap{{"accountId", accountId}, {"from", "owner@example.test"},
                        {"to", "friend@example.test"}, {"cc", QStringList{"copy@example.test"}},
                        {"bcc", QStringList{"hidden@example.test"}}, {"subject", "later"},
                        {"body", "hi"}, {"sendAt", when}},
            &error);
        QVERIFY2(!id.isEmpty(), qPrintable(error));
        QCOMPARE(store.outboxSendAt(id), when);
        QTest::qWait(1200);
        QVERIFY(smtp.commands().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!smtp.commands().isEmpty(), 6'000);
        QTRY_VERIFY_WITH_TIMEOUT(smtp.commands().join('\n').contains("hidden@example.test"), 3'000);
        QVERIFY(smtp.commands().join('\n').contains("copy@example.test"));
        QSettings().remove(QStringLiteral("send/undoSeconds"));
    }

    void contactSuggestionsRankByFrequencyAndEscapeWildcards()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        MailAccount account;
        account.id = QStringLiteral("contacts-account");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("owner@example.test");
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QList<QVariantMap> batch;
        auto add = [&](int n, const QString &name, const QString &address) {
            batch.append(QVariantMap{
                {"messageId", QString("m%1").arg(n)}, {"accountId", account.id}, {"remoteId", QString::number(n)},
                {"sender", name}, {"address", address}, {"initials", "X"}, {"subject", "s"}, {"preview", "p"},
                {"body", "p"}, {"time", "1"}, {"messageFolder", "inbox"}, {"avatarColor", "#fff"},
                {"unread", false}, {"starred", false}});
        };
        add(1, "Alice", "alice@example.test");
        add(2, "Alice B", "alice@example.test");
        add(3, "Alina", "alina@example.test");
        QVERIFY2(store.applySyncBatch(account.id, batch, {}, &error), qPrintable(error));
        const QVariantList hits = store.suggestContacts(QStringLiteral("ali"));
        QCOMPARE(hits.size(), 2);
        QCOMPARE(hits.first().toMap().value("address").toString(), QString("alice@example.test"));
        QVERIFY(store.suggestContacts(QStringLiteral("%")).isEmpty());
    }

    void accountSchemaDoesNotStoreCredentials()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));

        const QString connectionName = QStringLiteral("schema-inspection");
        QSqlDatabase inspection = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        inspection.setDatabaseName(databasePath);
        QVERIFY(inspection.open());
        QSqlQuery query(inspection);
        const QStringList credentialFreeTables{
            QStringLiteral("accounts"),
            QStringLiteral("account_identities"),
            QStringLiteral("account_sync_state")
        };
        for (const QString &table : credentialFreeTables) {
            QVERIFY(query.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table)));
            QStringList columns;
            while (query.next()) {
                columns.append(query.value(1).toString().toLower());
            }
            QVERIFY(!columns.isEmpty());
            for (const QString &column : columns) {
                QVERIFY(!column.contains(QStringLiteral("password")));
                QVERIFY(!column.contains(QStringLiteral("token")));
                QVERIFY(!column.contains(QStringLiteral("secret")));
            }
        }

        inspection.close();
        inspection = {};
        QSqlDatabase::removeDatabase(connectionName);
    }

    void accountMetadataAndSenderIdentitiesSurviveRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        MailAccount account;
        account.id = QStringLiteral("purelymail-test-account");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("owner@example.test");
        account.displayName = QStringLiteral("Test account");
        account.fromIdentities = {
            QStringLiteral("owner@example.test"),
            QStringLiteral("support@example.test"),
            QStringLiteral("ashton@example.test")
        };
        account.defaultFrom = QStringLiteral("support@example.test");

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().provider, MailProvider::PurelyMail);
            QCOMPARE(accounts.first().email, account.email);
            QCOMPARE(accounts.first().fromIdentities, account.fromIdentities);
            QCOMPARE(accounts.first().defaultFrom, account.defaultFrom);

            QVERIFY2(store.removeAccount(account.id, &error), qPrintable(error));
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QVERIFY(accounts.isEmpty());
            QVERIFY(!store.removeAccount(account.id, &error));
        }
    }

    void gmailOAuthClientIdSurvivesRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        const QString clientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        {
            MailStore store;
            FakeCredentialVault vault;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            AccountManager manager(&store, &vault);
            QVERIFY(manager.initializationError().isEmpty());
            const QString accountId = manager.addAccount(
                QStringLiteral("gmail"), QStringLiteral("owner@example.test"),
                QString{}, clientId);
            QVERIFY2(!accountId.isEmpty(), qPrintable(manager.lastError()));
        }
        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().oauthClientId, clientId);
            QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
        }
    }

    void accountManagerMaintainsSenderAliasesAndDefault()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());

        const QString accountId = manager.addAccount(
            QStringLiteral("purelymail"), QStringLiteral("owner@example.test"), QStringLiteral("Test"));
        QVERIFY(!accountId.isEmpty());
        QVERIFY(manager.addSenderIdentity(accountId, QStringLiteral("support@example.test")));
        QVERIFY(!manager.addSenderIdentity(accountId, QStringLiteral("support@example.test")));
        QVERIFY(manager.setDefaultFrom(accountId, QStringLiteral("support@example.test")));
        QVERIFY(!manager.removeSenderIdentity(accountId, QStringLiteral("owner@example.test")));

        const QVariantMap account = manager.accounts().first().toMap();
        QCOMPARE(account.value(QStringLiteral("defaultFrom")).toString(),
                 QStringLiteral("support@example.test"));
        QCOMPARE(account.value(QStringLiteral("fromIdentities")).toStringList(),
                 QStringList({QStringLiteral("owner@example.test"),
                              QStringLiteral("support@example.test")}));
    }

    void failedKeyringCleanupPreservesAccountMetadata()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString accountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("owner@example.test"), QString{});
        QVERIFY2(!accountId.isEmpty(), qPrintable(manager.lastError()));

        vault.removeSucceeds = false;
        QVERIFY(!manager.removeAccount(accountId));
        QVERIFY(!manager.lastError().isEmpty());
        QCOMPARE(manager.accounts().size(), 1);
        QList<MailAccount> storedAccounts;
        QVERIFY2(store.loadAccounts(&storedAccounts, &error), qPrintable(error));
        QCOMPARE(storedAccounts.size(), 1);
        QCOMPARE(storedAccounts.first().id, accountId);
    }

    void keyringStatusLookupIsDeferredAndRunsOffTheGuiThread()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        {
            MailAccount account;
            account.id = QStringLiteral("gmail-keyring-status");
            account.provider = MailProvider::Gmail;
            account.email = QStringLiteral("owner@example.test");
            account.fromIdentities = {account.email};
            account.defaultFrom = account.email;
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        }

        vault.loadSucceeds = false;
        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());
        QCOMPARE(vault.loadCalls.load(), 0);

        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QVERIFY(vault.lastLoadThread.load() != QThread::currentThread());
        QCOMPARE(manager.accounts().first().toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("unavailable"));
        QVERIFY(manager.lastError().contains(vault.loadError));
    }

    void gmailAuthorizationStateIsReadFromCredentialVault()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));

        MailAccount account;
        account.id = QStringLiteral("gmail-test-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.fromIdentities = {account.email};
        account.defaultFrom = account.email;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(vault.store(account.id, CredentialVault::legacyGmailRefreshTokenKind(),
                            QStringLiteral("fixture-only-token"), nullptr));

        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().first().toMap().value(QStringLiteral("authorized")).toBool(), true);
    }

    void gmailAuthorizationRejectsConcurrentAccountWithoutChangingActiveFlow()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString firstAccountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("first@example.test"), QString{},
            QStringLiteral("desktop-client-id"));
        const QString secondAccountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("second@example.test"), QString{},
            QStringLiteral("desktop-client-id"));
        QVERIFY(!firstAccountId.isEmpty());
        QVERIFY(!secondAccountId.isEmpty());
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        DesktopUrlCapture capture;
        ScopedHttpsUrlHandler urlHandler(&capture);
        QVERIFY2(manager.authorizeGmail(firstAccountId, QStringLiteral("desktop-client-id")),
                 qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 1);
        QCOMPARE(capture.lastUrl.host(), QStringLiteral("accounts.google.com"));
        QVERIFY(manager.gmailAuthorizationInProgress());

        QVERIFY(!manager.authorizeGmail(secondAccountId, QStringLiteral("desktop-client-id")));
        QVERIFY(manager.lastError().contains(QStringLiteral("already active")));
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("authorizing"));
        QCOMPARE(manager.accounts().at(1).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        manager.cancelGmailAuthorization(firstAccountId);
        QVERIFY(!manager.gmailAuthorizationInProgress());
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        QVERIFY2(manager.authorizeGmail(firstAccountId, QStringLiteral("desktop-client-id")),
                 qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 2);
        QVERIFY(manager.gmailAuthorizationInProgress());
        manager.cancelGmailAuthorization(firstAccountId);
        QVERIFY(!manager.gmailAuthorizationInProgress());
    }

    void changingGmailClientIdIsCommittedOnlyAfterAuthorizationSucceeds()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString accountId = QStringLiteral("existing-gmail-account");
        const QString oldClientId = QStringLiteral("old-desktop-client");
        const QString newClientId = QStringLiteral("new-desktop-client");
        FakeCredentialVault vault;

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailAccount account;
            account.id = accountId;
            account.provider = MailProvider::Gmail;
            account.email = QStringLiteral("owner@example.test");
            account.oauthClientId = oldClientId;
            account.fromIdentities = {account.email};
            account.defaultFrom = account.email;
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
            QVERIFY(vault.store(accountId, CredentialVault::legacyGmailRefreshTokenKind(),
                                QStringLiteral("existing-refresh-token"), &error));

            AccountManager manager(&store, &vault);
            QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
            manager.refreshAuthorizationStatus();
            QTRY_COMPARE(statusFinished.size(), 1);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));

            DesktopUrlCapture capture;
            ScopedHttpsUrlHandler urlHandler(&capture);
            QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
            QTRY_COMPARE(capture.calls, 1);

            QList<MailAccount> pendingAccounts;
            QVERIFY2(store.loadAccounts(&pendingAccounts, &error), qPrintable(error));
            QCOMPARE(pendingAccounts.first().oauthClientId, oldClientId);
            QCOMPARE(pendingAccounts.first().oauthCredentialClientId, QString{});

            manager.cancelGmailAuthorization(accountId);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().oauthClientId, oldClientId);
            QCOMPARE(accounts.first().oauthCredentialClientId, QString{});

            AccountManager manager(&store, &vault);
            QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
            manager.refreshAuthorizationStatus();
            QTRY_COMPARE(statusFinished.size(), 1);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));
            QCOMPARE(vault.credentials.value(
                         accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()),
                     QStringLiteral("existing-refresh-token"));
            QVERIFY(!vault.credentials.contains(
                accountId + u'/' + CredentialVault::gmailRefreshTokenKind(newClientId)));
        }
    }

    void failedGmailClientIdPersistenceKeepsExistingCredentialPairing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString accountId = QStringLiteral("existing-gmail-account");
        const QString oldClientId = QStringLiteral("old-desktop-client");
        const QString newClientId = QStringLiteral("new-desktop-client");
        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        MailAccount account;
        account.id = accountId;
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = oldClientId;
        account.fromIdentities = {account.email};
        account.defaultFrom = account.email;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));

        const QString triggerConnectionName = QStringLiteral("reject-oauth-client-update");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               triggerConnectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TRIGGER reject_oauth_client_change "
                "BEFORE UPDATE OF oauth_client_id ON accounts "
                "WHEN OLD.oauth_client_id <> NEW.oauth_client_id "
                "BEGIN SELECT RAISE(FAIL, 'test client ID save failure'); END")));
            database.close();
        }
        QSqlDatabase::removeDatabase(triggerConnectionName);

        FakeCredentialVault vault;
        QVERIFY(vault.store(accountId, CredentialVault::legacyGmailRefreshTokenKind(),
                            QStringLiteral("existing-refresh-token"), &error));
        AccountManager manager(&store, &vault);
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().first().toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("authorized"));

        DesktopUrlCapture capture;
        ScopedHttpsUrlHandler urlHandler(&capture);
        QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 1);
        const QString pendingKind = CredentialVault::gmailRefreshTokenKind(newClientId);
        QVERIFY(vault.store(accountId, pendingKind, QStringLiteral("staged-refresh-token"), &error));

        GmailOAuthSession *session = manager.findChild<GmailOAuthSession *>();
        QVERIFY(session);
        emit session->accountAuthorized(accountId);
        session->cancel();

        QVERIFY(!manager.gmailAuthorizationInProgress());
        QVERIFY(manager.lastError().contains(QStringLiteral("could not save the client configuration")));
        QList<MailAccount> savedAccounts;
        QVERIFY2(store.loadAccounts(&savedAccounts, &error), qPrintable(error));
        QCOMPARE(savedAccounts.first().oauthClientId, oldClientId);
        QCOMPARE(savedAccounts.first().oauthCredentialClientId, QString{});
        QCOMPARE(vault.credentials.value(
                     accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()),
                 QStringLiteral("existing-refresh-token"));
        QVERIFY(!vault.credentials.contains(accountId + u'/' + pendingKind));

        const QString dropTriggerConnectionName = QStringLiteral("remove-oauth-client-update-guard");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               dropTriggerConnectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral("DROP TRIGGER reject_oauth_client_change")));
            database.close();
        }
        QSqlDatabase::removeDatabase(dropTriggerConnectionName);

        QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 2);
        QVERIFY(vault.store(accountId, pendingKind, QStringLiteral("new-refresh-token"), &error));
        emit session->accountAuthorized(accountId);
        session->cancel();

        QVERIFY(!manager.gmailAuthorizationInProgress());
        QVERIFY(manager.lastError().isEmpty());
        QVERIFY2(store.loadAccounts(&savedAccounts, &error), qPrintable(error));
        QCOMPARE(savedAccounts.first().oauthClientId, newClientId);
        QCOMPARE(savedAccounts.first().oauthCredentialClientId, newClientId);
        QVERIFY(!vault.credentials.contains(
            accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()));
        QCOMPARE(vault.credentials.value(accountId + u'/' + pendingKind),
                 QStringLiteral("new-refresh-token"));
        QVERIFY(vault.store(accountId,
                            CredentialVault::gmailRefreshTokenKind(QStringLiteral("older-client")),
                            QStringLiteral("orphaned-refresh-token"), &error));
        QVERIFY(manager.removeAccount(accountId));
        QVERIFY(vault.credentials.isEmpty());
    }

    void versionOneAccountsMigratePrimarySenderIdentity()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-one-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', 'Owner', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=1")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().fromIdentities, QStringList{QStringLiteral("owner@example.test")});
        QCOMPARE(accounts.first().defaultFrom, QStringLiteral("owner@example.test"));
    }

    void versionTwoAccountsMigrateOAuthClientConfiguration()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-two-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE account_identities (account_id TEXT NOT NULL, email TEXT NOT NULL, "
                "is_default INTEGER NOT NULL, position INTEGER NOT NULL, PRIMARY KEY(account_id, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', 'Owner', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO account_identities VALUES ('existing', 'owner@example.test', 1, 0)")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=2")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().oauthClientId, QString{});
        QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
    }

    void versionThreeAccountsMigrateOAuthCredentialPairing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-three-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', "
                "oauth_client_id TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE account_identities (account_id TEXT NOT NULL, email TEXT NOT NULL, "
                "is_default INTEGER NOT NULL, position INTEGER NOT NULL, PRIMARY KEY(account_id, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', "
                "'Owner', 'existing-client-id', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO account_identities VALUES ('existing', 'owner@example.test', 1, 0)")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=3")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().oauthClientId, QStringLiteral("existing-client-id"));
        QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
    }

    void gmailAuthorizationUsesLoopbackAndPkce()
    {
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QString error;

        QVERIFY(!session.isListening());
        QVERIFY2(session.startAuthorization(QStringLiteral("test-gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &error),
                 qPrintable(error));
        QVERIFY(session.isListening());
        QVERIFY(session.callbackPort() > 0);
        QTRY_COMPARE(authorizationUrl.size(), 1);

        const QUrl url = authorizationUrl.constFirst().constFirst().toUrl();
        const QUrlQuery query(url);
        QCOMPARE(url.scheme(), QStringLiteral("https"));
        QCOMPARE(url.host(), QStringLiteral("accounts.google.com"));
        QCOMPARE(query.queryItemValue(QStringLiteral("code_challenge_method")), QStringLiteral("S256"));
        QVERIFY(!query.queryItemValue(QStringLiteral("code_challenge")).isEmpty());
        QVERIFY(!query.queryItemValue(QStringLiteral("state")).isEmpty());
        const QString scope = query.queryItemValue(QStringLiteral("scope"));
        QVERIFY(scope.contains(QStringLiteral("gmail.modify")));
        QVERIFY(!scope.contains(QStringLiteral("gmail.send")));
        QVERIFY(scope.contains(QStringLiteral("openid")));
        QVERIFY(scope.contains(QStringLiteral("email")));
        QCOMPARE(query.queryItemValue(QStringLiteral("access_type")), QStringLiteral("offline"));
        QCOMPARE(query.queryItemValue(QStringLiteral("prompt")), QStringLiteral("consent"));

        const QUrl callback(query.queryItemValue(QStringLiteral("redirect_uri")));
        QCOMPARE(callback.scheme(), QStringLiteral("http"));
        QVERIFY(QHostAddress(callback.host()).isLoopback());
        QCOMPARE(callback.port(), session.callbackPort());
        QVERIFY(!query.hasQueryItem(QStringLiteral("client_secret")));

        QString secondAuthorizationError;
        QVERIFY(!session.startAuthorization(QStringLiteral("another-account"),
                                            QStringLiteral("other@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &secondAuthorizationError));
        QVERIFY(!secondAuthorizationError.isEmpty());
        session.cancel();
        QVERIFY(!session.isListening());
        QVERIFY2(session.startAuthorization(QStringLiteral("test-gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 2);
        session.cancel();
        QVERIFY(!session.isListening());
    }

    void gmailIdentityVerifierRejectsNonLoopbackHttpBeforeRequest()
    {
        GmailIdentityVerifier verifier(
            QUrl(QStringLiteral("http://userinfo.example.invalid/v1/userinfo")));
        QSignalSpy failed(&verifier, &GmailIdentityVerifier::verificationFailed);

        QVERIFY(!verifier.verify(QStringLiteral("fixture-access-token"),
                                 QStringLiteral("owner@example.test")));
        QCOMPARE(failed.size(), 1);
        QVERIFY(failed.constFirst().constFirst().toString()
                    .contains(QStringLiteral("HTTPS or loopback")));
    }

    void gmailAuthorizationSavesTokenOnlyForVerifiedMatchingMailbox()
    {
        MockOAuthServer server(QStringLiteral("owner@example.test"));
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(authorized.size(), 1);
        QCOMPARE(failed.size(), 0);
        QCOMPARE(vault.credentials.value(
                     QStringLiteral("gmail-account/")
                         + CredentialVault::gmailRefreshTokenKind(QStringLiteral("fixture-client-id"))),
                 QStringLiteral("fixture-refresh-token"));
        QCOMPARE(server.authorizationHeader(), QStringLiteral("Bearer fixture-access-token"));
    }

    void gmailAuthorizationRejectsDifferentVerifiedMailboxWithoutSavingToken()
    {
        MockOAuthServer server(QStringLiteral("someone-else@example.test"));
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(authorized.size(), 0);
        QVERIFY(failed.constFirst().constFirst().toString().contains(QStringLiteral("does not match")));
        QVERIFY(vault.credentials.isEmpty());
    }

    void gmailAuthorizationRejectsUnverifiedMailboxWithoutSavingToken()
    {
        MockOAuthServer server(QStringLiteral("owner@example.test"), false);
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(authorized.size(), 0);
        QVERIFY(failed.constFirst().constFirst().toString().contains(QStringLiteral("verified email")));
        QVERIFY(vault.credentials.isEmpty());
    }

    void credentialVaultRejectsInvalidIdentifiersWithoutKeyringAccess()
    {
        SecretServiceCredentialVault vault;
        QString error;
        QVERIFY(!vault.store(QString{}, CredentialVault::legacyGmailRefreshTokenKind(),
                             QStringLiteral("not-a-real-credential"), &error));
        QVERIFY(!error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(MailModelTest)
#include "tst_mailmodel.moc"
