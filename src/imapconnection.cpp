#include "imapconnection.h"

#include <QSslSocket>

#include <algorithm>

namespace {
constexpr qsizetype kMaxBuffer = 16 * 1024 * 1024;

bool isPlainAscii(const QString &s)
{
    for (const QChar c : s) {
        if (c.unicode() < 0x20 || c.unicode() > 0x7e) {
            return false;
        }
    }
    return true;
}

QByteArray quoted(const QString &s)
{
    QByteArray out = "\"";
    for (const char c : s.toLatin1()) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + '"';
}
}

ImapConnection::ImapConnection(qint64 budgetMs, std::shared_ptr<std::atomic_bool> cancellation)
    : m_socket(new QSslSocket)
    , m_budgetMs(budgetMs)
    , m_cancel(std::move(cancellation))
{
    m_clock.start();
}

ImapConnection::~ImapConnection()
{
    m_socket->abort();
}

qint64 ImapConnection::remaining() const
{
    return std::max<qint64>(0, m_budgetMs - m_clock.elapsed());
}

bool ImapConnection::fill(QString *error)
{
    while (true) {
        if (m_cancel && m_cancel->load(std::memory_order_relaxed)) {
            *error = QStringLiteral("Sync cancelled because the account is being removed.");
            return false;
        }
        const qint64 left = remaining();
        if (left <= 0) {
            *error = QStringLiteral("The provider sync exceeded its time limit.");
            return false;
        }
        if (m_socket->bytesAvailable() > 0 || m_socket->waitForReadyRead(int(std::min<qint64>(left, 100)))) {
            m_buffer += m_socket->readAll();
            if (m_buffer.size() > kMaxBuffer) {
                *error = QStringLiteral("The IMAP response exceeded Vela's size limit.");
                return false;
            }
            return true;
        }
        if (m_socket->state() != QAbstractSocket::ConnectedState) {
            *error = QStringLiteral("The PurelyMail IMAP connection closed unexpectedly.");
            return false;
        }
    }
}

