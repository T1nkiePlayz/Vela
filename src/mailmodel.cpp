#include <QRegularExpression>
#include <QTimer>
#include <QUuid>
#include <QJsonDocument>
#include <QJsonObject>
#include "mailmodel.h"
#include "mailstore.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

MailModel::MailModel(MailStore *store, QObject *parent)
    : QAbstractListModel(parent)
    , m_store(store)
{
    m_snoozeTimer.setSingleShot(true);
    connect(&m_snoozeTimer, &QTimer::timeout, this, &MailModel::wakeSnoozed);
    m_messages = {
        {
            QStringLiteral("maya-launch"),
            QStringLiteral("Maya Chen"),
            QStringLiteral("maya@example.test"),
            QStringLiteral("MC"),
            QStringLiteral("A first look at the new workspace"),
            QStringLiteral("I put together a few directions for the dashboard. Would love your eyes on them."),
            QStringLiteral("Hi there,\n\nI put together a few directions for the dashboard and added them to the shared file. The warm, quieter palette is feeling right to me, but I also kept one brighter option in the mix.\n\nWould love your eyes on them before our check-in tomorrow. No rush tonight.\n\nTalk soon,\nMaya"),
            QStringLiteral("9:41 AM"),
            QStringLiteral("inbox"),
            QStringLiteral("#8b79e8"),
            true,
            true,
            {},
            {},
            {}
        },
        {
            QStringLiteral("daniel-notes"),
            QStringLiteral("Daniel Kim"),
            QStringLiteral("daniel@example.test"),
            QStringLiteral("DK"),
            QStringLiteral("Notes from yesterday's pairing"),
            QStringLiteral("Captured the edge cases we talked through, plus one small follow-up for the sync flow."),
            QStringLiteral("Hi!\n\nThanks again for the pairing session yesterday. I wrote up the edge cases we covered, and added a small follow-up about keeping the sync status visible when the window is tucked away.\n\nI think we're in good shape. Let me know if I missed anything.\n\nDaniel"),
            QStringLiteral("9:18 AM"),
            QStringLiteral("inbox"),
            QStringLiteral("#e2a36f"),
            true,
            false,
            {},
            {},
            {}
        },
        {
            QStringLiteral("weekend-plan"),
            QStringLiteral("Nora Patel"),
            QStringLiteral("nora@example.test"),
            QStringLiteral("NP"),
            QStringLiteral("Saturday, if the weather holds"),
            QStringLiteral("I found a trail that looks manageable and has a very convincing coffee stop at the end."),
            QStringLiteral("Hi there,\n\nI found a trail that looks manageable and has a very convincing coffee stop at the end. Forecast is looking good so far.\n\nWant to meet at the station around 9:30? I can bring snacks if you're sorting out the playlist.\n\nNora"),
            QStringLiteral("8:52 AM"),
            QStringLiteral("inbox"),
            QStringLiteral("#6fae99"),
            true,
            false,
            {},
            {},
            {}
        },
        {
            QStringLiteral("studio-receipt"),
            QStringLiteral("Studio North"),
            QStringLiteral("receipts@example.test"),
            QStringLiteral("SN"),
            QStringLiteral("Your receipt for Studio North"),
            QStringLiteral("Payment received. Your monthly plan renews on December 28."),
            QStringLiteral("Thanks for supporting independent work.\n\nYour monthly Studio plan has been paid. Your next renewal is December 28.\n\nView your receipt in your account whenever you need it."),
            QStringLiteral("Yesterday"),
            QStringLiteral("inbox"),
            QStringLiteral("#d77d89"),
            false,
            false,
            {},
            {},
            {}
        },
        {
            QStringLiteral("release-checklist"),
            QStringLiteral("Leo Martinez"),
            QStringLiteral("leo@example.test"),
            QStringLiteral("LM"),
            QStringLiteral("Re: the tiny details"),
            QStringLiteral("The keyboard shortcuts are in. I added a note about the focus ring so we don't lose it in dark mode."),
            QStringLiteral("This is looking lovely.\n\nThe keyboard shortcuts are in. I added a note about keeping the focus ring visible against the darker surfaces, especially when navigating the message list without a mouse.\n\nThanks for catching those tiny details.\n\nLeo"),
            QStringLiteral("Yesterday"),
            QStringLiteral("inbox"),
            QStringLiteral("#5b91b6"),
            false,
            true,
            {},
            {},
            {}
        },
        {
            QStringLiteral("flight-update"),
            QStringLiteral("Alaska Airlines"),
            QStringLiteral("trips@example.test"),
            QStringLiteral("AA"),
            QStringLiteral("Your trip is coming up"),
            QStringLiteral("A little reminder: your flight to Seattle is in three days."),
            QStringLiteral("Your trip is coming up.\n\nYour boarding pass is ready. Have a great trip."),
            QStringLiteral("Tue"),
            QStringLiteral("inbox"),
            QStringLiteral("#7294b9"),
            false,
            false,
            {},
            {},
            {}
        },
        {
            QStringLiteral("sent-thanks"),
            QStringLiteral("You"),
            QStringLiteral("you@example.test"),
            QStringLiteral("AS"),
            QStringLiteral("Thanks for the thoughtful notes"),
            QStringLiteral("This is exactly the kind of detail I was hoping to catch before the next pass."),
            QStringLiteral("Hi Maya,\n\nThanks for the thoughtful notes. This is exactly the kind of detail I was hoping to catch before the next pass.\n\nI’ll take a closer look this afternoon.\n\nYou"),
            QStringLiteral("Mon"),
            QStringLiteral("sent"),
            QStringLiteral("#8b79e8"),
            false,
            false,
            {},
            {},
            {}
        },
        {
            QStringLiteral("draft-weekly"),
            QStringLiteral("You"),
            QStringLiteral(""),
            QStringLiteral("AS"),
            QStringLiteral("A few things for next week"),
            QStringLiteral("A quiet draft, ready when you are."),
            QStringLiteral("A few things for next week…"),
            QStringLiteral("Draft"),
            QStringLiteral("drafts"),
            QStringLiteral("#8b79e8"),
            false,
            false,
            {},
            {},
            {}
        }
    };

    if (m_store) {
        QList<MailAccount> accounts;
        QString error;
        if (!m_store->loadAccounts(&accounts, &error)) {
            m_initializationError = error;
            return;
        }
        if (!accounts.isEmpty() && !m_store->removePreviewMessages(&error)) {
            m_initializationError = error;
            return;
        }
        QList<QVariantMap> storedMessages;
        if (!m_store->loadMessages(&storedMessages, &error)) {
            m_initializationError = error;
            return;
        }
        if (storedMessages.isEmpty() && accounts.isEmpty()) {
            QList<QVariantMap> samples;
            samples.reserve(m_messages.size());
            for (const Message &message : m_messages) {
                samples.append(toVariantMap(message));
            }
            if (!m_store->saveMessages(samples, &error)) {
                m_initializationError = error;
                return;
            }
        } else {
            m_messages.clear();
            m_messages.reserve(storedMessages.size());
            for (const QVariantMap &message : storedMessages) {
                m_messages.append(fromVariantMap(message));
            }
        }
    }

    m_selectedId = QStringLiteral("maya-launch");
    rebuildVisibleRows();
}

int MailModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_visibleRows.size();
}

QVariant MailModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_visibleRows.size()) {
        return {};
    }

    const Message &message = m_messages.at(m_visibleRows.at(index.row()));
    switch (role) {
    case IdRole: return message.id;
    case FromRole: return message.from;
    case AddressRole: return message.address;
    case InitialsRole: return message.initials;
    case SubjectRole: return message.subject;
    case PreviewRole: return message.preview;
    case BodyRole: return message.body;
    case TimeRole: return message.time;
    case UnreadRole: return message.unread || m_threadUnread.value(index.row(), false);
    case StarredRole: return message.starred;
    case AvatarColorRole: return message.avatarColor;
    case FolderRole: return message.folder;
    case ThreadCountRole: return m_threadCounts.value(index.row(), 1);
    case ThreadKeyRole: return threadKey(message);
    default: return {};
    }
}

QHash<int, QByteArray> MailModel::roleNames() const
{
    return {
        {IdRole, "messageId"},
        {FromRole, "sender"},
        {AddressRole, "address"},
        {InitialsRole, "initials"},
        {SubjectRole, "subject"},
        {PreviewRole, "preview"},
        {BodyRole, "body"},
        {TimeRole, "time"},
        {UnreadRole, "unread"},
        {StarredRole, "starred"},
        {AvatarColorRole, "avatarColor"},
        {FolderRole, "messageFolder"},
        {ThreadCountRole, "threadCount"},
        {ThreadKeyRole, "threadKey"}
    };
}

