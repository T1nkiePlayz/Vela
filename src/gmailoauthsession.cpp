#include "gmailoauthsession.h"

#include "credentialvault.h"
#include "gmailidentityverifier.h"

#include <QHostAddress>
#include <QOAuth2AuthorizationCodeFlow>
#include <QOAuthHttpServerReplyHandler>

namespace {

class ResettableAuthorizationCodeFlow final : public QOAuth2AuthorizationCodeFlow
{
public:
    using QOAuth2AuthorizationCodeFlow::QOAuth2AuthorizationCodeFlow;

    void reset()
    {
        setToken({});
        setRefreshToken({});
        setStatus(Status::NotAuthenticated);
    }
};

} // namespace

GmailOAuthSession::GmailOAuthSession(CredentialVault *credentialVault, QObject *parent)
    : GmailOAuthSession(credentialVault, GmailOAuthEndpoints{}, parent)
{
}

GmailOAuthSession::GmailOAuthSession(CredentialVault *credentialVault,
                                     const GmailOAuthEndpoints &endpoints,
                                     QObject *parent)
    : QObject(parent)
    , m_credentialVault(credentialVault)
    , m_flow(new ResettableAuthorizationCodeFlow(this))
    , m_replyHandler(new QOAuthHttpServerReplyHandler(QHostAddress::LocalHost, 0, m_flow))
    , m_identityVerifier(new GmailIdentityVerifier(endpoints.userInfo, this))
{
    m_flow->setAuthorizationUrl(endpoints.authorization);
    m_flow->setTokenUrl(endpoints.token);
    m_flow->setReplyHandler(m_replyHandler);
    m_replyHandler->close();
    m_flow->setPkceMethod(QOAuth2AuthorizationCodeFlow::PkceMethod::S256);
    m_flow->setRequestedScopeTokens({
        QByteArrayLiteral("https://www.googleapis.com/auth/gmail.modify"),
        QByteArrayLiteral("https://www.googleapis.com/auth/contacts.readonly"),
        QByteArrayLiteral("openid"),
        QByteArrayLiteral("email")
    });
    m_flow->setModifyParametersFunction([](QAbstractOAuth::Stage stage,
                                           QMultiMap<QString, QVariant> *parameters) {
        if (stage == QAbstractOAuth::Stage::RequestingAuthorization) {
            parameters->insert(QStringLiteral("access_type"), QStringLiteral("offline"));
            parameters->insert(QStringLiteral("prompt"), QStringLiteral("consent"));
        }
    });

    connect(m_flow, &QAbstractOAuth::authorizeWithBrowser,
            this, &GmailOAuthSession::authorizationUrlReady);
    connect(m_flow, &QAbstractOAuth::granted,
            this, &GmailOAuthSession::verifyMailbox);
    connect(m_flow, &QAbstractOAuth::requestFailed, this,
            [this](QAbstractOAuth::Error) {
                failAuthorization(QStringLiteral("Google authorization failed. Check the client ID, network, and consent screen configuration."));
            });
    connect(m_identityVerifier, &GmailIdentityVerifier::identityVerified,
            this, &GmailOAuthSession::finishAuthorization);
    connect(m_identityVerifier, &GmailIdentityVerifier::verificationFailed,
            this, &GmailOAuthSession::failAuthorization);
}

bool GmailOAuthSession::startAuthorization(const QString &accountId,
                                           const QString &expectedEmail,
                                           const QString &clientId,
                                           QString *error)
{
    if (!m_credentialVault) {
        if (error) {
            *error = QStringLiteral("A secure credential store is required before connecting Gmail.");
        }
        return false;
    }
    if (accountId.trimmed().isEmpty() || expectedEmail.trimmed().isEmpty()
        || clientId.trimmed().isEmpty()) {
        if (error) {
            *error = QStringLiteral("A Gmail account ID, mailbox address, and OAuth client ID are required.");
        }
        return false;
    }
    if (m_authorizationActive || m_flow->status() != QAbstractOAuth::Status::NotAuthenticated) {
        if (error) {
            *error = QStringLiteral("A Gmail authorization is already active.");
        }
        return false;
    }
    if (!m_replyHandler->isListening() && !m_replyHandler->listen(QHostAddress::LocalHost, 0)) {
        if (error) {
            *error = QStringLiteral("Cannot open a local callback listener for Gmail authorization.");
        }
        return false;
    }

    m_accountId = accountId.trimmed();
    m_expectedEmail = expectedEmail.trimmed();
    m_clientId = clientId.trimmed();
    m_authorizationActive = true;
    m_flow->setClientIdentifier(m_clientId);
    m_flow->grant();
    return true;
}

void GmailOAuthSession::cancel()
{
    m_identityVerifier->cancel();
    m_replyHandler->close();
    m_accountId.clear();
    m_expectedEmail.clear();
    m_clientId.clear();
    m_authorizationActive = false;
    static_cast<ResettableAuthorizationCodeFlow *>(m_flow)->reset();
}

bool GmailOAuthSession::isListening() const
{
    return m_replyHandler->isListening();
}

quint16 GmailOAuthSession::callbackPort() const
{
    return m_replyHandler->port();
}

void GmailOAuthSession::verifyMailbox()
{
    if (!m_authorizationActive) {
        return;
    }
    m_identityVerifier->verify(m_flow->token(), m_expectedEmail);
}

void GmailOAuthSession::finishAuthorization(const QString &verifiedEmail)
{
    if (!m_authorizationActive
        || verifiedEmail.compare(m_expectedEmail, Qt::CaseInsensitive) != 0) {
        failAuthorization(QStringLiteral("The verified Google account does not match the Vela account. No new credential was saved."));
        return;
    }

    const QString refreshToken = m_flow->refreshToken();
    if (refreshToken.isEmpty()) {
        failAuthorization(QStringLiteral("Google did not return an offline refresh token. Remove Vela's existing Google consent and try again."));
        return;
    }

    QString error;
    if (!m_credentialVault->store(m_accountId,
                                  CredentialVault::gmailRefreshTokenKind(m_clientId),
                                  refreshToken, &error)) {
        failAuthorization(QStringLiteral("Cannot securely save the Gmail refresh token: %1").arg(error));
        return;
    }

    const QString accountId = m_accountId;
    m_replyHandler->close();
    m_authorizationActive = false;
    m_expectedEmail.clear();
    m_accountId.clear();
    m_clientId.clear();
    emit accountAuthorized(accountId);
    static_cast<ResettableAuthorizationCodeFlow *>(m_flow)->reset();
}

void GmailOAuthSession::failAuthorization(const QString &message)
{
    if (!m_authorizationActive) {
        return;
    }
    m_identityVerifier->cancel();
    m_replyHandler->close();
    m_authorizationActive = false;
    m_accountId.clear();
    m_expectedEmail.clear();
    m_clientId.clear();
    static_cast<ResettableAuthorizationCodeFlow *>(m_flow)->reset();
    emit authorizationFailed(message);
}