bool ImapConnection::open(const QUrl &url, QString *error)
{
    const bool tls = url.scheme() == QLatin1String("imaps");
    const quint16 port = quint16(url.port(tls ? 993 : 143));
    if (tls) {
        m_socket->connectToHostEncrypted(url.host(), port);
        if (!m_socket->waitForEncrypted(int(std::min<qint64>(remaining(), 10'000)))) {
            *error = QStringLiteral("The PurelyMail IMAP TLS connection failed: %1")
                         .arg(m_socket->errorString());
            return false;
        }
    } else {
        m_socket->connectToHost(url.host(), port);
        if (!m_socket->waitForConnected(int(std::min<qint64>(remaining(), 10'000)))) {
            *error = QStringLiteral("The PurelyMail IMAP connection failed: %1")
                         .arg(m_socket->errorString());
            return false;
        }
    }
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
    // Greeting
    while (!m_buffer.contains("\r\n")) {
        if (!fill(error)) {
            return false;
        }
    }
    const qsizetype eol = m_buffer.indexOf("\r\n");
    const QByteArray greeting = m_buffer.left(eol).toUpper();
    m_buffer.remove(0, eol + 2);
    if (!greeting.startsWith("* OK") && !greeting.startsWith("* PREAUTH")) {
        *error = QStringLiteral("PurelyMail IMAP refused the connection.");
        return false;
    }
    return true;
}

bool ImapConnection::takeReply(QByteArray &buf, const QByteArray &tag, Reply *out)
{
    qsizetype pos = 0;
    QList<QByteArray> untagged;
    const QByteArray tagPrefix = tag + ' ';
    while (pos < buf.size()) {
        if (buf.mid(pos, tagPrefix.size()) == tagPrefix) {
            const qsizetype eol = buf.indexOf("\r\n", pos);
            if (eol < 0) {
                return false;
            }
            out->status = buf.mid(pos + tagPrefix.size(), eol - pos - tagPrefix.size());
            out->ok = out->status.toUpper().startsWith("OK");
            out->untagged = untagged;
            buf.remove(0, eol + 2);
            return true;
        }
        const qsizetype start = pos;
        while (true) {
            const qsizetype eol = buf.indexOf("\r\n", pos);
            if (eol < 0) {
                return false;
            }
            if (eol > pos && buf.at(eol - 1) == '}') {
                const qsizetype open = buf.lastIndexOf('{', eol - 1);
                bool valid = false;
                const qlonglong n = open >= pos
                    ? buf.mid(open + 1, eol - open - 2).toLongLong(&valid) : 0;
                if (valid && n >= 0) {
                    pos = eol + 2 + qsizetype(n);
                    if (pos > buf.size()) {
                        return false;
                    }
                    continue; // remainder of this logical response follows the literal
                }
            }
            pos = eol + 2;
            break;
        }
        untagged.append(buf.mid(start, pos - start));
    }
    return false;
}

bool ImapConnection::sendCommands(const QList<QByteArray> &commands, QList<QByteArray> *tags)
{
    QByteArray wire;
    for (const QByteArray &c : commands) {
        const QByteArray tag = "A" + QByteArray::number(++m_tag);
        tags->append(tag);
        wire += tag + ' ' + c + "\r\n";
    }
    m_socket->write(wire);
    return m_socket->waitForBytesWritten(int(std::min<qint64>(remaining(), 10'000)));
}

QList<ImapConnection::Reply> ImapConnection::readReplies(const QList<QByteArray> &tags)
{
    QList<Reply> replies;
    for (const QByteArray &tag : tags) {
        Reply reply;
        while (!takeReply(m_buffer, tag, &reply)) {
            if (!fill(&reply.error)) {
                break;
            }
        }
        replies.append(reply);
        if (!reply.error.isEmpty()) {
            break;
        }
    }
    return replies;
}

QList<ImapConnection::Reply> ImapConnection::pipeline(const QList<QByteArray> &commands)
{
    QList<QByteArray> tags;
    if (!sendCommands(commands, &tags)) {
        Reply r;
        r.error = QStringLiteral("Could not send IMAP commands.");
        return {r};
    }
    return readReplies(tags);
}

ImapConnection::Reply ImapConnection::command(const QByteArray &command)
{
    return pipeline({command}).value(0);
}

ImapConnection::Reply ImapConnection::append(const QByteArray &mailbox, const QByteArray &flags,
                                             const QByteArray &message)
{
    Reply reply;
    for (const char ch : mailbox) {
        if (ch < 0x21 || ch > 0x7e || ch == '"' || ch == '\\') {
            reply.error = QStringLiteral("Invalid mailbox name.");
            return reply;
        }
    }
    QList<QByteArray> tags;
    const QByteArray cmd = "APPEND \"" + mailbox + "\" (" + flags + ") {" + QByteArray::number(message.size()) + "}";
    if (!sendCommands({cmd}, &tags)) {
        reply.error = QStringLiteral("Could not send IMAP commands.");
        return reply;
    }
    QString error;
    // Wait for the continuation request, or a tagged refusal.
    while (!m_buffer.startsWith("+") && !m_buffer.contains(tags.first() + ' ')) {
        if (!fill(&error)) {
            reply.error = error;
            return reply;
        }
    }
    if (m_buffer.startsWith("+")) {
        const qsizetype eol = m_buffer.indexOf("\r\n");
        if (eol < 0) {
            reply.error = QStringLiteral("Malformed IMAP continuation.");
            return reply;
        }
        m_buffer.remove(0, eol + 2);
        m_socket->write(message + "\r\n");
        if (!m_socket->waitForBytesWritten(int(std::min<qint64>(remaining(), 10'000)))) {
            reply.error = QStringLiteral("Could not send the message to the IMAP server.");
            return reply;
        }
    }
    return readReplies(tags).value(0);
}

QList<ImapConnection::Reply> ImapConnection::login(const QString &user, const QString &password,
                                                   const QList<QByteArray> &pipelined)
{
    if (user.contains(QChar(0)) || password.contains(QChar(0))
        || user.contains(u'\r') || user.contains(u'\n')
        || password.contains(u'\r') || password.contains(u'\n')) {
        Reply r;
        r.error = QStringLiteral("The account credentials contain invalid characters.");
        return {r};
    }
    if (isPlainAscii(user) && isPlainAscii(password)) {
        QList<QByteArray> cmds{"LOGIN " + quoted(user) + ' ' + quoted(password)};
        cmds += pipelined;
        return pipeline(cmds);
    }
    // AUTHENTICATE PLAIN with a continuation round trip (no SASL-IR assumption).
    QList<QByteArray> tags;
    if (!sendCommands({"AUTHENTICATE PLAIN"}, &tags)) {
        Reply r;
        r.error = QStringLiteral("Could not send IMAP commands.");
        return {r};
    }
    QString error;
    while (!m_buffer.startsWith("+")) {
        if (!fill(&error)) {
            Reply r;
            r.error = error;
            return {r};
        }
    }
    m_buffer.clear();
    const QByteArray blob = (QByteArray(1, '\0') + user.toUtf8() + QByteArray(1, '\0')
                             + password.toUtf8()).toBase64();
    m_socket->write(blob + "\r\n");
    QList<Reply> replies = readReplies(tags);
    if (replies.size() == 1 && replies.first().ok && !pipelined.isEmpty()) {
        replies += pipeline(pipelined);
    }
    return replies;
}

void ImapConnection::logout()
{
    if (m_socket->state() == QAbstractSocket::ConnectedState) {
        m_socket->write("A" + QByteArray::number(++m_tag) + " LOGOUT\r\n");
        m_socket->waitForBytesWritten(500);
        m_socket->disconnectFromHost();
    }
}
