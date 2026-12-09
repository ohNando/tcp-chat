# Desktop app

A native chat client written in C, drawn with [Dear ImGui](https://github.com/ocornut/imgui)
on GLFW + OpenGL 3. It looks like the [web client](../Web): same layout,
fonts, sizes, themes and backgrounds. It reuses the server's C protocol and
crypto modules directly from [`Backend/src`](../Backend/src), so it always
speaks exactly the same wire format.

Dear ImGui is a C++ library, so the few files that call it are C++, written
like C: structs and plain functions, C headers, no C++ standard library,
classes, templates or lambdas. They build as C++11 without exceptions or
RTTI, and `scripts/check-c-style.sh` (run in CI) keeps it that way.

![Desktop app](../docs/images/desktop.png)

## Requirements

- Linux (POSIX sockets)
- CMake 3.20+, a C11 and C++11 compiler
- GLFW 3, OpenGL, libsodium
- Internet access on the first configure. CMake fetches, at pinned versions:
  - Dear ImGui v1.92.9b
  - stb_image, for background pictures
  - the fonts: Noto Sans, Noto Sans Mono and Noto Color Emoji (SIL Open
    Font License, checked by SHA-256)

  Without the fonts the app falls back to system fonts.

```bash
# Fedora
sudo dnf install gcc-c++ cmake pkgconf-pkg-config glfw-devel mesa-libGL-devel libsodium-devel
# Debian / Ubuntu
sudo apt install build-essential cmake pkg-config libglfw3-dev libgl-dev libsodium-dev
```

Optional: `zenity` or `kdialog` for the "Upload image…" file dialog (without
them you can paste a path instead), and `notify-send` for notifications.

## Build and run

```bash
cmake -S . -B build
cmake --build build -j
./build/tcp-chat-desktop
```

Start a server first (`make run-server` in `Backend`), then enter the
server, the port (8080) and a name. The app remembers them for next time.

## Features

- **Messaging-app chat:**
  - Bubbles grouped by sender, avatars, day separators.
  - Recent history replayed on join (shown faded).
  - "Is typing…" indicators.
  - Smart auto-scroll: it does not jump while you read older messages.
- **Settings** (the ⚙️ button), the same as on the web:
  - Six themes, or "Match system", which follows GNOME's light/dark setting.
  - Accent and bubble colors.
  - Built-in backgrounds or your own picture, with dim and blur.
  - Text size and a compact mode.
  - Notifications for private messages and mentions.

  They are saved to `~/.config/tcp-chat/desktop.ini`.
- **Replies and reactions**, like the web client: move the pointer over a
  message for ↩ (reply, with a quote) and 😊 (react). Reactions show as chips
  under the message; click yours to take it back. Esc cancels a reply.
- **Formatting:** `**bold**`, `*italic*`, `` `code` `` and links (they open
  in the browser), checked against the same cases as the web client
  (`format_test`).
- **Color emoji** with a picker. Noto Color Emoji is drawn by a small font
  loader (`src/emoji_cbdt.c`), so no FreeType is needed.
- **Accounts:** sign in with a name and a password, or create an account.
  - The password is hashed (Argon2id) on a separate thread, so the window
    does not freeze, and is never stored.
  - "Keep me signed in" keeps the keys per server in
    `~/.config/tcp-chat/logins` (mode 0600); Settings → Connection →
    Sign out deletes them.
  - A dropped connection signs in again without asking for the password.
    A wrong password or signing in somewhere else stops that and returns
    to the login screen.
- **End-to-end encrypted private messages:**
  - Click a 🔒 name in the user list.
  - The banner shows the safety number to compare with the other person.
- **Server identity:**
  - The first time you connect to a server, its key is remembered in
    `~/.config/tcp-chat/known_servers` (shared with the terminal client).
  - Settings → Connection shows its fingerprint.
  - If the key ever changes, the app refuses to connect and shows a warning.
- **Unread count** in the window title. Private messages and mentions also
  make the taskbar entry ask for attention.
- **Reconnects** automatically with backoff (1 s, 2 s, 4 s … 15 s).
- **`/users` and `/quit`** commands.
- **No networking thread:** the socket is polled once per frame. When idle,
  the app sleeps until input arrives, waking every 50 ms for the network.

## Command line

```
tcp-chat-desktop [--connect host port name [--password pw] [--create]] [--say text]
                 [--settings] [--emoji] [--dm name]
                 [--theme id] [--wallpaper id|image] [--size WxH]
                 [--screenshot out.ppm --wait seconds] [--script file]
```

| Option | |
|---|---|
| `--connect` | sign in on start-up (never kept signed in) |
| `--password` | the account's password, for `--connect` |
| `--create` | create the account first, for `--connect` |
| `--say` | send one message once joined |
| `--settings` | open the settings panel |
| `--emoji` | open the emoji picker once joined |
| `--dm` | open a private chat with that user once possible |
| `--theme` | `system`, `midnight`, `daylight`, `ocean`, `forest`, `sunset` or `lavender` (this run only) |
| `--wallpaper` | `none`, `dots`, `grid`, `waves`, `bubbles`, `aurora`, `dusk` or an image file (this run only) |
| `--size` | window size, default `1000x680` |
| `--screenshot` | render in a hidden window, save a PPM after `--wait` seconds, exit |
| `--script` | timed input for tests: lines like `3.2 click 404 327`, `3.5 type hello`, `3.7 key enter` (also `move X Y`, `wheel DY`, `key escape`) |

Most of these exist for automated screenshots, for example:

```bash
./build/tcp-chat-desktop --connect 127.0.0.1 8080 demo --password demo1234 --create --say "hello" \
    --theme sunset --wallpaper bubbles --screenshot shot.ppm --wait 2
magick shot.ppm shot.png
```

`TCPCHAT_DESKTOP_SETTINGS`, `TCPCHAT_KNOWN_SERVERS`, `TCPCHAT_KNOWN_PEERS`,
`TCPCHAT_USER_KEY` and `TCPCHAT_LOGINS` point the app at other files. Tests use them to stay
away from your real ones.

## Source

C, no ImGui:

| File | |
|---|---|
| `chat_client.c` | nonblocking connection and chat state |
| `format.c` | message formatting, the same rules as the web client |
| `settings.c` | `desktop.ini` load and save |
| `theme.c` | the six palettes (mirroring `Web/src/theme/themes.js`) |
| `wallpaper.c` | backgrounds, blur, custom pictures and the file dialog |
| `emoji_cbdt.c` | color emoji from a CBDT bitmap font |

C++ written like C, because they call ImGui:

| File | |
|---|---|
| `main.cpp` | GLFW window, command line, screenshot mode |
| `app.cpp` | the screens: login, chat, user list, DM banner, reply bar, emoji picker |
| `chat_view.cpp` | message bubbles, quotes, reactions, grouping and day separators |
| `settings_ui.cpp` | the settings panel |
| `ui.cpp` | drawing helpers in CSS pixels: fonts, text, buttons, inputs |
| `emoji_font.cpp` | hands the emoji glyphs to ImGui's font atlas |
| `imconfig_app.h` | lets ImGui's `ImVec4` and the C code's `struct Color` convert into each other |

## Tests

`client_smoke` drives the networking layer without a window:

```bash
./build/client_smoke 127.0.0.1 8080
```

It uses temporary key files and checks:

- that an unknown server key is held until accepted
- joining, message echo and duplicate names
- private messages between two users, with the same safety number
- the last 50 messages on join and older pages on request
- replies and reactions, also in history
- quitting
- that a changed server key is refused

`format_test` checks the formatter against the cases shared with the web
client (`Web/src/chat/format-cases.json`).
