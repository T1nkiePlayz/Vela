#include <QMutex>
#include <QHash>
#include "syncclient.h"

#include "credentialvault.h"
#include "imapconnection.h"
#include "mimebuilder.h"
#include "htmlsandbox.h"
#include "mimeparser.h"
#include "smtpclient.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>
#include <QUrlQuery>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <curl/curl.h>

#include <algorithm>
#include <mutex>
#include <utility>

namespace {

constexpr qint64 kMaximumJobDurationMs = 45'000;
constexpr long kMaximumRequestDurationMs = 10'000;
constexpr qsizetype kMaximumResponseBytes = 2 * 1024 * 1024;
constexpr qsizetype kMaximumMessageResponseBytes = 16 * 1024 * 1024;
constexpr int kMaximumMessagesPerSync = 50;

struct ResponseBuffer {
    QByteArray bytes;
    bool overflowed = false;
    qsizetype maximumBytes = kMaximumResponseBytes;
};

struct RequestBudget {
    QElapsedTimer timer;

    RequestBudget() { timer.start(); }

    long remaining() const
    {
        const qint64 left = kMaximumJobDurationMs - timer.elapsed();
        return left <= 0 ? 0L : static_cast<long>(std::min<qint64>(left, kMaximumRequestDurationMs));
    }
};

struct TransferResult {
    QByteArray body;
    QString error;
    long status = 0;
    bool succeeded = false;
};

void initializeCurl()
{
    static std::once_flag initialized;
    std::call_once(initialized, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

size_t receiveResponse(char *data, size_t size, size_t count, void *userData)
{
    auto *buffer = static_cast<ResponseBuffer *>(userData);
    const size_t byteCount = size * count;
    if (byteCount > static_cast<size_t>(buffer->maximumBytes - buffer->bytes.size())) {
        buffer->overflowed = true;
        return 0;
    }
    buffer->bytes.append(data, static_cast<qsizetype>(byteCount));
    return byteCount;
}

int abortIfCancelled(void *userData, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto *cancellation = static_cast<const std::atomic_bool *>(userData);
    return cancellation && cancellation->load(std::memory_order_relaxed) ? 1 : 0;
}

bool isLoopbackUrl(const QUrl &url)
{
    const QString host = url.host().toLower();
    if (host == QStringLiteral("localhost")) {
        return true;
    }
    QHostAddress address;
    return address.setAddress(host) && address.isLoopback();
}

bool isSafeHttpEndpoint(const QUrl &url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || !url.fragment().isEmpty()) {
        return false;
    }
    return url.scheme() == QStringLiteral("https")
        || (url.scheme() == QStringLiteral("http") && isLoopbackUrl(url));
}

bool isSafeImapEndpoint(const QUrl &url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || !url.fragment().isEmpty()) {
        return false;
    }
    return url.scheme() == QStringLiteral("imaps")
        || (url.scheme() == QStringLiteral("imap") && isLoopbackUrl(url));
}

TransferResult performHttp(CURL *curl,
                           const QUrl &url,
                           const QByteArray &method,
                           const QByteArray &body,
                           const QByteArray &bearerToken,
                           RequestBudget *budget,
                           const SyncCancellationToken &cancellation,
                           qsizetype maximumResponseBytes = kMaximumResponseBytes,
                           const char *contentType = "Content-Type: application/x-www-form-urlencoded")
{
    TransferResult result;
    if (cancellation && cancellation->load(std::memory_order_relaxed)) {
        result.error = QStringLiteral("Sync cancelled because the account is being removed.");
        return result;
    }
    if (!isSafeHttpEndpoint(url)) {
        result.error = QStringLiteral("The provider endpoint must use HTTPS; HTTP is allowed only on loopback.");
        return result;
    }
    const long timeout = budget->remaining();
    if (timeout <= 0) {
        result.error = QStringLiteral("The provider sync exceeded its time limit.");
        return result;
    }

    curl_easy_reset(curl);
    ResponseBuffer response{{}, false, maximumResponseBytes};
    curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/json");
    QByteArray authorizationHeader;
    if (!bearerToken.isEmpty()) {
        authorizationHeader = QByteArrayLiteral("Authorization: Bearer ") + bearerToken;
        headers = curl_slist_append(headers, authorizationHeader.constData());
    }
    if (method == QByteArrayLiteral("POST")) {
        headers = curl_slist_append(headers, contentType);
    }

    const QByteArray encodedUrl = url.toString(QUrl::FullyEncoded).toUtf8();
    curl_easy_setopt(curl, CURLOPT_URL, encodedUrl.constData());
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveResponse);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, timeout);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, abortIfCancelled);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancellation.get());
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, cancellation ? 0L : 1L);
    if (method == QByteArrayLiteral("POST")) {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.constData());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    } else {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }

    const CURLcode code = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
    curl_slist_free_all(headers);
    result.body = std::move(response.bytes);
    if (response.overflowed) {
        result.error = QStringLiteral("The provider response exceeded Vela's size limit.");
    } else if (code == CURLE_ABORTED_BY_CALLBACK && cancellation
               && cancellation->load(std::memory_order_relaxed)) {
        result.error = QStringLiteral("Sync cancelled because the account is being removed.");
    } else if (code != CURLE_OK) {
        result.error = QStringLiteral("The provider request failed: %1")
                           .arg(QString::fromUtf8(curl_easy_strerror(code)));
    } else {
        result.succeeded = result.status >= 200 && result.status < 300;
        if (!result.succeeded) {
            result.error = QStringLiteral("The provider returned HTTP %1.").arg(result.status);
        }
    }
    return result;
}

QUrl appendApiPath(const QUrl &base, const QString &path)
{
    QUrl url = base;
    QString basePath = url.path();
    while (basePath.endsWith(u'/')) {
        basePath.chop(1);
    }
    url.setPath(basePath + path);
    return url;
}

QUrl apiUrl(const QUrl &base, const QString &path, const QUrlQuery &query = {})
{
    QUrl url = appendApiPath(base, path);
    url.setQuery(query);
    return url;
}

QString headerValue(const QJsonObject &payload, const QString &name)
{
    const QJsonArray headers = payload.value(QStringLiteral("headers")).toArray();
    for (const QJsonValue &value : headers) {
        const QJsonObject header = value.toObject();
        if (header.value(QStringLiteral("name")).toString().compare(name, Qt::CaseInsensitive) == 0) {
            return header.value(QStringLiteral("value")).toString().trimmed();
        }
    }
    return {};
}

QString decodeBase64Url(const QString &encodedText)
{
    QByteArray encoded = encodedText.toLatin1();
    encoded.replace('-', '+');
    encoded.replace('_', '/');
    while (encoded.size() % 4 != 0) {
        encoded.append('=');
    }
    return QString::fromUtf8(QByteArray::fromBase64(encoded));
}

bool findPlainTextPart(const QJsonObject &part,
                       QString *plainText,
                       int depth,
                       int *partsRemaining,
                       const QString &wantedMime = QStringLiteral("text/plain"))
{
    if (depth > 64 || !partsRemaining || *partsRemaining <= 0) {
        return false;
    }
    --*partsRemaining;
    const QString mimeType = part.value(QStringLiteral("mimeType")).toString().toLower();
    const QString filename = part.value(QStringLiteral("filename")).toString();
    const QJsonObject body = part.value(QStringLiteral("body")).toObject();
    if (mimeType == wantedMime && filename.isEmpty()
        && body.contains(QStringLiteral("data"))) {
        *plainText = decodeBase64Url(body.value(QStringLiteral("data")).toString());
        plainText->replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        plainText->replace(u'\r', u'\n');
        return true;
    }

    for (const QJsonValue &child : part.value(QStringLiteral("parts")).toArray()) {
        if (findPlainTextPart(child.toObject(), plainText, depth + 1, partsRemaining, wantedMime)) {
            return true;
        }
    }
    return false;
}

void collectGmailAttachments(const QJsonObject &part, QJsonArray *out, int depth, int *left)
{
    if (depth > 64 || *left <= 0) {
        return;
    }
    --*left;
    const QString filename = part.value(QStringLiteral("filename")).toString();
    const QJsonObject body = part.value(QStringLiteral("body")).toObject();
    const QString id = body.value(QStringLiteral("attachmentId")).toString();
    if (!filename.isEmpty() && !id.isEmpty() && out->size() < 50) {
        out->append(QJsonObject{{QStringLiteral("name"), filename.left(200)},
                                {QStringLiteral("type"), part.value(QStringLiteral("mimeType")).toString()},
                                {QStringLiteral("size"), body.value(QStringLiteral("size")).toInt()},
                                {QStringLiteral("id"), id}});
    }
    for (const QJsonValue &child : part.value(QStringLiteral("parts")).toArray()) {
        collectGmailAttachments(child.toObject(), out, depth + 1, left);
    }
}

QString senderName(const QString &fromHeader, QString *address)
{
    static const QRegularExpression addressExpression(
        QStringLiteral("^\\s*(.*?)\\s*<([^<>]+)>\\s*$"));
    const QRegularExpressionMatch match = addressExpression.match(fromHeader);
    if (match.hasMatch()) {
        QString name = match.captured(1).trimmed();
        if (name.startsWith(u'"') && name.endsWith(u'"') && name.size() > 1) {
            name = name.mid(1, name.size() - 2);
        }
        *address = match.captured(2).trimmed();
        return name.isEmpty() ? *address : name;
    }
    *address = fromHeader.trimmed();
    return *address;
}

QString initialsFor(const QString &name)
{
    const QStringList words = name.simplified().split(u' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) {
        return QStringLiteral("?");
    }
    if (words.size() == 1) {
        return words.first().left(2).toUpper();
    }
    return words.first().left(1).toUpper() + words.last().left(1).toUpper();
}

QString timeLabel(const QDateTime &dateTime)
{
    if (!dateTime.isValid()) {
        return QStringLiteral("Unknown");
    }
    return QLocale().toString(dateTime.toLocalTime(), QLocale::ShortFormat);
}

