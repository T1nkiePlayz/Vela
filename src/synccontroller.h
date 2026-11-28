#pragma once

#include <QString>

// Minimal control surface the account layer needs from whatever runs sync
// (the in-process SyncManager in tests, or the daemon link in the UI).
class SyncController
{
public:
    virtual ~SyncController() = default;
    virtual void cancelAccountSync(const QString &accountId) = 0;
};
