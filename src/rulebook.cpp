#include "rulebook.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

namespace {
const auto kKey = QStringLiteral("rules/json");
const QStringList kFields = {QStringLiteral("from"), QStringLiteral("subject"), QStringLiteral("body"),
                             QStringLiteral("any")};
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
        const QVariantMap rule = normalize(v.toObject().toVariantMap());
        if (!rule.isEmpty()) {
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
    return addRule(name, QStringLiteral("all"),
                   {QVariantMap{{QStringLiteral("field"), field}, {QStringLiteral("op"), QStringLiteral("contains")},
                                {QStringLiteral("text"), text}}},
                   {action});
}

bool RuleBook::addRule(const QString &name, const QString &match, const QVariantList &conditions,
                       const QStringList &actions)
{
    if (m_rules.size() >= 100) {
        return false;
    }
    QVariantMap rule{{QStringLiteral("name"), name.trimmed()},
                     {QStringLiteral("enabled"), true},
                     {QStringLiteral("match"), match},
                     {QStringLiteral("conditions"), conditions},
                     {QStringLiteral("actions"), actions}};
    rule = normalize(rule);
    if (rule.isEmpty()) {
        return false;
    }
    m_rules.append(rule);
    save();
    emit changed();
    return true;
}

QVariantMap RuleBook::normalize(const QVariantMap &input)
{
    static const QStringList ops = {QStringLiteral("contains"), QStringLiteral("not"), QStringLiteral("is"),
                                    QStringLiteral("starts")};
    QVariantList rawConditions = input.value(QStringLiteral("conditions")).toList();
    QStringList rawActions = input.value(QStringLiteral("actions")).toStringList();
    if (rawConditions.isEmpty()) { // legacy single-condition shape
        rawConditions = {QVariantMap{{QStringLiteral("field"), input.value(QStringLiteral("field"))},
                                     {QStringLiteral("text"), input.value(QStringLiteral("text"))}}};
    }
    if (rawActions.isEmpty() && !input.value(QStringLiteral("action")).toString().isEmpty()) {
        rawActions = {input.value(QStringLiteral("action")).toString()};
    }
    QVariantList conditions;
    for (const QVariant &v : rawConditions) {
        const QVariantMap c = v.toMap();
        const QString field = c.value(QStringLiteral("field")).toString();
        QString op = c.value(QStringLiteral("op")).toString();
        const QString text = c.value(QStringLiteral("text")).toString().trimmed();
        if (!kFields.contains(field) || text.isEmpty()) {
            return {};
        }
        if (!ops.contains(op)) {
            op = QStringLiteral("contains");
        }
        conditions.append(QVariantMap{{QStringLiteral("field"), field}, {QStringLiteral("op"), op},
                                      {QStringLiteral("text"), text}});
    }
    QStringList actions;
    for (const QString &a : std::as_const(rawActions)) {
        if (!kActions.contains(a)) {
            return {};
        }
        if (!actions.contains(a)) {
            actions << a;
        }
    }
    if (conditions.isEmpty() || conditions.size() > 8 || actions.isEmpty()) {
        return {};
    }
    const QVariantMap first = conditions.first().toMap();
    QString name = input.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) {
        name = first.value(QStringLiteral("text")).toString();
    }
    return {{QStringLiteral("name"), name},
            {QStringLiteral("enabled"), input.value(QStringLiteral("enabled"), true).toBool()},
            {QStringLiteral("match"), input.value(QStringLiteral("match")).toString() == QLatin1String("any")
                                           ? QStringLiteral("any") : QStringLiteral("all")},
            {QStringLiteral("conditions"), conditions},
            {QStringLiteral("actions"), actions}};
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

namespace {
bool textMatches(const QString &haystack, const QString &op, const QString &needle)
{
    if (op == QLatin1String("is")) {
        return haystack.trimmed().compare(needle, Qt::CaseInsensitive) == 0;
    }
    if (op == QLatin1String("starts")) {
        return haystack.trimmed().startsWith(needle, Qt::CaseInsensitive);
    }
    return haystack.contains(needle, Qt::CaseInsensitive);
}

bool conditionHolds(const QVariantMap &c, const QVariantMap &message)
{
    const QString from = message.value(QStringLiteral("sender")).toString() + u' '
        + message.value(QStringLiteral("address")).toString();
    const QString subject = message.value(QStringLiteral("subject")).toString();
    const QString preview = message.value(QStringLiteral("preview")).toString();
    const QString field = c.value(QStringLiteral("field")).toString();
    const QString op = c.value(QStringLiteral("op")).toString();
    const QString text = c.value(QStringLiteral("text")).toString();
    const QString positiveOp = op == QLatin1String("not") ? QStringLiteral("contains") : op;
    bool hit = false;
    if (field == QLatin1String("from")) {
        hit = textMatches(from, positiveOp, text);
    } else if (field == QLatin1String("subject")) {
        hit = textMatches(subject, positiveOp, text);
    } else if (field == QLatin1String("body")) {
        hit = textMatches(preview, positiveOp, text);
    } else {
        hit = textMatches(from, positiveOp, text) || textMatches(subject, positiveOp, text)
            || textMatches(preview, positiveOp, text);
    }
    return op == QLatin1String("not") ? !hit : hit;
}
}

RuleBook::Outcome RuleBook::evaluate(const QVariantList &rules, const QVariantMap &message)
{
    Outcome out;
    for (const QVariant &v : rules) {
        if (!v.toMap().value(QStringLiteral("enabled"), true).toBool()) {
            continue;
        }
        const QVariantMap rule = normalize(v.toMap());
        if (rule.isEmpty()) {
            continue;
        }
        const bool all = rule.value(QStringLiteral("match")).toString() != QLatin1String("any");
        bool hit = all;
        for (const QVariant &cv : rule.value(QStringLiteral("conditions")).toList()) {
            const bool holds = conditionHolds(cv.toMap(), message);
            if (all && !holds) {
                hit = false;
                break;
            }
            if (!all && holds) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            continue;
        }
        for (const QString &action : rule.value(QStringLiteral("actions")).toStringList()) {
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
    }
    if (out.trash) {
        out.archive = false; // trash wins over archive
    }
    return out;
}
