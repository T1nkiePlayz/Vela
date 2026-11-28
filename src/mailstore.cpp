#include "mailstore.h"

#include <QDir>
#include <QFileInfo>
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
    query.bindValue(QStringLiteral(":id"), message.value(QStringLiteral("messageId")));
    query.bindValue(QStringLiteral(":sender"), message.value(QStringLiteral("sender")));
    query.bindValue(QStringLiteral(":address"), message.value(QStringLiteral("address")));
    query.bindValue(QStringLiteral(":initials"), message.value(QStringLiteral("initials")));
    query.bindValue(QStringLiteral(":subject"), message.value(QStringLiteral("subject")));
    query.bindValue(QStringLiteral(":preview"), message.value(QStringLiteral("preview")));
    query.bindValue(QStringLiteral(":body"), message.value(QStringLiteral("body")));
    query.bindValue(QStringLiteral(":time_label"), message.value(QStringLiteral("time")));
    query.bindValue(QStringLiteral(":folder"), message.value(QStringLiteral("messageFolder")));
    query.bindValue(QStringLiteral(":avatar_color"), message.value(QStringLiteral("avatarColor")));
    query.bindValue(QStringLiteral(":unread"), message.value(QStringLiteral("unread")).toBool());
    query.bindValue(QStringLiteral(":starred"), message.value(QStringLiteral("starred")).toBool());
    query.bindValue(QStringLiteral(":sort_order"), sortOrder);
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
            "SELECT id, sender, address, initials, subject, preview, body, time_label, "
            "folder, avatar_color, unread, starred FROM messages ORDER BY sort_order, rowid"))) {
        assignError(error, QStringLiteral("Cannot read cached messages"), query.lastError());
        return false;
    }

    messages->clear();
    while (query.next()) {
        messages->append({
            {QStringLiteral("messageId"), query.value(0)},
            {QStringLiteral("sender"), query.value(1)},
            {QStringLiteral("address"), query.value(2)},
            {QStringLiteral("initials"), query.value(3)},
            {QStringLiteral("subject"), query.value(4)},
            {QStringLiteral("preview"), query.value(5)},
            {QStringLiteral("body"), query.value(6)},
            {QStringLiteral("time"), query.value(7)},
            {QStringLiteral("messageFolder"), query.value(8)},
            {QStringLiteral("avatarColor"), query.value(9)},
            {QStringLiteral("unread"), query.value(10).toBool()},
            {QStringLiteral("starred"), query.value(11).toBool()}
        });
    }
    return true;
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

bool MailStore::initializeSchema(QString *error)
{
    QSqlQuery versionQuery(m_database);
    if (!versionQuery.exec(QStringLiteral("PRAGMA user_version")) || !versionQuery.next()) {
        assignError(error, QStringLiteral("Cannot read mail database version"), versionQuery.lastError());
        return false;
    }
    const int version = versionQuery.value(0).toInt();
    if (version > 1) {
        if (error) {
            *error = QStringLiteral("This mail database is newer than this Vela build supports.");
        }
        return false;
    }
    if (version == 1) {
        return true;
    }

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
    return true;
}

bool MailStore::insertOrUpdateMessage(const QVariantMap &message, int sortOrder, QString *error)
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO messages (id, sender, address, initials, subject, preview, body, time_label, "
        "folder, avatar_color, unread, starred, sort_order) "
        "VALUES (:id, :sender, :address, :initials, :subject, :preview, :body, :time_label, "
        ":folder, :avatar_color, :unread, :starred, :sort_order) "
        "ON CONFLICT(id) DO UPDATE SET sender=excluded.sender, address=excluded.address, "
        "initials=excluded.initials, subject=excluded.subject, preview=excluded.preview, "
        "body=excluded.body, time_label=excluded.time_label, folder=excluded.folder, "
        "avatar_color=excluded.avatar_color, unread=excluded.unread, starred=excluded.starred, "
        "sort_order=excluded.sort_order"));
    bindMessage(query, message, sortOrder);
    if (!query.exec()) {
        assignError(error, QStringLiteral("Cannot save cached message"), query.lastError());
        return false;
    }
    return true;
}
