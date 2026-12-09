# Security policy

## Reporting a vulnerability

Please do **not** open a public issue for security problems. Use GitHub's
private vulnerability reporting instead:
**Security → Report a vulnerability** on the repository page.

Include what you found, how to reproduce it, and what an attacker could do
with it. You should get an answer within a week.

This is a hobby and learning project: there is no bug bounty, but every
valid report is credited (unless you prefer otherwise).

## Supported versions

Only the latest commit on `main` is supported.

## Threat model

### In scope

| Threat | Mitigation |
|---|---|
| Eavesdropping on the network | Every record is encrypted with XChaCha20-Poly1305 (`crypto_secretstream`). |
| Modifying, replaying, dropping or reordering records | Poly1305 tags and the stream's internal counter; any such record fails to decrypt and the connection is closed. |
| Impersonating the server (man in the middle) | The server signs each handshake with its Ed25519 identity key; clients pin that key on first use and refuse a different one later. |
| Compromise of the server's long-term key exposing past traffic | Session keys come from ephemeral X25519 keys that are wiped after the handshake (forward secrecy). |
| Malformed input crashing the server | Strict, bounds-checked decoders; limits on record, frame, name and text sizes; tested under valgrind. |
| Slow or idle clients exhausting the server | Per-connection output cap (1 MiB), a 10 s handshake timeout and a member limit. |
| Terminal escape injection | Names and messages with control characters are rejected by the server and sanitized again by the terminal client. |
| HTML / script injection in the web client | React renders all user text as text, never as HTML. |
| The server operator reading private messages | Private messages are end-to-end encrypted with `crypto_box` between the two users' keys; the server only relays ciphertext and never logs DMs. |
| The server substituting a user's DM key | Clients show a safety number per conversation that both people can compare, and warn when a known user's key changes. |
| Someone else using your name | Names belong to password accounts. Sign-ins are signed with a key derived from the password (Argon2id) over the connection's handshake, so the password never reaches the server and a recorded sign-in cannot be replayed. |
| Guessing passwords through the server | Failed sign-ins per account and per address make each retry wait longer (1 s doubling up to 5 min); new accounts are limited per address per hour. |

### Out of scope / known limitations

- **Room messages are not end-to-end encrypted.** The server sees every
  room message in plaintext; only private messages are end-to-end encrypted.
- **Room history is stored unencrypted on the server** (`chat.db`, SQLite),
  so anyone with access to the server's disk can read past room messages.
  Use `-H days` to delete old messages, or `-s :memory:` to keep none on
  disk. Private messages are never stored.
- **Private messages have no forward secrecy.** They use long-term keys:
  whoever steals a user's key file can decrypt that user's past DMs if they
  also recorded the traffic.
- **The server distributes DM keys.** Until two people compare their safety
  number, a malicious server could give them its own keys and read their
  DMs. Key changes for a known name are flagged.
- **DM metadata is visible to the server:** who writes to whom and when.
- **A recorded DM can be replayed by the server.** The sender's timestamp
  inside the box shows when it was really written.
- **"Keep me signed in" stores keys, not the password.** The desktop app
  keeps the sign-in key and the DM key in `~/.config/tcp-chat/logins`
  (mode 0600), the browser in `localStorage`, where extensions or other
  scripts on the same origin could read them. Whoever has them can sign in
  as you and read your DMs until you change devices or sign out, which
  deletes them. With the option off, nothing is stored.
- **Account passwords can be guessed offline by the server.** It stores
  each account's salt, public key and sealed DM key; an operator (or a
  thief of `chat.db`) can try passwords against them. Argon2id with
  128 MiB per guess makes that slow, not impossible: use a long password.
- **A forgotten password cannot be recovered.** There is no reset: the
  account and its DM key are lost, and the name stays taken until the
  operator deletes the account (`-R`).
- **Trust on first use.** The very first connection to a server is not
  protected against a man in the middle unless you compare the fingerprint
  (Settings → Connection in the web and desktop apps, printed by the
  terminal client) with the one the server prints at start-up.
- **Plain HTTP for the web client.** The JavaScript itself is not protected
  in transit; serve it over HTTPS beyond `localhost`.
- **No `Origin` check** on WebSocket upgrades. There are no cookies or
  sessions, so this is low risk today.
- **Rate limiting is per connection.** Each connection may send 5 frames
  per second (`-r`); a flooding connection is warned, then closed. Someone
  opening many connections is limited only by the member limit (`-m`).

## Cryptography

All primitives come from [libsodium](https://libsodium.org) (and its
WebAssembly build in the browser); nothing is hand-rolled except the
protocol around them. The only hand-written hash, SHA-1, is used solely for
the WebSocket `Sec-WebSocket-Accept` header as RFC 6455 requires, never for
security. See [docs/PROTOCOL.md](docs/PROTOCOL.md) for the exact handshake.
