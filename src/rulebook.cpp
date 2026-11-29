#include "rulebook.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

namespace {
const auto kKey = QStringLiteral("rules/json");
const QStringList kFields = {QStringLiteral("from"), QStringLiteral("subject"), QStringLiteral("any")};
const QStringList kActions = {QStringLiteral("read"), QStringLiteral("star"), QStringLiteral("archive"),
                              QStringLiteral("trash")};
}

RuleBook::RuleBook(QObject *parent)
    : QObject(parent)
    , m_rules(load())
{
}

QVariantList RuleBook::load()
{
    QSettings settings;
    settings.sync();
    const QJsonArray array = QJsonDocument::fromJson(settings.value(kKey).toByteArray()).array();
    QVariantList out;
    for (const QJsonValue &v : array) {
        const QVariantMap rule = v.toObject().toVariantMap();
        if (kFields.contains(rule.value(QStringLiteral("field")).toString())
            && kActions.contains(rule.value(QStringLiteral("action")).toString())
            && !rule.value(QStringLiteral("text")).toString().isEmpty()) {
            out.append(rule);
        }
    }
    return out;
}

void RuleBook::save() const
{
    QJsonArray array;
    for (const QVariant &v : m_rules) {
        array.append(QJsonObject::fromVariantMap(v.toMap()));
    }
    QSettings settings;
    settings.setValue(kKey, QJsonDocument(array).toJson(QJsonDocument::Compact));
    settings.sync();
}

bool RuleBook::add(const QString &name, const QString &field, const QString &text, const QString &action)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !kFields.contains(field) || !kActions.contains(action)
        || m_rules.size() >= 100) {
        return false;
    }
    m_rules.append(QVariantMap{{QStringLiteral("name"), name.trimmed().isEmpty() ? trimmed : name.trimmed()},
                               {QStringLiteral("enabled"), true},
                               {QStringLiteral("field"), field},
                               {QStringLiteral("text"), trimmed},
                               {QStringLiteral("action"), action}});
    save();
    emit changed();
    return true;
}

void RuleBook::remove(int index)
{
    if (index < 0 || index >= m_rules.size()) {
        return;
    }
    m_rules.removeAt(index);
    save();
    emit changed();
}

void RuleBook::setEnabled(int index, bool enabled)
{
    if (index < 0 || index >= m_rules.size()) {
        return;
    }
    QVariantMap rule = m_rules.at(index).toMap();
    rule.insert(QStringLiteral("enabled"), enabled);
    m_rules[index] = rule;
    save();
    emit changed();
}

RuleBook::Outcome RuleBook::evaluate(const QVariantList &rules, const QVariantMap &message)
{
    Outcome out;
    const QString from = message.value(QStringLiteral("sender")).toString() + u' '
        + message.value(QStringLiteral("address")).toString();
    const QString subject = message.value(QStringLiteral("subject")).toString();
    const QString preview = message.value(QStringLiteral("preview")).toString();
    for (const QVariant &v : rules) {
        const QVariantMap rule = v.toMap();
        if (!rule.value(QStringLiteral("enabled"), true).toBool()) {
            continue;
        }
        const QString text = rule.value(QStringLiteral("text")).toString();
        const QString field = rule.value(QStringLiteral("field")).toString();
        const bool hit = (field == QLatin1String("from") && from.contains(text, Qt::CaseInsensitive))
            || (field == QLatin1String("subject") && subject.contains(text, Qt::CaseInsensitive))
            || (field == QLatin1String("any")
                && (from.contains(text, Qt::CaseInsensitive) || subject.contains(text, Qt::CaseInsensitive)
                    || preview.contains(text, Qt::CaseInsensitive)));
        if (!hit) {
            continue;
        }
        const QString action = rule.value(QStringLiteral("action")).toString();
        if (action == QLatin1String("read")) {
            out.markRead = true;
        } else if (action == QLatin1String("star")) {
            out.star = true;
        } else if (action == QLatin1String("archive")) {
            out.archive = true;
        } else if (action == QLatin1String("trash")) {
            out.trash = true;
        }
    }
    if (out.trash) {
        out.archive = false; // trash wins over archive
    }
    return out;
}
