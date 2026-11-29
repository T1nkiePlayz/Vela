#include "mailstore.h"

#include <QRegularExpression>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

namespace {

void assignError(QString *target, const QString &operation, const QSqlError &error)
{
    if (target) {
        *target = QStringLiteral("%1: %2").arg(operation, error.text());
    }
}

void bindMessage(QSqlQuery &query, const QVariantMap &message, int sortOrder)
{
    auto bindText = [&query, &message](const QString &parameter, const QString &key) {
        QString value = message.value(key).toString();
        if (value.isNull()) {
            value = QStringLiteral("");
        }
        query.bindValue(parameter, value);
    };
    query.bindValue(QStringLiteral(":id"), message.value(QStringLiteral("messageId")));
    query.bindValue(QStringLiteral(":sender"), message.value(QStringLiteral("sender")));
    query.bindValue(QStringLiteral(":address"), message.value(QStringLiteral("address")));
    query.bindValue(QStringLiteral(":initials"), message.value(QStringLiteral("initials")));
    query.bindValue(QStringLiteral(":subject"), message.value(QStringLiteral("subject")));
    query.bindValue(QStringLiteral(":preview"), message.value(QStringLiteral("preview")));
    query.bindValue(QStringLiteral(":body"), message.value(QStringLiteral("body")));
    QString fullBody = message.value(QStringLiteral("fullBody")).toString();
    if (fullBody.isNull()) {
        fullBody = QStringLiteral("");
    }
    query.bindValue(QStringLiteral(":full_body"), fullBody);
    query.bindValue(QStringLiteral(":full_body_loaded"),
                    message.value(QStringLiteral("fullBodyLoaded")).toBool());
    query.bindValue(QStringLiteral(":time_label"), message.value(QStringLiteral("time")));
    query.bindValue(QStringLiteral(":folder"), message.value(QStringLiteral("messageFolder")));
    query.bindValue(QStringLiteral(":avatar_color"), message.value(QStringLiteral("avatarColor")));
    query.bindValue(QStringLiteral(":unread"), message.value(QStringLiteral("unread")).toBool());
    query.bindValue(QStringLiteral(":starred"), message.value(QStringLiteral("starred")).toBool());
    query.bindValue(QStringLiteral(":sort_order"), sortOrder);
    bindText(QStringLiteral(":account_id"), QStringLiteral("accountId"));
    bindText(QStringLiteral(":remote_id"), QStringLiteral("remoteId"));
    bindText(QStringLiteral(":received_at"), QStringLiteral("receivedAt"));
}

QString providerName(MailProvider provider)
{
    switch (provider) {
    case MailProvider::Gmail:
        return QStringLiteral("gmail");
    case MailProvider::PurelyMail:
        return QStringLiteral("purelymail");
    }
    return {};
}

bool accountError(QString *error, const QString &message)
{
    if (error) {
        *error = message;
    }
    return false;
}

} // namespace

MailStore::~MailStore()
{
    if (!m_connectionName.isEmpty()) {
        m_database.close();
        m_database = {};
        QSqlDatabase::removeDatabase(m_connectionName);
    }
}

bool MailStore::open(const QString &databasePath, QString *error)
{
    if (databasePath.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The mail database path is empty.");
        }
        return false;
    }

    if (!QDir().mkpath(QFileInfo(databasePath).absolutePath())) {
        if (error) {
            *error = QStringLiteral("Cannot create the mail database directory.");
        }
        return false;
    }

    m_connectionName = QStringLiteral("vela-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    m_database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_database.setDatabaseName(databasePath);
    m_database.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));
    if (!m_database.open()) {
        assignError(error, QStringLiteral("Cannot open the local mail database"), m_database.lastError());
        return false;
    }

    QSqlQuery pragmas(m_database);
    if (!pragmas.exec(QStringLiteral("PRAGMA journal_mode=WAL"))
        || !pragmas.exec(QStringLiteral("PRAGMA synchronous=NORMAL"))
        || !initializeSchema(error)) {
        if (error && error->isEmpty()) {
            assignError(error, QStringLiteral("Cannot configure the local mail database"), pragmas.lastError());
        }
        return false;
    }
    return true;
}

QVariantList MailStore::suggestContacts(const QString &text, int limit) const
{
    QVariantList out;
    const QString needle = text.trimmed();
    if (!m_database.isOpen() || needle.size() < 1) {
        return out;
    }
    QString escaped = needle;
    escaped.replace(u'\\', QStringLiteral("\\\\")).replace(u'%', QStringLiteral("\\%")).replace(u'_', QStringLiteral("\\_"));
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT address, MAX(sender), COUNT(*) AS n FROM messages "
        "WHERE address LIKE :p ESCAPE '\\' OR sender LIKE :p ESCAPE '\\' "
        "GROUP BY lower(address) HAVING address LIKE '%@%' ORDER BY n DESC LIMIT :l"));
    query.bindValue(QStringLiteral(":p"), QLatin1Char('%') + escaped + QLatin1Char('%'));
    query.bindValue(QStringLiteral(":l"), limit);
    if (!query.exec()) {
        return out;
    }
    QSet<QString> seen;
    QSqlQuery people(m_database);
    people.prepare(QStringLiteral(
        "SELECT address, name FROM contacts WHERE address LIKE :p ESCAPE '\\' OR name LIKE :p ESCAPE '\\' "
        "ORDER BY name LIMIT :l"));
    people.bindValue(QStringLiteral(":p"), QLatin1Char('%') + escaped + QLatin1Char('%'));
    people.bindValue(QStringLiteral(":l"), limit);
    if (people.exec()) {
        while (people.next() && out.size() < limit) {
            seen.insert(people.value(0).toString().toLower());
            out.append(QVariantMap{{QStringLiteral("address"), people.value(0).toString()},
                                   {QStringLiteral("name"), people.value(1).toString()}});
        }
    }
    while (query.next() && out.size() < limit) {
        if (seen.contains(query.value(0).toString().toLower())) {
            continue;
        }
        out.append(QVariantMap{{QStringLiteral("address"), query.value(0).toString()},
                               {QStringLiteral("name"), query.value(1).toString()}});
    }
    return out;
}

bool MailStore::loadMessages(QList<QVariantMap> *messages, QString *error) const
{
    if (!m_database.isOpen() || !messages) {
        if (error) {
            *error = QStringLiteral("The local mail database is not ready.");
        }
        return false;
    }

    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT id, sender, address, initials, subject, preview, body, full_body, "
            "full_body_loaded, time_label, "
            "folder, avatar_color, unread, starred, account_id, remote_id, received_at, t.thread_key "
            "FROM messages LEFT JOIN message_threads t ON t.message_id = messages.id "
            "ORDER BY sort_order, messages.rowid"))) {
        assignError(error, QStringLiteral("Cannot read cached messages"), query.lastError());
        return false;
    }

    messages->clear();
    // Messages pruned from the cache take their thread links with them.
    QSqlQuery(m_database).exec(QStringLiteral(
        "DELETE FROM message_threads WHERE message_id NOT IN (SELECT id FROM messages)"));
    while (query.next()) {
        messages->append({
            {QStringLiteral("messageId"), query.value(0)},
            {QStringLiteral("sender"), query.value(1)},
            {QStringLiteral("address"), query.value(2)},
            {QStringLiteral("initials"), query.value(3)},
            {QStringLiteral("subject"), query.value(4)},
            {QStringLiteral("preview"), query.value(5)},
            {QStringLiteral("body"), query.value(6)},
            {QStringLiteral("fullBody"), query.value(7)},
            {QStringLiteral("fullBodyLoaded"), query.value(8).toBool()},
            {QStringLiteral("time"), query.value(9)},
            {QStringLiteral("messageFolder"), query.value(10)},
            {QStringLiteral("avatarColor"), query.value(11)},
            {QStringLiteral("unread"), query.value(12).toBool()},
            {QStringLiteral("starred"), query.value(13).toBool()},
            {QStringLiteral("accountId"), query.value(14)},
            {QStringLiteral("remoteId"), query.value(15)},
            {QStringLiteral("receivedAt"), query.value(16)},
            {QStringLiteral("storedThreadKey"), query.value(17)}
        });
    }
    return true;
}

