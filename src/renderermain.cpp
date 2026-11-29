// velarender: sandboxed HTML sanitizer process. Reads untrusted HTML (UTF-8) on
// stdin, writes {"html":..., "blockedImages":n} JSON on stdout. No network, no
// file access beyond stdio, hard CPU/memory limits.
#include "htmlsanitizer.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {
void limit(int resource, rlim_t value)
{
    const rlimit lim{value, value};
    setrlimit(resource, &lim);
}
}

int main(int argc, char *argv[])
{
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    limit(RLIMIT_CPU, 5);
    limit(RLIMIT_AS, rlim_t(512) << 20);
    limit(RLIMIT_NOFILE, 32);
    limit(RLIMIT_FSIZE, rlim_t(16) << 20);
    limit(RLIMIT_CORE, 0);
    QCoreApplication app(argc, argv);
    QByteArray input;
    char buffer[65536];
    size_t got;
    while (input.size() < (8 << 20) && (got = std::fread(buffer, 1, sizeof buffer, stdin)) > 0) {
        input.append(buffer, qsizetype(got));
    }
    const HtmlSanitizer::Result r = HtmlSanitizer::sanitize(QString::fromUtf8(input));
    const QByteArray out = QJsonDocument(QJsonObject{{QStringLiteral("html"), r.html},
                                                     {QStringLiteral("blockedImages"), r.blockedImages},
                                                     {QStringLiteral("htmlWithImages"), r.htmlWithImages}})
                               .toJson(QJsonDocument::Compact);
    std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
    return 0;
}
