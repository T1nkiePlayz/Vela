#include "accountmanager.h"
#include "app_paths.h"
#include "credentialvault.h"
#include "gmailidentityverifier.h"
#include "gmailoauthsession.h"
#include "mailmodel.h"
#include "mailstore.h"

#include <QDesktopServices>
#include <QDir>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QHostAddress>
#include <QHash>
#include <QUrlQuery>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <utility>

class FakeCredentialVault final : public CredentialVault
{
public:
    QHash<QString, QString> credentials;
    bool removeSucceeds = true;
    bool loadSucceeds = true;
    QString loadError = QStringLiteral("Simulated keyring failure.");
    std::atomic_int loadCalls = 0;
    std::atomic<QThread *> lastLoadThread = nullptr;
    bool store(const QString &accountId, const QString &kind, const QString &secret, QString *) override
    {
        credentials.insert(accountId + u'/' + kind, secret);
        return true;
    }
    bool load(const QString &accountId, const QString &kind, QString *secret, bool *found,
              QString *error) override
    {
        loadCalls.fetch_add(1);
        lastLoadThread.store(QThread::currentThread());
        if (!loadSucceeds) {
            if (error) {
                *error = loadError;
            }
            return false;
        }
        const auto it = credentials.constFind(accountId + u'/' + kind);
        *found = it != credentials.cend();
        *secret = *found ? it.value() : QString{};
        return true;
    }
    bool remove(const QString &accountId, const QString &kind, QString *error) override
    {
        if (!removeSucceeds && error) {
            *error = QStringLiteral("Simulated keyring failure.");
        }
        if (removeSucceeds) {
            credentials.remove(accountId + u'/' + kind);
        }
        return removeSucceeds;
    }
    bool removeAllForAccount(const QString &accountId, QString *error) override
    {
        if (!removeSucceeds) {
            if (error) {
                *error = QStringLiteral("Simulated keyring failure.");
            }
            return false;
        }
        const QString prefix = accountId + u'/';
        for (auto it = credentials.begin(); it != credentials.end();) {
            if (it.key().startsWith(prefix)) {
                it = credentials.erase(it);
            } else {
                ++it;
            }
        }
        return true;
    }
};

class MockOAuthServer final : public QObject
{
public:
    explicit MockOAuthServer(QString userEmail, bool emailVerified = true)
        : m_userEmail(std::move(userEmail))
        , m_emailVerified(emailVerified)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    const QByteArray request = socket->readAll();
                    const QList<QByteArray> lines = request.split('\n');
                    const QByteArray path = lines.value(0).split(' ').value(1);
                    for (const QByteArray &line : lines) {
                        if (line.trimmed().startsWith("Authorization:")) {
                            m_authorizationHeader = QString::fromUtf8(line.trimmed().mid(14)).trimmed();
                        }
                    }

                    QByteArray body;
                    if (path.startsWith("/token")) {
                        body = R"({"access_token":"fixture-access-token","expires_in":3600,"id_token":"fixture-id-token","refresh_token":"fixture-refresh-token","token_type":"Bearer"})";
                    } else if (path.startsWith("/userinfo")) {
                        body = QStringLiteral("{\"email\":\"%1\",\"email_verified\":%2}")
                                   .arg(m_userEmail, m_emailVerified ? QStringLiteral("true")
                                                                    : QStringLiteral("false"))
                                   .toUtf8();
                    } else {
                        body = R"({"error":"not found"})";
                    }
                    const QByteArray response = QByteArrayLiteral("HTTP/1.1 200 OK\r\n")
                        + QByteArrayLiteral("Content-Type: application/json\r\n")
                        + QByteArrayLiteral("Connection: close\r\nContent-Length: ")
                        + QByteArray::number(body.size())
                        + QByteArrayLiteral("\r\n\r\n") + body;
                    socket->write(response);
                    socket->waitForBytesWritten(1000);
                    socket->disconnectFromHost();
                    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                });
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_server.isListening(); }
    QString authorizationHeader() const { return m_authorizationHeader; }
    QUrl url(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2")
                        .arg(m_server.serverPort())
                        .arg(path));
    }