bool MailStore::addLocalMessage(const QVariantMap &message, QString *error)
{
    QSqlQuery minimum(m_database);
    const int order = minimum.exec(QStringLiteral("SELECT COALESCE(MIN(sort_order), 0) FROM messages"))
            && minimum.next() ? minimum.value(0).toInt() - 1 : 0;
    return saveMessage(message, order, error);
}

QHash<QString, qint64> MailStore::loadSnoozes() const
{
    QHash<QString, qint64> out;
    QSqlQuery query(m_database);
    query.exec(QStringLiteral("DELETE FROM snoozes WHERE message_id NOT IN (SELECT id FROM messages)"));
    if (query.exec(QStringLiteral("SELECT message_id, until FROM snoozes"))) {
        while (query.next()) {
            out.insert(query.value(0).toString(), query.value(1).toLongLong());
        }
    }
    return out;
}

bool MailStore::setSnooze(const QString &messageId, qint64 untilMs)
{
    QSqlQuery query(m_database);
    if (untilMs <= 0) {
        query.prepare(QStringLiteral("DELETE FROM snoozes WHERE message_id=:id"));
    } else {
        query.prepare(QStringLiteral("INSERT OR REPLACE INTO snoozes (message_id, until) VALUES (:id, :until)"));
        query.bindValue(QStringLiteral(":until"), untilMs);
    }
    query.bindValue(QStringLiteral(":id"), messageId);
    return query.exec();
}

QVariantMap MailStore::unsubscribeFor(const QString &messageId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT value, post FROM list_unsub WHERE message_id=:id"));
    query.bindValue(QStringLiteral(":id"), messageId);
    if (!query.exec() || !query.next()) {
        return {};
    }
    return {{QStringLiteral("value"), query.value(0).toString()},
            {QStringLiteral("post"), query.value(1).toString()}};
}

int MailStore::removeRemoteMessages(const QString &accountId, const QStringList &remoteIds)
{
    int removed = 0;
    for (const QString &remoteId : remoteIds) {
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("DELETE FROM messages WHERE account_id=:a AND remote_id=:r AND remote_id<>''"));
        query.bindValue(QStringLiteral(":a"), accountId);
        query.bindValue(QStringLiteral(":r"), remoteId);
        if (query.exec()) {
            removed += query.numRowsAffected();
        }
    }
    QSqlQuery cleanup(m_database);
    cleanup.exec(QStringLiteral("DELETE FROM list_unsub WHERE message_id NOT IN (SELECT id FROM messages)"));
    return removed;
}

int MailStore::pruneInboxMissing(const QString &accountId, const QSet<QString> &serverIds)
{
    QSqlQuery select(m_database);
    select.prepare(QStringLiteral(
        "SELECT remote_id FROM messages WHERE account_id=:a AND folder='inbox' AND remote_id<>''"));
    select.bindValue(QStringLiteral(":a"), accountId);
    QStringList gone;
    if (select.exec()) {
        while (select.next()) {
            if (!serverIds.contains(select.value(0).toString())) {
                gone << select.value(0).toString();
            }
        }
    }
    return removeRemoteMessages(accountId, gone);
}

int MailStore::pruneFolderMissing(const QString &accountId, const QString &prefix,
                                 const QSet<QString> &serverIds)
{
    QSqlQuery select(m_database);
    select.prepare(QStringLiteral(
        "SELECT remote_id FROM messages WHERE account_id=:a AND remote_id GLOB :p"));
    select.bindValue(QStringLiteral(":a"), accountId);
    select.bindValue(QStringLiteral(":p"), prefix + QStringLiteral("[0-9]*"));
    QStringList gone;
    if (select.exec()) {
        while (select.next()) {
            if (!serverIds.contains(select.value(0).toString())) {
                gone << select.value(0).toString();
            }
        }
    }
    return removeRemoteMessages(accountId, gone);
}

int MailStore::dropMovedCopies(const QString &accountId, const QString &folder,
                               const QList<QPair<QString, QString>> &subjectAddress)
{
    int removed = 0;
    for (const auto &pair : subjectAddress) {
        QSqlQuery drop(m_database);
        drop.prepare(QStringLiteral(
            "DELETE FROM messages WHERE id = (SELECT id FROM messages WHERE account_id=:a AND folder=:f "
            "AND remote_id GLOB '[0-9]*' AND subject=:s AND address=:d LIMIT 1)"));
        drop.bindValue(QStringLiteral(":a"), accountId);
        drop.bindValue(QStringLiteral(":f"), folder);
        drop.bindValue(QStringLiteral(":s"), pair.first);
        drop.bindValue(QStringLiteral(":d"), pair.second);
        if (drop.exec()) {
            removed += drop.numRowsAffected();
        }
    }
    return removed;
}

bool MailStore::saveContacts(const QList<QVariantMap> &contacts)
{
    if (!m_database.transaction()) {
        return false;
    }
    for (const QVariantMap &contact : contacts) {
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("INSERT OR REPLACE INTO contacts (address, name) VALUES (:a, :n)"));
        query.bindValue(QStringLiteral(":a"), contact.value(QStringLiteral("address")));
        query.bindValue(QStringLiteral(":n"), contact.value(QStringLiteral("name")));
        if (!query.exec()) {
            m_database.rollback();
            return false;
        }
    }
    return m_database.commit();
}

bool MailStore::deleteLocalMessage(const QString &messageId)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM messages WHERE id=:id AND remote_id=''"));
    query.bindValue(QStringLiteral(":id"), messageId);
    return query.exec() && query.numRowsAffected() == 1;
}