QVariantMap gmailMessage(const MailAccount &account, const QString &remoteId,
                         const QJsonObject &object)
{
    const QJsonObject payload = object.value(QStringLiteral("payload")).toObject();
    QString address;
    const QString from = senderName(headerValue(payload, QStringLiteral("From")), &address);
    const QString snippet = object.value(QStringLiteral("snippet")).toString().simplified();
    const QJsonArray labels = object.value(QStringLiteral("labelIds")).toArray();
    QStringList labelIds;
    for (const QJsonValue &label : labels) {
        labelIds.append(label.toString());
    }
    bool timestampValid = false;
    const qint64 timestamp = object.value(QStringLiteral("internalDate")).toString().toLongLong(&timestampValid);
    const QDateTime received = timestampValid
        ? QDateTime::fromMSecsSinceEpoch(timestamp, QTimeZone::UTC)
        : QDateTime::fromString(headerValue(payload, QStringLiteral("Date")), Qt::RFC2822Date);

    return {
        {QStringLiteral("messageId"), QStringLiteral("gmail:%1:%2").arg(account.id, remoteId)},
        {QStringLiteral("accountId"), account.id},
        {QStringLiteral("remoteId"), remoteId},
        {QStringLiteral("receivedAt"), received.isValid() ? received.toString(Qt::ISODateWithMs) : QString{}},
        {QStringLiteral("sender"), from},
        {QStringLiteral("address"), address},
        {QStringLiteral("initials"), initialsFor(from)},
        {QStringLiteral("subject"), headerValue(payload, QStringLiteral("Subject"))},
        {QStringLiteral("preview"), snippet},
        {QStringLiteral("body"), snippet},
        {QStringLiteral("fullBody"), QString{}},
        {QStringLiteral("fullBodyLoaded"), false},
        {QStringLiteral("time"), timeLabel(received)},
        {QStringLiteral("messageFolder"), QStringLiteral("inbox")},
        {QStringLiteral("avatarColor"), QStringLiteral("#8b79e8")},
        {QStringLiteral("unread"), labelIds.contains(QStringLiteral("UNREAD"))},
        {QStringLiteral("starred"), labelIds.contains(QStringLiteral("STARRED"))},
        {QStringLiteral("listUnsubscribe"), headerValue(payload, QStringLiteral("List-Unsubscribe"))},
        {QStringLiteral("listUnsubscribePost"), headerValue(payload, QStringLiteral("List-Unsubscribe-Post"))},
        {QStringLiteral("threadId"), object.value(QStringLiteral("threadId")).toString()},
        {QStringLiteral("rfcId"), headerValue(payload, QStringLiteral("Message-ID"))},
        {QStringLiteral("inReplyTo"), headerValue(payload, QStringLiteral("In-Reply-To"))},
        {QStringLiteral("references"), headerValue(payload, QStringLiteral("References"))}
    };
}

QList<QByteArray> imapLiterals(const QByteArray &response, QList<QByteArray> *prefixes)
{
    QList<QByteArray> literals;
    qsizetype cursor = 0;
    while (cursor < response.size()) {
        const qsizetype marker = response.indexOf(u'{', cursor);
        if (marker < 0) {
            break;
        }
        qsizetype digitEnd = marker + 1;
        while (digitEnd < response.size() && response.at(digitEnd) >= '0'
               && response.at(digitEnd) <= '9') {
            ++digitEnd;
        }
        if (digitEnd == marker + 1 || digitEnd + 2 >= response.size()
            || response.at(digitEnd) != '}'
            || response.at(digitEnd + 1) != '\r'
            || response.at(digitEnd + 2) != '\n') {
            cursor = marker + 1;
            continue;
        }
        bool lengthValid = false;
        const qlonglong length = response.mid(marker + 1, digitEnd - marker - 1).toLongLong(&lengthValid);
        const qsizetype dataStart = digitEnd + 3;
        if (!lengthValid || length < 0 || length > response.size() - dataStart) {
            break;
        }
        prefixes->append(response.mid(cursor, marker - cursor));
        literals.append(response.mid(dataStart, static_cast<qsizetype>(length)));
        cursor = dataStart + static_cast<qsizetype>(length);
    }
    return literals;
}

QHash<QString, QString> parseImapHeaders(const QByteArray &rawHeaders)
{
    QHash<QString, QString> headers;
    QString pendingName;
    QString pendingValue;
    const QString text = QString::fromUtf8(rawHeaders);
    for (QString line : text.split(QStringLiteral("\r\n"))) {
        if ((line.startsWith(u' ') || line.startsWith(u'\t')) && !pendingName.isEmpty()) {
            pendingValue += u' ' + line.trimmed();
            continue;
        }
        if (!pendingName.isEmpty()) {
            headers.insert(pendingName, pendingValue.trimmed());
        }
        const qsizetype separator = line.indexOf(u':');
        pendingName = separator > 0 ? line.left(separator).trimmed().toLower() : QString{};
        pendingValue = separator > 0 ? line.mid(separator + 1).trimmed() : QString{};
    }
    if (!pendingName.isEmpty()) {
        headers.insert(pendingName, pendingValue.trimmed());
    }
    return headers;
}

