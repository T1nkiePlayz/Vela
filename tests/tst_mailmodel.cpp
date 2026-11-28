#include "app_paths.h"
#include "mailmodel.h"
#include "mailstore.h"

#include <QDir>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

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
        QVERIFY(query.exec(QStringLiteral("PRAGMA table_info(accounts)")));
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

        inspection.close();
        inspection = {};
        QSqlDatabase::removeDatabase(connectionName);
    }
};

QTEST_GUILESS_MAIN(MailModelTest)
#include "tst_mailmodel.moc"