bool MailStore::saveMessages(const QList<QVariantMap> &messages, QString *error)
{
    if (!m_database.isOpen()) {
        if (error) {
            *error = QStringLiteral("The local mail database is not open.");
        }
        return false;
    }
    if (!m_database.transaction()) {
        assignError(error, QStringLiteral("Cannot start mail cache transaction"), m_database.lastError());
        return false;
    }

    for (qsizetype i = 0; i < messages.size(); ++i) {
        if (!insertOrUpdateMessage(messages.at(i), static_cast<int>(i), error)) {
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        assignError(error, QStringLiteral("Cannot commit mail cache transaction"), m_database.lastError());
        m_database.rollback();
        return false;
    }
    return true;
}

bool MailStore::saveMessage(const QVariantMap &message, int sortOrder, QString *error)
{
    if (!m_database.isOpen()) {
        if (error) {
            *error = QStringLiteral("The local mail database is not open.");
        }
        return false;
    }
    if (!m_database.transaction()) {
        assignError(error, QStringLiteral("Cannot start mail cache transaction"), m_database.lastError());
        return false;
    }

    const QString id = message.value(QStringLiteral("messageId")).toString();
    QSqlQuery exists(m_database);
    exists.prepare(QStringLiteral("SELECT 1 FROM messages WHERE id = :id"));
    exists.bindValue(QStringLiteral(":id"), id);
    if (!exists.exec()) {
        assignError(error, QStringLiteral("Cannot inspect cached message"), exists.lastError());
        m_database.rollback();
        return false;
    }
    const bool isNew = !exists.next();
    if (isNew) {
        QSqlQuery shift(m_database);
        shift.prepare(QStringLiteral("UPDATE messages SET sort_order = sort_order + 1 WHERE sort_order >= :position"));
        shift.bindValue(QStringLiteral(":position"), sortOrder);
        if (!shift.exec()) {
            assignError(error, QStringLiteral("Cannot order cached messages"), shift.lastError());
            m_database.rollback();
            return false;
        }
    }

    if (!insertOrUpdateMessage(message, sortOrder, error)) {
        m_database.rollback();
        return false;
    }
    if (!m_database.commit()) {
        assignError(error, QStringLiteral("Cannot commit cached message"), m_database.lastError());
        m_database.rollback();
        return false;
    }
    return true;
}

bool MailStore::enqueueAction(const QString &accountId, const QString &remoteId, const QString &kind,
                              bool value)
{
    if (!m_database.isOpen() || accountId.isEmpty() || remoteId.isEmpty() || kind.isEmpty()) {
        return false;
    }
    QSqlQuery del(m_database);
    del.prepare(QStringLiteral("DELETE FROM pending_actions WHERE account_id=:a AND remote_id=:r AND kind=:k"));
    del.bindValue(QStringLiteral(":a"), accountId);
    del.bindValue(QStringLiteral(":r"), remoteId);
    del.bindValue(QStringLiteral(":k"), kind);
    del.exec();
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO pending_actions (account_id, remote_id, kind, value, attempts) VALUES (:a, :r, :k, :v, 0)"));
    query.bindValue(QStringLiteral(":a"), accountId);
    query.bindValue(QStringLiteral(":r"), remoteId);
    query.bindValue(QStringLiteral(":k"), kind);
    query.bindValue(QStringLiteral(":v"), value ? 1 : 0);
    return query.exec();
}

QList<QVariantMap> MailStore::loadActions(const QString &accountId) const
{
    QList<QVariantMap> out;
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT seq, remote_id, kind, value FROM pending_actions WHERE account_id=:a ORDER BY seq LIMIT 200"));
    query.bindValue(QStringLiteral(":a"), accountId);
    if (query.exec()) {
        while (query.next()) {
            out.append({{QStringLiteral("seq"), query.value(0).toLongLong()},
                        {QStringLiteral("remoteId"), query.value(1).toString()},
                        {QStringLiteral("kind"), query.value(2).toString()},
                        {QStringLiteral("value"), query.value(3).toInt() != 0}});
        }
    }
    return out;
}

QStringList MailStore::accountsWithActions() const
{
    QStringList out;
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT DISTINCT account_id FROM pending_actions"))) {
        while (query.next()) {
            out << query.value(0).toString();
        }
    }
    return out;
}

void MailStore::removeAction(qint64 seq)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM pending_actions WHERE seq=:s"));
    query.bindValue(QStringLiteral(":s"), seq);
    query.exec();
}

void MailStore::failAction(qint64 seq)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE pending_actions SET attempts=attempts+1 WHERE seq=:s"));
    query.bindValue(QStringLiteral(":s"), seq);
    query.exec();
    QSqlQuery drop(m_database);
    drop.exec(QStringLiteral("DELETE FROM pending_actions WHERE attempts >= 5"));
}

int MailStore::messageCountForAccount(const QString &accountId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT COUNT(*) FROM messages WHERE account_id = :a"));
    query.bindValue(QStringLiteral(":a"), accountId);
    return query.exec() && query.next() ? query.value(0).toInt() : 0;
}

bool MailStore::hasMessage(const QString &messageId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT 1 FROM messages WHERE id = :id"));
    query.bindValue(QStringLiteral(":id"), messageId);
    return query.exec() && query.next();
}

bool MailStore::saveInsights(const QString &messageId, const QString &json)
{
    if (!m_database.isOpen() || messageId.isEmpty() || json.size() > 3 * 1024 * 1024) {
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO message_insights (message_id, json) VALUES (:id, :json) "
        "ON CONFLICT(message_id) DO UPDATE SET json = excluded.json"));
    query.bindValue(QStringLiteral(":id"), messageId);
    query.bindValue(QStringLiteral(":json"), json);
    return query.exec();
}

QString MailStore::loadInsights(const QString &messageId) const
{
    if (!m_database.isOpen()) {
        return {};
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT json FROM message_insights WHERE message_id = :id"));
    query.bindValue(QStringLiteral(":id"), messageId);
    return query.exec() && query.next() ? query.value(0).toString() : QString{};
}

bool MailStore::saveFullBody(const QString &messageId,
                             const QString &accountId,
                             const QString &remoteId,
                             const QString &fullBody,
                             QString *error)
{
    if (!m_database.isOpen() || messageId.trimmed().isEmpty()
        || accountId.trimmed().isEmpty() || remoteId.trimmed().isEmpty()) {
        return accountError(error, QStringLiteral("A cached message and its account IDs are required."));
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE messages SET full_body = :full_body, full_body_loaded = 1 "
        "WHERE id = :id AND account_id = :account_id AND remote_id = :remote_id"));
    query.bindValue(QStringLiteral(":full_body"), fullBody);
    query.bindValue(QStringLiteral(":id"), messageId);
    query.bindValue(QStringLiteral(":account_id"), accountId);
    query.bindValue(QStringLiteral(":remote_id"), remoteId);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot cache the full message body"), query.lastError());
        return false;
    }
    if (query.numRowsAffected() == 0) {
        return accountError(error, QStringLiteral("The message is no longer available in the local cache."));
    }
    return true;
}

bool MailStore::loadAccounts(QList<MailAccount> *accounts, QString *error) const
{
    if (!m_database.isOpen() || !accounts) {
        return accountError(error, QStringLiteral("The local mail database is not ready."));
    }

    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT id, provider, email, display_name, oauth_client_id, "
            "oauth_credential_client_id, enabled, created_at "
            "FROM accounts ORDER BY created_at, id"))) {
        assignError(error, QStringLiteral("Cannot read mail accounts"), query.lastError());
        return false;
    }

    QList<MailAccount> loadedAccounts;
    while (query.next()) {
        MailAccount account;
        account.id = query.value(0).toString();
        const QString provider = query.value(1).toString();
        if (provider == QStringLiteral("gmail")) {
            account.provider = MailProvider::Gmail;
        } else if (provider == QStringLiteral("purelymail")) {
            account.provider = MailProvider::PurelyMail;
        } else {
            return accountError(error, QStringLiteral("The mail database contains an unsupported account provider."));
        }
        account.email = query.value(2).toString();
        account.displayName = query.value(3).toString();
        account.oauthClientId = query.value(4).toString();
        account.oauthCredentialClientId = query.value(5).toString();
        account.enabled = query.value(6).toBool();
        account.createdAt = query.value(7).toString();

        QSqlQuery identities(m_database);
        identities.prepare(QStringLiteral(
            "SELECT email, is_default FROM account_identities "
            "WHERE account_id = :account_id ORDER BY position"));
        identities.bindValue(QStringLiteral(":account_id"), account.id);
        if (!identities.exec()) {
            assignError(error, QStringLiteral("Cannot read sender identities"), identities.lastError());
            return false;
        }
        while (identities.next()) {
            const QString identity = identities.value(0).toString();
            account.fromIdentities.append(identity);
            if (identities.value(1).toBool()) {
                account.defaultFrom = identity;
            }
        }
        loadedAccounts.append(account);
    }

    *accounts = loadedAccounts;
    return true;
}

