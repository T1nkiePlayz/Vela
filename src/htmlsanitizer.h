#pragma once

#include <QString>

namespace HtmlSanitizer {

struct Result {
    QString html;          // Qt rich-text subset, safe to display
    int blockedImages = 0; // remote/inline images that were not loaded
    bool truncated = false;
};

// Allowlist sanitizer: only structural/text tags survive, all attributes except a
// vetted http(s)/mailto href are dropped, scripts/styles/forms/frames and every
// image are removed. Output is well-nested and size-capped.
Result sanitize(const QString &untrustedHtml);

}
