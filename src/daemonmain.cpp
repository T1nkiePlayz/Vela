#include "app_paths.h"
#include "credentialvault.h"
#include "daemonserver.h"
#include "mailstore.h"
#include "syncmanager.h"

#include <QCoreApplication>
#include <QDir>
#include <QLocalSocket>
#include <cstdio>

// Headless background process: owns sync. Links no Gui/Quick/QML.
int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("vela"));
    QCoreApplication::setOrganizationName(QStringLiteral("Vela"));

    QString error;
    if (!AppPaths::ensure(&error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 1;
    }
    {
        QLocalSocket probe;
        probe.connectToServer(AppPaths::daemonSocketPath());
        if (probe.waitForConnected(200)) {
            return 0; // already running
        }
    }
    MailStore store;
    if (!store.open(QDir(AppPaths::dataDirectory()).filePath(QStringLiteral("mail.sqlite3")), &error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 1;
    }
    SecretServiceCredentialVault vault;
    SyncManager sync(&store, &vault);
    DaemonServer server(&sync);
    if (!server.listen(&error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 0; // already running is not a failure
    }
    QObject::connect(&server, &DaemonServer::quitRequested, &app, &QCoreApplication::quit);
    return app.exec();
}