bool MailStore::saveAccount(const MailAccount &account, QString *error)
{
    if (!m_database.isOpen()) {
        return accountError(error, QStringLiteral("The local mail database is not open."));
    }
    const QString provider = providerName(account.provider);
    const QString accountId = account.id.trimmed();
    const QString email = account.email.trimmed();
    if (accountId.isEmpty() || provider.isEmpty() || email.isEmpty()) {
        return accountError(error, QStringLiteral("An account ID, supported provider, and email address are required."));
    }

    QStringList identities;
    QSet<QString> seenIdentities;
    for (const QString &identity : account.fromIdentities) {
        const QString normalized = identity.trimmed();
        if (normalized.isEmpty()) {
            continue;
        }
        const QString key = normalized.toCaseFolded();
        if (!seenIdentities.contains(key)) {
            seenIdentities.insert(key);
            identities.append(normalized);
        }
    }
    if (!seenIdentities.contains(email.toCaseFolded())) {
        identities.prepend(email);
        seenIdentities.insert(email.toCaseFolded());
    }
    const QString defaultFrom = account.defaultFrom.trimmed().isEmpty()
                                    ? email
                                    : account.defaultFrom.trimmed();
    if (!seenIdentities.contains(defaultFrom.toCaseFolded())) {
        return accountError(error, QStringLiteral("The default sender must be one of this account's configured identities."));
    }

    if (!m_database.transaction()) {
        assignError(error, QStringLiteral("Cannot start account transaction"), m_database.lastError());
        return false;
    }
    QSqlQuery save(m_database);
    save.prepare(QStringLiteral(
        "INSERT INTO accounts (id, provider, email, display_name, oauth_client_id, "
        "oauth_credential_client_id, enabled, created_at) "
        "VALUES (:id, :provider, :email, :display_name, :oauth_client_id, "
        ":oauth_credential_client_id, :enabled, :created_at) "
        "ON CONFLICT(id) DO UPDATE SET provider=excluded.provider, email=excluded.email, "
        "display_name=excluded.display_name, oauth_client_id=excluded.oauth_client_id, "
        "oauth_credential_client_id=excluded.oauth_credential_client_id, enabled=excluded.enabled"));
    save.bindValue(QStringLiteral(":id"), accountId);
    save.bindValue(QStringLiteral(":provider"), provider);
    save.bindValue(QStringLiteral(":email"), email);
    const QString displayName = account.displayName.trimmed();
    save.bindValue(QStringLiteral(":display_name"),
                   displayName.isNull() ? QStringLiteral("") : displayName);
    const QString oauthClientId = account.provider == MailProvider::Gmail
                                      ? account.oauthClientId.trimmed()
                                      : QStringLiteral("");
    save.bindValue(QStringLiteral(":oauth_client_id"),
                   oauthClientId.isNull() ? QStringLiteral("") : oauthClientId);
    const QString oauthCredentialClientId = account.provider == MailProvider::Gmail
                                                ? account.oauthCredentialClientId.trimmed()
                                                : QStringLiteral("");
    save.bindValue(QStringLiteral(":oauth_credential_client_id"),
                   oauthCredentialClientId.isNull()
                       ? QStringLiteral("")
                       : oauthCredentialClientId);
    save.bindValue(QStringLiteral(":enabled"), account.enabled);
    save.bindValue(QStringLiteral(":created_at"),
                   account.createdAt.isEmpty()
                       ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
                       : account.createdAt);
    if (!save.exec()) {
        assignError(error, QStringLiteral("Cannot save mail account"), save.lastError());
        m_database.rollback();
        return false;
    }

    QSqlQuery removeIdentities(m_database);
    removeIdentities.prepare(QStringLiteral("DELETE FROM account_identities WHERE account_id = :account_id"));
    removeIdentities.bindValue(QStringLiteral(":account_id"), accountId);
    if (!removeIdentities.exec()) {
        assignError(error, QStringLiteral("Cannot update sender identities"), removeIdentities.lastError());
        m_database.rollback();
        return false;
    }

    QSqlQuery saveIdentity(m_database);
    saveIdentity.prepare(QStringLiteral(
        "INSERT INTO account_identities (account_id, email, is_default, position) "
        "VALUES (:account_id, :email, :is_default, :position)"));
    for (qsizetype i = 0; i < identities.size(); ++i) {
        const QString identity = identities.at(i);
        saveIdentity.bindValue(QStringLiteral(":account_id"), accountId);
        saveIdentity.bindValue(QStringLiteral(":email"), identity);
        saveIdentity.bindValue(QStringLiteral(":is_default"),
                                identity.compare(defaultFrom, Qt::CaseInsensitive) == 0);
        saveIdentity.bindValue(QStringLiteral(":position"), static_cast<int>(i));
        if (!saveIdentity.exec()) {
            assignError(error, QStringLiteral("Cannot save sender identity"), saveIdentity.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        assignError(error, QStringLiteral("Cannot commit account transaction"), m_database.lastError());
        m_database.rollback();
        return false;
    }
    return true;
}

bool MailStore::removeAccount(const QString &accountId, QString *error)
{
    if (!m_database.isOpen() || accountId.trimmed().isEmpty()) {
        return accountError(error, QStringLiteral("A valid account ID and open mail database are required."));
    }
    if (!m_database.transaction()) {
        assignError(error, QStringLiteral("Cannot start account removal transaction"), m_database.lastError());
        return false;
    }

    QSqlQuery removeIdentities(m_database);
    removeIdentities.prepare(QStringLiteral("DELETE FROM account_identities WHERE account_id = :account_id"));
    removeIdentities.bindValue(QStringLiteral(":account_id"), accountId);
    if (!removeIdentities.exec()) {
        assignError(error, QStringLiteral("Cannot remove sender identities"), removeIdentities.lastError());
        m_database.rollback();
        return false;
    }

    QSqlQuery removeSyncState(m_database);
    {
        QSqlQuery removeFolders(m_database);
        removeFolders.prepare(QStringLiteral("DELETE FROM folder_sync_state WHERE account_id = :account_id"));
        removeFolders.bindValue(QStringLiteral(":account_id"), accountId);
        removeFolders.exec();
    }
    removeSyncState.prepare(QStringLiteral("DELETE FROM account_sync_state WHERE account_id = :account_id"));
    removeSyncState.bindValue(QStringLiteral(":account_id"), accountId);
    if (!removeSyncState.exec()) {
        assignError(error, QStringLiteral("Cannot remove account sync state"), removeSyncState.lastError());
        m_database.rollback();
        return false;
    }

    QSqlQuery remove(m_database);
    remove.prepare(QStringLiteral("DELETE FROM accounts WHERE id = :account_id"));
    remove.bindValue(QStringLiteral(":account_id"), accountId);
    if (!remove.exec()) {
        assignError(error, QStringLiteral("Cannot remove mail account"), remove.lastError());
        m_database.rollback();
        return false;
    }
    if (remove.numRowsAffected() == 0) {
        accountError(error, QStringLiteral("The mail account does not exist."));
        m_database.rollback();
        return false;
    }
    if (!m_database.commit()) {
        assignError(error, QStringLiteral("Cannot commit account removal"), m_database.lastError());
        m_database.rollback();
        return false;
    }
    return true;
}

bool MailStore::enqueueOutbox(const QVariantMap &item, QString *error)
{
    if (!m_database.isOpen()) {
        return accountError(error, QStringLiteral("The mail database is not open."));
    }
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO outbox (id, account_id, message_id, recipients, envelope_from, subject, rfc822, "
        "state, created_at, updated_at, send_at) VALUES (:id, :account, :mid, :rcpt, :from, :subject, :raw, "
        "'queued', :now, :now, :sendAt)"));
    query.bindValue(QStringLiteral(":sendAt"), item.value(QStringLiteral("sendAt")).toLongLong());
    query.bindValue(QStringLiteral(":id"), item.value(QStringLiteral("id")));
    query.bindValue(QStringLiteral(":account"), item.value(QStringLiteral("accountId")));
    query.bindValue(QStringLiteral(":mid"), item.value(QStringLiteral("messageId")));
    query.bindValue(QStringLiteral(":rcpt"), item.value(QStringLiteral("recipients")).toStringList().join(u'\n'));
    query.bindValue(QStringLiteral(":from"), item.value(QStringLiteral("envelopeFrom")));
    query.bindValue(QStringLiteral(":subject"), item.value(QStringLiteral("subject")));
    query.bindValue(QStringLiteral(":raw"), item.value(QStringLiteral("rfc822")).toByteArray());
    query.bindValue(QStringLiteral(":now"), now);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot queue the outgoing message"), query.lastError());
        return false;
    }
    return true;
}

