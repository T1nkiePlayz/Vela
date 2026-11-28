#include "app_paths.h"

#include <QDir>
#include <QStandardPaths>

QString AppPaths::configDirectory()
{
    return applicationDirectory(QStandardPaths::writableLocation(QStandardPaths::ConfigLocation));
}

QString AppPaths::dataDirectory()
{
    return applicationDirectory(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
}

QString AppPaths::cacheDirectory()
{
    return applicationDirectory(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation));
}

QString AppPaths::daemonSocketPath()
{
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) {
        runtime = QDir::tempPath();
    }
    return QDir(runtime).filePath(QStringLiteral("vela-daemon.sock"));
}

bool AppPaths::ensure(QString *error)
{
    const QList<QString> directories{configDirectory(), dataDirectory(), cacheDirectory()};
    for (const QString &directory : directories) {
        if (directory.isEmpty() || !QDir().mkpath(directory)) {
            if (error) {
                *error = QStringLiteral("Cannot create Vela's application directory: %1").arg(directory);
            }
            return false;
        }
    }
    return true;
}

QString AppPaths::applicationDirectory(const QString &baseDirectory)
{
    return baseDirectory.isEmpty() ? QString{} : QDir(baseDirectory).filePath(QStringLiteral("vela"));
}
