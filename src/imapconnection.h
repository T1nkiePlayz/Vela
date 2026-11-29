#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <QUrl>

#include <atomic>
#include <memory>

class QSslSocket;

// Minimal blocking IMAP client over QSslSocket (TLS verified; plaintext only
// for loopback test servers). Supports command pipelining and literals.
// Use from a single thread.
class ImapConnection final
{
public:
    struct Reply {
        bool ok = false;
        QByteArray status;            // tagged status text, e.g. "OK selected"
        QList<QByteArray> untagged;   // raw untagged responses incl. literals
        QString error;                // transport/protocol error, if any
    };

    ImapConnection(qint64 budgetMs, std::shared_ptr<std::atomic_bool> cancellation);
    ~ImapConnection();

    bool open(const QUrl &url, QString *error);
    // Authenticates; ASCII credentials use LOGIN, others AUTHENTICATE PLAIN.
    // Extra commands are pipelined behind it and returned after the login reply.
    QList<Reply> login(const QString &user, const QString &password,
                       const QList<QByteArray> &pipelined = {});
    QList<Reply> pipeline(const QList<QByteArray> &commands);
    Reply command(const QByteArray &command);
    // APPEND with a synchronizing literal; mailbox must be a plain ASCII name.
    Reply append(const QByteArray &mailbox, const QByteArray &flags, const QByteArray &message);
    void logout();

    // Exposed for tests: extract one tagged reply from a buffer.
    static bool takeReply(QByteArray &buffer, const QByteArray &tag, Reply *out);

private:
    bool fill(QString *error);
    bool sendCommands(const QList<QByteArray> &commands, QList<QByteArray> *tags);
    QList<Reply> readReplies(const QList<QByteArray> &tags);
    qint64 remaining() const;

    std::unique_ptr<QSslSocket> m_socket;
    QByteArray m_buffer;
    QElapsedTimer m_clock;
    qint64 m_budgetMs;
    std::shared_ptr<std::atomic_bool> m_cancel;
    int m_tag = 0;
};