bool MailStore::loadOutbox(const QString &id, QVariantMap *item, QString *error) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT account_id, message_id, recipients, envelope_from, subject, rfc822, state, attempts "
        "FROM outbox WHERE id = :id"));
    query.bindValue(QStringLiteral(":id"), id);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot read the outbox"), query.lastError());
        return false;
    }
    if (!query.next()) {
        return accountError(error, QStringLiteral("The outgoing message no longer exists."));
    }
    *item = {
        {QStringLiteral("id"), id},
        {QStringLiteral("accountId"), query.value(0)},
        {QStringLiteral("messageId"), query.value(1)},
        {QStringLiteral("recipients"), query.value(2).toString().split(u'\n', Qt::SkipEmptyParts)},
        {QStringLiteral("envelopeFrom"), query.value(3)},
        {QStringLiteral("subject"), query.value(4)},
        {QStringLiteral("rfc822"), query.value(5)},
        {QStringLiteral("state"), query.value(6)},
        {QStringLiteral("attempts"), query.value(7)}
    };
    return true;
}

QStringList MailStore::outboxIdsInState(const QString &state) const
{
    QStringList ids;
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id FROM outbox WHERE state = :s ORDER BY created_at"));
    query.bindValue(QStringLiteral(":s"), state);
    if (query.exec()) {
        while (query.next()) {
            ids << query.value(0).toString();
        }
    }
    return ids;
}

bool MailStore::setOutboxState(const QString &id, const QString &state, const QString &errorText,
                               const QString &remoteId, bool countAttempt, QString *error)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE outbox SET state = :s, error = :e, remote_id = CASE WHEN :r = '' THEN remote_id ELSE :r END, "
        "attempts = attempts + :a, updated_at = :now WHERE id = :id"));
    query.bindValue(QStringLiteral(":s"), state);
    query.bindValue(QStringLiteral(":e"), errorText);
    query.bindValue(QStringLiteral(":r"), remoteId);
    query.bindValue(QStringLiteral(":a"), countAttempt ? 1 : 0);
    query.bindValue(QStringLiteral(":now"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    query.bindValue(QStringLiteral(":id"), id);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot update the outbox"), query.lastError());
        return false;
    }
    return true;
}

qint64 MailStore::outboxSendAt(const QString &id) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT send_at FROM outbox WHERE id=:id"));
    query.bindValue(QStringLiteral(":id"), id);
    return query.exec() && query.next() ? query.value(0).toLongLong() : 0;
}

QList<QVariantMap> MailStore::scheduledOutbox() const
{
    QList<QVariantMap> items;
    QSqlQuery query(m_database);
    if (query.exec(QStringLiteral("SELECT id, subject, send_at, recipients FROM outbox "
                                  "WHERE state='queued' AND send_at > 0 ORDER BY send_at"))) {
        while (query.next()) {
            items.append({{QStringLiteral("id"), query.value(0)},
                          {QStringLiteral("subject"), query.value(1)},
                          {QStringLiteral("at"), query.value(2).toLongLong()},
                          {QStringLiteral("to"), query.value(3).toString().replace(u'\n', QStringLiteral(", "))}});
        }
    }
    return items;
}

bool MailStore::rescheduleQueuedOutbox(const QString &id, qint64 sendAtMs)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE outbox SET send_at=:t WHERE id=:id AND state='queued'"));
    query.bindValue(QStringLiteral(":t"), sendAtMs);
    query.bindValue(QStringLiteral(":id"), id);
    return query.exec() && query.numRowsAffected() == 1;
}

bool MailStore::cancelQueuedOutbox(const QString &id)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM outbox WHERE id=:id AND state='queued'"));
    query.bindValue(QStringLiteral(":id"), id);
    return query.exec() && query.numRowsAffected() == 1;
}

bool MailStore::recoverInterruptedSends(QString *error)
{
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "UPDATE outbox SET state='uncertain', error='Vela stopped while this message was being sent; "
            "it may or may not have been delivered. Check your Sent folder.' WHERE state='sending'"))) {
        assignError(error, QStringLiteral("Cannot recover interrupted sends"), query.lastError());
        return false;
    }
    return true;
}

int MailStore::dropLocalSentCopies(const QString &accountId, const QStringList &subjects)
{
    int removed = 0;
    for (const QString &subject : subjects) {
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral(
            "DELETE FROM messages WHERE id = (SELECT id FROM messages WHERE account_id = :a "
            "AND folder = 'sent' AND remote_id = '' AND subject = :s LIMIT 1)"));
        query.bindValue(QStringLiteral(":a"), accountId);
        query.bindValue(QStringLiteral(":s"), subject);
        if (query.exec()) {
            removed += query.numRowsAffected() > 0 ? 1 : 0;
        }
    }
    return removed;
}

bool MailStore::loadSyncState(const QString &accountId, MailSyncState *state, QString *error) const
{
    if (!m_database.isOpen() || !state || accountId.trimmed().isEmpty()) {
        return accountError(error, QStringLiteral("A valid account and open mail database are required."));
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT cursor, uid_validity FROM account_sync_state WHERE account_id = :account_id"));
    query.bindValue(QStringLiteral(":account_id"), accountId);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot read account sync state"), query.lastError());
        return false;
    }
    *state = {};
    if (query.next()) {
        state->cursor = query.value(0).toString();
        state->uidValidity = query.value(1).toString();
    }
    QSqlQuery folders(m_database);
    folders.prepare(QStringLiteral(
        "SELECT folder, cursor, validity FROM folder_sync_state WHERE account_id = :account_id"));
    folders.bindValue(QStringLiteral(":account_id"), accountId);
    if (folders.exec()) {
        while (folders.next()) {
            state->folders.insert(folders.value(0).toString(),
                                  {folders.value(1).toString(), folders.value(2).toString()});
        }
    }
    return true;
}

