# TCP Chat protocol

This document describes everything that travels between a client and the
server. The reference implementation is in `Backend/src` (`frame.c`,
`message.c`, `handshake.c`, `secure.c`); the JavaScript client mirrors it in
`Web/src/protocol`.

All integers are **big-endian** (network byte order). Strings are encoded as
`u16 length` followed by that many bytes of UTF-8, without a terminating NUL.

## Layers

```
┌───────────────────────────────────────────────┐
│ message     LOGIN, MSG, CHAT, JOIN, ...       │  typed payload
├───────────────────────────────────────────────┤
│ frame       12-byte header + payload          │  application framing
├───────────────────────────────────────────────┤
│ record      encrypted with secretstream       │  confidentiality + integrity
├───────────────────────────────────────────────┤
│ transport   TCP: u32 length prefix            │  message boundaries
│             WebSocket: one binary message     │
└───────────────────────────────────────────────┘
```

1. **Transport** delimits records.
   - Raw TCP (port 8080 by default) is a byte stream, so every record is
     prefixed with its length: `u32 length | body`.
   - WebSocket (port 8081 by default, any path) already has message
     boundaries: every record is exactly one **binary** message. Text frames
     are rejected with close code 1003.
2. **Records** carry the handshake first, then ciphertext (see below).
3. **Frames** are what is inside a decrypted record.

Maximum record body: 65 612 bytes (a full frame plus room for the
encryption overhead). Larger records close the connection.

## Handshake

Before any frame can be sent, the client and server set up a secure channel.
All four handshake messages are plain records.

```
Client                                           Server
  │  CLIENT_HELLO  "TCHT" | ver | client_eph_pk[32] │
  │ ───────────────────────────────────────────────▶│
  │                                                 │
  │  SERVER_HELLO  "TCHT" | ver | server_eph_pk[32]  │
  │                | server_id_pk[32] | sig[64]      │
  │ ◀───────────────────────────────────────────────│
  │  server stream header [24]                      │
  │ ◀───────────────────────────────────────────────│
  │                                                 │
  │  client stream header [24]                      │
  │ ───────────────────────────────────────────────▶│
  │                                                 │
  │  encrypted records in both directions           │
```

| Field | Size | Meaning |
|---|---|---|
| `"TCHT"` | 4 | magic |
| `ver` | 1 | protocol version, currently `1` |
| `*_eph_pk` | 32 | fresh X25519 public key for this connection (`crypto_kx`) |
| `server_id_pk` | 32 | the server's long-term Ed25519 identity key |
| `sig` | 64 | Ed25519 signature by the identity key over the transcript |

The **transcript** that the server signs is:

```
"TCHT-handshake-v1" | client_eph_pk | server_eph_pk | server_id_pk
```

The context string stops the signature from being valid for anything else,
and covering both ephemeral keys binds it to this one connection: an old
`SERVER_HELLO` cannot be replayed and keys cannot be swapped in transit.