QString MailModel::folder() const
{
    return m_folder;
}

QString MailModel::searchText() const
{
    return m_searchText;
}

QString MailModel::initializationError() const
{
    return m_initializationError;
}

QVariantMap MailModel::selectedMessage() const
{
    const int index = indexForId(m_selectedId);
    if (index < 0) {
        return {};
    }
    const Message &message = m_messages.at(index);
    QVariantMap selected = toVariantMap(message);
    selected.insert(QStringLiteral("bodyLoading"), message.bodyLoading);
    selected.insert(QStringLiteral("bodyError"), message.bodyError);
    selected.insert(QStringLiteral("insights"),
                    m_store && message.fullBodyLoaded ? m_store->loadInsights(message.id) : QString{});
    selected.insert(QStringLiteral("fullBodySupported"),
                    m_fullBodySupportedAccounts.contains(message.accountId));
    return selected;
}

int MailModel::unreadCount() const
{
    return unreadForFolder(QStringLiteral("inbox"));
}

QVariantList MailModel::suggestContacts(const QString &text) const
{
    return m_store ? m_store->suggestContacts(text) : QVariantList{};
}

int MailModel::unreadForFolder(const QString &folderName) const
{
    return static_cast<int>(std::count_if(m_messages.cbegin(), m_messages.cend(),
        [this, &folderName](const Message &message) {
            const bool inFolder = folderName == QStringLiteral("all") || folderName == QStringLiteral("inbox")
                ? message.folder == QStringLiteral("inbox") && !isSnoozed(message)
                : folderName == QStringLiteral("starred")
                    ? message.starred && message.folder != QStringLiteral("drafts")
                    : message.folder == folderName;
            return inFolder && message.unread;
        }));
}

void MailModel::setFolder(const QString &folderName)
{
    static const QSet<QString> folders{
        QStringLiteral("inbox"),
        QStringLiteral("starred"),
        QStringLiteral("sent"),
        QStringLiteral("drafts"),
        QStringLiteral("all"),
        QStringLiteral("archive"),
        QStringLiteral("trash"),
        QStringLiteral("junk"),
        QStringLiteral("snoozed")
    };
    if (!folders.contains(folderName) || folderName == m_folder) {
        return;
    }

    m_folder = folderName;
    rebuildVisibleRows();
    emit folderChanged();
}

void MailModel::setSearchText(const QString &text)
{
    if (m_searchText == text) {
        return;
    }

    m_searchText = text;
    rebuildVisibleRows();
    emit searchTextChanged();
}

void MailModel::openMessage(const QString &id)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }

    Message &message = m_messages[index];
    if (message.unread) {
        message.unread = false;
        if (!persistMessage(index)) {
            message.unread = true;
            return;
        }
        const int visibleIndex = m_visibleRows.indexOf(index);
        if (visibleIndex >= 0) {
            emit dataChanged(this->index(visibleIndex), this->index(visibleIndex), {UnreadRole});
        }
        queueAction(message, QStringLiteral("read"), true);
        emit unreadCountChanged();
    }
    selectMessage(id);
    requestFullBody(id);
}

void MailModel::retryFullBody(const QString &id)
{
    requestFullBody(id);
}

void MailModel::showMessage(const QString &id)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }
    const QString folder = m_messages.at(index).folder;
    setFolder(folder == QLatin1String("archive") || folder == QLatin1String("trash")
            || folder == QLatin1String("junk") ? folder
                                                                                      : QStringLiteral("inbox"));
    openMessage(id);
}

void MailModel::selectMessage(const QString &id)
{
    if (indexForId(id) < 0 || m_selectedId == id) {
        return;
    }

    m_selectedId = id;
    emit selectedMessageChanged();
}