bool MailStore::applySyncBatch(const QString &accountId,
                               const QList<QVariantMap> &messages,
                               const MailSyncState &state,
                               QString *error)
{
    if (!m_database.isOpen() || accountId.trimmed().isEmpty()) {
        return accountError(error, QStringLiteral("A valid account and open mail database are required."));
    }
    if (!m_database.transaction()) {
        assignError(error, QStringLiteral("Cannot start synchronized mail transaction"), m_database.lastError());
        return false;
    }

    QSqlQuery accountExists(m_database);
    accountExists.prepare(QStringLiteral("SELECT 1 FROM accounts WHERE id = :account_id"));
    accountExists.bindValue(QStringLiteral(":account_id"), accountId);
    if (!accountExists.exec()) {
        assignError(error, QStringLiteral("Cannot verify synchronized account"), accountExists.lastError());
        m_database.rollback();
        return false;
    }
    if (!accountExists.next()) {
        accountError(error, QStringLiteral("The account was removed before its sync results could be saved."));
        m_database.rollback();
        return false;
    }
    accountExists.finish();

    for (const QString &folder : state.resetFolders) {
        // UIDVALIDITY changed: every cached UID of that folder is meaningless now.
        static const QHash<QString, QString> patterns{{QStringLiteral("inbox"), QStringLiteral("[0-9]*")},
                                                      {QStringLiteral("sent"), QStringLiteral("S[0-9]*")},
                                                      {QStringLiteral("archive"), QStringLiteral("A[0-9]*")},
                                                      {QStringLiteral("trash"), QStringLiteral("T[0-9]*")},
                                                      {QStringLiteral("junk"), QStringLiteral("J[0-9]*")}};
        if (!patterns.contains(folder)) {
            continue;
        }
        QSqlQuery reset(m_database);
        reset.prepare(QStringLiteral("DELETE FROM messages WHERE account_id=:a AND remote_id GLOB :p"));
        reset.bindValue(QStringLiteral(":a"), accountId);
        reset.bindValue(QStringLiteral(":p"), patterns.value(folder));
        if (!reset.exec()) {
            assignError(error, QStringLiteral("Cannot reset a folder after a UIDVALIDITY change"), reset.lastError());
            m_database.rollback();
            return false;
        }
    }

    QSqlQuery minimumOrder(m_database);
    if (!minimumOrder.exec(QStringLiteral("SELECT COALESCE(MIN(sort_order), 0) FROM messages"))
        || !minimumOrder.next()) {
        assignError(error, QStringLiteral("Cannot determine synchronized message order"),
                    minimumOrder.lastError());
        m_database.rollback();
        return false;
    }
    int nextOrder = minimumOrder.value(0).toInt() - 1;
    minimumOrder.finish();
    for (qsizetype i = messages.size(); i > 0; --i) {
        QVariantMap message = messages.at(i - 1);
        if (message.value(QStringLiteral("accountId")).toString() != accountId
            || message.value(QStringLiteral("remoteId")).toString().isEmpty()
            || message.value(QStringLiteral("messageId")).toString().isEmpty()) {
            accountError(error, QStringLiteral("A synchronized message is missing its account or remote ID."));
            m_database.rollback();
            return false;
        }

        QSqlQuery exists(m_database);
        exists.prepare(QStringLiteral(
            "SELECT sort_order, unread, starred, full_body, full_body_loaded "
            "FROM messages WHERE id = :id"));
        exists.bindValue(QStringLiteral(":id"), message.value(QStringLiteral("messageId")));
        if (!exists.exec()) {
            assignError(error, QStringLiteral("Cannot inspect synchronized message"), exists.lastError());
            m_database.rollback();
            return false;
        }
        int sortOrder = nextOrder--;
        if (exists.next()) {
            sortOrder = exists.value(0).toInt();
            message.insert(QStringLiteral("unread"), exists.value(1).toBool());
            message.insert(QStringLiteral("starred"), exists.value(2).toBool());
            message.insert(QStringLiteral("fullBody"), exists.value(3).toString());
            message.insert(QStringLiteral("fullBodyLoaded"), exists.value(4).toBool());
        }
        exists.finish();
        if (!insertOrUpdateMessage(message, sortOrder, error)) {
            m_database.rollback();
            return false;
        }
    }

    QSqlQuery saveState(m_database);
    saveState.prepare(QStringLiteral(
        "INSERT INTO account_sync_state (account_id, cursor, uid_validity, last_synced_at) "
        "VALUES (:account_id, :cursor, :uid_validity, :last_synced_at) "
        "ON CONFLICT(account_id) DO UPDATE SET cursor=excluded.cursor, "
        "uid_validity=excluded.uid_validity, last_synced_at=excluded.last_synced_at"));
    saveState.bindValue(QStringLiteral(":account_id"), accountId);
    saveState.bindValue(QStringLiteral(":cursor"),
                        state.cursor.isNull() ? QStringLiteral("") : state.cursor);
    saveState.bindValue(QStringLiteral(":uid_validity"),
                        state.uidValidity.isNull() ? QStringLiteral("") : state.uidValidity);
    saveState.bindValue(QStringLiteral(":last_synced_at"),
                        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    if (!saveState.exec()) {
        assignError(error, QStringLiteral("Cannot save account sync state"), saveState.lastError());
        m_database.rollback();
        return false;
    }
    for (auto it = state.folders.cbegin(); it != state.folders.cend(); ++it) {
        QSqlQuery folderState(m_database);
        folderState.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO folder_sync_state (account_id, folder, cursor, validity) "
            "VALUES (:a, :f, :c, :v)"));
        folderState.bindValue(QStringLiteral(":a"), accountId);
        folderState.bindValue(QStringLiteral(":f"), it.key());
        folderState.bindValue(QStringLiteral(":c"), it.value().cursor);
        folderState.bindValue(QStringLiteral(":v"), it.value().validity);
        if (!folderState.exec()) {
            assignError(error, QStringLiteral("Cannot save folder sync state"), folderState.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (!m_database.commit()) {
        assignError(error, QStringLiteral("Cannot commit synchronized mail"), m_database.lastError());
        m_database.rollback();
        return false;
    }
    return true;
}

bool MailStore::removePreviewMessages(QString *error)
{
    if (!m_database.isOpen()) {
        return accountError(error, QStringLiteral("The local mail database is not open."));
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "DELETE FROM messages WHERE id IN "
        "('maya-launch', 'daniel-notes', 'weekend-plan', 'studio-receipt', "
        "'release-checklist', 'flight-update', 'sent-thanks', 'draft-weekly')"));
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot remove sample preview messages"), query.lastError());
        return false;
    }
    return true;
}

