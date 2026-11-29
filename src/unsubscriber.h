#pragma once

#include <QNetworkAccessManager>
#include <QObject>

// RFC 8058 one-click unsubscribe: a single HTTPS POST, no cookies, no credentials.
class Unsubscriber final : public QObject
{
    Q_OBJECT
public:
    explicit Unsubscriber(QObject *parent = nullptr);
    Q_INVOKABLE void oneClick(const QString &url);

signals:
    void finished(bool ok, const QString &message);

private:
    QNetworkAccessManager m_network;
};
