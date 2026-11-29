#include "accountmanager.h"
#include "mailmodel.h"
#include "trustedsenders.h"
#include "rulebook.h"
#include "composeformatter.h"
#include "unsubscriber.h"
#include "app_paths.h"
#include "credentialvault.h"
#include "mailstore.h"
#include "daemonlink.h"

#include "trayicon.h"

#include <QApplication>
#include <QWindow>
#include <QFile>
#include <QDir>
#include <QUrl>
#include <QQmlError>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <cstdio>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("vela"));
    QGuiApplication::setApplicationVersion(QString::fromLatin1(VELA_VERSION));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    QString pathError;
    if (!AppPaths::ensure(&pathError)) {
        std::fprintf(stderr, "%s\n", qPrintable(pathError));
        return 1;
    }

    MailStore store;
    QString storeError;
    const QString databasePath = QDir(AppPaths::dataDirectory()).filePath(QStringLiteral("mail.sqlite3"));
    if (!store.open(databasePath, &storeError)) {
        std::fprintf(stderr, "%s\n", qPrintable(storeError));
        return 1;
    }

    SecretServiceCredentialVault credentialVault;
    AccountManager accountManager(&store, &credentialVault);
    if (!accountManager.initializationError().isEmpty()) {
        std::fprintf(stderr, "%s\n", qPrintable(accountManager.initializationError()));
        return 1;
    }

    MailModel mailbox(&store);
    if (!mailbox.initializationError().isEmpty()) {
        std::fprintf(stderr, "%s\n", qPrintable(mailbox.initializationError()));
        return 1;
    }
    DaemonLink syncManager;
    accountManager.setSyncManager(&syncManager);
    QObject::connect(&syncManager, &DaemonLink::messagesUpdated,
                     &mailbox, &MailModel::reload);
    QObject::connect(&mailbox, &MailModel::actionQueued,
                     &syncManager, &DaemonLink::flushActions);
    QObject::connect(&mailbox, &MailModel::draftDeleted,
                     &syncManager, &DaemonLink::removeServerDraft);
    QObject::connect(&mailbox, &MailModel::fullBodyRequested,
                     &syncManager, &DaemonLink::fetchFullBody);
    QObject::connect(&syncManager, &DaemonLink::fullBodyFetched,
                     &mailbox, &MailModel::completeFullBodyFetch);
    QObject::connect(&accountManager, &AccountManager::accountsChanged,
                     &mailbox, &MailModel::reload);
    QObject::connect(&accountManager, &AccountManager::accountsChanged,
                     &syncManager, &DaemonLink::pruneAccountTokens);
    QObject::connect(&mailbox, &MailModel::storageError, &app, [](const QString &message) {
        std::fprintf(stderr, "Vela storage error: %s\n", qPrintable(message));
    });
    QObject::connect(&accountManager, &AccountManager::lastErrorChanged, &app, [&accountManager]() {
        if (!accountManager.lastError().isEmpty()) {
            std::fprintf(stderr, "Vela account error: %s\n", qPrintable(accountManager.lastError()));
        }
    });
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("mailbox"), &mailbox);
    engine.rootContext()->setContextProperty(QStringLiteral("accountManager"), &accountManager);
    engine.rootContext()->setContextProperty(QStringLiteral("syncManager"), &syncManager);
    TrustedSenders trustedSenders;
    engine.rootContext()->setContextProperty(QStringLiteral("trustedSenders"), &trustedSenders);
    Unsubscriber unsubscriber;
    engine.rootContext()->setContextProperty(QStringLiteral("unsubscriber"), &unsubscriber);
    ComposeFormatter composeFormatter;
    engine.rootContext()->setContextProperty(QStringLiteral("composeFormatter"), &composeFormatter);
    RuleBook ruleBook;
    engine.rootContext()->setContextProperty(QStringLiteral("ruleBook"), &ruleBook);
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                     [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings) {
            std::fprintf(stderr, "%s\n", qPrintable(warning.toString()));
        }
    });
    TrayIcon tray;
    engine.rootContext()->setContextProperty(QStringLiteral("tray"), &tray);
    QObject::connect(&mailbox, &MailModel::unreadCountChanged, &tray, [&]() {
        tray.setUnread(mailbox.unreadForFolder(QStringLiteral("inbox")));
    });
    tray.setUnread(mailbox.unreadForFolder(QStringLiteral("inbox")));
    QObject::connect(&tray, &TrayIcon::syncRequested, &syncManager, &DaemonLink::syncNow);
    QObject::connect(&tray, &TrayIcon::quitRequested, &app, &QCoreApplication::quit);
    QObject::connect(&tray, &TrayIcon::quitAllRequested, &app, [&]() {
        syncManager.quitDaemon();
        QCoreApplication::quit();
    });
    const auto raiseWindow = [&engine]() {
        for (QObject *root : engine.rootObjects()) {
            if (auto *window = qobject_cast<QWindow *>(root)) {
                window->show();
                window->raise();
                window->requestActivate();
            }
        }
    };
    QObject::connect(&tray, &TrayIcon::showRequested, &app, raiseWindow);
    QObject::connect(&syncManager, &DaemonLink::openMessageRequested, &app,
                     [&mailbox, raiseWindow](const QString &id) {
        mailbox.showMessage(id);
        raiseWindow();
    });
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Vela/qml/Main.qml")));

    if (engine.rootObjects().isEmpty()) {
        std::fprintf(stderr, "Vela's main QML view failed to load; embedded resource present: %s\n",
                     QFile::exists(QStringLiteral(":/qt/qml/Vela/qml/Main.qml")) ? "yes" : "no");
        return 1;
    }
    const QStringList arguments = app.arguments();
    const int openIndex = arguments.indexOf(QStringLiteral("--open"));
    if (openIndex >= 0 && openIndex + 1 < arguments.size()) {
        mailbox.showMessage(arguments.at(openIndex + 1));
    }
    return app.exec();
}