bool MailStore::initializeSchema(QString *error)
{
    QSqlQuery versionQuery(m_database);
    if (!versionQuery.exec(QStringLiteral("PRAGMA user_version")) || !versionQuery.next()) {
        assignError(error, QStringLiteral("Cannot read mail database version"), versionQuery.lastError());
        return false;
    }
    const int version = versionQuery.value(0).toInt();
    if (version > 15) {
        if (error) {
            *error = QStringLiteral("This mail database is newer than this Vela build supports.");
        }
        return false;
    }
    if (version == 0) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start mail database migration"), m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "CREATE TABLE messages ("
                "id TEXT PRIMARY KEY NOT NULL, sender TEXT NOT NULL, address TEXT NOT NULL, "
                "initials TEXT NOT NULL, subject TEXT NOT NULL, preview TEXT NOT NULL, body TEXT NOT NULL, "
                "time_label TEXT NOT NULL, folder TEXT NOT NULL, avatar_color TEXT NOT NULL, "
                "unread INTEGER NOT NULL CHECK(unread IN (0, 1)), "
                "starred INTEGER NOT NULL CHECK(starred IN (0, 1)), sort_order INTEGER NOT NULL, "
                "account_id TEXT NOT NULL DEFAULT '', remote_id TEXT NOT NULL DEFAULT '', "
                "received_at TEXT NOT NULL DEFAULT '')"),
            QStringLiteral("CREATE INDEX messages_folder_order ON messages(folder, sort_order)"),
            QStringLiteral(
                "CREATE TABLE accounts ("
                "id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL CHECK(provider IN ('gmail', 'purelymail')), "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1 "
                "CHECK(enabled IN (0, 1)), created_at TEXT NOT NULL, UNIQUE(provider, email))"),
            QStringLiteral("PRAGMA user_version=1")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot create or migrate mail database"), schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit mail database migration"), m_database.lastError());
            m_database.rollback();
            return false;
        }
    }

    if (version < 2) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start sender identity migration"), m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "CREATE TABLE account_identities ("
                "account_id TEXT NOT NULL, email TEXT NOT NULL, "
                "is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)), "
                "position INTEGER NOT NULL, PRIMARY KEY(account_id, email), "
                "FOREIGN KEY(account_id) REFERENCES accounts(id) ON DELETE CASCADE)"),
            QStringLiteral(
                "INSERT INTO account_identities (account_id, email, is_default, position) "
                "SELECT id, email, 1, 0 FROM accounts"),
            QStringLiteral("PRAGMA user_version=2")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate sender identities"), schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit sender identity migration"), m_database.lastError());
            m_database.rollback();
            return false;
        }
    }

    if (version < 3) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start Gmail client configuration migration"),
                        m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "ALTER TABLE accounts ADD COLUMN oauth_client_id TEXT NOT NULL DEFAULT ''"),
            QStringLiteral("PRAGMA user_version=3")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate Gmail client configuration"),
                            schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit Gmail client configuration migration"),
                        m_database.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (version < 4) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start Gmail credential pairing migration"),
                        m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "ALTER TABLE accounts ADD COLUMN oauth_credential_client_id TEXT NOT NULL DEFAULT ''"),
            QStringLiteral("PRAGMA user_version=4")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate Gmail credential pairing"),
                            schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit Gmail credential pairing migration"),
                        m_database.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (version < 5) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start account sync-state migration"),
                        m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "CREATE TABLE account_sync_state ("
                "account_id TEXT PRIMARY KEY NOT NULL, cursor TEXT NOT NULL DEFAULT '', "
                "uid_validity TEXT NOT NULL DEFAULT '', last_synced_at TEXT NOT NULL)"),
            QStringLiteral("PRAGMA user_version=5")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate account sync state"), schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit account sync-state migration"),
                        m_database.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (version < 6) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start full-message cache migration"),
                        m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        QStringList statements;
        QSqlQuery messagesTable(m_database);
        if (!messagesTable.exec(QStringLiteral(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='messages'"))) {
            assignError(error, QStringLiteral("Cannot inspect the message table for body migration"),
                        messagesTable.lastError());
            m_database.rollback();
            return false;
        }
        if (messagesTable.next()) {
            statements.append(QStringLiteral(
                "ALTER TABLE messages ADD COLUMN full_body TEXT NOT NULL DEFAULT ''"));
            statements.append(QStringLiteral(
                "ALTER TABLE messages ADD COLUMN full_body_loaded INTEGER NOT NULL DEFAULT 0 "
                "CHECK(full_body_loaded IN (0, 1))"));
        }
        messagesTable.finish();
        statements.append(QStringLiteral("PRAGMA user_version=6"));
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate full-message cache"),
                            schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit full-message cache migration"),
                        m_database.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (version < 7) {
        if (!m_database.transaction()) {
            assignError(error, QStringLiteral("Cannot start outbox migration"), m_database.lastError());
            return false;
        }
        QSqlQuery schema(m_database);
        const QStringList statements{
            QStringLiteral(
                "CREATE TABLE outbox ("
                "id TEXT PRIMARY KEY NOT NULL, account_id TEXT NOT NULL, "
                "message_id TEXT NOT NULL, recipients TEXT NOT NULL, envelope_from TEXT NOT NULL, "
                "subject TEXT NOT NULL, rfc822 BLOB NOT NULL, "
                "state TEXT NOT NULL CHECK(state IN ('queued','sending','sent','failed','uncertain')), "
                "error TEXT NOT NULL DEFAULT '', remote_id TEXT NOT NULL DEFAULT '', "
                "attempts INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL, updated_at TEXT NOT NULL)"),
            QStringLiteral("CREATE INDEX outbox_state ON outbox(state)"),
            QStringLiteral("PRAGMA user_version=7")
        };
        for (const QString &statement : statements) {
            if (!schema.exec(statement)) {
                assignError(error, QStringLiteral("Cannot migrate outbox"), schema.lastError());
                m_database.rollback();
                return false;
            }
        }
        if (!m_database.commit()) {
            assignError(error, QStringLiteral("Cannot commit outbox migration"), m_database.lastError());
            m_database.rollback();
            return false;
        }
    }
    if (version < 8) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS message_insights ("
                "message_id TEXT PRIMARY KEY NOT NULL, json TEXT NOT NULL)"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=8"))) {
            assignError(error, QStringLiteral("Cannot migrate message insights"), schema.lastError());
            return false;
        }
        // Best effort: keeps insights from outliving their message.
        schema.exec(QStringLiteral(
            "CREATE TRIGGER IF NOT EXISTS message_insights_cleanup AFTER DELETE ON messages "
            "BEGIN DELETE FROM message_insights WHERE message_id = old.id; END"));
    }
    if (version < 9) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS pending_actions ("
                "seq INTEGER PRIMARY KEY AUTOINCREMENT, account_id TEXT NOT NULL, remote_id TEXT NOT NULL, "
                "kind TEXT NOT NULL, value INTEGER NOT NULL, attempts INTEGER NOT NULL DEFAULT 0)"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=9"))) {
            assignError(error, QStringLiteral("Cannot migrate pending actions"), schema.lastError());
            return false;
        }
    }
    if (version < 10) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral("ALTER TABLE outbox ADD COLUMN send_at INTEGER NOT NULL DEFAULT 0"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=10"))) {
            assignError(error, QStringLiteral("Cannot migrate outbox schedule"), schema.lastError());
            return false;
        }
    }
    if (version < 11) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS snoozes (message_id TEXT PRIMARY KEY, until INTEGER NOT NULL)"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=11"))) {
            assignError(error, QStringLiteral("Cannot migrate snoozes"), schema.lastError());
            return false;
        }
    }
    if (version < 12) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS contacts (address TEXT PRIMARY KEY COLLATE NOCASE, "
                "name TEXT NOT NULL DEFAULT '')"))
            || !schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS list_unsub (message_id TEXT PRIMARY KEY, "
                "value TEXT NOT NULL, post TEXT NOT NULL DEFAULT '')"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=12"))) {
            assignError(error, QStringLiteral("Cannot migrate contacts"), schema.lastError());
            return false;
        }
    }
    if (version < 13) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral("ALTER TABLE account_sync_state ADD COLUMN sent_cursor TEXT NOT NULL DEFAULT ''"))
            || !schema.exec(QStringLiteral("ALTER TABLE account_sync_state ADD COLUMN sent_validity TEXT NOT NULL DEFAULT ''"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=13"))) {
            assignError(error, QStringLiteral("Cannot migrate sent-folder sync state"), schema.lastError());
            return false;
        }
    }
    if (version < 14) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS folder_sync_state (account_id TEXT NOT NULL, folder TEXT NOT NULL, "
                "cursor TEXT NOT NULL DEFAULT '', validity TEXT NOT NULL DEFAULT '', "
                "PRIMARY KEY (account_id, folder))"))
            || !schema.exec(QStringLiteral(
                "INSERT OR IGNORE INTO folder_sync_state (account_id, folder, cursor, validity) "
                "SELECT account_id, 'sent', sent_cursor, sent_validity FROM account_sync_state "
                "WHERE sent_validity <> ''"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=14"))) {
            assignError(error, QStringLiteral("Cannot migrate folder sync state"), schema.lastError());
            return false;
        }
    }
    if (version < 15) {
        QSqlQuery schema(m_database);
        if (!schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS message_threads (message_id TEXT PRIMARY KEY, "
                "thread_key TEXT NOT NULL, rfc_id TEXT NOT NULL DEFAULT '', refs TEXT NOT NULL DEFAULT '')"))
            || !schema.exec(QStringLiteral(
                "CREATE INDEX IF NOT EXISTS message_threads_rfc ON message_threads(rfc_id)"))
            || !schema.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS muted_threads (account_id TEXT NOT NULL, thread_key TEXT NOT NULL, "
                "PRIMARY KEY (account_id, thread_key))"))
            || !schema.exec(QStringLiteral("PRAGMA user_version=15"))) {
            assignError(error, QStringLiteral("Cannot migrate threading"), schema.lastError());
            return false;
        }
    }
    return true;
}

QString MailStore::subjectThreadKey(const QString &accountId, const QString &rawSubject)
{
    static const QRegularExpression prefix(
        QStringLiteral("^\\s*(?:re|fwd?|aw|wg|sv|vs)\\s*(?:\\[\\d+\\])?\\s*:\\s*"),
        QRegularExpression::CaseInsensitiveOption);
    QString subject = rawSubject;
    for (int i = 0; i < 8; ++i) {
        const QString next = QString(subject).remove(prefix);
        if (next == subject) {
            break;
        }
        subject = next;
    }
    subject = subject.simplified().toLower();
    return subject.isEmpty() ? QString() : accountId + QLatin1Char('|') + subject;
}

