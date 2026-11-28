#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <atomic>
#include <memory>

struct SmtpEndpoint {
    // smtps = implicit TLS (465); smtp = STARTTLS required (587), plaintext only on loopback.
    QUrl url{QStringLiteral("smtps://smtp.purelymail.com:465")};
};

struct SmtpResult {
    enum class Outcome {
        Sent,       // 250 after end of DATA
        Rejected,   // permanent 5xx, definitely not sent
        Temporary,  // 4xx before the data was accepted, definitely not sent
        Uncertain   // connection lost after DATA was transmitted; may have been delivered
    };
    Outcome outcome = Outcome::Temporary;
    QString error;
    QString serverReply;
};

class SmtpClient final
{
public:
    explicit SmtpClient(SmtpEndpoint endpoint = {}, qint64 budgetMs = 60'000);

    SmtpResult send(const QString &user, const QString &password, const QString &envelopeFrom,
                    const QStringList &recipients, const QByteArray &message,
                    std::shared_ptr<std::atomic_bool> cancellation = {}) const;

    // RFC 5321 dot-stuffing plus the terminating "." line.
    static QByteArray dotStuff(const QByteArray &message);

private:
    SmtpEndpoint m_endpoint;
    qint64 m_budgetMs;
};
