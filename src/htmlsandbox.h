#pragma once

#include <QString>

namespace HtmlSandbox {

// Sanitizes untrusted HTML in the separate `velarender` process (rlimits, no_new_privs).
// Falls back to the in-process allowlist sanitizer only if the helper binary is absent.
// Returns false (empty out) on timeout/crash so the caller shows plain text instead.
bool sanitize(const QString &html, QString *sanitizedHtml, int *blockedImages,
              QString *htmlWithImages = nullptr);

// Adds {"html","blockedImages"} to an insights JSON object (or creates one).
QString attachHtml(const QString &insightsJson, const QString &untrustedHtml);

}
