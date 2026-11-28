#pragma once

#include <QObject>
#include <QString>
#include <QUrl>

class CredentialVault;
class GmailIdentityVerifier;
class QOAuth2AuthorizationCodeFlow;
class QOAuthHttpServerReplyHandler;

struct GmailOAuthEndpoints
{
    QUrl authorization{QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth")};
    QUrl token{QStringLiteral("https://oauth2.googleapis.com/token")};
    QUrl userInfo{QStringLiteral("https://openidconnect.googleapis.com/v1/userinfo")};
};

class GmailOAuthSession final : public QObject
{
    Q_OBJECT

public:
    explicit GmailOAuthSession(CredentialVault *credentialVault, QObject *parent = nullptr);
    GmailOAuthSession(CredentialVault *credentialVault,
                      const GmailOAuthEndpoints &endpoints,
                      QObject *parent = nullptr);

    bool startAuthorization(const QString &accountId,
                            const QString &expectedEmail,
                            const QString &clientId,
                            QString *error = nullptr);
    void cancel();

    bool isListening() const;
    quint16 callbackPort() const;

signals:
    void authorizationUrlReady(const QUrl &url);
    void accountAuthorized(const QString &accountId);
    void authorizationFailed(const QString &message);

private:
    void verifyMailbox();
    void finishAuthorization(const QString &verifiedEmail);
    void failAuthorization(const QString &message);

    CredentialVault *m_credentialVault = nullptr;
    QOAuth2AuthorizationCodeFlow *m_flow = nullptr;
    QOAuthHttpServerReplyHandler *m_replyHandler = nullptr;
    GmailIdentityVerifier *m_identityVerifier = nullptr;
    QString m_accountId;
    QString m_expectedEmail;
    QString m_clientId;
    bool m_authorizationActive = false;
};