void MailModel::completeFullBodyFetch(const QString &messageId,
                                      const QString &plainText,
                                      const QString &error,
                                      const QString &insights)
{
    const int index = indexForId(messageId);
    if (index < 0) {
        return;
    }
    Message &message = m_messages[index];
    message.bodyLoading = false;
    message.bodyError.clear();
    if (!error.isEmpty()) {
        message.bodyError = error;
    } else {
        if (!m_store) {
            message.bodyError = QStringLiteral("Local mail storage is unavailable.");
        } else if (m_store->saveFullBody(message.id, message.accountId, message.remoteId,
                                         plainText, &message.bodyError)) {
            message.fullBody = plainText;
            message.fullBodyLoaded = true;
            if (!insights.isEmpty()) {
                m_store->saveInsights(message.id, insights);
            }
        }
    }
    if (m_selectedId == messageId) {
        emit selectedMessageChanged();
    }
}

void MailModel::queueAction(const Message &message, const QString &kind, bool value)
{
    if (!m_store || message.accountId.isEmpty() || message.remoteId.isEmpty()) {
        return; // local-only message
    }
    if (m_store->enqueueAction(message.accountId, message.remoteId, kind, value)) {
        emit actionQueued();
    }
}

void MailModel::toggleRead(const QString &id)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }
    Message &message = m_messages[index];
    message.unread = !message.unread;
    if (!persistMessage(index)) {
        message.unread = !message.unread;
        return;
    }
    queueAction(message, QStringLiteral("read"), !message.unread);
    rebuildVisibleRows();
    emit selectedMessageChanged();
    emit unreadCountChanged();
}

void MailModel::moveToFolder(const QString &id, const QString &folder, const QString &kind)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }
    Message &message = m_messages[index];
    const QString previous = message.folder;
    message.folder = folder;
    if (!persistMessage(index)) {
        message.folder = previous;
        return;
    }
    queueAction(message, kind, true);
    if (m_selectedId == id) {
        m_selectedId.clear();
    }
    rebuildVisibleRows();
    emit selectedMessageChanged();
    emit unreadCountChanged();
}

void MailModel::archive(const QString &id)
{
    moveToFolder(id, QStringLiteral("archive"), QStringLiteral("archive"));
}

void MailModel::moveToTrash(const QString &id)
{
    moveToFolder(id, QStringLiteral("trash"), QStringLiteral("trash"));
}

void MailModel::toggleStar(const QString &id)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }

    m_messages[index].starred = !m_messages.at(index).starred;
    if (!persistMessage(index)) {
        m_messages[index].starred = !m_messages.at(index).starred;
        return;
    }
    queueAction(m_messages.at(index), QStringLiteral("star"), m_messages.at(index).starred);
    const int visibleIndex = m_visibleRows.indexOf(index);
    if (visibleIndex >= 0) {
        emit dataChanged(this->index(visibleIndex), this->index(visibleIndex), {StarredRole});
    }
    if (m_folder == QStringLiteral("starred")) {
        rebuildVisibleRows();
    }
    if (m_selectedId == id) {
        emit selectedMessageChanged();
    }
    emit unreadCountChanged();
}

void MailModel::sendMessage(const QString &to, const QString &subject, const QString &body)
{
    const QString trimmedTo = to.trimmed();
    const QString trimmedSubject = subject.trimmed();
    const QString trimmedBody = body.trimmed();
    if (trimmedTo.isEmpty() || trimmedSubject.isEmpty() || trimmedBody.isEmpty()) {
        return;
    }

    const QString id = QStringLiteral("local-sent-%1").arg(QDateTime::currentMSecsSinceEpoch());
    const QString preview = trimmedBody.left(120).simplified();
    m_messages.prepend({
        id,
        QStringLiteral("You"),
        QStringLiteral("you@example.test"),
        QStringLiteral("AS"),
        trimmedSubject,
        preview,
        trimmedBody,
        QStringLiteral("Just now"),
        QStringLiteral("sent"),
        QStringLiteral("#8b79e8"),
        false,
        false,
        {},
        {},
        {}
    });
    if (!persistMessage(0)) {
        m_messages.removeFirst();
        return;
    }
    m_selectedId = id;
    rebuildVisibleRows();
    emit selectedMessageChanged();
    emit unreadCountChanged();
}

