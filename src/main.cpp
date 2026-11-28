#include "mailmodel.h"
#include "app_paths.h"
#include "mailstore.h"

#include <QGuiApplication>
#include <QFile>
#include <QDir>
#include <QUrl>
#include <QQmlError>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <cstdio>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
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

    MailModel mailbox(&store);
    if (!mailbox.initializationError().isEmpty()) {
        std::fprintf(stderr, "%s\n", qPrintable(mailbox.initializationError()));
        return 1;
    }
    QObject::connect(&mailbox, &MailModel::storageError, &app, [](const QString &message) {
        std::fprintf(stderr, "Vela storage error: %s\n", qPrintable(message));
    });
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("mailbox"), &mailbox);
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                     [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings) {
            std::fprintf(stderr, "%s\n", qPrintable(warning.toString()));
        }
    });
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Vela/qml/Main.qml")));

    if (engine.rootObjects().isEmpty()) {
        std::fprintf(stderr, "Vela's main QML view failed to load; embedded resource present: %s\n",
                     QFile::exists(QStringLiteral(":/qt/qml/Vela/qml/Main.qml")) ? "yes" : "no");
        return 1;
    }
    return app.exec();
}
