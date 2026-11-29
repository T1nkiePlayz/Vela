#pragma once

#include <QObject>
#include <QStringList>

// Domains whose mail may load remote images automatically. Ships with a default
// list of large, well-known senders; the user can add/remove their own.
class TrustedSenders final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList userDomains READ userDomains NOTIFY changed)
    Q_PROPERTY(QStringList defaultDomains READ defaultDomains CONSTANT)
public:
    explicit TrustedSenders(QObject *parent = nullptr);
    QStringList userDomains() const { return m_user; }
    QStringList defaultDomains() const;
    // True for the domain itself or any subdomain of a trusted domain.
    Q_INVOKABLE bool isTrusted(const QString &addressOrDomain) const;
    Q_INVOKABLE bool add(const QString &addressOrDomain);
    Q_INVOKABLE void remove(const QString &domain);
    Q_INVOKABLE static QString domainOf(const QString &addressOrDomain);

signals:
    void changed();

private:
    QStringList m_user;
};
