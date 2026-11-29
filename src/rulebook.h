#pragma once

#include <QObject>
#include <QVariantList>
#include <QVariantMap>

// User mail rules. Each rule: {name, enabled, match(all|any), conditions:[{field(from|subject|body|any),
// op(contains|not|is|starts), text}], actions:[read|star|archive|trash]}. Legacy single
// {field,text,action} rules are normalized on load.
// Stored as JSON in QSettings so the UI edits them and the daemon re-reads them per sync.
class RuleBook final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList rules READ rules NOTIFY changed)
public:
    struct Outcome {
        bool markRead = false;
        bool star = false;
        bool archive = false;
        bool trash = false;
        bool any() const { return markRead || star || archive || trash; }
    };

    explicit RuleBook(QObject *parent = nullptr);
    QVariantList rules() const { return m_rules; }
    Q_INVOKABLE bool add(const QString &name, const QString &field, const QString &text,
                         const QString &action);
    // Multi-condition rule. conditions: [{field, op, text}], actions: list of action keys.
    Q_INVOKABLE bool addRule(const QString &name, const QString &match,
                             const QVariantList &conditions, const QStringList &actions);
    Q_INVOKABLE void remove(int index);
    Q_INVOKABLE void setEnabled(int index, bool enabled);

    // Fresh read from settings (for the daemon, which does not share this instance).
    static QVariantList load();
    // Evaluates rules against a message map (sender, address, subject, preview).
    static QVariantMap normalize(const QVariantMap &rule); // empty map when invalid
    static Outcome evaluate(const QVariantList &rules, const QVariantMap &message);

signals:
    void changed();

private:
    void save() const;
    QVariantList m_rules;
};
