#include "gmailidentityverifier.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace {

const QUrl defaultUserInfoEndpoint{
    QStringLiteral("https://openidconnect.googleapis.com/v1/userinfo")
};

} // namespace

GmailIdentityVerifier::GmailIdentityVerifier(const QUrl &userInfoEndpoint, QObject *parent)
    : QObject(parent)
    , m_networkAccessManager(new QNetworkAccessManager(this))
    , m_userInfoEndpoint(userInfoEndpoint.isEmpty() ? defaultUserInfoEndpoint : userInfoEndpoint)
{
}

bool GmailIdentityVerifier::verify(const QString &accessToken, const QString &expectedEmail)
{
    if (m_reply) {
        emit verificationFailed(QStringLiteral("A Google account verification is already in progress."));
        return false;
    }
    if (accessToken.isEmpty() || expectedEmail.trimmed().isEmpty()
        || !m_userInfoEndpoint.isValid()
        || (m_userInfoEndpoint.scheme() != QStringLiteral("https")
            && m_userInfoEndpoint.scheme() != QStringLiteral("http"))) {
        emit verificationFailed(QStringLiteral("Google account verification requires a valid token, mailbox, and userinfo endpoint."));
        return false;
    }

    QNetworkRequest request(m_userInfoEndpoint);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", QByteArrayLiteral("Bearer ") + accessToken.toUtf8());
    m_reply = m_networkAccessManager->get(request);
    QNetworkReply *reply = m_reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, expectedEmail]() {
        if (m_reply == reply) {
            m_reply = nullptr;
        }

        if (reply->error() == QNetworkReply::OperationCanceledError) {
            reply->deleteLater();
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            const QString error = reply->errorString();
            reply->deleteLater();
            emit verificationFailed(QStringLiteral("Could not verify the Google account identity: %1").arg(error));
            return;
        }

        const QJsonDocument document = QJsonDocument::fromJson(reply->readAll());
        reply->deleteLater();
        if (!document.isObject()) {
            emit verificationFailed(QStringLiteral("Google returned an invalid account identity response."));
            return;
        }

        const QJsonObject userInfo = document.object();
        const QString verifiedEmail = userInfo.value(QStringLiteral("email")).toString().trimmed();
        const QJsonValue emailVerified = userInfo.value(QStringLiteral("email_verified"));
        if (verifiedEmail.isEmpty() || !emailVerified.isBool() || !emailVerified.toBool()) {
            emit verificationFailed(QStringLiteral("Google did not confirm a verified email address for this account."));
            return;
        }
        if (verifiedEmail.compare(expectedEmail.trimmed(), Qt::CaseInsensitive) != 0) {
            emit verificationFailed(
                QStringLiteral("The Google account %1 does not match the Vela account %2. No new credential was saved.")
                    .arg(verifiedEmail, expectedEmail.trimmed()));
            return;
        }

        emit identityVerified(verifiedEmail);
    });
    return true;
}

void GmailIdentityVerifier::cancel()
{
    if (m_reply) {
        m_reply->abort();
        m_reply = nullptr;
    }
}
