#pragma once

#include <QString>

class AppPaths final
{
public:
    static QString configDirectory();
    static QString dataDirectory();
    static QString cacheDirectory();
    static QString daemonSocketPath();
    static bool ensure(QString *error = nullptr);

private:
    static QString applicationDirectory(const QString &baseDirectory);
};
