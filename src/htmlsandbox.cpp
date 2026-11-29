#include "htmlsandbox.h"

#include "htmlsanitizer.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

namespace HtmlSandbox {

bool sanitize(const QString &html, QString *out, int *blocked, QString *withImages)
{
    QString ignored;
    if (!withImages) {
        withImages = &ignored;
    }
    withImages->clear();
    out->clear();
    *blocked = 0;
    if (html.trimmed().isEmpty()) {
        return false;
    }
    const QString helper = QCoreApplication::applicationDirPath() + QStringLiteral("/velarender");
    if (!QFile::exists(helper)) {
        const HtmlSanitizer::Result r = HtmlSanitizer::sanitize(html);
        *out = r.html;
        *blocked = r.blockedImages;
        *withImages = r.htmlWithImages;
        return true;
    }
    QProcess process;
    process.setProcessEnvironment(QProcessEnvironment()); // empty environment
    process.start(helper, {});
    if (!process.waitForStarted(2000)) {
        return false;
    }
    process.write(html.toUtf8());
    process.closeWriteChannel();
    if (!process.waitForFinished(6000)) {
        process.kill();
        process.waitForFinished(500);
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    *out = o.value(QStringLiteral("html")).toString();
    *blocked = o.value(QStringLiteral("blockedImages")).toInt();
    *withImages = o.value(QStringLiteral("htmlWithImages")).toString();
    return !out->trimmed().isEmpty();
}

QString attachHtml(const QString &insightsJson, const QString &untrustedHtml)
{
    QString clean;
    QString withImages;
    int blocked = 0;
    if (!sanitize(untrustedHtml, &clean, &blocked, &withImages)) {
        return insightsJson;
    }
    QJsonObject o = QJsonDocument::fromJson(insightsJson.toUtf8()).object();
    o.insert(QStringLiteral("html"), clean);
    o.insert(QStringLiteral("blockedImages"), blocked);
    if (!withImages.isEmpty()) {
        o.insert(QStringLiteral("htmlWithImages"), withImages);
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

}