Both sides also keep a **binding** for the connection,
`BLAKE2b-256("TCHT-binding-v1" | transcript)`. Account sign-ins sign it
(see [Accounts](#accounts)), so a signature is only good for the
connection it was made on.

The client then:

1. verifies the signature; a bad signature closes the connection;
2. checks the identity key against its pinned keys (trust on first use,
   see [Trust](#trust));
3. derives one key per direction with
   `crypto_kx_client_session_keys(client_eph, server_eph)`; the server uses
   `crypto_kx_server_session_keys`. Ephemeral secret keys are wiped right
   away, which gives **forward secrecy**;
4. starts `crypto_secretstream_xchacha20poly1305` in each direction and
   sends its stream header.

A connection that does not finish the handshake within 10 seconds is closed.

## Encrypted records

After the handshake every record body is the output of
`crypto_secretstream_xchacha20poly1305_push`: XChaCha20 encryption plus a
Poly1305 tag (17 bytes of overhead). The stream has an internal counter, so a
record that is modified, replayed, dropped or reordered fails to decrypt and
the connection is closed.

The client marks its last record (the `QUIT` frame) with `TAG_FINAL`; the
server closes the connection after such a record.

## Frame header

```
 0       1       2       3       4               8               12
 ┌───────┬───────┬───────┬───────┬───────────────┬───────────────┬──────────
 │  ver  │ type  │ flags │  rsv  │   seq (u32)   │   len (u32)   │ payload
 └───────┴───────┴───────┴───────┴───────────────┴───────────────┴──────────
```

| Field | Meaning |
|---|---|
| `ver` | frame format version, `3` (version 2 had names without accounts, version 1 no message ids; frames with another version are refused) |
| `type` | message type, see below |
| `flags` | bit field, see below; unknown bits are ignored |
| `rsv` | must be `0` |
| `seq` | per-sender counter, for debugging |
| `len` | payload length, at most 65 536 |

| Flag | Value | Meaning |
|---|---|---|
| `HISTORY` | `0x01` | a `CHAT` replayed from the server's history, not a live message |
| `PAGE` | `0x02` | a `CHAT` (or `HISTORY_END`) answering a `HISTORY_REQ`: an older page, to be shown above the messages already on screen |

Decoding is strict: unknown types, a wrong version, a non-zero reserved byte,
truncated payloads and trailing bytes are all rejected.

## Messages

### Client → server

| Type | Code | Payload |
|---|---|---|
| `LOGIN` | `0x01` | `str name` · `sig[64]`: signs in to an account (see [Accounts](#accounts)) |
| `MSG` | `0x02` | `str text` · `u64 reply_to` (0 = not a reply) |
| `USERS_REQ` | `0x03` | empty |
| `QUIT` | `0x04` | empty |
| `PING` | `0x05` | empty |
| `PONG` | `0x06` | empty |
| `TYPING` | `0x07` | `u8 active` (1 = typing, 0 = stopped) |
| `DM` | `0x09` | `str to` · `nonce[24]` · `u16 len` · `box[len]` |
| `HISTORY_REQ` | `0x0A` | `u64 before_id` · `u16 limit`: messages older than `before_id` (0 = the newest), at most 100 |
| `REACT` | `0x0B` | `u64 msg_id` · `str emoji` · `u8 on` (1 = add, 0 = remove) |
| `SALT_REQ` | `0x0C` | `str name`: asks for an account's salt |
| `REGISTER` | `0x0D` | `str name` · `salt[16]` · `auth_pk[32]` · `dm_pk[32]` · `backup[72]` · `sig[64]`: creates an account |

`PING` and `PONG` work in both directions: the receiver of a `PING`
answers with a `PONG`.

### Heartbeat

The server sends a `PING` to any connection that has been silent for 40 %
of its idle timeout (75 s by default, `-t` on the server), and closes a
connection that sends nothing at all for the whole timeout. This removes
dead peers (pulled cable, suspended laptop) that TCP alone would keep open
forever. Clients must answer with `PONG`; any other traffic also counts.

### Server → client

| Type | Code | Payload |
|---|---|---|
| `WELCOME` | `0x81` | `str name` (the account's spelling) · `str text` |
| `CHAT` | `0x82` | `u64 id` · `u64 timestamp_ms` · `str name` · `str text` · `u64 reply_to` · `str reply_name` · `str reply_text` |
| `JOIN` | `0x83` | `str name` |
| `LEAVE` | `0x84` | `str name` |
| `USERS` | `0x85` | `u16 count` · `count × str name` |
| `ERR` | `0x86` | `u16 code` · `str text` |
| `USER_TYPING` | `0x87` | `str name` · `u8 active` |
| `PEER_KEY` | `0x88` | `str name` · `key[32]` |
| `DM_RECV` | `0x89` | `u64 timestamp_ms` · `str from` · `str to` · `nonce[24]` · `u16 len` · `box[len]` |
| `HISTORY_END` | `0x8A` | `u8 more`: ends a batch of history; `more = 1` if even older messages exist |
| `REACTIONS` | `0x8B` | `u64 msg_id` · `u8 n` · `n × (str emoji · u16 count · u8 k · k × str name)` |
| `SALT` | `0x8C` | `str name` · `u8 found` · `salt[16]` (zeros when `found = 0`) |
| `ACCOUNT_KEY` | `0x8D` | `backup[72]`: the account's sealed DM key, sent after a successful `LOGIN` |

### History

The server keeps room messages on disk (SQLite) and gives each one a
stable, increasing `id`. Everybody sees the same id for the same message,
so clients use it to drop duplicates (for example the history replayed
after a reconnect). An id of 0 means the server could not store that
message. Private messages are never stored: the server only relays them.

- **On join**, before `WELCOME`, the server sends the last 50 messages as
  `CHAT` with `HISTORY`, oldest first, then `HISTORY_END`.
- **Older pages:** a client asks with `HISTORY_REQ(before_id = the oldest
  id it has, limit)`. The answer is the page as `CHAT` with
  `HISTORY | PAGE`, oldest first, then `HISTORY_END` with `PAGE`.
- `more = 0` in `HISTORY_END` means the client has reached the beginning
  of the chat.

### Replies and reactions

Both work on stored room messages, by id. Private messages are not stored,
so they have neither.

- **Replies:** a `MSG` with `reply_to` set answers that message. The server
  adds the quoted message's sender and a preview (its first 120 bytes, never
  cut inside a character) to the `CHAT`, so a client can show the quote
  even if it never loaded the original. Replying to a message that does not
  exist sends a normal message. If the quoted message is deleted later
  (`-H` retention), `reply_name` is empty.
- **Reactions:** `REACT` adds or removes the sender's reaction: one short
  emoji, at most 32 bytes of UTF-8 without spaces or control characters.
  After every change the server sends the message's full reaction list as
  `REACTIONS` to everybody: each emoji with its exact count and up to 32
  names, in the order the emoji were first used. A message has at most 20
  different emoji, and an empty list means no reactions are left.
- **History:** a stored message with reactions is followed by its
  `REACTIONS`, carrying the same `HISTORY` / `PAGE` flags as the `CHAT`.

The server forwards a member's `TYPING` to everybody else as
`USER_TYPING`. Clients send `active = 1` at most every 2 seconds while the
user types and `active = 0` when the input is cleared or sent; a receiver
hides the indicator if it is not refreshed within 5 seconds.

### Error codes

| Code | Name | When |
|---|---|---|
| 1 | `PROTOCOL` | malformed frame or unexpected type (connection is closed) |
| 2 | `NAME_INVALID` | name breaks the rules below |
| 3 | `NAME_TAKEN` | `REGISTER` with a name that already has an account (names are compared as described in [Accounts](#accounts)) |
| 4 | `NOT_REGISTERED` | a frame other than `SALT_REQ`, `LOGIN`, `REGISTER`, `PING`, `PONG` or `QUIT` before signing in |
| 5 | `ALREADY_REGISTERED` | a second `LOGIN` or `REGISTER` on a signed-in connection |
| 6 | `ROOM_FULL` | member limit reached (connection is closed) |
| 7 | `TEXT_INVALID` | empty, too long, or contains control characters |
| 8 | `NO_SUCH_USER` | a `DM` names someone who is not in the room |
| 9 | `NO_KEY` | a `DM` to someone whose DM key the server does not have |
| 10 | `RATE_LIMITED` | the client sends too fast (see below); the frame was dropped |
| 11 | `NO_SUCH_MESSAGE` | a `REACT` names a message the server does not have |
| 12 | `REACTION_INVALID` | not a valid reaction, or the message already has 20 different ones |
| 13 | `NO_SUCH_ACCOUNT` | `LOGIN` to a name without an account |
| 14 | `WRONG_PASSWORD` | the `LOGIN` signature does not verify (the text says "Wrong name or password."), or a `REGISTER` signature is bad |
| 15 | `SLOW_DOWN` | too many failed sign-ins for this account or address; the text says how many seconds to wait |
| 16 | `SIGNED_IN_ELSEWHERE` | the same account signed in on another connection; this one is closed |
| 17 | `ACCOUNT_LIMIT` | too many new accounts from this address in the last hour (`-A`) |

### Flood protection

Every frame a client sends, except `PING`, `PONG` and `QUIT`, costs one
token from a per-connection bucket that refills at `-r` frames per second
(5 by default) and holds four seconds' worth (20). A person typing never
reaches it. When the bucket is empty the frame is dropped and the client
gets one `RATE_LIMITED` error; further frames are dropped silently, and a
connection that had a whole bucket's worth dropped is closed.

## Session flow

```
client                         server
  ── handshake ──────────────────
  SALT_REQ "ali"      ─────▶
                      ◀─────   SALT ("ali", found = 1, salt)
  (Argon2id on the client)
  LOGIN ("ali", sig)  ─────▶
                      ◀─────   ACCOUNT_KEY (backup)
                      ◀─────   CHAT … (HISTORY, the last 50 messages)
                      ◀─────   HISTORY_END (more = 1)
                      ◀─────   WELCOME ("Ali", "Welcome, Ali! 2 user(s) online.")
                      ◀─────   USERS ["Ali", "veli"], PEER_KEY …
                               JOIN "Ali", PEER_KEY  ─────▶ other members
  MSG "selam"         ─────▶
                      ◀─────   CHAT (id, ts, "ali", "selam")  ─────▶ everyone
  HISTORY_REQ (id, 50) ─────▶
                      ◀─────   CHAT … (HISTORY | PAGE), HISTORY_END (PAGE, more)
  QUIT (TAG_FINAL)    ─────▶
                               LEAVE "Ali"  ─────▶ other members
```

The sender receives its own `CHAT` back: the server is the single source of
truth for what was said and in which order.

## Accounts

A name belongs to whoever created its account, and signing in needs the
account's password. The server never sees the password, and cannot read
private messages even though it stores the account.

**Keys from the password.** The client derives everything from the
password and the account's random 16-byte salt:

```
master     = Argon2id13(password, salt, opslimit = 3, memlimit = 128 MiB)
auth_seed  = crypto_kdf_derive_from_key(32, id = 1, "TCHTacct", master)
backup_key = crypto_kdf_derive_from_key(32, id = 2, "TCHTacct", master)
auth key pair = Ed25519 from auth_seed
```

The server stores the name, the salt, `auth_pk`, the public DM key and the
backup, never the password or anything that unlocks the backup.

**Signature.** `LOGIN` and `REGISTER` carry an Ed25519 signature by the
auth key over

```
"TCHT-login-v1" | binding | canonical(name)
```

where `binding` is the connection's binding from the
[handshake](#handshake). A recorded signature is therefore useless on any
other connection.

**Canonical names.** Names are compared after folding: ASCII,
Latin-1 and Latin Extended-A letters become lower case without accents
being dropped (`Ş` → `ş`), and `I`, `İ`, `ı` and `i` all become `i`. Other
characters (3- and 4-byte UTF-8) stay as they are. So `ALİ`, `Alı` and
`ali` are the same account. The account keeps the spelling it was created
with, which `WELCOME` returns and the room shows.

**DM key backup.** The account's X25519 private key for private messages
is sealed with `crypto_secretbox_easy(dm_sk, nonce, backup_key)` and sent
as `backup = nonce[24] | box[48]` (72 bytes). After a successful `LOGIN`
the server sends it back in `ACCOUNT_KEY`, so a new device gets the same
DM key and the same safety numbers.

**Flow.**

1. After the handshake the client sends `SALT_REQ(name)`.
2. `SALT` says whether the account exists.
   - To **sign in** (`found = 1`): derive the keys with the account's salt,
     send `LOGIN(name, sig)`. The server checks the signature against
     `auth_pk`, then sends `ACCOUNT_KEY`, the history and `WELCOME`.
   - To **create** (`found = 0`): pick a random salt, derive the keys, make
     (or reuse) a DM key pair, seal it, and send `REGISTER`. The server
     checks the signature against the `auth_pk` it was given and signs the
     connection in.
3. Clients that keep you signed in remember `auth_seed` and `dm_sk`
   (not the password) and sign in again with them, skipping Argon2id.

**One session per account.** A new sign-in closes the older connection of
the same account with `SIGNED_IN_ELSEWHERE`; that client does not
reconnect by itself.

**Brakes.** Failed sign-ins are counted per account and per address. A
few are free (`-F`, 5 by default; four times that per address), then each
retry must wait, doubling from 1 s up to 5 minutes (`SLOW_DOWN`); a
success clears the account's count. Nobody is ever locked out for good.
New accounts are limited per address per hour (`-A`, 5 by default).
Accounts that have not signed in for `-N` days are deleted (off by
default), and `-R name` deletes one by hand.

**A forgotten password cannot be recovered.** Nobody, including the
server, can open the DM backup or sign in without it. The name stays taken
until the server's operator deletes the account.

## Private messages (end-to-end encrypted)

Private messages are encrypted by the sender for the recipient; the server
only relays the ciphertext and cannot read it.

**Keys.** Every account has a long-term X25519 key pair (`crypto_box`).
The public key is stored with the account, and the private key travels only
inside the password-sealed backup (see [Accounts](#accounts)). When someone
signs in, the server sends their public key to everybody else as
`PEER_KEY`, and sends the newcomer a `PEER_KEY` for every other member.

**Box.** The plaintext is `u64 sent_at_ms | str text`. It is encrypted with
`crypto_box_easy(plaintext, nonce, recipient_pk, sender_sk)`
(X25519 + XSalsa20-Poly1305) and a random 24-byte nonce. The server sends
the resulting `DM_RECV` to the recipient **and back to the sender**: both
derive the same shared key, so the sender can open its own copy, and every
client shows what the server actually delivered.

The recipient checks the text with the same rules as chat text, because the
server cannot.

**Safety number.** The server hands out the keys, so a malicious server
could substitute its own. Clients therefore show a safety number for each
conversation: BLAKE2b-256 over `"TCHT-safety-v1"` followed by the two public
keys in ascending byte order, printed as eight groups of five digits
(each group is a big-endian u32 of the hash modulo 100000). Both people see
the same number and can compare it out of band. Clients also remember each
`host:port/name`'s key and warn if it changes.

## Content rules

| Item | Rule |
|---|---|
| name | 2–24 bytes of valid UTF-8; ASCII letters, digits, `_`, `-`, `.` or any non-ASCII character (`Şükrü` is fine); no spaces |
| text | 1–2000 bytes of valid UTF-8; no control characters except tab |
| members | at most 256 per room (`-m` on the server) |

Control characters are rejected so nobody can inject ANSI escape sequences
into other people's terminals. Clients still sanitize what they display.

## Trust

The server's identity key never changes unless its key file is replaced.
Clients remember it per `host:port` the first time they connect:

| Client | Where | First contact |
|---|---|---|
| terminal | `~/.config/tcp-chat/known_servers` | saved automatically, fingerprint printed |
| desktop app | same file | asks the user |
| browser | `localStorage` | saved automatically, fingerprint shown |

The fingerprint is BLAKE2b-256 of the public key, printed as 16 groups of 4
hex digits. It is logged by the server at start-up so it can be compared out
of band. If a later connection presents a different key, every client
refuses to continue and shows both fingerprints.
