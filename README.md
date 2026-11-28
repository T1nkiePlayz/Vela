# Vela

Vela is a Linux desktop email client in development, built with Qt 6, C++ and
Qt Quick. The initial prototype focuses on a keyboard-friendly inbox, message
reader, search, starring and composing.

## Build

Supported toolchain: CMake 3.21 or newer, Qt 6.8 up to (but not including) Qt 7,
and a C++20 compiler (GCC 11+ or Clang 14+). Install Qt Core, Gui, NetworkAuth, Quick, Quick Controls 2 and Sql development
packages, plus libsecret; Qt Test is also needed when building tests. On
Arch/CachyOS these are provided by `base-devel`, `cmake`, `libsecret`,
`qt6-base` and `qt6-declarative`. The initial project build was verified with
Qt 6.12.1, GCC 16.2.1 and CMake 4.5.1.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./out/build/release/vela
```

The window requires a working Qt platform plugin (Wayland or X11).

## Install

For a per-user install on Arch/CachyOS, configure the install prefix before
building so the desktop launcher points to the installed binary:

```sh
cmake -S . -B out/install -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$HOME/.local" -DBUILD_TESTING=OFF
cmake --build out/install
cmake --install out/install
```

This installs `~/.local/bin/vela`, a desktop entry and an hicolor SVG icon.
Launch it from the desktop menu or run `vela` if `~/.local/bin` is on `PATH`.
To remove the installed files, run `cmake --build out/install --target uninstall`.
The uninstall target removes only paths recorded by CMake's install manifest;
it does not touch Vela's XDG data directories.

Vela keeps its configuration, durable data and regenerable cache under the
XDG-resolved `~/.config/vela`, `~/.local/share/vela` and `~/.cache/vela`
directories. Package upgrades and uninstalls leave those per-user directories
alone.

## Current functionality

The app seeds a local SQLite mail cache with sample messages on first launch.
Read/star state and locally composed Sent items survive restarts. Account
metadata and multiple PurelyMail sender identities are also stored locally.
Gmail can be authorized with a desktop OAuth client using browser-based PKCE;
Vela verifies the Google-reported verified email address matches the account
before saving a refresh token. Refresh tokens are kept in the desktop Secret
Service keyring and never in SQLite. The non-secret Gmail OAuth client ID is
persisted with the account so future token refresh can reuse it. Gmail and
PurelyMail message synchronization, server-side sending,
PurelyMail IMAP/SMTP credentials, background sync, tray lifecycle and desktop
notifications are not connected yet. The sample messages are not real account
mail, and the cache currently has no retention/purge UI or encryption.

Account credentials are not needed to build or explore Vela. Gmail
authorization requires a Google OAuth desktop client ID and an available
Secret Service implementation (for example GNOME Keyring or KDE Wallet).
Refresh tokens are stored in client-specific Secret Service entries, with the
active client/token pairing committed locally only after authorization succeeds;
canceled attempts leave the prior pairing unchanged.
Removing an account removes its local settings and any Vela-stored credentials
(including a Gmail refresh token, if present), but never deletes server mail.
There is currently no synchronized account cache;
when that exists, account removal will preserve cached messages until the user
separately purges them through cache management.

The interface follows the active system palette by default. Use the appearance
control in the top bar to switch to a light palette or the optional Catppuccin
Mocha palette.
