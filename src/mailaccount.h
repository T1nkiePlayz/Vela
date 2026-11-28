#pragma once

#include <QString>
#include <QStringList>

enum class MailProvider {
    Gmail,
    PurelyMail
};

struct MailAccount {
    QString id;
    MailProvider provider = MailProvider::Gmail;
    QString email;
    QString displayName;
    QString oauthClientId;
    QString oauthCredentialClientId;
    QStringList fromIdentities;
    QString defaultFrom;
    bool enabled = true;
    QString createdAt;
};
