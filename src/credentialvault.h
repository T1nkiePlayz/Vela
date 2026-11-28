#pragma once

#include <QString>

class CredentialVault
{
public:
    virtual ~CredentialVault() = default;

    static QString gmailRefreshTokenKind(const QString &clientId);
    static QString legacyGmailRefreshTokenKind();
    static QString purelyMailPasswordKind();

    virtual bool store(const QString &accountId,
                       const QString &kind,
                       const QString &secret,
                       QString *error = nullptr) = 0;
    virtual bool load(const QString &accountId,
                      const QString &kind,
                      QString *secret,
                      bool *found,
                      QString *error = nullptr) = 0;
    virtual bool remove(const QString &accountId,
                        const QString &kind,
                        QString *error = nullptr) = 0;
    virtual bool removeAllForAccount(const QString &accountId,
                                     QString *error = nullptr) = 0;
};

class SecretServiceCredentialVault final : public CredentialVault
{
public:
    bool store(const QString &accountId,
               const QString &kind,
               const QString &secret,
               QString *error = nullptr) override;
    bool load(const QString &accountId,
              const QString &kind,
              QString *secret,
              bool *found,
              QString *error = nullptr) override;
    bool remove(const QString &accountId,
                const QString &kind,
                QString *error = nullptr) override;
    bool removeAllForAccount(const QString &accountId,
                             QString *error = nullptr) override;
};