QString MailModel::saveDraft(const QVariantMap &draft)
{
    if (!m_store) {
        return {};
    }
    const QString id = draft.value(QStringLiteral("id")).toString().isEmpty()
        ? QStringLiteral("draft:%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces))
        : draft.value(QStringLiteral("id")).toString();
    const QString plain = draft.value(QStringLiteral("plain")).toString();
    const QString to = draft.value(QStringLiteral("to")).toString().trimmed();
    const QString preview = plain.left(160).simplified();
    const QVariantMap message{
        {QStringLiteral("messageId"), id},
        {QStringLiteral("accountId"), draft.value(QStringLiteral("accountId"))},
        {QStringLiteral("remoteId"), QString{}},
        {QStringLiteral("receivedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("sender"), to.isEmpty() ? tr("(no recipient)") : to},
        {QStringLiteral("address"), to},
        {QStringLiteral("initials"), QStringLiteral("\u270e")},
        {QStringLiteral("subject"), draft.value(QStringLiteral("subject")).toString()},
        {QStringLiteral("preview"), preview},
        {QStringLiteral("body"), preview},
        {QStringLiteral("fullBody"), plain},
        {QStringLiteral("fullBodyLoaded"), true},
        {QStringLiteral("time"), tr("Draft")},
        {QStringLiteral("messageFolder"), QStringLiteral("drafts")},
        {QStringLiteral("avatarColor"), QStringLiteral("#8b79e8")},
        {QStringLiteral("unread"), false},
        {QStringLiteral("starred"), false}};
    // Re-saving keeps the draft's place; first save goes to the top.
    const bool existed = m_store->hasMessage(id);
    if (existed) {
        QString error;
        if (!m_store->saveMessage(message, 0, &error)) {
            return {};
        }
    } else if (!m_store->addLocalMessage(message)) {
        return {};
    }
    const QJsonObject extra{{QStringLiteral("draftHtml"), draft.value(QStringLiteral("html")).toString()},
                            {QStringLiteral("draftCc"), draft.value(QStringLiteral("cc")).toString()},
                            {QStringLiteral("draftBcc"), draft.value(QStringLiteral("bcc")).toString()}};
    m_store->saveInsights(id, QString::fromUtf8(QJsonDocument(extra).toJson(QJsonDocument::Compact)));
    reload();
    return id;
}

QVariantMap MailModel::loadDraft(const QString &id) const
{
    const int index = indexForId(id);
    if (index < 0 || !m_store || m_messages.at(index).folder != QLatin1String("drafts")) {
        return {};
    }
    const Message &message = m_messages.at(index);
    const QJsonObject extra = QJsonDocument::fromJson(m_store->loadInsights(id).toUtf8()).object();
    return {{QStringLiteral("id"), id},
            {QStringLiteral("accountId"), message.accountId},
            {QStringLiteral("to"), message.address},
            {QStringLiteral("cc"), extra.value(QStringLiteral("draftCc")).toString()},
            {QStringLiteral("bcc"), extra.value(QStringLiteral("draftBcc")).toString()},
            {QStringLiteral("subject"), message.subject},
            {QStringLiteral("plain"), message.fullBody},
            {QStringLiteral("html"), extra.value(QStringLiteral("draftHtml")).toString()}};
}

QVariantList MailModel::scheduledSends() const
{
    QVariantList list;
    if (m_store) {
        for (const QVariantMap &item : m_store->scheduledOutbox()) {
            list.append(item);
        }
    }
    return list;
}

void MailModel::deleteDraft(const QString &id)
{
    QString accountId;
    if (const int idx = indexForId(id); idx >= 0) {
        accountId = m_messages.at(idx).accountId;
    }
    if (m_store && id.startsWith(QLatin1String("draft:")) && m_store->deleteLocalMessage(id)) {
        emit draftDeleted(id, accountId);
        if (m_selectedId == id) {
            m_selectedId.clear();
        }
        reload();
        emit selectedMessageChanged();
    }
}

void MailModel::reload()
{
    if (!m_store) {
        return;
    }
    QList<MailAccount> accounts;
    QString error;
    if (!m_store->loadAccounts(&accounts, &error)) {
        emit storageError(error);
        return;
    }
    if (!accounts.isEmpty() && !m_store->removePreviewMessages(&error)) {
        emit storageError(error);
        return;
    }
    m_fullBodySupportedAccounts.clear();
    for (const MailAccount &account : accounts) {
        if (account.enabled && account.provider == MailProvider::Gmail) {
            m_fullBodySupportedAccounts.insert(account.id);
        }
    }
    QList<QVariantMap> storedMessages;
    if (!m_store->loadMessages(&storedMessages, &error)) {
        emit storageError(error);
        return;
    }

    const QString selectedId = m_selectedId;
    m_messages.clear();
    m_messages.reserve(storedMessages.size());
    for (const QVariantMap &message : storedMessages) {
        m_messages.append(fromVariantMap(message));
    }
    m_selectedId = indexForId(selectedId) >= 0
                       ? selectedId
                       : (m_messages.isEmpty() ? QString{} : m_messages.first().id);
    if (m_store) {
        m_snoozes = m_store->loadSnoozes();
    }
    rebuildVisibleRows();
    armSnoozeTimer();
    emit selectedMessageChanged();
    emit unreadCountChanged();
}

bool MailModel::isSnoozed(const Message &message) const
{
    const auto it = m_snoozes.constFind(message.id);
    return it != m_snoozes.constEnd() && it.value() > QDateTime::currentMSecsSinceEpoch();
}

QVariantMap MailModel::unsubscribeInfo(const QString &id) const
{
    QVariantMap out{{QStringLiteral("available"), false}};
    if (!m_store) {
        return out;
    }
    const QVariantMap saved = m_store->unsubscribeFor(id);
    const QString value = saved.value(QStringLiteral("value")).toString();
    QString https;
    QString mailto;
    static const QRegularExpression entry(QStringLiteral("<([^>]+)>"));
    auto matches = entry.globalMatch(value);
    while (matches.hasNext()) {
        const QString url = matches.next().captured(1).trimmed();
        if (https.isEmpty() && url.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
            https = url;
        } else if (mailto.isEmpty() && url.startsWith(QLatin1String("mailto:"), Qt::CaseInsensitive)) {
            mailto = url;
        }
    }
    out.insert(QStringLiteral("https"), https);
    out.insert(QStringLiteral("mailto"), mailto);
    out.insert(QStringLiteral("oneClick"),
               !https.isEmpty()
                   && saved.value(QStringLiteral("post")).toString().contains(
                       QLatin1String("One-Click"), Qt::CaseInsensitive));
    out.insert(QStringLiteral("available"), !https.isEmpty() || !mailto.isEmpty());
    return out;
}

void MailModel::snooze(const QString &id, double untilMs)
{
    const int index = indexForId(id);
    if (index < 0 || !m_store || m_messages.at(index).folder != QLatin1String("inbox")) {
        return;
    }
    const qint64 until = untilMs > QDateTime::currentMSecsSinceEpoch() ? static_cast<qint64>(untilMs) : 0;
    if (!m_store->setSnooze(id, until)) {
        return;
    }
    if (until > 0) {
        m_snoozes.insert(id, until);
    } else {
        m_snoozes.remove(id);
    }
    rebuildVisibleRows();
    armSnoozeTimer();
    emit selectedMessageChanged();
    emit unreadCountChanged();
}

void MailModel::armSnoozeTimer()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    qint64 next = 0;
    for (const qint64 until : std::as_const(m_snoozes)) {
        if (until > now && (next == 0 || until < next)) {
            next = until;
        }
    }
    if (next == 0) {
        m_snoozeTimer.stop();
        return;
    }
    m_snoozeTimer.start(static_cast<int>(std::min<qint64>(next - now + 50, 24LL * 24 * 3600 * 1000)));
}

void MailModel::wakeSnoozed()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_snoozes.begin(); it != m_snoozes.end();) {
        if (it.value() <= now) {
            if (m_store) {
                m_store->setSnooze(it.key(), 0);
            }
            it = m_snoozes.erase(it);
        } else {
            ++it;
        }
    }
    rebuildVisibleRows();
    armSnoozeTimer();
    emit unreadCountChanged();
}