QString MailStore::computeThreadKey(const QVariantMap &message) const
{
    const QString account = message.value(QStringLiteral("accountId")).toString();
    const QString threadId = message.value(QStringLiteral("threadId")).toString();
    if (!threadId.isEmpty()) {
        return QStringLiteral("g|%1|%2").arg(account, threadId);
    }
    const QString rfc = message.value(QStringLiteral("rfcId")).toString().trimmed();
    static const QRegularExpression idPattern(QStringLiteral("<[^<>\\s]+>"));
    QStringList refs;
    auto links = idPattern.globalMatch(message.value(QStringLiteral("references")).toString() + u' '
                                       + message.value(QStringLiteral("inReplyTo")).toString());
    while (links.hasNext()) {
        refs << links.next().captured();
    }
    if (rfc.isEmpty() && refs.isEmpty()) {
        return {};
    }
    QSqlQuery query(m_database);
    for (qsizetype i = refs.size() - 1; i >= 0; --i) {
        query.prepare(QStringLiteral(
            "SELECT t.thread_key FROM message_threads t JOIN messages m ON m.id = t.message_id "
            "WHERE m.account_id = :a AND t.rfc_id = :r LIMIT 1"));
        query.bindValue(QStringLiteral(":a"), account);
        query.bindValue(QStringLiteral(":r"), refs.at(i));
        if (query.exec() && query.next()) {
            return query.value(0).toString();
        }
    }
    if (!rfc.isEmpty()) { // a reply may have been cached before its original
        query.prepare(QStringLiteral(
            "SELECT t.thread_key FROM message_threads t JOIN messages m ON m.id = t.message_id "
            "WHERE m.account_id = :a AND instr(t.refs, :r) > 0 LIMIT 1"));
        query.bindValue(QStringLiteral(":a"), account);
        query.bindValue(QStringLiteral(":r"), rfc);
        if (query.exec() && query.next()) {
            return query.value(0).toString();
        }
    }
    if (!refs.isEmpty()) {
        const QString bySubject = subjectThreadKey(account, message.value(QStringLiteral("subject")).toString());
        if (!bySubject.isEmpty()) {
            return bySubject;
        }
    }
    return QStringLiteral("m|%1|%2").arg(account, rfc.isEmpty() ? message.value(QStringLiteral("messageId")).toString() : rfc);
}

void MailStore::saveThreadLinks(const QVariantMap &message)
{
    const QString id = message.value(QStringLiteral("messageId")).toString();
    if (message.value(QStringLiteral("threadId")).toString().isEmpty()
        && message.value(QStringLiteral("rfcId")).toString().isEmpty()
        && message.value(QStringLiteral("references")).toString().isEmpty()
        && message.value(QStringLiteral("inReplyTo")).toString().isEmpty()) {
        return;
    }
    QSqlQuery existing(m_database);
    existing.prepare(QStringLiteral("SELECT 1 FROM message_threads WHERE message_id = :id"));
    existing.bindValue(QStringLiteral(":id"), id);
    if (existing.exec() && existing.next()) {
        return; // a message keeps the thread it was first filed under
    }
    QSqlQuery save(m_database);
    save.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO message_threads (message_id, thread_key, rfc_id, refs) "
        "VALUES (:id, :key, :rfc, :refs)"));
    save.bindValue(QStringLiteral(":id"), id);
    save.bindValue(QStringLiteral(":key"), computeThreadKey(message));
    save.bindValue(QStringLiteral(":rfc"), message.value(QStringLiteral("rfcId")).toString().trimmed());
    save.bindValue(QStringLiteral(":refs"), (message.value(QStringLiteral("references")).toString() + u' '
                                              + message.value(QStringLiteral("inReplyTo")).toString()).left(4000));
    save.exec();
}

QVariantMap MailStore::replyHeaders(const QString &messageId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT rfc_id, refs FROM message_threads WHERE message_id = :id"));
    query.bindValue(QStringLiteral(":id"), messageId);
    if (!query.exec() || !query.next() || query.value(0).toString().isEmpty()) {
        return {};
    }
    const QString rfc = query.value(0).toString();
    static const QRegularExpression idPattern(QStringLiteral("<[^<>\\s]+>"));
    QStringList chain;
    auto links = idPattern.globalMatch(query.value(1).toString());
    while (links.hasNext()) {
        const QString link = links.next().captured();
        if (!chain.contains(link) && link != rfc) {
            chain << link;
        }
    }
    chain << rfc;
    while (chain.size() > 12) {
        chain.removeAt(1); // keep the root and the most recent ancestors
    }
    return {{QStringLiteral("inReplyTo"), rfc}, {QStringLiteral("references"), chain.join(u' ')}};
}

bool MailStore::muteThread(const QString &accountId, const QString &threadKey)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT OR IGNORE INTO muted_threads (account_id, thread_key) VALUES (:a, :k)"));
    query.bindValue(QStringLiteral(":a"), accountId);
    query.bindValue(QStringLiteral(":k"), threadKey);
    return query.exec();
}

bool MailStore::unmuteThread(const QString &accountId, const QString &threadKey)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM muted_threads WHERE account_id = :a AND thread_key = :k"));
    query.bindValue(QStringLiteral(":a"), accountId);
    query.bindValue(QStringLiteral(":k"), threadKey);
    return query.exec();
}

bool MailStore::isThreadMuted(const QString &accountId, const QString &threadKey) const
{
    if (threadKey.isEmpty()) {
        return false;
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT 1 FROM muted_threads WHERE account_id = :a AND thread_key = :k"));
    query.bindValue(QStringLiteral(":a"), accountId);
    query.bindValue(QStringLiteral(":k"), threadKey);
    return query.exec() && query.next();
}

bool MailStore::insertOrUpdateMessage(const QVariantMap &message, int sortOrder, QString *error)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO messages (id, sender, address, initials, subject, preview, body, full_body, "
        "full_body_loaded, time_label, "
        "folder, avatar_color, unread, starred, sort_order, account_id, remote_id, received_at) "
        "VALUES (:id, :sender, :address, :initials, :subject, :preview, :body, :full_body, "
        ":full_body_loaded, :time_label, "
        ":folder, :avatar_color, :unread, :starred, :sort_order, :account_id, :remote_id, :received_at) "
        "ON CONFLICT(id) DO UPDATE SET sender=excluded.sender, address=excluded.address, "
        "initials=excluded.initials, subject=excluded.subject, preview=excluded.preview, "
        "body=excluded.body, full_body=excluded.full_body, "
        "full_body_loaded=excluded.full_body_loaded, time_label=excluded.time_label, folder=excluded.folder, "
        "avatar_color=excluded.avatar_color, unread=excluded.unread, starred=excluded.starred, "
        "sort_order=excluded.sort_order, account_id=excluded.account_id, "
        "remote_id=excluded.remote_id, received_at=excluded.received_at"));
    bindMessage(query, message, sortOrder);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot save cached message"), query.lastError());
        return false;
    }
    saveThreadLinks(message);
    const QString unsubscribe = message.value(QStringLiteral("listUnsubscribe")).toString().left(2000);
    if (!unsubscribe.isEmpty()) {
        QSqlQuery save(m_database);
        save.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO list_unsub (message_id, value, post) VALUES (:id, :v, :p)"));
        save.bindValue(QStringLiteral(":id"), message.value(QStringLiteral("messageId")));
        save.bindValue(QStringLiteral(":v"), unsubscribe);
        save.bindValue(QStringLiteral(":p"), message.value(QStringLiteral("listUnsubscribePost")).toString().left(200));
        save.exec();
    }
    return true;
}
