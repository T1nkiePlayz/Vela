#include "unsubscriber.h"

#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

Unsubscriber::Unsubscriber(QObject *parent)
    : QObject(parent)
{
    m_network.setCookieJar(nullptr);
}

void Unsubscriber::oneClick(const QString &urlText)
{
    const QUrl url(urlText);
    if (!url.isValid() || url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0
        || url.host().isEmpty()) {
        emit finished(false, tr("Unsubscribe link is not a secure web address."));
        return;
    }
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/x-www-form-urlencoded"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    request.setTransferTimeout(15000);
    QNetworkReply *reply = m_network.post(request, QByteArrayLiteral("List-Unsubscribe=One-Click"));
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
        emit finished(ok, ok ? tr("Unsubscribed.") : tr("Unsubscribe request failed (%1).")
                                  .arg(status > 0 ? QString::number(status) : reply->errorString()));
        reply->deleteLater();
    });
}
