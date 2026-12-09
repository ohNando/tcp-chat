# Changelog

Notable changes per version. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/) (0.x: the protocol may still
change between minor versions). Planned work is in
[docs/ROADMAP.md](docs/ROADMAP.md).

## [Unreleased]

## [0.6.0] - 2026-12-09

Accounts: a name belongs to whoever created it. Protocol version 3; older
clients and servers cannot talk to this one.

### Added

- Sign in with a name and a password, or create an account, in the web,
  desktop and terminal clients. The password never leaves the device: a
  key derived from it (Argon2id) signs each sign-in for that one
  connection.
- Private messages follow the account: the DM key is stored on the server
  sealed with the password, so a new device reads the same DMs and keeps
  the same safety numbers.
- "Keep me signed in" in the web and desktop apps keeps the keys, never
  the password; Settings → Connection shows who is signed in and has
  Sign out.
- Signing in somewhere else signs the older session out ("You signed in
  somewhere else.").
- Server options: `-A` new accounts per address per hour, `-F` free failed
  sign-ins before retries must wait, `-N` delete accounts unused for that
  many days, `-R name` delete an account.

### Changed

- Names are compared after folding Latin letters to lower case, with
  `I`, `İ`, `ı` and `i` all the same, so `ALİ` and `ali` are one account.
  The account keeps its own spelling.
- The web client uses the libsodium build that includes Argon2id
  (`libsodium-wrappers-sumo`).

### Removed

- The `NAME` and `KEY` frames (replaced by `LOGIN`, `REGISTER` and the
  account's stored DM key).

### Fixed

- A connection on the login screen answering the server's heartbeat is no
  longer told "Sign in first.".

## [0.5.1] - 2026-12-01

The desktop app in C, and two fixes.

### Changed

- The desktop app is written in C now. Only the files that call Dear ImGui
  are C++, in a C-like style (no C++ standard library, classes or lambdas),
  checked in CI. It looks and behaves the same.

### Fixed

- Desktop: background textures are freed before the OpenGL context closes.
- Desktop: inline code with spaces is one box, as on the web.
- The reaction menu and emoji picker open below a message near the top of
  the list instead of going off screen (web and desktop).

## [0.5.0] - 2026-12-01

History that survives restarts, replies, reactions and formatting.

### Added

- Persistent room history in SQLite on the server (`-s` database file,
  `-H` retention in days). Newcomers get the last 50 messages.
- Loading older messages: scroll up in the web and desktop clients, or use
  `/history` in the terminal client.
- Message formatting: `**bold**`, `*italic*` / `_italic_`, `` `code` `` and
  http(s) links, the same in the web and desktop clients (shared test cases).
- Replies with a quote and emoji reactions, in the web client and the
  desktop app.
- Flood protection: a token bucket per connection (`-r`, 5 frames/s with
  bursts of 20 by default). Clients that keep flooding are disconnected
  (error code 10, `RATE_LIMITED`).
- Code of conduct, support guide, changelog, monthly Dependabot updates and
  CodeQL scanning.

### Changed

- Protocol version 2: `CHAT` carries a stable message id and replies; `MSG`
  can answer a message. New `HISTORY_REQ` / `HISTORY_END`, `REACT` /
  `REACTIONS` frames and the `PAGE` flag. Clients of
  version 0.4 cannot talk to this server.

## [0.4.0] - 2026-11-26

The messaging-app look, on the web and on the desktop.

### Added

- Chat bubbles grouped by sender, with avatars and day separators.
- Six themes plus "Match system", custom accent and bubble colors.
- Chat backgrounds: built-in patterns and gradients, or your own picture
  with dim and blur.
- Text size (S/M/L) and a compact mode.
- An emoji picker, and color emoji in the desktop app.
- Unread count in the tab and window title, plus optional notifications for
  private messages and mentions.
- A settings panel on web and desktop. Settings are kept in `localStorage`
  on the web and in `~/.config/tcp-chat/desktop.ini` on the desktop.
- Desktop: `--theme`, `--wallpaper`, `--settings`, `--emoji`, `--dm` and
  `--size` options for screenshots.
- A roadmap for contributors ([docs/ROADMAP.md](docs/ROADMAP.md)).

### Changed

- The desktop app now matches the web client's fonts, sizes and layout. It
  uses Noto Sans and Noto Color Emoji, fetched at build time.
- The desktop app trusts a new server on first use, like the web client,
  instead of asking. A changed server key is still refused.
- The server fingerprint moved from the login screen and chat to
  Settings → Connection.

## [0.3.0] - 2026-11-24

### Added

- End-to-end encrypted private messages with safety numbers, in all three
  clients.
- Recent history (last 50 messages) replayed to people who join.
- "Is typing…" indicators.
- A heartbeat that drops unresponsive connections (`-t` idle timeout).
- Brotli and gzip copies of the web build, with long-term caching.
- A load generator and [performance notes](docs/PERFORMANCE.md).

### Fixed

- Latency of 34 ms per message caused by Nagle's algorithm (`TCP_NODELAY`).

## [0.2.0] - 2026-11-23

A rewrite of the original project.

### Added

- A binary, length-prefixed protocol ([docs/PROTOCOL.md](docs/PROTOCOL.md)).
- Encryption between each client and the server with libsodium:
  - X25519 key exchange
  - Ed25519-signed handshake
  - XChaCha20-Poly1305 records
  - server identity pinning
- A hand-written WebSocket server (RFC 6455) and static file serving for the
  web client.
- An encrypted React web client and a native Dear ImGui desktop app.
- Unit tests, an end-to-end test, a browser test and GitHub Actions CI.

### Changed

- The thread-per-client server became a single-threaded `epoll` event loop.

### Removed

- libwebsockets and the Electron wrapper.

## [0.1.0] - 2025-10-30

The original learning project: a thread-per-client TCP chat server and
client in C, with an early React front end through libwebsockets.

[Unreleased]: https://github.com/ohNando/tcp-chat/compare/v0.6.0...HEAD
[0.6.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.6.0
[0.5.1]: https://github.com/ohNando/tcp-chat/releases/tag/v0.5.1
[0.5.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.5.0
[0.4.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.4.0
[0.3.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.3.0
[0.2.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.2.0
[0.1.0]: https://github.com/ohNando/tcp-chat/releases/tag/v0.1.0
