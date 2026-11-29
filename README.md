# Vela

**A thoughtful email client for Linux desktops.**

Vela is an early-stage desktop email client built with C++, Qt 6 and Qt
Quick, with a small background daemon, sandboxed HTML rendering and a
rules engine. Many everyday features work, but it is not yet tested
against live accounts at scale.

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

- **Accounts:** Gmail through browser-based OAuth with PKCE (identity
  verified, refresh tokens in the Secret Service keyring) and PurelyMail over
  IMAP/TLS and SMTP. Multiple PurelyMail sender identities with a default.
- **Sync:** a headless `veladaemon` syncs the Inbox (Gmail history API, IMAP
  `UIDVALIDITY`/UID with IDLE push), mirrors read, star, archive and trash to
  the provider through a durable action queue, and follows server-side
  deletes, trashing and archiving. The check interval is configurable.
  Opening the app syncs immediately.
- **Reading:** search, folders (Inbox, Starred, Sent, Drafts, All, Archive,
  Trash, Junk, Snoozed), on-demand full bodies, attachments, and HTML mail shown
  through a sanitising renderer in a separate sandboxed process (`velarender`).
  Remote images and styles are blocked unless you trust the sender's domain.
  Message insights flag SPF/DKIM/DMARC results, Reply-To mismatch, deceptive
  links and tracking pixels.
- **Writing:** HTML compose editor, Cc/Bcc, reply and forward with quoting,
  contact autocomplete (Google Contacts plus past correspondents), undo send,
  send later (durable scheduled outbox, listed in the UI with reschedule and cancel), and drafts that autosave, reopen with their formatting and mirror to a PurelyMail Drafts folder.
- **Conversations:** threads follow Gmail thread ids or Message-ID /
  In-Reply-To / References headers (falling back to the subject, ignoring
  Re:/Fwd:) and collapse into one list row with a count; the reading pane
  shows the whole conversation, including your sent replies, and collapses
  quoted history. Archive and trash act on the whole conversation. Replies
  carry In-Reply-To/References, and "Mute thread" archives a conversation and
  any later replies.
- **Triage:** snooze (hide until a time, local only), one-click or web
  unsubscribe, mute sender, and a rules engine (several conditions per rule,
  matched with all/any on from, subject, body preview or anything, using
  contains/not/is/starts, to archive, trash, mark read or star).
- **Background:** desktop notifications for new unseen mail from the daemon
  (clicking one opens that message), a system tray icon with an unread badge
  (optional close-to-tray) and an optional systemd user unit (`veladaemon --install-autostart`).
- **Appearance:** system, light and Catppuccin Mocha themes.

The first launch includes synthetic demo messages; adding an account removes
them. Removing an account clears its sync cursor and Vela-stored credentials
but keeps cached messages.

## Known limitations

- Nothing has been verified against live providers beyond mock-server tests.
- PurelyMail pulls the Inbox, Sent, Archive, Trash and Junk (newest 100 per
  folder). Folder names come from IMAP LIST special-use attributes, then
  common names (Sent Items, Deleted Items, Spam...). Sent mail is also
  appended to Sent over IMAP. A changed UIDVALIDITY drops that folder's cached
  copy and re-pulls it. Gmail Junk/Spam is pulled. Drafts are mirrored to the
  server only for PurelyMail (pushed when the editor closes, removed on
  send/discard); Gmail drafts and drafts made on other devices are not synced.
- Rules match headers and preview only, are not retroactive and apply to new
  Inbox mail (max 8 conditions per rule).
- Snooze and mute-thread are local only. Scheduled sends need the daemon
  running at send time.
- Google Contacts needs a Gmail account re-authorized for the contacts scope
  and the People API enabled in your own Cloud project. `contacts/google` in
  QSettings turns it off; there is no UI toggle.
- Messages cached before threading headers were stored keep subject grouping.
- The tray needs a StatusNotifier host (KDE, or a GNOME AppIndicator
  extension); without one close-to-tray is disabled. Closing to tray trims
  memory but keeps the UI process resident; the daemon syncs regardless.
  No cache purge controls or packaging. The local SQLite cache is not encrypted.

## Background sync process

Sync runs in `veladaemon`, a small headless process the app starts on demand.
It keeps syncing after the window closes. The tray menu offers "Quit window
(keep syncing)" and "Quit and stop background sync".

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
to the prefix appropriate for your system (for example `$HOME/.local`). This
installs `vela`, `veladaemon` and `velarender` together; they must stay in the
same directory. The desktop launcher path is fixed at configure time.

## Local data and privacy

Vela uses the XDG base directories (or their standard defaults):

| Purpose | Location |
| --- | --- |
| Configuration | `${XDG_CONFIG_HOME:-$HOME/.config}/vela` |
| Mail database and durable app data | `${XDG_DATA_HOME:-$HOME/.local/share}/vela` |
| Cache | `${XDG_CACHE_HOME:-$HOME/.cache}/vela` |

The SQLite database currently stores cached message metadata and previews,
on-demand message bodies, drafts, contacts, snoozes, the outbox, account metadata, sync cursors and
local-only read/star state. It is not encrypted.
Provider credentials, including Gmail refresh tokens, are stored in the
desktop Secret Service keyring and not in SQLite. Gmail's OAuth flow requests
the Gmail modify and contacts (read-only) scopes; on-demand message reading caches extracted plain-text
bodies in the local database. Connecting Gmail also requires a desktop OAuth
client ID and an available Secret Service implementation.

Sync covers the Inbox (plus Gmail Sent, and PurelyMail Sent/Archive/Trash/Junk). Composed mail is sent through
your provider's SMTP or Gmail API. Removing an account preserves its cached
messages. There is no
retention or purge control yet, so review the local data locations above
before connecting a real mailbox.

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md) for development and pull request
guidance, and [SECURITY.md](SECURITY.md) for responsible security reporting.
Please use synthetic or fully redacted data in all public reports.

## License

Vela is distributed under the [MIT License](LICENSE), a straightforward
permissive license suited to this early-stage public project.
