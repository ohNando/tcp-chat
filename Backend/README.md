# Backend

The chat server and the terminal client, written in C (C11, POSIX).

- One thread, one `epoll` loop, no mutexes.
- Raw TCP clients on one port, HTTP + WebSocket clients on another, all in
  the same room.
- Every connection is encrypted with libsodium after a signed handshake
  (see [docs/PROTOCOL.md](../docs/PROTOCOL.md)).
- Optionally serves the built web client over HTTP.

## Requirements

- Linux (uses `epoll`, `signalfd`, `sendfile`)
- GCC or Clang, GNU Make, `pkg-config`
- libsodium development files
- SQLite 3 development files (the server keeps message history in it)
- valgrind (optional, for `make memcheck`)

```bash
# Fedora
sudo dnf install gcc make pkgconf-pkg-config libsodium-devel sqlite-devel valgrind
# Debian / Ubuntu
sudo apt install build-essential pkg-config libsodium-dev libsqlite3-dev valgrind
```

## Build

```bash
make            # builds bin/server and bin/client
make test       # unit tests
make memcheck   # unit tests under valgrind
make clean
```

Warnings are errors (`-Wall -Wextra -Werror`).

## Run the server

```bash
make run-server
# or
./bin/server [-p port] [-w ws_port] [-d web_root] [-m max_clients] [-k key_file] [-A n] [-F n] [-N days]
./bin/server -R name      # delete an account and exit
```

| Option | Default | Meaning |
|---|---|---|
| `-p` | `8080` | raw TCP port for the terminal client and desktop app |
| `-w` | `8081` | HTTP / WebSocket port, `0` disables it |
| `-d` | none | directory to serve over HTTP (e.g. `../Web/dist`) |
| `-m` | `64` | maximum number of members, 1–256 |
| `-k` | `server_identity.key` | identity key file, created on first start |
| `-t` | `75` | idle timeout in seconds: silent connections are pinged, then dropped |
| `-s` | `chat.db` | message history database (SQLite), created on first start; `:memory:` keeps it only while the server runs |
| `-H` | `0` | delete room messages older than this many days; `0` keeps them forever |
| `-r` | `5` | frames per second one client may send (bursts of 4×); `0` turns flood protection off |
| `-A` | `5` | new accounts per address per hour; `0` means no limit |
| `-F` | `5` | failed sign-ins per account before each retry must wait (4× that per address); `0` means no wait |
| `-N` | `0` | delete accounts that have not signed in for this many days; `0` keeps them forever |
| `-R` | — | delete the named account from the database and exit, freeing the name |

`make run-server` passes `-d ../Web/dist` automatically if the web client
has been built (`npm run build` in `Web`).

On start the server prints its **fingerprint**:

```
[16:23:44] server fingerprint: DDE0:1D04:25DE:0DB4:1C36:E1AA:DE1F:3B63:...
```

The terminal client prints the same fingerprint on its first connection,
and the web and desktop apps show it under Settings → Connection; compare
them to be sure you are talking to the right server. Keep
`server_identity.key` private (it is created with mode `0600` and is
ignored by git). Deleting it gives the server a new identity, and every
client will then warn that the key changed.

Room messages and accounts are kept in `chat.db` (and its `-wal` / `-shm`
companions) in the directory the server runs in: people who join later see
the last 50 messages and can scroll back further. Private messages are
never stored, and accounts hold no passwords (see
[Accounts](../docs/PROTOCOL.md#accounts)). Deleting the file empties the
history and frees every name.

Stop the server with Ctrl+C; it closes all connections and exits cleanly.

## Benchmark

```bash
tools/bench.sh                     # standard scenarios, fresh server each
./bin/bench -c 200 -r 5 -d 10 -P <server_pid> 127.0.0.1 8080
```

`bin/bench` creates one account per connection, so run its server with
`-A 0` (and `-s :memory:` to keep the accounts out of `chat.db`);
`tools/bench.sh` does both. It opens many encrypted connections and reports throughput,
round-trip latency percentiles and the server's CPU and memory. Results and
analysis are in [docs/PERFORMANCE.md](../docs/PERFORMANCE.md).

## Run the terminal client

```bash
make run-client
# or
./bin/client [host] [port]      # defaults: 127.0.0.1 8080
```

Type your name. If the account exists, type its password; otherwise the
client offers to create it and asks for a new password twice (at least 8
characters; nothing is echoed). Then chat. Commands:

| Command | |
|---|---|
| `/users` | list online users |
| `/msg <name> <text>` | end-to-end encrypted private message |
| `/safety <name>` | safety number to compare with that person |
| `/history` | show 20 earlier messages (repeat for more) |
| `/quit` | leave the chat |
| `/help` | show the commands |

Files in `~/.config/tcp-chat/` (each can be overridden for tests):

| File | Variable | |
|---|---|---|
| `known_servers` | `TCPCHAT_KNOWN_SERVERS` | pinned server keys |
| `user.key` | `TCPCHAT_USER_KEY` | the private-message key a new account starts with; after that the account's key (unlocked by the password) is used |
| `known_peers` | `TCPCHAT_KNOWN_PEERS` | other users' DM keys, per server and name |

## Layout

```
include/   headers, one per module
src/       server.c, client.c and the shared modules
tests/     unit tests (one binary per test_*.c) and a tiny test framework
```

See [docs/ARCHITECTURE.md](../docs/ARCHITECTURE.md) for how the modules fit
together.
