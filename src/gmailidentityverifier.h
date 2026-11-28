#pragma once

#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

class GmailIdentityVerifier final : public QObject
{
    Q_OBJECT

public:
    explicit GmailIdentityVerifier(const QUrl &userInfoEndpoint = {},
                                   QObject *parent = nullptr);

    bool verify(const QString &accessToken, const QString &expectedEmail);
    void cancel();

signals:
    void identityVerified(const QString &email);
    void verificationFailed(const QString &message);

private:
    QNetworkAccessManager *m_networkAccessManager = nullptr;
    QNetworkReply *m_reply = nullptr;
    QUrl m_userInfoEndpoint;
};
