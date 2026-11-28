# Security policy

Vela is an early-stage email client. Do not rely on it for sensitive or
business-critical mail. The local SQLite database is not encrypted, cache
retention and purge controls are not available, and some provider features are
not implemented.

## Reporting a vulnerability

Please do not publish exploit details, proof-of-concept code, or sensitive
reproduction data in a public issue or pull request. Check the repository's
GitHub **Security** tab for a private vulnerability reporting option and use
it if available.

If private reporting is unavailable, you may open a public issue asking the
maintainer to enable GitHub private vulnerability reporting. Include no
vulnerability description, impact, reproduction steps, or other sensitive
details in that request, and do not disclose them publicly while waiting for
a private channel.

There is no published response-time commitment or supported-version policy.

## Protect mailbox data

When reporting a non-sensitive bug, use synthetic accounts and messages.
Never share real message bodies, mailbox addresses, credentials, tokens,
local secrets, or unredacted logs or screenshots. Remove sensitive data from
diagnostic output before sharing it.

Gmail authorization currently requests Gmail modify access. Provider sync
caches message headers and small previews/snippets locally; PurelyMail fetches
a 512-byte body-text range to form a preview. Full message bodies are not
downloaded. The local cache is not encrypted and there is no user-facing
retention or purge control yet. Review the
[README's local data and privacy notes](README.md#local-data-and-privacy)
before connecting a real account.
