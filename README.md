# Vela

**A thoughtful email client for Linux desktops.**

Vela is an early-stage desktop email prototype built with C++, Qt 6 and Qt
Quick. The interface and account flows are taking shape; provider sync is
available, but several everyday email features are not finished yet.

> [!WARNING]
> Vela is not ready to be relied on as your primary email client. Review the
> current limitations and privacy notes below before connecting an account.

## At a glance

| | |
| --- | --- |
| **Platform** | Linux desktop |
| **Stack** | C++20 · Qt 6 · Qt Quick · SQLite |
| **Project status** | Early development |
| **License** | MIT |

## What works today

- Browse and search the local mailbox. Read and starred state is stored
  locally between launches; provider-side read/star changes are not synced.
- Connect Gmail through browser-based OAuth with PKCE. Vela verifies the
  returned account identity, stores refresh credentials in the desktop Secret
  Service keyring and refreshes access tokens.
- Sync new and recent Gmail Inbox messages: the first sync fetches the latest
  50 messages, then Gmail history processes message additions and label
  additions. Provider-side removals, label changes and read/star edits are
  not yet fully mirrored.
- Connect PurelyMail over IMAP/TLS at
  `imaps://imap.purelymail.com:993/INBOX` and reconcile messages incrementally
  using IMAP `UIDVALIDITY` and UIDs.
- Reconcile provider mail about once a minute, with batches limited to 50
  messages per provider and network work bounded to 45 seconds per account.
- Cache headers and small previews/snippets locally. Opening a Gmail message
  fetches the Gmail message payload and caches only its extracted plain-text
  body; HTML is never rendered and attachments are not presented or opened.
  PurelyMail still shows its existing preview.
- Add PurelyMail sender identities and choose a default sender.
- Compose a message into the local Sent view. **SMTP delivery is not
  implemented**, so composing does not send mail.
- Switch between the system appearance, light theme and Catppuccin Mocha.

The first launch includes synthetic demo messages. Adding an account removes
those demo previews. Removing an account clears its sync cursor and
Vela-stored keyring credentials, but preserves cached messages.

## Known limitations

- Sending mail through SMTP
- Full-message retrieval for PurelyMail, HTML rendering and attachments
- IMAP IDLE or other push-based updates
- Background/tray lifecycle and desktop notifications
- Cache retention controls and a user-facing cache purge

These features are not currently available; do not assume that a missing
feature is handled in the background. The local SQLite cache is also not
encrypted; this is a current limitation, not a stated roadmap item.

## Background sync process

Sync runs in `veladaemon`, a small headless process the app starts on demand.
It keeps syncing after the window closes; there is no tray or Quit control
for it yet, so stop it with `pkill veladaemon`.

## Screenshots

Screenshots are forthcoming once the interface is finalized. No screenshots
are included yet.

## Build and run

### Requirements

- Linux with a working Qt platform plugin (Wayland or X11)
- CMake 3.21 or newer and a C++20 compiler
- Qt 6.8 or newer, before Qt 7, with Core, Gui, NetworkAuth, Quick,
  Quick Controls 2, Sql and Test development components
- `pkg-config`, `libsecret-1` development files and libcurl 7.85 or newer

Qt Test is needed for the test target. The repository's CMake configuration
uses the `debug` and `release` presets.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./out/build/release/vela
```

For a debug build, replace `release` with `debug`. You can also install the
configured project with CMake; set `CMAKE_INSTALL_PREFIX` during configuration
to the prefix appropriate for your system. The desktop launcher path is fixed
at configure time.

## Local data and privacy

Vela uses the XDG base directories (or their standard defaults):

| Purpose | Location |
| --- | --- |
| Configuration | `${XDG_CONFIG_HOME:-$HOME/.config}/vela` |
| Mail database and durable app data | `${XDG_DATA_HOME:-$HOME/.local/share}/vela` |
| Cache | `${XDG_CACHE_HOME:-$HOME/.cache}/vela` |

The SQLite database currently stores cached message metadata and previews,
on-demand Gmail plain-text bodies, account metadata, sync cursors and
local-only read/star state. It is not encrypted.
Provider credentials, including Gmail refresh tokens, are stored in the
desktop Secret Service keyring and not in SQLite. Gmail's OAuth flow requests
the Gmail modify scope; on-demand message reading caches extracted plain-text
bodies in the local database. Connecting Gmail also requires a desktop OAuth
client ID and an available Secret Service implementation.

Sync is limited to the configured Inbox; Vela does not send composed messages
to a provider, and provider-side removals or read/star edits are not fully
mirrored. Removing an account preserves its cached messages. There is no
retention or purge control yet, so review the local data locations above
before connecting a real mailbox.

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md) for development and pull request
guidance, and [SECURITY.md](SECURITY.md) for responsible security reporting.
Please use synthetic or fully redacted data in all public reports.

## License

Vela is distributed under the [MIT License](LICENSE), a straightforward
permissive license suited to this early-stage public project.
