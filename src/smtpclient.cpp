#include "smtpclient.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QSslSocket>

#include <algorithm>

namespace {

struct Reply {
    int code = 0;
    QByteArray text;
    QString error;
    bool ok() const { return error.isEmpty() && code >= 200 && code < 400; }
};

class Session
{
public:
    Session(qint64 budgetMs, std::shared_ptr<std::atomic_bool> cancel)
        : m_budget(budgetMs), m_cancel(std::move(cancel))
    {
        m_clock.start();
    }

    QSslSocket socket;

    qint64 remaining() const { return std::max<qint64>(0, m_budget - m_clock.elapsed()); }

    bool write(const QByteArray &data)
    {
        socket.write(data);
        return socket.waitForBytesWritten(int(std::min<qint64>(remaining(), 15'000)));
    }

    Reply readReply()
    {
        Reply reply;
        while (true) {
            const qsizetype eol = m_buffer.indexOf("\r\n");
            if (eol >= 0) {
                const QByteArray line = m_buffer.left(eol);
                m_buffer.remove(0, eol + 2);
                if (line.size() < 3) {
                    reply.error = QStringLiteral("Malformed SMTP reply.");
                    return reply;
                }
                bool ok = false;
                const int code = line.left(3).toInt(&ok);
                if (!ok) {
                    reply.error = QStringLiteral("Malformed SMTP reply.");
                    return reply;
                }
                reply.code = code;
                reply.text += line.mid(4) + '\n';
                if (line.size() == 3 || line.at(3) == ' ') {
                    return reply;
                }
                continue;
            }
            if (m_buffer.size() > 64 * 1024) {
                reply.error = QStringLiteral("SMTP reply too large.");
                return reply;
            }
            if (m_cancel && m_cancel->load(std::memory_order_relaxed)) {
                reply.error = QStringLiteral("Send cancelled.");
                return reply;
            }
            const qint64 left = remaining();
            if (left <= 0) {
                reply.error = QStringLiteral("The SMTP server timed out.");
                return reply;
            }
            if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(int(std::min<qint64>(left, 100)))) {
                m_buffer += socket.readAll();
            } else if (socket.state() != QAbstractSocket::ConnectedState) {
                reply.error = QStringLiteral("The SMTP connection closed unexpectedly.");
                return reply;
            }
        }
    }

    Reply command(const QByteArray &line)
    {
        if (!write(line + "\r\n")) {
            Reply r;
            r.error = QStringLiteral("Could not write to the SMTP server.");
            return r;
        }
        return readReply();
    }

    void drop() { m_buffer.clear(); }

private:
    qint64 m_budget;
    std::shared_ptr<std::atomic_bool> m_cancel;
    QElapsedTimer m_clock;
    QByteArray m_buffer;
};

bool isLoopback(const QString &host)
{
    const QHostAddress address(host);
    return address.isLoopback() || host == QLatin1String("localhost");
}

SmtpResult failure(SmtpResult::Outcome outcome, const QString &message, const QByteArray &reply = {})
{
    SmtpResult r;
    r.outcome = outcome;
    r.error = message;
    r.serverReply = QString::fromUtf8(reply).trimmed();
    return r;
}

SmtpResult classify(const Reply &reply, const QString &context)
{
    if (!reply.error.isEmpty()) {
        return failure(SmtpResult::Outcome::Temporary, reply.error);
    }
    const auto outcome = reply.code >= 500 ? SmtpResult::Outcome::Rejected
                                           : SmtpResult::Outcome::Temporary;
    return failure(outcome, QStringLiteral("%1 (%2)").arg(context).arg(reply.code), reply.text);
}

QByteArray quotedParam(const QString &address)
{
    return '<' + address.toUtf8() + '>';
}

} // namespace

SmtpClient::SmtpClient(SmtpEndpoint endpoint, qint64 budgetMs)
    : m_endpoint(std::move(endpoint))
    , m_budgetMs(budgetMs)
{
}

QByteArray SmtpClient::dotStuff(const QByteArray &message)
{
    QByteArray out;
    out.reserve(message.size() + 16);
    bool lineStart = true;
    for (qsizetype i = 0; i < message.size(); ++i) {
        const char c = message.at(i);
        if (lineStart && c == '.') {
            out += '.';
        }
        out += c;
        lineStart = (c == '\n');
    }
    if (!out.endsWith("\r\n")) {
        out += "\r\n";
    }
    out += ".\r\n";
    return out;
}

SmtpResult SmtpClient::send(const QString &user, const QString &password,
                            const QString &envelopeFrom, const QStringList &recipients,
                            const QByteArray &message,
                            std::shared_ptr<std::atomic_bool> cancellation) const
{
    using Outcome = SmtpResult::Outcome;
    const QString scheme = m_endpoint.url.scheme();
    const QString host = m_endpoint.url.host();
    const bool implicitTls = scheme == QLatin1String("smtps");
    if (!implicitTls && scheme != QLatin1String("smtp")) {
        return failure(Outcome::Rejected, QStringLiteral("Unsupported SMTP URL scheme."));
    }
    const bool loopback = isLoopback(host);
    if (user.isEmpty() || password.isEmpty() || recipients.isEmpty() || envelopeFrom.isEmpty()) {
        return failure(Outcome::Rejected, QStringLiteral("Missing SMTP credentials or recipients."));
    }
    for (const QString &s : QStringList{user, password, envelopeFrom}) {
        if (s.contains(u'\r') || s.contains(u'\n') || s.contains(QChar(0))) {
            return failure(Outcome::Rejected, QStringLiteral("Invalid characters in SMTP credentials."));
        }
    }

    Session s(m_budgetMs, cancellation);
    const quint16 port = quint16(m_endpoint.url.port(implicitTls ? 465 : 587));
    if (implicitTls) {
        s.socket.connectToHostEncrypted(host, port);
        if (!s.socket.waitForEncrypted(10'000)) {
            return failure(Outcome::Temporary,
                           QStringLiteral("SMTP TLS connection failed: %1").arg(s.socket.errorString()));
        }
    } else {
        s.socket.connectToHost(host, port);
        if (!s.socket.waitForConnected(10'000)) {
            return failure(Outcome::Temporary,
                           QStringLiteral("SMTP connection failed: %1").arg(s.socket.errorString()));
        }
    }
    s.socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);

    Reply greeting = s.readReply();
    if (!greeting.ok()) {
        return classify(greeting, QStringLiteral("SMTP greeting refused"));
    }
    Reply ehlo = s.command("EHLO localhost");
    if (!ehlo.ok()) {
        return classify(ehlo, QStringLiteral("EHLO failed"));
    }
    if (!implicitTls && !loopback) {
        if (!ehlo.text.toUpper().contains("STARTTLS")) {
            return failure(Outcome::Rejected, QStringLiteral("The server does not offer STARTTLS."));
        }
        Reply tls = s.command("STARTTLS");
        if (!tls.ok()) {
            return classify(tls, QStringLiteral("STARTTLS failed"));
        }
        s.socket.startClientEncryption();
        if (!s.socket.waitForEncrypted(10'000)) {
            return failure(Outcome::Temporary, QStringLiteral("SMTP STARTTLS handshake failed."));
        }
        s.drop();
        ehlo = s.command("EHLO localhost");
        if (!ehlo.ok()) {
            return classify(ehlo, QStringLiteral("EHLO failed"));
        }
    }
    const QByteArray caps = ehlo.text.toUpper();
    const bool pipelining = caps.contains("PIPELINING");

    const QByteArray plain = QByteArray(1, '\0') + user.toUtf8() + QByteArray(1, '\0') + password.toUtf8();
    Reply auth = s.command("AUTH PLAIN " + plain.toBase64());
    if (!auth.ok()) {
        return failure(auth.code >= 500 || auth.code == 0 ? Outcome::Rejected : Outcome::Temporary,
                       QStringLiteral("SMTP authentication failed (%1).").arg(auth.code));
    }

    QByteArray mailFrom = "MAIL FROM:" + quotedParam(envelopeFrom);
    if (caps.contains("8BITMIME")) {
        mailFrom += " BODY=8BITMIME";
    }
    QList<QByteArray> commands{mailFrom};
    for (const QString &r : recipients) {
        commands << "RCPT TO:" + quotedParam(r);
    }
    commands << "DATA";

    Reply dataReply;
    if (pipelining) {
        QByteArray wire;
        for (const QByteArray &c : commands) {
            wire += c + "\r\n";
        }
        if (!s.write(wire)) {
            return failure(Outcome::Temporary, QStringLiteral("Could not write to the SMTP server."));
        }
        for (qsizetype i = 0; i < commands.size() - 1; ++i) {
            const Reply r = s.readReply();
            if (!r.ok()) {
                // RSET is not needed: we drop the connection.
                return classify(r, i == 0 ? QStringLiteral("Sender rejected")
                                          : QStringLiteral("Recipient rejected"));
            }
        }
        dataReply = s.readReply();
    } else {
        for (qsizetype i = 0; i < commands.size() - 1; ++i) {
            const Reply r = s.command(commands.at(i));
            if (!r.ok()) {
                return classify(r, i == 0 ? QStringLiteral("Sender rejected")
                                          : QStringLiteral("Recipient rejected"));
            }
        }
        dataReply = s.command("DATA");
    }
    if (dataReply.code != 354) {
        return classify(dataReply, QStringLiteral("DATA refused"));
    }

    // Past this point a lost connection means the outcome is unknown.
    if (!s.write(dotStuff(message))) {
        return failure(Outcome::Uncertain, QStringLiteral("Connection lost while sending the message."));
    }
    const Reply done = s.readReply();
    if (!done.error.isEmpty()) {
        return failure(Outcome::Uncertain, done.error);
    }
    if (done.code >= 200 && done.code < 300) {
        s.write("QUIT\r\n");
        SmtpResult ok;
        ok.outcome = Outcome::Sent;
        ok.serverReply = QString::fromUtf8(done.text).trimmed();
        return ok;
    }
    return classify(done, QStringLiteral("The server rejected the message"));
}