bool MailModel::matches(const Message &message) const
{
    bool inFolder = false;
    if (m_folder == QStringLiteral("all") || m_folder == QStringLiteral("inbox")) {
        inFolder = message.folder == QStringLiteral("inbox") && !isSnoozed(message);
    } else if (m_folder == QStringLiteral("snoozed")) {
        inFolder = message.folder == QStringLiteral("inbox") && isSnoozed(message);
    } else if (m_folder == QStringLiteral("starred")) {
        inFolder = message.starred && message.folder != QStringLiteral("drafts");
    } else {
        inFolder = message.folder == m_folder;
    }
    if (!inFolder) {
        return false;
    }

    const QString query = m_searchText.trimmed();
    if (query.isEmpty()) {
        return true;
    }

    const QString haystack = QStringList{
        message.from, message.address, message.subject, message.preview, message.body,
        message.fullBody
    }.join(u' ');
    return haystack.contains(query, Qt::CaseInsensitive);
}

QString MailModel::threadKey(const Message &message)
{
    if (message.folder == QLatin1String("drafts")) {
        return message.id;
    }
    if (!message.storedThread.isEmpty()) {
        return message.storedThread;
    }
    const QString key = MailStore::subjectThreadKey(message.accountId, message.subject);
    return key.isEmpty() ? message.id : key;
}

