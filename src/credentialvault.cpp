#include <libsecret/secret.h>

#include "credentialvault.h"

#include <QCryptographicHash>

#include <memory>

namespace {

const SecretSchema *credentialSchema()
{
    static const std::unique_ptr<SecretSchema, decltype(&secret_schema_unref)> schema(
        secret_schema_new(
            "com.github.t1nkieplayz.Vela.Credentials",
            SECRET_SCHEMA_NONE,
            "account_id", SECRET_SCHEMA_ATTRIBUTE_STRING,
            "kind", SECRET_SCHEMA_ATTRIBUTE_STRING,
            nullptr),
        secret_schema_unref);
    return schema.get();
}

bool validAttributes(const QString &accountId, const QString &kind, QString *error)
{
    if (!accountId.trimmed().isEmpty() && !kind.trimmed().isEmpty()) {
        return true;
    }
    if (error) {
        *error = QStringLiteral("Credential account ID and type must not be empty.");
    }
    return false;
}

QString errorText(GError *error)
{
    if (!error) {
        return QStringLiteral("Secret Service operation failed.");
    }
    const QString text = QString::fromUtf8(error->message);
    g_error_free(error);
    return text;
}

} // namespace

QString CredentialVault::gmailRefreshTokenKind(const QString &clientId)
{
    if (clientId.trimmed().isEmpty()) {
        return {};
    }
    const QByteArray digest = QCryptographicHash::hash(
        clientId.trimmed().toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("gmail-refresh-token-client-%1").arg(QString::fromLatin1(digest));
}

QString CredentialVault::legacyGmailRefreshTokenKind()
{
    return QStringLiteral("gmail-refresh-token");
}

QString CredentialVault::purelyMailPasswordKind()
{
    return QStringLiteral("purelymail-mailbox-password");
}

bool SecretServiceCredentialVault::store(const QString &accountId,
                                         const QString &kind,
                                         const QString &secret,
                                         QString *error)
{
    if (!validAttributes(accountId, kind, error)) {
        return false;
    }
    if (secret.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Refusing to store an empty credential.");
        }
        return false;
    }

    const QByteArray id = accountId.toUtf8();
    const QByteArray type = kind.toUtf8();
    const QByteArray value = secret.toUtf8();
    GError *serviceError = nullptr;
    const gboolean stored = secret_password_store_sync(
        credentialSchema(),
        SECRET_COLLECTION_DEFAULT,
        "Vela account credential",
        value.constData(),
        nullptr,
        &serviceError,
        "account_id", id.constData(),
        "kind", type.constData(),
        nullptr);
    if (!stored) {
        if (error) {
            *error = errorText(serviceError);
        } else if (serviceError) {
            g_error_free(serviceError);
        }
        return false;
    }
    return true;
}

bool SecretServiceCredentialVault::load(const QString &accountId,
                                        const QString &kind,
                                        QString *secret,
                                        bool *found,
                                        QString *error)
{
    if (!validAttributes(accountId, kind, error) || !secret || !found) {
        if (error && (secret == nullptr || found == nullptr)) {
            *error = QStringLiteral("Credential result arguments must not be null.");
        }
        return false;
    }

    const QByteArray id = accountId.toUtf8();
    const QByteArray type = kind.toUtf8();
    GError *serviceError = nullptr;
    gchar *value = secret_password_lookup_sync(
        credentialSchema(),
        nullptr,
        &serviceError,
        "account_id", id.constData(),
        "kind", type.constData(),
        nullptr);
    if (serviceError) {
        if (error) {
            *error = errorText(serviceError);
        } else {
            g_error_free(serviceError);
        }
        return false;
    }

    *found = value != nullptr;
    secret->clear();
    if (value) {
        *secret = QString::fromUtf8(value);
        secret_password_free(value);
    }
    return true;
}

bool SecretServiceCredentialVault::remove(const QString &accountId,
                                          const QString &kind,
                                          QString *error)
{
    if (!validAttributes(accountId, kind, error)) {
        return false;
    }

    const QByteArray id = accountId.toUtf8();
    const QByteArray type = kind.toUtf8();
    GError *serviceError = nullptr;
    const gboolean removed = secret_password_clear_sync(
        credentialSchema(),
        nullptr,
        &serviceError,
        "account_id", id.constData(),
        "kind", type.constData(),
        nullptr);
    if (!removed && serviceError) {
        if (error) {
            *error = errorText(serviceError);
        } else {
            g_error_free(serviceError);
        }
        return false;
    }
    return true;
}

bool SecretServiceCredentialVault::removeAllForAccount(const QString &accountId,
                                                       QString *error)
{
    if (accountId.trimmed().isEmpty()) {
        if (error) {
            *error = QStringLiteral("Credential account ID must not be empty.");
        }
        return false;
    }

    const QByteArray id = accountId.toUtf8();
    GError *serviceError = nullptr;
    const gboolean removed = secret_password_clear_sync(
        credentialSchema(),
        nullptr,
        &serviceError,
        "account_id", id.constData(),
        nullptr);
    if (!removed && serviceError) {
        if (error) {
            *error = errorText(serviceError);
        } else {
            g_error_free(serviceError);
        }
        return false;
    }
    return true;
}