QVariantMap imapMessage(const MailAccount &account, const QByteArray &response,
                        const QByteArray &headerLiteral, const QByteArray &bodyLiteral,
                        QString *error)
{
    QByteArray protocol;
    QList<QByteArray> prefixes;
    const QList<QByteArray> literals = imapLiterals(response, &prefixes);
    qsizetype cursor = 0;
    qsizetype literalIndex = 0;
    while (literalIndex < prefixes.size()) {
        protocol += prefixes.at(literalIndex);
        protocol += '\n';
        const qsizetype marker = response.indexOf(u'{', cursor);
        const qsizetype digitEnd = response.indexOf("}\r\n", marker) + 1;
        bool lengthValid = false;
        const qlonglong length = response.mid(marker + 1, digitEnd - marker - 2).toLongLong(&lengthValid);
        if (!lengthValid || length < 0) {
            break;
        }
        cursor = digitEnd + 2 + static_cast<qsizetype>(length);
        ++literalIndex;
    }
    protocol += response.mid(cursor);
    Q_UNUSED(literals);
    static const QRegularExpression uidExpression(QStringLiteral("\\bUID\\s+(\\d+)"),
                                                   QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch uidMatch = uidExpression.match(QString::fromUtf8(protocol));
    if (!uidMatch.hasMatch()) {
        if (error) {
            *error = QStringLiteral("PurelyMail returned a message without a UID.");
        }
        return {};
    }

    const QHash<QString, QString> headers = parseImapHeaders(headerLiteral);
    QString address;
    const QString from = senderName(headers.value(QStringLiteral("from")), &address);
    const QDateTime received = QDateTime::fromString(headers.value(QStringLiteral("date")),
                                                      Qt::RFC2822Date);
    const QString preview = QString::fromUtf8(bodyLiteral).simplified().left(500);
    static const QRegularExpression flagsExpression(QStringLiteral("\\bFLAGS\\s+\\(([^)]*)\\)"),
                                                     QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch flagsMatch = flagsExpression.match(QString::fromUtf8(protocol));
    const QString flags = flagsMatch.captured(1).toUpper();
    const QString uid = uidMatch.captured(1);

    return {
        {QStringLiteral("messageId"), QStringLiteral("purelymail:%1:%2").arg(account.id, uid)},
        {QStringLiteral("accountId"), account.id},
        {QStringLiteral("remoteId"), uid},
        {QStringLiteral("receivedAt"), received.isValid() ? received.toString(Qt::ISODateWithMs) : QString{}},
        {QStringLiteral("sender"), from},
        {QStringLiteral("address"), address},
        {QStringLiteral("initials"), initialsFor(from)},
        {QStringLiteral("subject"), headers.value(QStringLiteral("subject"))},
        {QStringLiteral("preview"), preview},
        {QStringLiteral("body"), preview},
        {QStringLiteral("fullBody"), QString{}},
        {QStringLiteral("fullBodyLoaded"), false},
        {QStringLiteral("time"), timeLabel(received)},
        {QStringLiteral("messageFolder"), QStringLiteral("inbox")},
        {QStringLiteral("avatarColor"), QStringLiteral("#8bb7a5")},
        {QStringLiteral("unread"), !flags.contains(QStringLiteral("\\SEEN"))},
        {QStringLiteral("starred"), flags.contains(QStringLiteral("\\FLAGGED"))},
        {QStringLiteral("listUnsubscribe"), headers.value(QStringLiteral("list-unsubscribe"))},
        {QStringLiteral("listUnsubscribePost"), headers.value(QStringLiteral("list-unsubscribe-post"))},
        {QStringLiteral("toHeader"), headers.value(QStringLiteral("to"))},
        {QStringLiteral("rfcId"), headers.value(QStringLiteral("message-id"))},
        {QStringLiteral("inReplyTo"), headers.value(QStringLiteral("in-reply-to"))},
        {QStringLiteral("references"), headers.value(QStringLiteral("references"))}
    };
}

bool validAccount(const MailAccount &account, MailProvider provider, const QString &secret,
                  QString *error)
{
    if (account.provider != provider || account.id.trimmed().isEmpty()
        || account.email.trimmed().isEmpty() || secret.isEmpty()) {
        if (error) {
            *error = QStringLiteral("The account or its secure credential is missing.");
        }
        return false;
    }
    return true;
}

} // namespace

GmailSyncClient::GmailSyncClient(GmailSyncEndpoints endpoints)
    : m_endpoints(std::move(endpoints))
{
}

MailSyncBatch GmailSyncClient::sync(const MailAccount &account,
                                    const QString &refreshToken,
                                    const MailSyncState &state,
                                    const QString &cachedAccessToken,
                                    const QDateTime &cachedAccessTokenExpiresAt,
                                    SyncCancellationToken cancellation,
                                    bool wantContacts) const
{
    MailSyncBatch batch;
    batch.state = state;
    if (!validAccount(account, MailProvider::Gmail, refreshToken, &batch.error)) {
        return batch;
    }
    if (account.oauthClientId.trimmed().isEmpty()
        || (!account.oauthCredentialClientId.isEmpty()
            && account.oauthCredentialClientId != account.oauthClientId)) {
        batch.error = QStringLiteral("The Gmail OAuth client configuration does not match its saved credential.");
        return batch;
    }
    if (!isSafeHttpEndpoint(m_endpoints.tokenUrl)
        || !isSafeHttpEndpoint(m_endpoints.apiBaseUrl)) {
        batch.error = QStringLiteral("Gmail endpoints must use HTTPS except for loopback test endpoints.");
        return batch;
    }

    initializeCurl();
    CURL *curl = curl_easy_init();
    if (!curl) {
        batch.error = QStringLiteral("Cannot initialize the Gmail network client.");
        return batch;
    }
    RequestBudget budget;

    bool unauthorizedRetryUsed = false;
    auto refreshAccessToken = [&]() -> bool {
        QUrlQuery tokenForm;
        tokenForm.addQueryItem(QStringLiteral("client_id"), account.oauthClientId);
        tokenForm.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
        tokenForm.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
        const TransferResult tokenResponse = performHttp(
            curl, m_endpoints.tokenUrl, QByteArrayLiteral("POST"),
            tokenForm.query(QUrl::FullyEncoded).toUtf8(), {}, &budget, cancellation);
        if (!tokenResponse.succeeded) {
            batch.error = QStringLiteral("Gmail token refresh failed: %1").arg(tokenResponse.error);
            return false;
        }
        const QJsonDocument tokenJson = QJsonDocument::fromJson(tokenResponse.body);
        const QJsonObject tokenObject = tokenJson.object();
        const QString token = tokenObject.value(QStringLiteral("access_token")).toString();
        if (token.isEmpty()) {
            batch.error = QStringLiteral("Google returned no access token.");
            return false;
        }
        const int expiresIn = tokenObject.value(QStringLiteral("expires_in")).toInt();
        batch.accessToken = token;
        batch.accessTokenExpiresAt = expiresIn > 0
            ? QDateTime::currentDateTimeUtc().addSecs(expiresIn)
            : QDateTime{};
        return true;
    };

    QString accessToken = cachedAccessToken;
    if (accessToken.isEmpty()
        || !cachedAccessTokenExpiresAt.isValid()
        || cachedAccessTokenExpiresAt <= QDateTime::currentDateTimeUtc().addSecs(60)) {
        if (!refreshAccessToken()) {
            curl_easy_cleanup(curl);
            return batch;
        }
        accessToken = batch.accessToken;
    } else {
        batch.accessToken = accessToken;
        batch.accessTokenExpiresAt = cachedAccessTokenExpiresAt;
    }

    auto getJson = [&](const QUrl &url, long *status = nullptr) -> QJsonObject {
        TransferResult response = performHttp(curl, url, QByteArrayLiteral("GET"), {},
                                              accessToken.toUtf8(), &budget, cancellation);
        if (response.status == 401 && !unauthorizedRetryUsed) {
            if (!refreshAccessToken()) {
                batch.accessToken.clear();
                batch.accessTokenExpiresAt = {};
                return {};
            }
            unauthorizedRetryUsed = true;
            accessToken = batch.accessToken;
            response = performHttp(curl, url, QByteArrayLiteral("GET"), {},
                                   accessToken.toUtf8(), &budget, cancellation);
        }
        if (status) {
            *status = response.status;
        }
        if (!response.succeeded) {
            batch.error = response.error;
            return {};
        }
        const QJsonDocument document = QJsonDocument::fromJson(response.body);
        if (!document.isObject()) {
            batch.error = QStringLiteral("Google returned an invalid Gmail response.");
            return {};
        }
        return document.object();
    };
    auto captureHistoryId = [&]() -> QString {
        const QJsonObject profile = getJson(apiUrl(m_endpoints.apiBaseUrl,
                                                   QStringLiteral("/users/me/profile")));
        if (!batch.error.isEmpty()) {
            return {};
        }
        const QString historyId = profile.value(QStringLiteral("historyId")).toString();
        if (historyId.isEmpty()) {
            batch.error = QStringLiteral("Google did not return a Gmail history cursor.");
        }
        return historyId;
    };

    const QJsonDocument savedCursor = QJsonDocument::fromJson(state.cursor.toUtf8());
    const QJsonObject cursorObject = savedCursor.object();
    const QString cursorHistoryId = cursorObject.contains(QStringLiteral("historyId"))
        ? cursorObject.value(QStringLiteral("historyId")).toString()
        : state.cursor;
    const QString cursorPageToken = cursorObject.value(QStringLiteral("pageToken")).toString();
    QStringList pendingIds;
    for (const QJsonValue &value : cursorObject.value(QStringLiteral("pendingIds")).toArray()) {
        const QString id = value.toString();
        if (!id.isEmpty()) {
            pendingIds.append(id);
        }
    }

    QString nextCursorHistoryId = cursorObject.value(QStringLiteral("pendingHistoryId")).toString();
    if (cursorHistoryId.isEmpty() && pendingIds.isEmpty()) {
        nextCursorHistoryId = captureHistoryId();
        if (!batch.error.isEmpty()) {
            curl_easy_cleanup(curl);
            return batch;
        }
    }

    QStringList remoteIds;
    QSet<QString> seenIds;
    auto addRemoteId = [&remoteIds, &seenIds](const QString &id) {
        if (!id.isEmpty() && !seenIds.contains(id)) {
            seenIds.insert(id);
            remoteIds.append(id);
        }
    };
    QSet<QString> archiveCandidates;
    QString nextPageToken;
    if (!pendingIds.isEmpty()) {
        for (const QString &id : std::as_const(pendingIds)) {
            addRemoteId(id);
        }
        nextPageToken = cursorPageToken;
    } else if (cursorHistoryId.isEmpty()) {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("q"), QStringLiteral("in:inbox OR in:sent OR in:spam"));
        query.addQueryItem(QStringLiteral("maxResults"), QString::number(kMaximumMessagesPerSync));
        const QJsonObject list = getJson(apiUrl(m_endpoints.apiBaseUrl,
                                                 QStringLiteral("/users/me/messages"), query));
        if (!batch.error.isEmpty()) {
            curl_easy_cleanup(curl);
            return batch;
        }
        const QJsonArray messages = list.value(QStringLiteral("messages")).toArray();
        for (const QJsonValue &message : messages) {
            const QString id = message.toObject().value(QStringLiteral("id")).toString();
            addRemoteId(id);
        }
    } else {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("startHistoryId"), cursorHistoryId);
        query.addQueryItem(QStringLiteral("maxResults"), QStringLiteral("50"));
        query.addQueryItem(QStringLiteral("historyTypes"), QStringLiteral("messageAdded"));
        query.addQueryItem(QStringLiteral("historyTypes"), QStringLiteral("labelAdded"));
        query.addQueryItem(QStringLiteral("historyTypes"), QStringLiteral("labelRemoved"));
        query.addQueryItem(QStringLiteral("historyTypes"), QStringLiteral("messageDeleted"));
        if (!cursorPageToken.isEmpty()) {
            query.addQueryItem(QStringLiteral("pageToken"), cursorPageToken);
        }
        long historyStatus = 0;
        const QJsonObject history = getJson(apiUrl(m_endpoints.apiBaseUrl,
                                                   QStringLiteral("/users/me/history"), query),
                                            &historyStatus);
        if (historyStatus == 404) {
            batch.error.clear();
            nextCursorHistoryId = captureHistoryId();
            if (!batch.error.isEmpty()) {
                curl_easy_cleanup(curl);
                return batch;
            }
            QUrlQuery listQuery;
            listQuery.addQueryItem(QStringLiteral("q"), QStringLiteral("in:inbox OR in:sent OR in:spam"));
            listQuery.addQueryItem(QStringLiteral("maxResults"),
                                   QString::number(kMaximumMessagesPerSync));
            const QJsonObject list = getJson(apiUrl(m_endpoints.apiBaseUrl,
                                                     QStringLiteral("/users/me/messages"), listQuery));
            if (!batch.error.isEmpty()) {
                curl_easy_cleanup(curl);
                return batch;
            }
            for (const QJsonValue &message : list.value(QStringLiteral("messages")).toArray()) {
                const QString id = message.toObject().value(QStringLiteral("id")).toString();
                addRemoteId(id);
            }
        } else if (!batch.error.isEmpty()) {
            curl_easy_cleanup(curl);
            return batch;
        } else {
            const QJsonArray records = history.value(QStringLiteral("history")).toArray();
            for (const QJsonValue &recordValue : records) {
                const QJsonObject record = recordValue.toObject();
                const QJsonArray added = record.value(QStringLiteral("messagesAdded")).toArray();
                const QJsonArray labeled = record.value(QStringLiteral("labelsAdded")).toArray();
                for (const QJsonValue &item : added) {
                    const QString id = item.toObject().value(QStringLiteral("message"))
                                           .toObject().value(QStringLiteral("id")).toString();
                    addRemoteId(id);
                }
                for (const QJsonValue &item : record.value(QStringLiteral("messagesDeleted")).toArray()) {
                    const QString id = item.toObject().value(QStringLiteral("message"))
                                           .toObject().value(QStringLiteral("id")).toString();
                    if (!id.isEmpty()) {
                        batch.removedRemoteIds.append(id);
                    }
                }
                for (const QJsonValue &item : record.value(QStringLiteral("labelsRemoved")).toArray()) {
                    const QString id = item.toObject().value(QStringLiteral("message"))
                                           .toObject().value(QStringLiteral("id")).toString();
                    for (const QJsonValue &label : item.toObject().value(QStringLiteral("labelIds")).toArray()) {
                        if (label.toString() == QLatin1String("INBOX") && !id.isEmpty()) {
                            archiveCandidates.insert(id);
                            addRemoteId(id);
                        }
                    }
                }
                for (const QJsonValue &item : labeled) {
                    const QJsonObject message = item.toObject().value(QStringLiteral("message")).toObject();
                    const QJsonArray labels = item.toObject().value(QStringLiteral("labelIds")).toArray();
                    const QString id = message.value(QStringLiteral("id")).toString();
                    if (!labels.isEmpty()) {
                        addRemoteId(id);
                    }
                }
            }
            nextPageToken = history.value(QStringLiteral("nextPageToken")).toString();
            if (nextPageToken.isEmpty()) {
                nextCursorHistoryId = history.value(QStringLiteral("historyId")).toString();
                if (nextCursorHistoryId.isEmpty()) {
                    batch.error = QStringLiteral("Google did not return a Gmail history cursor.");
                    curl_easy_cleanup(curl);
                    return batch;
                }
            }
        }
    }

    const QStringList remainingIds = remoteIds.mid(kMaximumMessagesPerSync);
    const QStringList idsToFetch = remoteIds.mid(0, kMaximumMessagesPerSync);
    for (const QString &remoteId : idsToFetch) {
        const QByteArray encodedId = QUrl::toPercentEncoding(remoteId);
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("format"), QStringLiteral("metadata"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("From"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("To"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("Subject"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("Date"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("List-Unsubscribe"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("List-Unsubscribe-Post"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("Message-ID"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("In-Reply-To"));
        query.addQueryItem(QStringLiteral("metadataHeaders"), QStringLiteral("References"));
        long messageStatus = 0;
        const QJsonObject message = getJson(
            apiUrl(m_endpoints.apiBaseUrl,
                   QStringLiteral("/users/me/messages/%1").arg(QString::fromLatin1(encodedId)),
                   query),
            &messageStatus);
        if (messageStatus == 404) {
            batch.error.clear();
            continue;
        }
        if (!batch.error.isEmpty()) {
            curl_easy_cleanup(curl);
            return batch;
        }
        const QJsonArray labels = message.value(QStringLiteral("labelIds")).toArray();
        QStringList labelIds;
        for (const QJsonValue &label : labels) {
            labelIds.append(label.toString());
        }
        if (labelIds.contains(QStringLiteral("TRASH"))) {
            QVariantMap trashed = gmailMessage(account, remoteId, message);
            trashed.insert(QStringLiteral("messageFolder"), QStringLiteral("trash"));
            batch.messages.append(trashed);
        } else if (labelIds.contains(QStringLiteral("SPAM"))) {
            QVariantMap junk = gmailMessage(account, remoteId, message);
            junk.insert(QStringLiteral("messageFolder"), QStringLiteral("junk"));
            junk.insert(QStringLiteral("unread"), false);
            batch.messages.append(junk);
        } else if (labelIds.contains(QStringLiteral("INBOX"))) {
            batch.messages.append(gmailMessage(account, remoteId, message));
        } else if (archiveCandidates.contains(remoteId) && !labelIds.contains(QStringLiteral("SENT"))) {
            QVariantMap archived = gmailMessage(account, remoteId, message);
            archived.insert(QStringLiteral("messageFolder"), QStringLiteral("archive"));
            batch.messages.append(archived);
        } else if (labelIds.contains(QStringLiteral("SENT"))) {
            // Sent mail is listed by recipient, read, and filed under Sent.
            QVariantMap sent = gmailMessage(account, remoteId, message);
            QString toAddress;
            const QString to = senderName(headerValue(message.value(QStringLiteral("payload")).toObject(),
                                                      QStringLiteral("To")).section(u',', 0, 0),
                                          &toAddress);
            if (!toAddress.isEmpty()) {
                sent.insert(QStringLiteral("sender"), to);
                sent.insert(QStringLiteral("address"), toAddress);
                sent.insert(QStringLiteral("initials"), initialsFor(to));
            }
            sent.insert(QStringLiteral("messageFolder"), QStringLiteral("sent"));
            sent.insert(QStringLiteral("unread"), false);
            batch.messages.append(sent);
        }
    }

    if (!remainingIds.isEmpty()) {
        QJsonObject nextCursor{
            {QStringLiteral("historyId"), cursorHistoryId},
            {QStringLiteral("pageToken"), nextPageToken},
            {QStringLiteral("pendingIds"), QJsonArray::fromStringList(remainingIds)}
        };
        if (!nextCursorHistoryId.isEmpty()) {
            nextCursor.insert(QStringLiteral("pendingHistoryId"), nextCursorHistoryId);
        }
        batch.state.cursor = QString::fromUtf8(QJsonDocument(nextCursor).toJson(QJsonDocument::Compact));
    } else if (!nextPageToken.isEmpty() && !cursorHistoryId.isEmpty()) {
        QJsonObject nextCursor{
            {QStringLiteral("historyId"), cursorHistoryId},
            {QStringLiteral("pageToken"), nextPageToken}
        };
        batch.state.cursor = QString::fromUtf8(QJsonDocument(nextCursor).toJson(QJsonDocument::Compact));
    } else if (!nextCursorHistoryId.isEmpty()) {
        batch.state.cursor = nextCursorHistoryId;
    } else {
        batch.state.cursor = cursorHistoryId;
    }
    // Loopback (test) mail endpoints never reach the real People API.
    const auto isLoopbackHost = [](const QUrl &url) {
        return url.host() == QLatin1String("127.0.0.1") || url.host() == QLatin1String("localhost")
            || url.host() == QLatin1String("::1");
    };
    if (wantContacts && isLoopbackHost(m_endpoints.apiBaseUrl) == isLoopbackHost(m_endpoints.peopleBaseUrl)) {
        // Google contacts (People API). Failures never fail the mail sync.
        QString pageToken;
        QList<QVariantMap> contacts;
        bool ok = true;
        for (int page = 0; page < 5 && ok; ++page) {
            QUrlQuery query;
            query.addQueryItem(QStringLiteral("personFields"), QStringLiteral("names,emailAddresses"));
            query.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("1000"));
            if (!pageToken.isEmpty()) {
                query.addQueryItem(QStringLiteral("pageToken"), pageToken);
            }
            const QString mailError = batch.error;
            const QJsonObject people = getJson(apiUrl(m_endpoints.peopleBaseUrl,
                                                      QStringLiteral("/people/me/connections"), query));
            ok = batch.error.isEmpty();
            batch.error = mailError;
            if (!ok) {
                break;
            }
            for (const QJsonValue &person : people.value(QStringLiteral("connections")).toArray()) {
                const QJsonObject object = person.toObject();
                const QString name = object.value(QStringLiteral("names")).toArray().first().toObject()
                                         .value(QStringLiteral("displayName")).toString();
                for (const QJsonValue &email : object.value(QStringLiteral("emailAddresses")).toArray()) {
                    const QString address = email.toObject().value(QStringLiteral("value")).toString().trimmed();
                    if (address.contains(u'@') && address.size() < 255) {
                        contacts.append({{QStringLiteral("address"), address}, {QStringLiteral("name"), name}});
                    }
                }
            }
            pageToken = people.value(QStringLiteral("nextPageToken")).toString();
            if (pageToken.isEmpty()) {
                break;
            }
        }
        if (ok) {
            batch.contacts = contacts;
            batch.contactsFetched = true;
        }
    }
    curl_easy_cleanup(curl);
    batch.succeeded = true;
    return batch;
}

MailFullBodyResult GmailSyncClient::fetchPlainTextBody(
    const MailAccount &account,
    const QString &refreshToken,
    const QString &remoteId,
    const QString &cachedAccessToken,
    const QDateTime &cachedAccessTokenExpiresAt,
    SyncCancellationToken cancellation) const
{
    MailFullBodyResult result;
    if (!validAccount(account, MailProvider::Gmail, refreshToken, &result.error)
        || remoteId.trimmed().isEmpty()) {
        if (result.error.isEmpty()) {
            result.error = QStringLiteral("A Gmail message ID is required.");
        }
        return result;
    }
    if (account.oauthClientId.trimmed().isEmpty()
        || (!account.oauthCredentialClientId.isEmpty()
            && account.oauthCredentialClientId != account.oauthClientId)) {
        result.error = QStringLiteral("The Gmail OAuth client configuration does not match its saved credential.");
        return result;
    }
    if (!isSafeHttpEndpoint(m_endpoints.tokenUrl)
        || !isSafeHttpEndpoint(m_endpoints.apiBaseUrl)) {
        result.error = QStringLiteral("Gmail endpoints must use HTTPS except for loopback test endpoints.");
        return result;
    }

    initializeCurl();
    CURL *curl = curl_easy_init();
    if (!curl) {
        result.error = QStringLiteral("Cannot initialize the Gmail network client.");
        return result;
    }
    RequestBudget budget;
    auto refreshAccessToken = [&]() -> bool {
        QUrlQuery tokenForm;
        tokenForm.addQueryItem(QStringLiteral("client_id"), account.oauthClientId);
        tokenForm.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
        tokenForm.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
        const TransferResult tokenResponse = performHttp(
            curl, m_endpoints.tokenUrl, QByteArrayLiteral("POST"),
            tokenForm.query(QUrl::FullyEncoded).toUtf8(), {}, &budget, cancellation);
        if (!tokenResponse.succeeded) {
            result.error = QStringLiteral("Gmail token refresh failed: %1").arg(tokenResponse.error);
            return false;
        }
        const QJsonObject tokenObject = QJsonDocument::fromJson(tokenResponse.body).object();
        result.accessToken = tokenObject.value(QStringLiteral("access_token")).toString();
        if (result.accessToken.isEmpty()) {
            result.error = QStringLiteral("Google returned no access token.");
            return false;
        }
        const int expiresIn = tokenObject.value(QStringLiteral("expires_in")).toInt();
        result.accessTokenExpiresAt = expiresIn > 0
            ? QDateTime::currentDateTimeUtc().addSecs(expiresIn)
            : QDateTime{};
        return true;
    };

    if (cachedAccessToken.isEmpty()
        || !cachedAccessTokenExpiresAt.isValid()
        || cachedAccessTokenExpiresAt <= QDateTime::currentDateTimeUtc().addSecs(60)) {
        if (!refreshAccessToken()) {
            curl_easy_cleanup(curl);
            return result;
        }
    } else {
        result.accessToken = cachedAccessToken;
        result.accessTokenExpiresAt = cachedAccessTokenExpiresAt;
    }

    bool unauthorizedRetryUsed = false;
    auto getMessage = [&]() -> QJsonObject {
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("format"), QStringLiteral("full"));
        const QUrl url = apiUrl(
            m_endpoints.apiBaseUrl,
            QStringLiteral("/users/me/messages/%1").arg(
                QString::fromLatin1(QUrl::toPercentEncoding(remoteId))),
            query);
        TransferResult response = performHttp(
            curl, url, QByteArrayLiteral("GET"), {}, result.accessToken.toUtf8(), &budget,
            cancellation, kMaximumMessageResponseBytes);
        if (response.status == 401 && !unauthorizedRetryUsed) {
            if (!refreshAccessToken()) {
                result.accessToken.clear();
                result.accessTokenExpiresAt = {};
                return {};
            }
            unauthorizedRetryUsed = true;
            response = performHttp(
                curl, url, QByteArrayLiteral("GET"), {}, result.accessToken.toUtf8(), &budget,
                cancellation, kMaximumMessageResponseBytes);
        }
        if (!response.succeeded) {
            result.error = response.error;
            return {};
        }
        const QJsonDocument document = QJsonDocument::fromJson(response.body);
        if (!document.isObject()) {
            result.error = QStringLiteral("Google returned an invalid Gmail message.");
            return {};
        }
        return document.object();
    };

    const QJsonObject message = getMessage();
    if (!result.error.isEmpty()) {
        curl_easy_cleanup(curl);
        return result;
    }
    const QJsonObject payload = message.value(QStringLiteral("payload")).toObject();
    int partsRemaining = 4096;
    QString html;
    int htmlParts = 4096;
    const bool hasHtml = findPlainTextPart(payload, &html, 0, &htmlParts, QStringLiteral("text/html"));
    if (!findPlainTextPart(payload, &result.plainText, 0, &partsRemaining)) {
        result.plainText = hasHtml ? MimeParser::htmlToText(html)
                                   : QStringLiteral("No readable content was found in this message.");
    }
    QJsonArray attachments;
    int attachmentsLeft = 4096;
    collectGmailAttachments(payload, &attachments, 0, &attachmentsLeft);
    if (hasHtml || !attachments.isEmpty()) {
        const QString base = QString::fromUtf8(QJsonDocument(QJsonObject{
            {QStringLiteral("attachments"), attachments},
            {QStringLiteral("warnings"), QJsonArray{}},
            {QStringLiteral("links"), QJsonArray{}},
            {QStringLiteral("unsubscribe"), QString{}},
            {QStringLiteral("auth"), QJsonObject{}}}).toJson(QJsonDocument::Compact));
        result.insights = hasHtml ? HtmlSandbox::attachHtml(base, html) : base;
    }
    curl_easy_cleanup(curl);
    result.succeeded = true;
    return result;
}

MailAttachmentResult GmailSyncClient::fetchAttachment(const MailAccount &account,
                                                      const QString &refreshToken,
                                                      const QString &remoteId,
                                                      const QString &attachmentId,
                                                      SyncCancellationToken cancellation) const
{
    MailAttachmentResult result;
    if (!validAccount(account, MailProvider::Gmail, refreshToken, &result.error)) {
        return result;
    }
    if (remoteId.trimmed().isEmpty() || attachmentId.trimmed().isEmpty()
        || account.oauthClientId.trimmed().isEmpty()) {
        result.error = QStringLiteral("The attachment reference is incomplete.");
        return result;
    }
    if (!isSafeHttpEndpoint(m_endpoints.tokenUrl) || !isSafeHttpEndpoint(m_endpoints.apiBaseUrl)) {
        result.error = QStringLiteral("Gmail endpoints must use HTTPS except for loopback test endpoints.");
        return result;
    }
    initializeCurl();
    CURL *curl = curl_easy_init();
    if (!curl) {
        result.error = QStringLiteral("Cannot initialize the Gmail network client.");
        return result;
    }
    RequestBudget budget;
    QUrlQuery tokenForm;
    tokenForm.addQueryItem(QStringLiteral("client_id"), account.oauthClientId);
    tokenForm.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
    tokenForm.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
    const TransferResult tokenResponse = performHttp(
        curl, m_endpoints.tokenUrl, QByteArrayLiteral("POST"),
        tokenForm.query(QUrl::FullyEncoded).toUtf8(), {}, &budget, cancellation);
    const QString accessToken = tokenResponse.succeeded
        ? QJsonDocument::fromJson(tokenResponse.body).object().value(QStringLiteral("access_token")).toString()
        : QString{};
    if (accessToken.isEmpty()) {
        curl_easy_cleanup(curl);
        result.error = QStringLiteral("Gmail token refresh failed: %1").arg(tokenResponse.error);
        return result;
    }
    const QUrl url = apiUrl(
        m_endpoints.apiBaseUrl,
        QStringLiteral("/users/me/messages/%1/attachments/%2")
            .arg(QString::fromLatin1(QUrl::toPercentEncoding(remoteId)),
                 QString::fromLatin1(QUrl::toPercentEncoding(attachmentId))),
        {});
    const TransferResult response = performHttp(curl, url, QByteArrayLiteral("GET"), {},
                                                accessToken.toUtf8(), &budget, cancellation,
                                                40 * 1024 * 1024);
    curl_easy_cleanup(curl);
    if (!response.succeeded) {
        result.error = response.error;
        return result;
    }
    const QString data = QJsonDocument::fromJson(response.body).object().value(QStringLiteral("data")).toString();
    result.data = QByteArray::fromBase64(data.toLatin1(),
                                         QByteArray::Base64UrlEncoding | QByteArray::IgnoreBase64DecodingErrors);
    if (result.data.isEmpty()) {
        result.error = QStringLiteral("Google returned an empty attachment.");
        return result;
    }
    result.succeeded = true;
    return result;
}

MailSendResult GmailSyncClient::send(const MailAccount &account,
                                     const QString &refreshToken,
                                     const QByteArray &rfc822,
                                     const QString &cachedAccessToken,
                                     const QDateTime &cachedAccessTokenExpiresAt,
                                     SyncCancellationToken cancellation) const
{
    using Outcome = SmtpResult::Outcome;
    MailSendResult result;
    result.outcome = Outcome::Rejected;
    if (!validAccount(account, MailProvider::Gmail, refreshToken, &result.error)) {
        return result;
    }
    if (account.oauthClientId.trimmed().isEmpty()
        || (!account.oauthCredentialClientId.isEmpty()
            && account.oauthCredentialClientId != account.oauthClientId)) {
        result.error = QStringLiteral("The Gmail OAuth client configuration does not match its saved credential.");
        return result;
    }
    if (!isSafeHttpEndpoint(m_endpoints.tokenUrl) || !isSafeHttpEndpoint(m_endpoints.apiBaseUrl)) {
        result.error = QStringLiteral("Gmail endpoints must use HTTPS except for loopback test endpoints.");
        return result;
    }
    initializeCurl();
    CURL *curl = curl_easy_init();
    if (!curl) {
        result.outcome = Outcome::Temporary;
        result.error = QStringLiteral("Cannot initialize the Gmail network client.");
        return result;
    }
    RequestBudget budget;
    result.accessToken = cachedAccessToken;
    result.accessTokenExpiresAt = cachedAccessTokenExpiresAt;
    auto refresh = [&]() -> bool {
        QUrlQuery form;
        form.addQueryItem(QStringLiteral("client_id"), account.oauthClientId);
        form.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
        form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
        const TransferResult r = performHttp(curl, m_endpoints.tokenUrl, QByteArrayLiteral("POST"),
                                             form.query(QUrl::FullyEncoded).toUtf8(), {}, &budget,
                                             cancellation);
        const QJsonObject object = QJsonDocument::fromJson(r.body).object();
        result.accessToken = object.value(QStringLiteral("access_token")).toString();
        if (!r.succeeded || result.accessToken.isEmpty()) {
            result.outcome = Outcome::Temporary;
            result.error = QStringLiteral("Gmail token refresh failed: %1").arg(r.error);
            return false;
        }
        const int expiresIn = object.value(QStringLiteral("expires_in")).toInt();
        result.accessTokenExpiresAt = expiresIn > 0
            ? QDateTime::currentDateTimeUtc().addSecs(expiresIn) : QDateTime{};
        return true;
    };
    if (result.accessToken.isEmpty() || !result.accessTokenExpiresAt.isValid()
        || result.accessTokenExpiresAt <= QDateTime::currentDateTimeUtc().addSecs(60)) {
        if (!refresh()) {
            curl_easy_cleanup(curl);
            return result;
        }
    }

    const QByteArray raw = rfc822.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("raw"), QString::fromLatin1(raw)}})
                                .toJson(QJsonDocument::Compact);
    const QUrl url = apiUrl(m_endpoints.apiBaseUrl, QStringLiteral("/users/me/messages/send"));
    auto post = [&]() {
        return performHttp(curl, url, QByteArrayLiteral("POST"), body, result.accessToken.toUtf8(),
                           &budget, cancellation, kMaximumResponseBytes,
                           "Content-Type: application/json");
    };
    TransferResult response = post();
    if (response.status == 401 && refresh()) {
        response = post();
    }
    curl_easy_cleanup(curl);
    if (!result.error.isEmpty() && response.status == 0) {
        return result;
    }
    if (response.succeeded) {
        result.outcome = Outcome::Sent;
        result.error.clear();
        result.remoteId = QJsonDocument::fromJson(response.body).object()
                              .value(QStringLiteral("id")).toString();
        return result;
    }
    result.error = response.error;
    if (response.status == 429) {
        result.outcome = Outcome::Temporary;
    } else if (response.status >= 400 && response.status < 500) {
        result.outcome = Outcome::Rejected;
    } else {
        // Transport failure or 5xx after the body was sent: delivery is unknown.
        result.outcome = Outcome::Uncertain;
    }
    return result;
}

PurelyMailImapClient::PurelyMailImapClient(PurelyMailSyncEndpoints endpoints)
    : m_endpoints(std::move(endpoints))
{
}

namespace {

// Splits a pipelined range FETCH into per-message results.
bool collectFetched(const MailAccount &account, const ImapConnection::Reply &fetch,
                    quint64 startUid, quint64 endUid, QList<QVariantMap> *messages,
                    QString *error)
{
    for (const QByteArray &response : fetch.untagged) {
        if (!response.contains(" FETCH ") && !response.contains(" fetch ")) {
            continue;
        }
        QList<QByteArray> prefixes;
        const QList<QByteArray> literals = imapLiterals(response, &prefixes);
        QByteArray header;
        QByteArray body;
        for (qsizetype i = 0; i < prefixes.size(); ++i) {
            const QByteArray prefix = prefixes.at(i).toUpper();
            if (prefix.contains("BODY[HEADER.FIELDS")) {
                header = literals.value(i);
            } else if (prefix.contains("BODY[TEXT")) {
                body = literals.value(i);
            }
        }
        QString parseError;
        const QVariantMap message = imapMessage(account, response, header, body, &parseError);
        if (!parseError.isEmpty()) {
            *error = parseError;
            return false;
        }
        const quint64 uid = message.value(QStringLiteral("remoteId")).toString().toULongLong();
        if (uid < startUid || uid > endUid) {
            continue; // e.g. servers that include the highest UID for "n:*"
        }
        messages->append(message);
    }
    return true;
}

QByteArray fetchCommand(quint64 startUid, quint64 endUid)
{
    return QByteArrayLiteral("UID FETCH ") + QByteArray::number(startUid) + ':'
        + QByteArray::number(endUid)
        + QByteArrayLiteral(" (UID FLAGS BODY.PEEK[HEADER.FIELDS (FROM TO SUBJECT DATE LIST-UNSUBSCRIBE LIST-UNSUBSCRIBE-POST MESSAGE-ID IN-REPLY-TO REFERENCES)]"
                            " BODY.PEEK[TEXT]<0.512>)");
}


// Remote ids: plain digits are INBOX UIDs; a leading S/A/T/J marks the Sent, Archive,
// Trash or Junk folder (resolved through LIST / SPECIAL-USE, see FolderNames).
struct FolderKind {
    const char *key;
    QChar prefix;
    const char *messageFolder;
    const char *defaultName;
    const char *specialUse;
};
const FolderKind kFolderKinds[] = {
    {"sent", QLatin1Char('S'), "sent", "Sent", "\\sent"},
    {"archive", QLatin1Char('A'), "archive", "Archive", "\\archive"},
    {"trash", QLatin1Char('T'), "trash", "Trash", "\\trash"},
    {"junk", QLatin1Char('J'), "junk", "Junk", "\\junk"},
};

const FolderKind *folderKindForPrefix(QChar prefix)
{
    for (const FolderKind &kind : kFolderKinds) {
        if (kind.prefix == prefix) {
            return &kind;
        }
    }
    return nullptr;
}

const FolderKind *folderKindForKey(const QString &key)
{
    for (const FolderKind &kind : kFolderKinds) {
        if (key == QLatin1String(kind.key)) {
            return &kind;
        }
    }
    return nullptr;
}

// Server folder names per account, learned from LIST during sync and reused by body fetches,
// actions and APPEND (which run on their own connections). Falls back to conventional names.
QMutex &folderNameMutex()
{
    static QMutex mutex;
    return mutex;
}
QHash<QString, QHash<QString, QString>> &folderNameCache()
{
    static QHash<QString, QHash<QString, QString>> cache;
    return cache;
}

bool hasCachedFolderNames(const QString &email)
{
    QMutexLocker lock(&folderNameMutex());
    return folderNameCache().contains(email);
}

void cacheFolderNames(const QString &email, const QHash<QString, QString> &names)
{
    QMutexLocker lock(&folderNameMutex());
    folderNameCache().insert(email, names);
}

QString folderNameFor(const QString &email, const FolderKind &kind)
{
    QMutexLocker lock(&folderNameMutex());
    return folderNameCache().value(email).value(QString::fromLatin1(kind.key),
                                                 QString::fromLatin1(kind.defaultName));
}

QByteArray quoteMailbox(const QString &name)
{
    QByteArray out = name.toUtf8();
    out.replace('\\', "\\\\");
    out.replace('"', "\\\"");
    return '"' + out + '"';
}

// Parses LIST replies and picks Sent/Archive/Trash/Junk: RFC 6154 special-use attributes
// first, then conventional names. Unselectable folders are ignored.
QHash<QString, QString> parseFolderList(const ImapConnection::Reply &reply)
{
    static const QRegularExpression lineExpression(
        QStringLiteral("^\\* LIST \\(([^)]*)\\) (?:\"((?:[^\"\\\\]|\\\\.)*)\"|(\\S+)) "
                       "(?:\"((?:[^\"\\\\]|\\\\.)*)\"|(\\S+))\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QHash<QString, QStringList> conventional{
        {QStringLiteral("sent"), {QStringLiteral("sent"), QStringLiteral("sent items"),
                                  QStringLiteral("sent mail"), QStringLiteral("sent messages")}},
        {QStringLiteral("archive"), {QStringLiteral("archive"), QStringLiteral("archives")}},
        {QStringLiteral("trash"), {QStringLiteral("trash"), QStringLiteral("deleted items"),
                                   QStringLiteral("deleted messages"), QStringLiteral("bin")}},
        {QStringLiteral("junk"), {QStringLiteral("junk"), QStringLiteral("spam"),
                                  QStringLiteral("junk e-mail"), QStringLiteral("junk mail"),
                                  QStringLiteral("bulk mail")}},
    };
    QHash<QString, QString> bySpecialUse;
    QHash<QString, QString> byName;
    for (const QByteArray &raw : reply.untagged) {
        const QString line = QString::fromUtf8(raw.left(raw.indexOf("\r\n") < 0 ? raw.size() : raw.indexOf("\r\n")));
        const QRegularExpressionMatch match = lineExpression.match(line);
        if (!match.hasMatch()) {
            continue;
        }
        const QString attributes = match.captured(1).toLower();
        if (attributes.contains(QLatin1String("\\noselect")) || attributes.contains(QLatin1String("\\nonexistent"))) {
            continue;
        }
        const QString delimiter = match.captured(2).isNull() ? match.captured(3) : match.captured(2);
        QString name = match.captured(4).isNull() ? match.captured(5) : match.captured(4);
        name.replace(QLatin1String("\\\""), QLatin1String("\""));
        name.replace(QLatin1String("\\\\"), QLatin1String("\\"));
        if (name.isEmpty()) {
            continue;
        }
        for (const FolderKind &kind : kFolderKinds) {
            if (attributes.contains(QLatin1String(kind.specialUse)) && !bySpecialUse.contains(QLatin1String(kind.key))) {
                bySpecialUse.insert(QLatin1String(kind.key), name);
            }
        }
        QString leaf = name;
        if (delimiter.size() == 1 && delimiter != QLatin1String("NIL")) {
            leaf = name.section(delimiter.at(0), -1);
        }
        for (auto it = conventional.cbegin(); it != conventional.cend(); ++it) {
            if (it.value().contains(leaf.toLower()) && !byName.contains(it.key())) {
                byName.insert(it.key(), name);
            }
        }
    }
    QHash<QString, QString> result = byName;
    for (auto it = bySpecialUse.cbegin(); it != bySpecialUse.cend(); ++it) {
        result.insert(it.key(), it.value());
    }
    return result;
}

struct ImapRef {
    QByteArray mailbox = QByteArrayLiteral("INBOX"); // ready for SELECT/EXAMINE
    QByteArray folderKey;                              // empty for the inbox
    quint64 uid = 0;
    bool valid = false;
};

ImapRef parseImapRef(const QString &remoteId, const QString &email)
{
    ImapRef ref;
    QString digits = remoteId;
    if (!remoteId.isEmpty()) {
        if (const FolderKind *kind = folderKindForPrefix(remoteId.at(0))) {
            ref.mailbox = quoteMailbox(folderNameFor(email, *kind));
            ref.folderKey = QByteArray(kind->key);
            digits = remoteId.mid(1);
        }
    }
    ref.uid = digits.toULongLong(&ref.valid);
    ref.valid = ref.valid && ref.uid > 0;
    return ref;
}

// Best-effort pull of one non-inbox folder on an already-open, authenticated connection.
// Never fails the batch; a missing folder is simply skipped. A UIDVALIDITY change drops the
// folder's cached messages (batch->state.resetFolders) and re-pulls its newest messages.
void pullFolder(ImapConnection &imap, const MailAccount &account, const MailSyncState &state,
                const FolderKind &kind, const QString &mailbox, MailSyncBatch *batch)
{
    const QString key = QString::fromLatin1(kind.key);
    const FolderCursor saved = state.folders.value(key);
    batch->state.folders.insert(key, saved);
    const QList<ImapConnection::Reply> selected = imap.pipeline(
        {QByteArrayLiteral("EXAMINE ") + quoteMailbox(mailbox), QByteArrayLiteral("UID SEARCH ALL")});
    if (selected.size() < 2 || !selected.at(0).error.isEmpty() || !selected.at(0).ok) {
        return;
    }
    QString text;
    for (const QByteArray &line : selected.at(0).untagged) {
        text += QString::fromUtf8(line);
    }
    static const QRegularExpression validityExpression(
        QStringLiteral("\\bUIDVALIDITY\\s+(\\d+)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression nextExpression(
        QStringLiteral("\\bUIDNEXT\\s+(\\d+)"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch validityMatch = validityExpression.match(text);
    const QRegularExpressionMatch nextMatch = nextExpression.match(text);
    if (!validityMatch.hasMatch() || !nextMatch.hasMatch()) {
        return;
    }
    const QString validity = validityMatch.captured(1);
    const quint64 uidNext = nextMatch.captured(1).toULongLong();
    bool cursorValid = false;
    const quint64 savedUid = saved.cursor.toULongLong(&cursorValid);
    const bool hadState = cursorValid && !saved.cursor.isEmpty() && !saved.validity.isEmpty();
    const bool trusted = hadState && saved.validity == validity;
    if (hadState && !trusted) {
        batch->state.resetFolders << key; // UIDs are no longer valid: forget the old ones
    }
    if (selected.at(1).ok) {
        QSet<QString> ids;
        static const QRegularExpression numberExpression(QStringLiteral("\\d+"));
        for (const QByteArray &line : selected.at(1).untagged) {
            const QString searchLine = QString::fromLatin1(line);
            if (!searchLine.startsWith(QLatin1String("* SEARCH"), Qt::CaseInsensitive)) {
                continue;
            }
            auto numbers = numberExpression.globalMatch(searchLine);
            while (numbers.hasNext()) {
                ids.insert(QString(kind.prefix) + numbers.next().captured());
            }
        }
        batch->folderServerIds.insert(QString(kind.prefix), ids);
    }
    const quint64 last = trusted ? savedUid
        : (uidNext > quint64(kMaximumMessagesPerSync + 1) ? uidNext - quint64(kMaximumMessagesPerSync + 1) : 0);
    const quint64 start = last + 1;
    const quint64 end = std::min(uidNext > 0 ? uidNext - 1 : 0, start + quint64(kMaximumMessagesPerSync - 1));
    if (start > end) {
        batch->state.folders.insert(key, {QString::number(last), validity});
        return;
    }
    const ImapConnection::Reply fetch = imap.command(fetchCommand(start, end));
    if (!fetch.error.isEmpty() || !fetch.ok) {
        return;
    }
    QList<QVariantMap> messages;
    QString parseError;
    if (!collectFetched(account, fetch, start, end, &messages, &parseError)) {
        return;
    }
    const bool sent = key == QLatin1String("sent");
    for (QVariantMap message : messages) {
        const QString uid = message.value(QStringLiteral("remoteId")).toString();
        const QString remote = QString(kind.prefix) + uid;
        message.insert(QStringLiteral("messageId"),
                       QStringLiteral("purelymail:%1:%2").arg(account.id, remote));
        message.insert(QStringLiteral("remoteId"), remote);
        message.insert(QStringLiteral("messageFolder"), QString::fromLatin1(kind.messageFolder));
        if (sent) {
            const QString to = message.value(QStringLiteral("toHeader")).toString();
            QString address;
            const QString name = senderName(to, &address);
            message.insert(QStringLiteral("unread"), false);
            message.insert(QStringLiteral("sender"), name.isEmpty() ? to : name);
            message.insert(QStringLiteral("address"), address.isEmpty() ? to : address);
            message.insert(QStringLiteral("initials"), QStringLiteral("↗"));
        } else if (key == QLatin1String("trash") || key == QLatin1String("junk")) {
            message.insert(QStringLiteral("unread"), false);
        }
        batch->messages.append(message);
    }
    batch->state.folders.insert(key, {QString::number(end), validity});
}

// Resolves folder names from the LIST reply (when present), caches them, then pulls
// Sent, Archive, Trash and Junk.
void pullExtraFolders(ImapConnection &imap, const MailAccount &account, const MailSyncState &state,
                      const ImapConnection::Reply *listReply, MailSyncBatch *batch)
{
    batch->state.folders = state.folders;
    if (listReply && listReply->ok) {
        const QHash<QString, QString> names = parseFolderList(*listReply);
        cacheFolderNames(account.email, names);
    } else if (!hasCachedFolderNames(account.email)) {
        const ImapConnection::Reply list = imap.command(QByteArrayLiteral("LIST \"\" \"*\""));
        if (list.ok) {
            cacheFolderNames(account.email, parseFolderList(list));
        }
    }
    for (const FolderKind &kind : kFolderKinds) {
        pullFolder(imap, account, state, kind, folderNameFor(account.email, kind), batch);
    }
}

} // namespace

MailSyncBatch PurelyMailImapClient::sync(const MailAccount &account,
                                         const QString &password,
                                         const MailSyncState &state,
                                         SyncCancellationToken cancellation) const
{
    MailSyncBatch batch;
    batch.state = state;
    if (!validAccount(account, MailProvider::PurelyMail, password, &batch.error)) {
        return batch;
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        batch.error = QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback.");
        return batch;
    }

    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    if (!imap.open(m_endpoints.imapUrl, &batch.error)) {
        return batch;
    }
    // Speculative pipeline: when a trusted cursor exists, LOGIN, EXAMINE and the
    // range FETCH go out in a single round trip.
    bool cursorValid = false;
    const quint64 savedUid = state.cursor.toULongLong(&cursorValid);
    const bool speculate = cursorValid && !state.uidValidity.isEmpty();
    const quint64 specStart = savedUid + 1;
    const quint64 specEnd = specStart + quint64(kMaximumMessagesPerSync - 1);
    QList<QByteArray> extra{QByteArrayLiteral("EXAMINE INBOX")};
    if (speculate) {
        extra.append(fetchCommand(specStart, specEnd));
    }
    // Every UID still in the inbox, so server-side deletions can be mirrored locally.
    extra.append(QByteArrayLiteral("UID SEARCH ALL"));
    const qsizetype searchIndex = extra.size();
    extra.append(QByteArrayLiteral("LIST \"\" \"*\""));
    const qsizetype listIndex = extra.size();
    const QList<ImapConnection::Reply> first = imap.login(account.email, password, extra);
    auto fail = [&](const QString &message) {
        batch.error = message;
        imap.logout();
        return batch;
    };
    if (first.isEmpty() || !first.first().error.isEmpty()) {
        return fail(first.isEmpty() ? QStringLiteral("The PurelyMail IMAP request failed.")
                                    : first.first().error);
    }
    if (!first.first().ok) {
        return fail(QStringLiteral("PurelyMail rejected the IMAP login."));
    }
    if (first.size() < 2) {
        return fail(QStringLiteral("The PurelyMail IMAP request failed."));
    }
    if (!first.at(1).error.isEmpty() || !first.at(1).ok) {
        return fail(first.at(1).error.isEmpty() ? QStringLiteral("PurelyMail rejected an IMAP command.")
                                               : first.at(1).error);
    }
    static const QRegularExpression validityExpression(
        QStringLiteral("\\bUIDVALIDITY\\s+(\\d+)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression nextExpression(
        QStringLiteral("\\bUIDNEXT\\s+(\\d+)"), QRegularExpression::CaseInsensitiveOption);
    QString selectedText;
    for (const QByteArray &line : first.at(1).untagged) {
        selectedText += QString::fromUtf8(line);
    }
    const QRegularExpressionMatch validityMatch = validityExpression.match(selectedText);
    const QRegularExpressionMatch nextMatch = nextExpression.match(selectedText);
    if (!validityMatch.hasMatch() || !nextMatch.hasMatch()) {
        return fail(QStringLiteral("PurelyMail did not return mailbox UID metadata."));
    }
    const QString uidValidity = validityMatch.captured(1);
    bool nextValid = false;
    const quint64 uidNext = nextMatch.captured(1).toULongLong(&nextValid);
    if (!nextValid || uidNext == 0) {
        return fail(QStringLiteral("PurelyMail returned invalid mailbox UID metadata."));
    }

    quint64 lastUid = savedUid;
    const bool trusted = speculate && state.uidValidity == uidValidity;
    if (trusted && first.size() > searchIndex && first.at(searchIndex).ok) {
        static const QRegularExpression numberExpression(QStringLiteral("\\d+"));
        for (const QByteArray &line : first.at(searchIndex).untagged) {
            const QString text = QString::fromLatin1(line);
            if (!text.startsWith(QLatin1String("* SEARCH"), Qt::CaseInsensitive)) {
                continue;
            }
            auto numbers = numberExpression.globalMatch(text);
            while (numbers.hasNext()) {
                batch.serverUids.insert(numbers.next().captured());
            }
        }
        batch.hasServerUids = true;
    }
    if (!state.uidValidity.isEmpty() && state.uidValidity != uidValidity) {
        batch.state.resetFolders << QStringLiteral("inbox"); // stale UIDs: drop and re-pull
    }
    if (!trusted) {
        lastUid = uidNext > static_cast<quint64>(kMaximumMessagesPerSync + 1)
            ? uidNext - static_cast<quint64>(kMaximumMessagesPerSync + 1)
            : 0;
    }
    const quint64 startUid = lastUid + 1;
    const quint64 endUid = std::min(uidNext - 1,
                                    startUid + static_cast<quint64>(kMaximumMessagesPerSync - 1));
    if (startUid > endUid) {
        batch.state.cursor = QString::number(lastUid);
        batch.state.uidValidity = uidValidity;
        batch.succeeded = true;
        pullExtraFolders(imap, account, state, first.size() > listIndex ? &first.at(listIndex) : nullptr, &batch);
        imap.logout();
        return batch;
    }

    ImapConnection::Reply fetch;
    if (trusted) {
        if (first.size() < 3) {
            return fail(QStringLiteral("The PurelyMail IMAP request failed."));
        }
        fetch = first.at(2);
    } else {
        fetch = imap.command(fetchCommand(startUid, endUid));
    }
    if (!fetch.error.isEmpty() || !fetch.ok) {
        return fail(fetch.error.isEmpty() ? QStringLiteral("PurelyMail rejected an IMAP command.")
                                          : fetch.error);
    }
    QString parseError;
    if (!collectFetched(account, fetch, startUid, endUid, &batch.messages, &parseError)) {
        return fail(parseError);
    }
    if (batch.messages.size() > kMaximumMessagesPerSync) {
        batch.messages = batch.messages.mid(0, kMaximumMessagesPerSync);
    }

    batch.state.cursor = QString::number(endUid);
    batch.state.uidValidity = uidValidity;
    batch.succeeded = true;
    pullExtraFolders(imap, account, state, first.size() > listIndex ? &first.at(listIndex) : nullptr, &batch);
    imap.logout();
    return batch;
}

MailAttachmentResult PurelyMailImapClient::fetchAttachment(const MailAccount &account,
                                                           const QString &password,
                                                           const QString &remoteId,
                                                           const QString &attachmentId,
                                                           SyncCancellationToken cancellation) const
{
    MailAttachmentResult result;
    const ImapRef ref = parseImapRef(remoteId, account.email);
    const bool uidValid = ref.valid;
    const quint64 uid = ref.uid;
    if (!validAccount(account, MailProvider::PurelyMail, password, &result.error)) {
        return result;
    }
    if (!uidValid || uid == 0) {
        result.error = QStringLiteral("This message has no valid IMAP UID.");
        return result;
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        result.error = QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback.");
        return result;
    }
    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    if (!imap.open(m_endpoints.imapUrl, &result.error)) {
        return result;
    }
    const QList<ImapConnection::Reply> replies = imap.login(
        account.email, password,
        {QByteArrayLiteral("EXAMINE ") + ref.mailbox,
         QByteArrayLiteral("UID FETCH ") + QByteArray::number(uid) + QByteArrayLiteral(" (UID BODY.PEEK[])")});
    imap.logout();
    if (replies.size() < 3 || !replies.first().ok || !replies.at(2).ok) {
        result.error = replies.size() >= 3 && !replies.at(2).error.isEmpty()
            ? replies.at(2).error
            : QStringLiteral("PurelyMail could not fetch this message (attachments over ~12 MB are not supported).");
        return result;
    }
    QByteArray raw;
    for (const QByteArray &response : replies.at(2).untagged) {
        QList<QByteArray> prefixes;
        const QList<QByteArray> literals = imapLiterals(response, &prefixes);
        if (!literals.isEmpty()) {
            raw = literals.first();
            break;
        }
    }
    if (raw.isEmpty() || !MimeParser::attachmentData(raw, attachmentId, &result.data)) {
        result.error = QStringLiteral("The attachment could not be found in the message.");
        return result;
    }
    result.succeeded = true;
    return result;
}

MailFullBodyResult PurelyMailImapClient::fetchPlainTextBody(const MailAccount &account,
                                                            const QString &password,
                                                            const QString &remoteId,
                                                            SyncCancellationToken cancellation) const
{
    MailFullBodyResult result;
    const ImapRef ref = parseImapRef(remoteId, account.email);
    const bool uidValid = ref.valid;
    const quint64 uid = ref.uid;
    if (!validAccount(account, MailProvider::PurelyMail, password, &result.error)) {
        return result;
    }
    if (!uidValid || uid == 0) {
        result.error = QStringLiteral("This message has no valid IMAP UID.");
        return result;
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        result.error = QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback.");
        return result;
    }
    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    if (!imap.open(m_endpoints.imapUrl, &result.error)) {
        return result;
    }
    const QList<ImapConnection::Reply> replies = imap.login(
        account.email, password,
        {QByteArrayLiteral("EXAMINE ") + ref.mailbox,
         QByteArrayLiteral("UID FETCH ") + QByteArray::number(uid)
             + QByteArrayLiteral(" (UID BODY.PEEK[]<0.524288>)")});
    imap.logout();
    if (replies.isEmpty() || !replies.first().error.isEmpty() || !replies.first().ok) {
        result.error = replies.isEmpty() || replies.first().error.isEmpty()
            ? QStringLiteral("PurelyMail rejected the IMAP login.") : replies.first().error;
        return result;
    }
    if (replies.size() < 3 || !replies.at(2).error.isEmpty() || !replies.at(2).ok) {
        result.error = replies.size() >= 3 && !replies.at(2).error.isEmpty()
            ? replies.at(2).error : QStringLiteral("PurelyMail could not fetch this message.");
        return result;
    }
    QByteArray raw;
    for (const QByteArray &response : replies.at(2).untagged) {
        QList<QByteArray> prefixes;
        const QList<QByteArray> literals = imapLiterals(response, &prefixes);
        if (!literals.isEmpty()) {
            raw = literals.first();
            break;
        }
    }
    if (raw.isEmpty()) {
        result.error = QStringLiteral("The message no longer exists on the server.");
        return result;
    }
    result.insights = HtmlSandbox::attachHtml(MimeParser::inspectJson(raw), MimeParser::htmlPart(raw));
    result.plainText = MimeParser::plainTextBody(raw);
    if (result.plainText.isEmpty()) {
        result.plainText = QStringLiteral("This message has no readable text content.");
    }
    result.succeeded = true;
    return result;
}

MailActionResult GmailSyncClient::applyActions(const MailAccount &account,
                                               const QString &refreshToken,
                                               const QList<MailActionItem> &items,
                                               const QString &cachedAccessToken,
                                               const QDateTime &cachedAccessTokenExpiresAt,
                                               SyncCancellationToken cancellation) const
{
    MailActionResult result;
    result.accessToken = cachedAccessToken;
    result.accessTokenExpiresAt = cachedAccessTokenExpiresAt;
    auto failAll = [&](const QString &error) {
        result.error = error;
        for (const MailActionItem &item : items) {
            result.failed << item.seq;
        }
        return result;
    };
    QString validation;
    if (!validAccount(account, MailProvider::Gmail, refreshToken, &validation)) {
        return failAll(validation);
    }
    if (!isSafeHttpEndpoint(m_endpoints.tokenUrl) || !isSafeHttpEndpoint(m_endpoints.apiBaseUrl)) {
        return failAll(QStringLiteral("Gmail endpoints must use HTTPS except for loopback test endpoints."));
    }
    initializeCurl();
    CURL *curl = curl_easy_init();
    if (!curl) {
        return failAll(QStringLiteral("Cannot initialize the Gmail network client."));
    }
    RequestBudget budget;
    auto refresh = [&]() -> bool {
        QUrlQuery form;
        form.addQueryItem(QStringLiteral("client_id"), account.oauthClientId);
        form.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
        form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
        const TransferResult r = performHttp(curl, m_endpoints.tokenUrl, QByteArrayLiteral("POST"),
                                             form.query(QUrl::FullyEncoded).toUtf8(), {}, &budget,
                                             cancellation);
        const QJsonObject object = QJsonDocument::fromJson(r.body).object();
        result.accessToken = object.value(QStringLiteral("access_token")).toString();
        if (!r.succeeded || result.accessToken.isEmpty()) {
            result.error = QStringLiteral("Gmail token refresh failed: %1").arg(r.error);
            return false;
        }
        const int expiresIn = object.value(QStringLiteral("expires_in")).toInt();
        result.accessTokenExpiresAt = expiresIn > 0
            ? QDateTime::currentDateTimeUtc().addSecs(expiresIn) : QDateTime{};
        return true;
    };
    if (result.accessToken.isEmpty() || !result.accessTokenExpiresAt.isValid()
        || result.accessTokenExpiresAt <= QDateTime::currentDateTimeUtc().addSecs(60)) {
        if (!refresh()) {
            curl_easy_cleanup(curl);
            return failAll(result.error);
        }
    }
    for (const MailActionItem &item : items) {
        QJsonArray add;
        QJsonArray remove;
        bool trash = false;
        if (item.kind == QLatin1String("read")) {
            (item.value ? remove : add).append(QStringLiteral("UNREAD"));
        } else if (item.kind == QLatin1String("star")) {
            (item.value ? add : remove).append(QStringLiteral("STARRED"));
        } else if (item.kind == QLatin1String("archive")) {
            remove.append(QStringLiteral("INBOX"));
            remove.append(QStringLiteral("SPAM")); // archiving a junk message rescues it
        } else if (item.kind == QLatin1String("trash")) {
            trash = true;
        } else {
            result.done << item.seq; // unknown kind: drop it
            continue;
        }
        const QByteArray id = QUrl::toPercentEncoding(item.remoteId);
        const QUrl url = apiUrl(m_endpoints.apiBaseUrl,
                                QStringLiteral("/users/me/messages/%1/%2")
                                    .arg(QString::fromLatin1(id),
                                         trash ? QStringLiteral("trash") : QStringLiteral("modify")));
        const QByteArray body = trash
            ? QByteArrayLiteral("{}")
            : QJsonDocument(QJsonObject{{QStringLiteral("addLabelIds"), add},
                                        {QStringLiteral("removeLabelIds"), remove}})
                  .toJson(QJsonDocument::Compact);
        auto post = [&]() {
            return performHttp(curl, url, QByteArrayLiteral("POST"), body, result.accessToken.toUtf8(),
                               &budget, cancellation, kMaximumResponseBytes,
                               "Content-Type: application/json");
        };
        TransferResult response = post();
        if (response.status == 401 && refresh()) {
            response = post();
        }
        if (response.succeeded || response.status == 404) {
            result.done << item.seq; // 404: the message is already gone
        } else {
            result.failed << item.seq;
            result.error = response.error;
            if (response.status == 0 || response.status == 429 || response.status >= 500) {
                break; // transport trouble: stop and retry the rest next time
            }
        }
    }
    curl_easy_cleanup(curl);
    for (const MailActionItem &item : items) {
        if (!result.done.contains(item.seq) && !result.failed.contains(item.seq)) {
            result.failed << item.seq;
        }
    }
    return result;
}

MailActionResult PurelyMailImapClient::applyActions(const MailAccount &account,
                                                    const QString &password,
                                                    const QList<MailActionItem> &items,
                                                    SyncCancellationToken cancellation) const
{
    MailActionResult result;
    auto failAll = [&](const QString &error) {
        result.error = error;
        for (const MailActionItem &item : items) {
            result.failed << item.seq;
        }
        return result;
    };
    QString validation;
    if (!validAccount(account, MailProvider::PurelyMail, password, &validation)) {
        return failAll(validation);
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        return failAll(QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback."));
    }
    QList<QByteArray> commands;
    QList<qsizetype> replyIndex; // reply position per item (login is reply 0)
    QByteArray current;
    for (const MailActionItem &item : items) {
        const ImapRef ref = parseImapRef(item.remoteId, account.email);
        const QByteArray u = QByteArray::number(ref.uid);
        QByteArray command;
        if (!ref.valid) {
            command = QByteArrayLiteral("NOOP");
        } else if (item.kind == QLatin1String("read")) {
            command = "UID STORE " + u + (item.value ? " +FLAGS.SILENT (\\Seen)" : " -FLAGS.SILENT (\\Seen)");
        } else if (item.kind == QLatin1String("star")) {
            command = "UID STORE " + u + (item.value ? " +FLAGS.SILENT (\\Flagged)" : " -FLAGS.SILENT (\\Flagged)");
        } else if (item.kind == QLatin1String("archive")) {
            command = ref.folderKey == "archive" ? QByteArrayLiteral("NOOP")
                : "UID MOVE " + u + " " + quoteMailbox(folderNameFor(account.email, kFolderKinds[1]));
        } else if (item.kind == QLatin1String("trash")) {
            command = ref.folderKey == "trash" ? QByteArrayLiteral("NOOP")
                : "UID MOVE " + u + " " + quoteMailbox(folderNameFor(account.email, kFolderKinds[2]));
        } else {
            command = QByteArrayLiteral("NOOP");
        }
        if (ref.valid && ref.mailbox != current) {
            commands << (QByteArrayLiteral("SELECT ") + ref.mailbox);
            current = ref.mailbox;
        }
        replyIndex << commands.size() + 1;
        commands << command;
    }
    if (commands.isEmpty()) {
        return result;
    }
    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    QString error;
    if (!imap.open(m_endpoints.imapUrl, &error)) {
        return failAll(error);
    }
    const QList<ImapConnection::Reply> replies = imap.login(account.email, password, commands);
    imap.logout();
    if (replies.isEmpty() || !replies.first().ok) {
        return failAll(replies.isEmpty() || replies.first().error.isEmpty()
                           ? QStringLiteral("PurelyMail rejected the IMAP login.") : replies.first().error);
    }
    for (qsizetype i = 0; i < items.size(); ++i) {
        const qsizetype r = replyIndex.at(i);
        if (r < replies.size() && replies.at(r).ok) {
            result.done << items.at(i).seq;
        } else {
            result.failed << items.at(i).seq;
            if (r < replies.size()) {
                result.error = QString::fromUtf8(replies.at(r).status);
            }
        }
    }
    return result;
}

QString PurelyMailImapClient::appendMessage(const MailAccount &account, const QString &password,
                                            const QString &mailbox, const QByteArray &rfc822,
                                            SyncCancellationToken cancellation) const
{
    QString error;
    if (!validAccount(account, MailProvider::PurelyMail, password, &error)) {
        return error;
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        return QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback.");
    }
    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    if (!imap.open(m_endpoints.imapUrl, &error)) {
        return error;
    }
    const QList<ImapConnection::Reply> login = imap.login(account.email, password);
    if (login.isEmpty() || !login.first().error.isEmpty() || !login.first().ok) {
        imap.logout();
        return QStringLiteral("PurelyMail rejected the IMAP login.");
    }
    QString target = mailbox;
    if (const FolderKind *kind = folderKindForKey(mailbox.toLower())) {
        if (!hasCachedFolderNames(account.email)) {
            const ImapConnection::Reply list = imap.command(QByteArrayLiteral("LIST \"\" \"*\""));
            if (list.ok) {
                cacheFolderNames(account.email, parseFolderList(list));
            }
        }
        target = folderNameFor(account.email, *kind);
    }
    const ImapConnection::Reply reply = imap.append(target.toUtf8(), QByteArrayLiteral("\\Seen"), rfc822);
    imap.logout();
    if (!reply.error.isEmpty()) {
        return reply.error;
    }
    return reply.ok ? QString{} : QString::fromUtf8(reply.status);
}

QString PurelyMailImapClient::replaceDraft(const MailAccount &account, const QString &password,
                                           const QString &messageIdHeader, const QByteArray &rfc822,
                                           SyncCancellationToken cancellation) const
{
    QString error;
    if (!validAccount(account, MailProvider::PurelyMail, password, &error)) {
        return error;
    }
    if (!isSafeImapEndpoint(m_endpoints.imapUrl)) {
        return QStringLiteral("PurelyMail IMAP must use TLS; plaintext IMAP is allowed only on loopback.");
    }
    ImapConnection imap(kMaximumJobDurationMs, cancellation);
    if (!imap.open(m_endpoints.imapUrl, &error)) {
        return error;
    }
    const QList<ImapConnection::Reply> login = imap.login(account.email, password);
    if (login.isEmpty() || !login.first().error.isEmpty() || !login.first().ok) {
        imap.logout();
        return QStringLiteral("PurelyMail rejected the IMAP login.");
    }
    QString folder = QStringLiteral("Drafts");
    const ImapConnection::Reply list = imap.command(QByteArrayLiteral("LIST \"\" \"*\""));
    if (list.ok) {
        static const QRegularExpression drafts(
            QStringLiteral("^\\* LIST \\([^)]*\\\\Drafts[^)]*\\) (?:\"[^\"]*\"|\\S+) (?:\"([^\"]*)\"|(\\S+))"),
            QRegularExpression::CaseInsensitiveOption);
        for (const QByteArray &raw : list.untagged) {
            const QRegularExpressionMatch m = drafts.match(QString::fromUtf8(raw).section(QLatin1String("\r\n"), 0, 0));
            if (m.hasMatch()) {
                folder = m.captured(1).isNull() ? m.captured(2) : m.captured(1);
                break;
            }
        }
    }
    QString result;
    const ImapConnection::Reply select = imap.command("SELECT " + quoteMailbox(folder));
    if (select.ok && !messageIdHeader.isEmpty() && !messageIdHeader.contains(QLatin1Char('"'))) {
        const ImapConnection::Reply found = imap.command(
            "UID SEARCH HEADER Message-ID \"" + messageIdHeader.toUtf8() + "\"");
        QStringList uids;
        static const QRegularExpression number(QStringLiteral("\\d+"));
        for (const QByteArray &raw : found.untagged) {
            const QString line = QString::fromUtf8(raw).section(QLatin1String("\r\n"), 0, 0);
            if (line.startsWith(QLatin1String("* SEARCH"), Qt::CaseInsensitive)) {
                auto it = number.globalMatch(line);
                while (it.hasNext()) {
                    uids << it.next().captured();
                }
            }
        }
        if (!uids.isEmpty()) {
            imap.command("UID STORE " + uids.join(u',').toUtf8() + " +FLAGS.SILENT (\\Deleted)");
            imap.command(QByteArrayLiteral("EXPUNGE"));
        }
    }
    if (!rfc822.isEmpty()) {
        const ImapConnection::Reply reply = imap.append(folder.toUtf8(), QByteArrayLiteral("\\Draft \\Seen"), rfc822);
        if (!reply.error.isEmpty()) {
            result = reply.error;
        } else if (!reply.ok) {
            result = QString::fromUtf8(reply.status);
        }
    }
    imap.logout();
    return result;
}