void MailModel::muteThread(const QString &id)
{
    const int idx = indexForId(id);
    if (idx < 0) {
        return;
    }
    const QString key = threadKey(m_messages.at(idx));
    m_store->muteThread(m_messages.at(idx).accountId, key);
    archiveThread(id);
}

void MailModel::unmuteThread(const QString &id)
{
    const int idx = indexForId(id);
    if (idx >= 0) {
        m_store->unmuteThread(m_messages.at(idx).accountId, threadKey(m_messages.at(idx)));
    }
}

bool MailModel::isThreadMuted(const QString &id) const
{
    const int idx = indexForId(id);
    return idx >= 0 && m_store->isThreadMuted(m_messages.at(idx).accountId, threadKey(m_messages.at(idx)));
}

QVariantMap MailModel::replyHeaders(const QString &id) const
{
    return m_store->replyHeaders(id);
}

void MailModel::rebuildVisibleRows()
{
    beginResetModel();
    m_visibleRows.clear();
    m_threadCounts.clear();
    m_threadUnread.clear();
    QHash<QString, int> headRow; // thread key -> position in m_visibleRows
    for (int i = 0; i < m_messages.size(); ++i) {
        const Message &message = m_messages.at(i);
        if (!matches(message)) {
            continue;
        }
        if (message.folder != QLatin1String("drafts")) {
            const QString key = threadKey(message);
            const auto it = headRow.constFind(key);
            if (it != headRow.constEnd()) {
                ++m_threadCounts[*it];
                if (message.unread) {
                    m_threadUnread[*it] = true;
                }
                continue;
            }
            headRow.insert(key, m_visibleRows.size());
        }
        m_visibleRows.append(i);
        m_threadCounts.append(1);
        m_threadUnread.append(false);
    }
    endResetModel();
    emit visibleCountChanged();
}

QVariantList MailModel::threadMessages(const QString &id) const
{
    QVariantList out;
    const int idx = indexForId(id);
    if (idx < 0) {
        return out;
    }
    const QString key = threadKey(m_messages.at(idx));
    for (int i = m_messages.size() - 1; i >= 0; --i) { // oldest first
        const Message &m = m_messages.at(i);
        if (m.folder == QLatin1String("trash") || m.folder == QLatin1String("drafts")
            || threadKey(m) != key) {
            continue;
        }
        out.append(QVariantMap{
            {QStringLiteral("messageId"), m.id}, {QStringLiteral("sender"), m.from},
            {QStringLiteral("address"), m.address}, {QStringLiteral("initials"), m.initials},
            {QStringLiteral("avatarColor"), m.avatarColor}, {QStringLiteral("time"), m.time},
            {QStringLiteral("preview"), m.preview}, {QStringLiteral("unread"), m.unread},
            {QStringLiteral("messageFolder"), m.folder},
            {QStringLiteral("current"), m.id == id}});
    }
    return out;
}

