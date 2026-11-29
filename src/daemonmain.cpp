#include "app_paths.h"
#include "credentialvault.h"
#include "daemonserver.h"
#include "imapidlewatcher.h"
#include "mailstore.h"
#include "notifier.h"
#include "syncmanager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QLocalSocket>
#include <cstdio>

namespace {

// systemd user unit (reliable on Hyprland/Wayland sessions, unlike XDG autostart).
int setAutostart(bool enable)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/systemd/user");
    const QString unit = dir + QStringLiteral("/vela-daemon.service");
    if (enable) {
        QDir().mkpath(dir);
        QFile file(unit);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            std::fprintf(stderr, "Cannot write %s\n", qPrintable(unit));
            return 1;
        }
        file.write(QByteArrayLiteral("[Unit]\nDescription=Vela background mail sync\n"
                                     "After=graphical-session.target\n\n[Service]\nExecStart=")
                   + QCoreApplication::applicationFilePath().toUtf8()
                   + QByteArrayLiteral("\nRestart=on-failure\nRestartSec=10\nMemoryHigh=150M\n"
                                       "Nice=10\n\n[Install]\nWantedBy=default.target\n"));
        file.close();
    }
    QProcess::execute(QStringLiteral("systemctl"), {QStringLiteral("--user"), QStringLiteral("daemon-reload")});
    const int rc = QProcess::execute(
        QStringLiteral("systemctl"),
        {QStringLiteral("--user"), enable ? QStringLiteral("enable") : QStringLiteral("disable"),
         QStringLiteral("--now"), QStringLiteral("vela-daemon.service")});
    if (!enable) {
        QFile::remove(unit);
    }
    return rc == 0 ? 0 : 1;
}

} // namespace

// Headless background process: owns sync. Links no Gui/Quick/QML.
int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("vela"));
    QCoreApplication::setOrganizationName(QStringLiteral("Vela"));

    if (app.arguments().contains(QStringLiteral("--install-autostart"))) {
        return setAutostart(true);
    }
    if (app.arguments().contains(QStringLiteral("--remove-autostart"))) {
        return setAutostart(false);
    }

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
    sync.setReconciliationIntervalMs(QSettings().value(QStringLiteral("sync/intervalSeconds"), 60).toInt() * 1000);
    Notifier notifier;
    QObject::connect(&sync, &SyncManager::newMailArrived, &notifier,
                     [&notifier](const QString &title, const QString &body, int, const QString &id) {
                         notifier.notifyNewMail(title, body, id);
                     });
    IdleCoordinator idle(&store, &vault, PurelyMailSyncEndpoints{}.imapUrl);
    QObject::connect(&idle, &IdleCoordinator::syncRequested, &sync, &SyncManager::syncNow);
    QObject::connect(&sync, &SyncManager::messagesUpdated, &idle, &IdleCoordinator::refresh);
    idle.refresh();
    DaemonServer server(&sync);
    if (!server.listen(&error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 0; // already running is not a failure
    }
    QObject::connect(&notifier, &Notifier::activated, &server, &DaemonServer::requestOpen);
    QObject::connect(&server, &DaemonServer::quitRequested, &app, &QCoreApplication::quit);
    return app.exec();
}
