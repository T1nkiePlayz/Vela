# Vela

Vela is a Linux desktop email client in development, built with Qt 6, C++ and
Qt Quick. The initial prototype focuses on a keyboard-friendly inbox, message
reader, search, starring and composing.

## Build

Supported toolchain: CMake 3.21 or newer, Qt 6.8 up to (but not including) Qt 7,
and a C++20 compiler (GCC 11+ or Clang 14+). Install Qt Core, Gui, Quick, Quick Controls 2 and Sql development packages;
Qt Test is also needed when building tests. On Arch/CachyOS these are provided
by `base-devel`, `cmake`, `qt6-base` and `qt6-declarative`. The initial project
build was verified with Qt 6.12.1, GCC 16.2.1 and CMake 4.5.1.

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
Read/star state and locally composed Sent items survive restarts. This is
device-local data only: compose does not contact a mail server, and the sample
messages are not real account mail. The cache currently has no retention/purge
UI, and its content is not encrypted.

There is not yet a provider connection, credential storage, background sync,
tray lifecycle or desktop notification. No account credentials are needed to
build or explore the current milestone.

The interface follows the active system palette by default. Use the appearance
control in the top bar to switch to a light palette or the optional Catppuccin
Mocha palette.