private:
    QTcpServer m_server;
    QString m_userEmail;
    bool m_emailVerified = true;
    QString m_authorizationHeader;
};

class DesktopUrlCapture final : public QObject
{
    Q_OBJECT

public:
    int calls = 0;
    QUrl lastUrl;

public slots:
    void handleUrl(const QUrl &url)
    {
        ++calls;
        lastUrl = url;
    }
};

class ScopedHttpsUrlHandler final
{
public:
    explicit ScopedHttpsUrlHandler(DesktopUrlCapture *capture)
    {
        QDesktopServices::setUrlHandler(QStringLiteral("https"), capture,
                                        "handleUrl");
    }

    ~ScopedHttpsUrlHandler()
    {
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    }
};

bool deliverOAuthCallback(const QUrl &authorizationUrl)
{
    const QUrlQuery parameters(authorizationUrl);
    const QUrl redirect(parameters.queryItemValue(QStringLiteral("redirect_uri")));
    const QString state = parameters.queryItemValue(QStringLiteral("state"));
    if (!redirect.isValid() || redirect.port() <= 0 || state.isEmpty()) {
        return false;
    }

    QUrlQuery callbackQuery;
    callbackQuery.addQueryItem(QStringLiteral("code"), QStringLiteral("fixture-code"));
    callbackQuery.addQueryItem(QStringLiteral("state"), state);
    const QByteArray request = QByteArrayLiteral("GET ")
        + redirect.path().toUtf8() + QByteArrayLiteral("?")
        + callbackQuery.query(QUrl::FullyEncoded).toUtf8()
        + QByteArrayLiteral(" HTTP/1.1\r\nHost: ")
        + redirect.authority().toUtf8()
        + QByteArrayLiteral("\r\nConnection: close\r\n\r\n");

    QTcpSocket callback;
    callback.connectToHost(redirect.host(), redirect.port());
    if (!callback.waitForConnected(1000)) {
        return false;
    }
    return callback.write(request) == request.size() && callback.flush();
}

class MailModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void applicationPathsUseXdgRoots()
    {
        QCOMPARE(AppPaths::configDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation))
                     .filePath(QStringLiteral("vela")));
        QCOMPARE(AppPaths::dataDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                     .filePath(QStringLiteral("vela")));
        QCOMPARE(AppPaths::cacheDirectory(),
                 QDir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation))
                     .filePath(QStringLiteral("vela")));
    }

    void startsWithInboxMessages()
    {
        MailModel model;
        QCOMPARE(model.folder(), QStringLiteral("inbox"));
        QCOMPARE(model.rowCount(), 6);
        QCOMPARE(model.unreadCount(), 3);
    }

    void searchFiltersCurrentFolder()
    {
        MailModel model;
        model.setSearchText(QStringLiteral("dashboard"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                 QStringLiteral("A first look at the new workspace"));

        model.setFolder(QStringLiteral("sent"));
        QCOMPARE(model.rowCount(), 0);
    }

    void openingMessageMarksItRead()
    {
        MailModel model;
        QSignalSpy unreadChanged(&model, &MailModel::unreadCountChanged);

        model.openMessage(QStringLiteral("maya-launch"));

        QCOMPARE(model.unreadCount(), 2);
        QCOMPARE(model.selectedMessage().value(QStringLiteral("messageId")).toString(),
                 QStringLiteral("maya-launch"));
        QVERIFY(!model.selectedMessage().value(QStringLiteral("unread")).toBool());
        QCOMPARE(unreadChanged.size(), 1);
    }

    void starringMovesMessageIntoStarredFolder()
    {
        MailModel model;
        model.setFolder(QStringLiteral("starred"));
        QCOMPARE(model.rowCount(), 2);

        model.toggleStar(QStringLiteral("maya-launch"));

        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.unreadForFolder(QStringLiteral("starred")), 0);
        QVERIFY(!model.selectedMessage().value(QStringLiteral("starred")).toBool());
    }

    void sendingAddsMessageToSentFolder()
    {
        MailModel model;
        model.sendMessage(QStringLiteral("friend@example.com"),
                          QStringLiteral("Hello"),
                          QStringLiteral("A note from Vela."));
        QCOMPARE(model.rowCount(), 6);
        QCOMPARE(model.folder(), QStringLiteral("inbox"));

        model.setFolder(QStringLiteral("sent"));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                 QStringLiteral("Hello"));

        model.sendMessage(QStringLiteral(""), QStringLiteral("Missing recipient"),
                          QStringLiteral("This should not be added."));
        QCOMPARE(model.rowCount(), 2);
    }

    void mailStateAndLocalSentMessagesSurviveRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailModel model(&store);
            QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));

            model.openMessage(QStringLiteral("maya-launch"));
            model.toggleStar(QStringLiteral("maya-launch"));
            model.sendMessage(QStringLiteral("friend@example.test"),
                              QStringLiteral("Saved locally"),
                              QStringLiteral("This stays on this device."));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailModel model(&store);
            QVERIFY2(model.initializationError().isEmpty(), qPrintable(model.initializationError()));

            QCOMPARE(model.unreadCount(), 2);
            QVERIFY(!model.selectedMessage().value(QStringLiteral("unread")).toBool());
            QVERIFY(!model.selectedMessage().value(QStringLiteral("starred")).toBool());
            model.setFolder(QStringLiteral("sent"));
            QCOMPARE(model.rowCount(), 2);
            QCOMPARE(model.data(model.index(0), MailModel::SubjectRole).toString(),
                     QStringLiteral("Saved locally"));
        }
    }

    void accountSchemaDoesNotStoreCredentials()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));

        const QString connectionName = QStringLiteral("schema-inspection");
        QSqlDatabase inspection = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        inspection.setDatabaseName(databasePath);
        QVERIFY(inspection.open());
        QSqlQuery query(inspection);
        const QStringList credentialFreeTables{
            QStringLiteral("accounts"),
            QStringLiteral("account_identities")
        };
        for (const QString &table : credentialFreeTables) {
            QVERIFY(query.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table)));
            QStringList columns;
            while (query.next()) {
                columns.append(query.value(1).toString().toLower());
            }
            QVERIFY(!columns.isEmpty());
            for (const QString &column : columns) {
                QVERIFY(!column.contains(QStringLiteral("password")));
                QVERIFY(!column.contains(QStringLiteral("token")));
                QVERIFY(!column.contains(QStringLiteral("secret")));
            }
        }

        inspection.close();
        inspection = {};
        QSqlDatabase::removeDatabase(connectionName);
    }

    void accountMetadataAndSenderIdentitiesSurviveRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        MailAccount account;
        account.id = QStringLiteral("purelymail-test-account");
        account.provider = MailProvider::PurelyMail;
        account.email = QStringLiteral("owner@example.test");
        account.displayName = QStringLiteral("Test account");
        account.fromIdentities = {
            QStringLiteral("owner@example.test"),
            QStringLiteral("support@example.test"),
            QStringLiteral("ashton@example.test")
        };
        account.defaultFrom = QStringLiteral("support@example.test");

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().provider, MailProvider::PurelyMail);
            QCOMPARE(accounts.first().email, account.email);
            QCOMPARE(accounts.first().fromIdentities, account.fromIdentities);
            QCOMPARE(accounts.first().defaultFrom, account.defaultFrom);

            QVERIFY2(store.removeAccount(account.id, &error), qPrintable(error));
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QVERIFY(accounts.isEmpty());
            QVERIFY(!store.removeAccount(account.id, &error));
        }
    }

    void gmailOAuthClientIdSurvivesRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));

        const QString clientId = QStringLiteral("desktop-client.apps.googleusercontent.com");
        {
            MailStore store;
            FakeCredentialVault vault;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            AccountManager manager(&store, &vault);
            QVERIFY(manager.initializationError().isEmpty());
            const QString accountId = manager.addAccount(
                QStringLiteral("gmail"), QStringLiteral("owner@example.test"),
                QString{}, clientId);
            QVERIFY2(!accountId.isEmpty(), qPrintable(manager.lastError()));
        }
        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().oauthClientId, clientId);
            QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
        }
    }

    void accountManagerMaintainsSenderAliasesAndDefault()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());

        const QString accountId = manager.addAccount(
            QStringLiteral("purelymail"), QStringLiteral("owner@example.test"), QStringLiteral("Test"));
        QVERIFY(!accountId.isEmpty());
        QVERIFY(manager.addSenderIdentity(accountId, QStringLiteral("support@example.test")));
        QVERIFY(!manager.addSenderIdentity(accountId, QStringLiteral("support@example.test")));
        QVERIFY(manager.setDefaultFrom(accountId, QStringLiteral("support@example.test")));
        QVERIFY(!manager.removeSenderIdentity(accountId, QStringLiteral("owner@example.test")));

        const QVariantMap account = manager.accounts().first().toMap();
        QCOMPARE(account.value(QStringLiteral("defaultFrom")).toString(),
                 QStringLiteral("support@example.test"));
        QCOMPARE(account.value(QStringLiteral("fromIdentities")).toStringList(),
                 QStringList({QStringLiteral("owner@example.test"),
                              QStringLiteral("support@example.test")}));
    }

    void failedKeyringCleanupPreservesAccountMetadata()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString accountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("owner@example.test"), QString{});
        QVERIFY2(!accountId.isEmpty(), qPrintable(manager.lastError()));

        vault.removeSucceeds = false;
        QVERIFY(!manager.removeAccount(accountId));
        QVERIFY(!manager.lastError().isEmpty());
        QCOMPARE(manager.accounts().size(), 1);
        QList<MailAccount> storedAccounts;
        QVERIFY2(store.loadAccounts(&storedAccounts, &error), qPrintable(error));
        QCOMPARE(storedAccounts.size(), 1);
        QCOMPARE(storedAccounts.first().id, accountId);
    }

    void keyringStatusLookupIsDeferredAndRunsOffTheGuiThread()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        {
            MailAccount account;
            account.id = QStringLiteral("gmail-keyring-status");
            account.provider = MailProvider::Gmail;
            account.email = QStringLiteral("owner@example.test");
            account.fromIdentities = {account.email};
            account.defaultFrom = account.email;
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        }

        vault.loadSucceeds = false;
        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());
        QCOMPARE(vault.loadCalls.load(), 0);

        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QVERIFY(vault.lastLoadThread.load() != QThread::currentThread());
        QCOMPARE(manager.accounts().first().toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("unavailable"));
        QVERIFY(manager.lastError().contains(vault.loadError));
    }

    void gmailAuthorizationStateIsReadFromCredentialVault()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));

        MailAccount account;
        account.id = QStringLiteral("gmail-test-account");
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.fromIdentities = {account.email};
        account.defaultFrom = account.email;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
        QVERIFY(vault.store(account.id, CredentialVault::legacyGmailRefreshTokenKind(),
                            QStringLiteral("fixture-only-token"), nullptr));

        AccountManager manager(&store, &vault);
        QVERIFY(manager.initializationError().isEmpty());
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().first().toMap().value(QStringLiteral("authorized")).toBool(), true);
    }

    void gmailAuthorizationRejectsConcurrentAccountWithoutChangingActiveFlow()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MailStore store;
        FakeCredentialVault vault;
        QString error;
        QVERIFY2(store.open(directory.filePath(QStringLiteral("mail.sqlite3")), &error), qPrintable(error));
        AccountManager manager(&store, &vault);
        const QString firstAccountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("first@example.test"), QString{},
            QStringLiteral("desktop-client-id"));
        const QString secondAccountId = manager.addAccount(
            QStringLiteral("gmail"), QStringLiteral("second@example.test"), QString{},
            QStringLiteral("desktop-client-id"));
        QVERIFY(!firstAccountId.isEmpty());
        QVERIFY(!secondAccountId.isEmpty());
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        DesktopUrlCapture capture;
        ScopedHttpsUrlHandler urlHandler(&capture);
        QVERIFY2(manager.authorizeGmail(firstAccountId, QStringLiteral("desktop-client-id")),
                 qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 1);
        QCOMPARE(capture.lastUrl.host(), QStringLiteral("accounts.google.com"));
        QVERIFY(manager.gmailAuthorizationInProgress());

        QVERIFY(!manager.authorizeGmail(secondAccountId, QStringLiteral("desktop-client-id")));
        QVERIFY(manager.lastError().contains(QStringLiteral("already active")));
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("authorizing"));
        QCOMPARE(manager.accounts().at(1).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        manager.cancelGmailAuthorization(firstAccountId);
        QVERIFY(!manager.gmailAuthorizationInProgress());
        QCOMPARE(manager.accounts().at(0).toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("not-authorized"));

        QVERIFY2(manager.authorizeGmail(firstAccountId, QStringLiteral("desktop-client-id")),
                 qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 2);
        QVERIFY(manager.gmailAuthorizationInProgress());
        manager.cancelGmailAuthorization(firstAccountId);
        QVERIFY(!manager.gmailAuthorizationInProgress());
    }

    void changingGmailClientIdIsCommittedOnlyAfterAuthorizationSucceeds()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString accountId = QStringLiteral("existing-gmail-account");
        const QString oldClientId = QStringLiteral("old-desktop-client");
        const QString newClientId = QStringLiteral("new-desktop-client");
        FakeCredentialVault vault;

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            MailAccount account;
            account.id = accountId;
            account.provider = MailProvider::Gmail;
            account.email = QStringLiteral("owner@example.test");
            account.oauthClientId = oldClientId;
            account.fromIdentities = {account.email};
            account.defaultFrom = account.email;
            QVERIFY2(store.saveAccount(account, &error), qPrintable(error));
            QVERIFY(vault.store(accountId, CredentialVault::legacyGmailRefreshTokenKind(),
                                QStringLiteral("existing-refresh-token"), &error));

            AccountManager manager(&store, &vault);
            QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
            manager.refreshAuthorizationStatus();
            QTRY_COMPARE(statusFinished.size(), 1);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));

            DesktopUrlCapture capture;
            ScopedHttpsUrlHandler urlHandler(&capture);
            QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
            QTRY_COMPARE(capture.calls, 1);

            QList<MailAccount> pendingAccounts;
            QVERIFY2(store.loadAccounts(&pendingAccounts, &error), qPrintable(error));
            QCOMPARE(pendingAccounts.first().oauthClientId, oldClientId);
            QCOMPARE(pendingAccounts.first().oauthCredentialClientId, QString{});

            manager.cancelGmailAuthorization(accountId);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));
        }

        {
            MailStore store;
            QString error;
            QVERIFY2(store.open(databasePath, &error), qPrintable(error));
            QList<MailAccount> accounts;
            QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
            QCOMPARE(accounts.size(), 1);
            QCOMPARE(accounts.first().oauthClientId, oldClientId);
            QCOMPARE(accounts.first().oauthCredentialClientId, QString{});

            AccountManager manager(&store, &vault);
            QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
            manager.refreshAuthorizationStatus();
            QTRY_COMPARE(statusFinished.size(), 1);
            QCOMPARE(manager.accounts().first().toMap()
                         .value(QStringLiteral("authorizationStatus")).toString(),
                     QStringLiteral("authorized"));
            QCOMPARE(vault.credentials.value(
                         accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()),
                     QStringLiteral("existing-refresh-token"));
            QVERIFY(!vault.credentials.contains(
                accountId + u'/' + CredentialVault::gmailRefreshTokenKind(newClientId)));
        }
    }

    void failedGmailClientIdPersistenceKeepsExistingCredentialPairing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString accountId = QStringLiteral("existing-gmail-account");
        const QString oldClientId = QStringLiteral("old-desktop-client");
        const QString newClientId = QStringLiteral("new-desktop-client");
        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        MailAccount account;
        account.id = accountId;
        account.provider = MailProvider::Gmail;
        account.email = QStringLiteral("owner@example.test");
        account.oauthClientId = oldClientId;
        account.fromIdentities = {account.email};
        account.defaultFrom = account.email;
        QVERIFY2(store.saveAccount(account, &error), qPrintable(error));

        const QString triggerConnectionName = QStringLiteral("reject-oauth-client-update");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               triggerConnectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TRIGGER reject_oauth_client_change "
                "BEFORE UPDATE OF oauth_client_id ON accounts "
                "WHEN OLD.oauth_client_id <> NEW.oauth_client_id "
                "BEGIN SELECT RAISE(FAIL, 'test client ID save failure'); END")));
            database.close();
        }
        QSqlDatabase::removeDatabase(triggerConnectionName);

        FakeCredentialVault vault;
        QVERIFY(vault.store(accountId, CredentialVault::legacyGmailRefreshTokenKind(),
                            QStringLiteral("existing-refresh-token"), &error));
        AccountManager manager(&store, &vault);
        QSignalSpy statusFinished(&manager, &AccountManager::authorizationStatusCheckFinished);
        manager.refreshAuthorizationStatus();
        QTRY_COMPARE(statusFinished.size(), 1);
        QCOMPARE(manager.accounts().first().toMap()
                     .value(QStringLiteral("authorizationStatus")).toString(),
                 QStringLiteral("authorized"));

        DesktopUrlCapture capture;
        ScopedHttpsUrlHandler urlHandler(&capture);
        QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 1);
        const QString pendingKind = CredentialVault::gmailRefreshTokenKind(newClientId);
        QVERIFY(vault.store(accountId, pendingKind, QStringLiteral("staged-refresh-token"), &error));

        GmailOAuthSession *session = manager.findChild<GmailOAuthSession *>();
        QVERIFY(session);
        emit session->accountAuthorized(accountId);
        session->cancel();

        QVERIFY(!manager.gmailAuthorizationInProgress());
        QVERIFY(manager.lastError().contains(QStringLiteral("could not save the client configuration")));
        QList<MailAccount> savedAccounts;
        QVERIFY2(store.loadAccounts(&savedAccounts, &error), qPrintable(error));
        QCOMPARE(savedAccounts.first().oauthClientId, oldClientId);
        QCOMPARE(savedAccounts.first().oauthCredentialClientId, QString{});
        QCOMPARE(vault.credentials.value(
                     accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()),
                 QStringLiteral("existing-refresh-token"));
        QVERIFY(!vault.credentials.contains(accountId + u'/' + pendingKind));

        const QString dropTriggerConnectionName = QStringLiteral("remove-oauth-client-update-guard");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               dropTriggerConnectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral("DROP TRIGGER reject_oauth_client_change")));
            database.close();
        }
        QSqlDatabase::removeDatabase(dropTriggerConnectionName);

        QVERIFY2(manager.authorizeGmail(accountId, newClientId), qPrintable(manager.lastError()));
        QTRY_COMPARE(capture.calls, 2);
        QVERIFY(vault.store(accountId, pendingKind, QStringLiteral("new-refresh-token"), &error));
        emit session->accountAuthorized(accountId);
        session->cancel();

        QVERIFY(!manager.gmailAuthorizationInProgress());
        QVERIFY(manager.lastError().isEmpty());
        QVERIFY2(store.loadAccounts(&savedAccounts, &error), qPrintable(error));
        QCOMPARE(savedAccounts.first().oauthClientId, newClientId);
        QCOMPARE(savedAccounts.first().oauthCredentialClientId, newClientId);
        QVERIFY(!vault.credentials.contains(
            accountId + u'/' + CredentialVault::legacyGmailRefreshTokenKind()));
        QCOMPARE(vault.credentials.value(accountId + u'/' + pendingKind),
                 QStringLiteral("new-refresh-token"));
        QVERIFY(vault.store(accountId,
                            CredentialVault::gmailRefreshTokenKind(QStringLiteral("older-client")),
                            QStringLiteral("orphaned-refresh-token"), &error));
        QVERIFY(manager.removeAccount(accountId));
        QVERIFY(vault.credentials.isEmpty());
    }

    void versionOneAccountsMigratePrimarySenderIdentity()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-one-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', 'Owner', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=1")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().fromIdentities, QStringList{QStringLiteral("owner@example.test")});
        QCOMPARE(accounts.first().defaultFrom, QStringLiteral("owner@example.test"));
    }

    void versionTwoAccountsMigrateOAuthClientConfiguration()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-two-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE account_identities (account_id TEXT NOT NULL, email TEXT NOT NULL, "
                "is_default INTEGER NOT NULL, position INTEGER NOT NULL, PRIMARY KEY(account_id, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', 'Owner', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO account_identities VALUES ('existing', 'owner@example.test', 1, 0)")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=2")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().oauthClientId, QString{});
        QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
    }

    void versionThreeAccountsMigrateOAuthCredentialPairing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString databasePath = directory.filePath(QStringLiteral("mail.sqlite3"));
        const QString connectionName = QStringLiteral("version-three-schema");
        {
            QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                               connectionName);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE accounts (id TEXT PRIMARY KEY NOT NULL, provider TEXT NOT NULL, "
                "email TEXT NOT NULL, display_name TEXT NOT NULL DEFAULT '', "
                "oauth_client_id TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, "
                "created_at TEXT NOT NULL, UNIQUE(provider, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE account_identities (account_id TEXT NOT NULL, email TEXT NOT NULL, "
                "is_default INTEGER NOT NULL, position INTEGER NOT NULL, PRIMARY KEY(account_id, email))")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO accounts VALUES ('existing', 'gmail', 'owner@example.test', "
                "'Owner', 'existing-client-id', 1, '2026-01-01')")));
            QVERIFY(query.exec(QStringLiteral(
                "INSERT INTO account_identities VALUES ('existing', 'owner@example.test', 1, 0)")));
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version=3")));
            database.close();
        }
        QSqlDatabase::removeDatabase(connectionName);

        MailStore store;
        QString error;
        QVERIFY2(store.open(databasePath, &error), qPrintable(error));
        QList<MailAccount> accounts;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QCOMPARE(accounts.size(), 1);
        QCOMPARE(accounts.first().oauthClientId, QStringLiteral("existing-client-id"));
        QCOMPARE(accounts.first().oauthCredentialClientId, QString{});
    }

    void gmailAuthorizationUsesLoopbackAndPkce()
    {
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QString error;

        QVERIFY(!session.isListening());
        QVERIFY2(session.startAuthorization(QStringLiteral("test-gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &error),
                 qPrintable(error));
        QVERIFY(session.isListening());
        QVERIFY(session.callbackPort() > 0);
        QTRY_COMPARE(authorizationUrl.size(), 1);

        const QUrl url = authorizationUrl.constFirst().constFirst().toUrl();
        const QUrlQuery query(url);
        QCOMPARE(url.scheme(), QStringLiteral("https"));
        QCOMPARE(url.host(), QStringLiteral("accounts.google.com"));
        QCOMPARE(query.queryItemValue(QStringLiteral("code_challenge_method")), QStringLiteral("S256"));
        QVERIFY(!query.queryItemValue(QStringLiteral("code_challenge")).isEmpty());
        QVERIFY(!query.queryItemValue(QStringLiteral("state")).isEmpty());
        const QString scope = query.queryItemValue(QStringLiteral("scope"));
        QVERIFY(scope.contains(QStringLiteral("gmail.modify")));
        QVERIFY(!scope.contains(QStringLiteral("gmail.send")));
        QVERIFY(scope.contains(QStringLiteral("openid")));
        QVERIFY(scope.contains(QStringLiteral("email")));
        QCOMPARE(query.queryItemValue(QStringLiteral("access_type")), QStringLiteral("offline"));
        QCOMPARE(query.queryItemValue(QStringLiteral("prompt")), QStringLiteral("consent"));

        const QUrl callback(query.queryItemValue(QStringLiteral("redirect_uri")));
        QCOMPARE(callback.scheme(), QStringLiteral("http"));
        QVERIFY(QHostAddress(callback.host()).isLoopback());
        QCOMPARE(callback.port(), session.callbackPort());
        QVERIFY(!query.hasQueryItem(QStringLiteral("client_secret")));

        QString secondAuthorizationError;
        QVERIFY(!session.startAuthorization(QStringLiteral("another-account"),
                                            QStringLiteral("other@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &secondAuthorizationError));
        QVERIFY(!secondAuthorizationError.isEmpty());
        session.cancel();
        QVERIFY(!session.isListening());
        QVERIFY2(session.startAuthorization(QStringLiteral("test-gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("desktop-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 2);
        session.cancel();
        QVERIFY(!session.isListening());
    }

    void gmailIdentityVerifierRejectsNonLoopbackHttpBeforeRequest()
    {
        GmailIdentityVerifier verifier(
            QUrl(QStringLiteral("http://userinfo.example.invalid/v1/userinfo")));
        QSignalSpy failed(&verifier, &GmailIdentityVerifier::verificationFailed);

        QVERIFY(!verifier.verify(QStringLiteral("fixture-access-token"),
                                 QStringLiteral("owner@example.test")));
        QCOMPARE(failed.size(), 1);
        QVERIFY(failed.constFirst().constFirst().toString()
                    .contains(QStringLiteral("HTTPS or loopback")));
    }

    void gmailAuthorizationSavesTokenOnlyForVerifiedMatchingMailbox()
    {
        MockOAuthServer server(QStringLiteral("owner@example.test"));
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(authorized.size(), 1);
        QCOMPARE(failed.size(), 0);
        QCOMPARE(vault.credentials.value(
                     QStringLiteral("gmail-account/")
                         + CredentialVault::gmailRefreshTokenKind(QStringLiteral("fixture-client-id"))),
                 QStringLiteral("fixture-refresh-token"));
        QCOMPARE(server.authorizationHeader(), QStringLiteral("Bearer fixture-access-token"));
    }

    void gmailAuthorizationRejectsDifferentVerifiedMailboxWithoutSavingToken()
    {
        MockOAuthServer server(QStringLiteral("someone-else@example.test"));
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(authorized.size(), 0);
        QVERIFY(failed.constFirst().constFirst().toString().contains(QStringLiteral("does not match")));
        QVERIFY(vault.credentials.isEmpty());
    }

    void gmailAuthorizationRejectsUnverifiedMailboxWithoutSavingToken()
    {
        MockOAuthServer server(QStringLiteral("owner@example.test"), false);
        QVERIFY(server.isListening());
        GmailOAuthEndpoints endpoints;
        endpoints.authorization = server.url(QStringLiteral("/authorize"));
        endpoints.token = server.url(QStringLiteral("/token"));
        endpoints.userInfo = server.url(QStringLiteral("/userinfo"));
        FakeCredentialVault vault;
        GmailOAuthSession session(&vault, endpoints);
        QSignalSpy authorizationUrl(&session, &GmailOAuthSession::authorizationUrlReady);
        QSignalSpy authorized(&session, &GmailOAuthSession::accountAuthorized);
        QSignalSpy failed(&session, &GmailOAuthSession::authorizationFailed);
        QString error;

        QVERIFY2(session.startAuthorization(QStringLiteral("gmail-account"),
                                            QStringLiteral("owner@example.test"),
                                            QStringLiteral("fixture-client-id"),
                                            &error),
                 qPrintable(error));
        QTRY_COMPARE(authorizationUrl.size(), 1);
        QVERIFY(deliverOAuthCallback(authorizationUrl.constFirst().constFirst().toUrl()));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(authorized.size(), 0);
        QVERIFY(failed.constFirst().constFirst().toString().contains(QStringLiteral("verified email")));
        QVERIFY(vault.credentials.isEmpty());
    }

    void credentialVaultRejectsInvalidIdentifiersWithoutKeyringAccess()
    {
        SecretServiceCredentialVault vault;
        QString error;
        QVERIFY(!vault.store(QString{}, CredentialVault::legacyGmailRefreshTokenKind(),
                             QStringLiteral("not-a-real-credential"), &error));
        QVERIFY(!error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(MailModelTest)
#include "tst_mailmodel.moc"
