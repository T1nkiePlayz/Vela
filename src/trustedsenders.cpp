#include "trustedsenders.h"

#include <QRegularExpression>
#include <QSettings>

namespace {
const QStringList &defaults()
{
    static const QStringList list{
        "google.com", "gmail.com", "youtube.com", "microsoft.com", "office.com", "outlook.com",
        "live.com", "github.com", "gitlab.com", "apple.com", "icloud.com", "amazon.com", "amazon.co.uk",
        "paypal.com", "stripe.com", "linkedin.com", "facebookmail.com", "meta.com", "instagram.com",
        "x.com", "twitter.com", "slack.com", "atlassian.com", "notion.so", "dropbox.com", "zoom.us",
        "adobe.com", "spotify.com", "netflix.com", "steampowered.com", "valvesoftware.com",
        "discord.com", "cloudflare.com", "digitalocean.com", "anthropic.com", "openai.com",
        "purelymail.com", "ebay.com", "uber.com", "airbnb.com"};
    return list;
}
}

TrustedSenders::TrustedSenders(QObject *parent)
    : QObject(parent), m_user(QSettings().value(QStringLiteral("trust/domains")).toStringList())
{
}

QStringList TrustedSenders::defaultDomains() const { return defaults(); }

QString TrustedSenders::domainOf(const QString &input)
{
    QString d = input.trimmed().toLower();
    const qsizetype lt = d.lastIndexOf(u'<');
    if (lt >= 0) {
        d = d.mid(lt + 1);
    }
    const qsizetype at = d.lastIndexOf(u'@');
    if (at >= 0) {
        d = d.mid(at + 1);
    }
    d.remove(QRegularExpression(QStringLiteral("[>\\s]")));
    static const QRegularExpression valid(QStringLiteral("^([a-z0-9-]+\\.)+[a-z0-9-]{2,}$"));
    return valid.match(d).hasMatch() ? d : QString();
}

bool TrustedSenders::isTrusted(const QString &input) const
{
    const QString d = domainOf(input);
    if (d.isEmpty()) {
        return false;
    }
    auto matches = [&d](const QString &t) { return d == t || d.endsWith(u'.' + t); };
    for (const QString &t : defaults()) {
        if (matches(t)) {
            return true;
        }
    }
    for (const QString &t : m_user) {
        if (matches(t)) {
            return true;
        }
    }
    return false;
}

bool TrustedSenders::add(const QString &input)
{
    const QString d = domainOf(input);
    if (d.isEmpty()) {
        return false;
    }
    if (!m_user.contains(d)) {
        m_user << d;
        QSettings().setValue(QStringLiteral("trust/domains"), m_user);
        emit changed();
    }
    return true;
}

void TrustedSenders::remove(const QString &domain)
{
    if (m_user.removeAll(domain) > 0) {
        QSettings().setValue(QStringLiteral("trust/domains"), m_user);
        emit changed();
    }
}