QStringList MailModel::threadInboxIds(const QString &id) const
{
    QStringList ids;
    const int idx = indexForId(id);
    if (idx < 0) {
        return ids;
    }
    const QString key = threadKey(m_messages.at(idx));
    for (const Message &m : m_messages) {
        if (m.folder == QLatin1String("inbox") && threadKey(m) == key) {
            ids.append(m.id);
        }
    }
    return ids;
}

void MailModel::archiveThread(const QString &id)
{
    for (const QString &mid : threadInboxIds(id)) {
        archive(mid);
    }
}

void MailModel::trashThread(const QString &id)
{
    for (const QString &mid : threadInboxIds(id)) {
        moveToTrash(mid);
    }
}

int MailModel::indexForId(const QString &id) const
{
    for (int i = 0; i < m_messages.size(); ++i) {
        if (m_messages.at(i).id == id) {
            return i;
        }
    }
    return -1;
}

QVariantMap MailModel::toVariantMap(const Message &message) const
{
    return {
        {QStringLiteral("messageId"), message.id},
        {QStringLiteral("sender"), message.from},
        {QStringLiteral("address"), message.address},
        {QStringLiteral("initials"), message.initials},
        {QStringLiteral("subject"), message.subject},
        {QStringLiteral("preview"), message.preview},
        {QStringLiteral("body"), message.body},
        {QStringLiteral("time"), message.time},
        {QStringLiteral("unread"), message.unread},
        {QStringLiteral("starred"), message.starred},
        {QStringLiteral("avatarColor"), message.avatarColor},
        {QStringLiteral("messageFolder"), message.folder},
        {QStringLiteral("threadKey"), threadKey(message)},
        {QStringLiteral("accountId"), message.accountId},
        {QStringLiteral("remoteId"), message.remoteId},
        {QStringLiteral("receivedAt"), message.receivedAt},
        {QStringLiteral("fullBody"), message.fullBody},
        {QStringLiteral("fullBodyLoaded"), message.fullBodyLoaded}
    };
}

MailModel::Message MailModel::fromVariantMap(const QVariantMap &message) const
{
    Message result{
        message.value(QStringLiteral("messageId")).toString(),
        message.value(QStringLiteral("sender")).toString(),
        message.value(QStringLiteral("address")).toString(),
        message.value(QStringLiteral("initials")).toString(),
        message.value(QStringLiteral("subject")).toString(),
        message.value(QStringLiteral("preview")).toString(),
        message.value(QStringLiteral("body")).toString(),
        message.value(QStringLiteral("time")).toString(),
        message.value(QStringLiteral("messageFolder")).toString(),
        message.value(QStringLiteral("avatarColor")).toString(),
        message.value(QStringLiteral("unread")).toBool(),
        message.value(QStringLiteral("starred")).toBool(),
        message.value(QStringLiteral("accountId")).toString(),
        message.value(QStringLiteral("remoteId")).toString(),
        message.value(QStringLiteral("receivedAt")).toString(),
        message.value(QStringLiteral("fullBody")).toString(),
        message.value(QStringLiteral("fullBodyLoaded")).toBool()
    };
    result.storedThread = message.value(QStringLiteral("storedThreadKey")).toString();
    return result;
}

void MailModel::requestFullBody(const QString &id)
{
    const int index = indexForId(id);
    if (index < 0) {
        return;
    }
    Message &message = m_messages[index];
    if (message.accountId.isEmpty() || message.remoteId.isEmpty()
        || message.fullBodyLoaded || message.bodyLoading) {
        return;
    }
    message.bodyLoading = true;
    message.bodyError.clear();
    if (m_selectedId == id) {
        emit selectedMessageChanged();
    }
    emit fullBodyRequested(message.id, message.accountId, message.remoteId);
}

bool MailModel::persistMessage(int index)
{
    if (!m_store) {
        return true;
    }

    QString error;
    if (m_store->saveMessage(toVariantMap(m_messages.at(index)), index, &error)) {
        return true;
    }
    emit storageError(error);
    return false;
}
