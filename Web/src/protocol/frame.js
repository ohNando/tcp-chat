// Binary frame and message codec. Mirrors Backend/src/frame.c and
// message.c byte for byte: any change here must be made there too.
//
// Frame header (12 bytes, big-endian):
//   ver u8 | type u8 | flags u8 | reserved u8 | seq u32 | payload len u32
// Strings are u16 length + UTF-8 bytes.

// 2: CHAT carries a message id and a reply; HISTORY_REQ / HISTORY_END,
// REACT / REACTIONS added. 3: accounts (SALT_REQ, SALT, REGISTER, LOGIN
// instead of NAME, ACCOUNT_KEY); KEY is gone, the DM key comes with the
// account.
export const FRAME_VERSION = 3
export const FRAME_HEADER_SIZE = 12
export const FRAME_MAX_PAYLOAD = 64 * 1024

export const NAME_MAX_LEN = 24
export const TEXT_MAX_LEN = 2000
export const USERS_MAX = 256

export const DM_KEY_BYTES = 32
export const DM_NONCE_BYTES = 24
// Accounts (Backend SALT_LEN, AUTH_PK_LEN, SIG_LEN, BACKUP_LEN).
export const SALT_LEN = 16
export const AUTH_PK_LEN = 32
export const SIG_LEN = 64
export const BACKUP_LEN = 72
// Poly1305 tag (16) + plaintext (u64 sent_at + str text)
export const DM_BOX_MAX = 16 + 8 + 2 + TEXT_MAX_LEN

export const FT = Object.freeze({
  // client -> server
  LOGIN: 0x01, // was NAME in version 2
  MSG: 0x02,
  USERS_REQ: 0x03,
  QUIT: 0x04,
  PING: 0x05,
  PONG: 0x06,
  TYPING: 0x07,
  // 0x08 was KEY in version 2
  DM: 0x09,
  HISTORY_REQ: 0x0a,
  REACT: 0x0b,
  SALT_REQ: 0x0c,
  REGISTER: 0x0d,
  // server -> client
  WELCOME: 0x81,
  CHAT: 0x82,
  JOIN: 0x83,
  LEAVE: 0x84,
  USERS: 0x85,
  ERR: 0x86,
  USER_TYPING: 0x87,
  PEER_KEY: 0x88,
  DM_RECV: 0x89,
  HISTORY_END: 0x8a,
  REACTIONS: 0x8b,
  SALT: 0x8c,
  ACCOUNT_KEY: 0x8d,
})

// Frame flags (header byte 2). Unknown flags are ignored.
export const FLAG = Object.freeze({
  HISTORY: 0x01, // CHAT replayed from history, not live
  PAGE: 0x02, // CHAT answering a HISTORY_REQ (an older page)
})

// Replies carry a preview of the quoted message (Backend REPLY_PREVIEW_MAX).
export const REPLY_PREVIEW_MAX = 120
// Reactions (Backend EMOJI_MAX_LEN, REACTION_KINDS_MAX, REACTION_NAMES_MAX).
export const EMOJI_MAX_LEN = 32
export const REACTION_KINDS_MAX = 20
export const REACTION_NAMES_MAX = 32

// At most this many messages per history page (Backend STORE_PAGE_MAX).
export const HISTORY_PAGE_MAX = 100

export const ERR = Object.freeze({
  PROTOCOL: 1,
  NAME_INVALID: 2,
  NAME_TAKEN: 3,
  NOT_REGISTERED: 4,
  ALREADY_REGISTERED: 5,
  ROOM_FULL: 6,
  TEXT_INVALID: 7,
  NO_SUCH_USER: 8,
  NO_KEY: 9,
  RATE_LIMITED: 10,
  NO_SUCH_MESSAGE: 11,
  REACTION_INVALID: 12,
  NO_SUCH_ACCOUNT: 13, // LOGIN for a name nobody registered
  WRONG_PASSWORD: 14, // the login signature does not check out
  SLOW_DOWN: 15, // too many failed logins: wait and retry
  SIGNED_IN_ELSEWHERE: 16, // a newer login of the same account took over
  ACCOUNT_LIMIT: 17, // too many new accounts from this address
})

const KNOWN_TYPES = new Set(Object.values(FT))

export class ProtocolError extends Error {}

const encoder = new TextEncoder()
// fatal: invalid UTF-8 throws instead of becoming U+FFFD.
const decoder = new TextDecoder('utf-8', { fatal: true })

class Writer {
  constructor() {
    this.buf = new Uint8Array(256)
    this.view = new DataView(this.buf.buffer)
    this.pos = 0
  }

  reserve(n) {
    if (this.pos + n <= this.buf.length) return
    let cap = this.buf.length * 2
    while (cap < this.pos + n) cap *= 2
    const next = new Uint8Array(cap)
    next.set(this.buf)
    this.buf = next
    this.view = new DataView(next.buffer)
  }

  u8(v) { this.reserve(1); this.view.setUint8(this.pos, v); this.pos += 1 }
  u16(v) { this.reserve(2); this.view.setUint16(this.pos, v); this.pos += 2 }
  u32(v) { this.reserve(4); this.view.setUint32(this.pos, v); this.pos += 4 }
  u64(v) { this.reserve(8); this.view.setBigUint64(this.pos, BigInt(v)); this.pos += 8 }

  str(s, maxBytes) {
    const bytes = encoder.encode(s)
    if (bytes.length > maxBytes) throw new ProtocolError(`string longer than ${maxBytes} bytes`)
    this.u16(bytes.length)
    this.reserve(bytes.length)
    this.buf.set(bytes, this.pos)
    this.pos += bytes.length
  }

  raw(bytes) {
    this.reserve(bytes.length)
    this.buf.set(bytes, this.pos)
    this.pos += bytes.length
  }

  bytes() { return this.buf.slice(0, this.pos) }
}

class Reader {
  constructor(bytes) {
    this.bytes = bytes
    this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
    this.pos = 0
  }

  need(n) {
    if (this.pos + n > this.bytes.length) throw new ProtocolError('truncated payload')
  }

  u8() { this.need(1); return this.view.getUint8(this.pos++) }
  u16() { this.need(2); const v = this.view.getUint16(this.pos); this.pos += 2; return v }
  u32() { this.need(4); const v = this.view.getUint32(this.pos); this.pos += 4; return v }
  u64() { this.need(8); const v = this.view.getBigUint64(this.pos); this.pos += 8; return v }

  str(maxBytes) {
    const n = this.u16()
    if (n > maxBytes) throw new ProtocolError(`string longer than ${maxBytes} bytes`)
    this.need(n)
    const s = this.bytes.subarray(this.pos, this.pos + n)
    this.pos += n
    try {
      return decoder.decode(s)
    } catch {
      throw new ProtocolError('invalid UTF-8')
    }
  }

  raw(n) {
    this.need(n)
    const out = this.bytes.slice(this.pos, this.pos + n)
    this.pos += n
    return out
  }

  get remaining() { return this.bytes.length - this.pos }
}

function fixed(bytes, n, what) {
  if (!(bytes instanceof Uint8Array) || bytes.length !== n)
    throw new ProtocolError(`${what} must be ${n} bytes`)
  return bytes
}

// nonce[24] | u16 len | box[len]
function writeBox(w, m) {
  fixed(m.nonce, DM_NONCE_BYTES, 'nonce')
  if (!(m.box instanceof Uint8Array) || m.box.length > DM_BOX_MAX)
    throw new ProtocolError('box too large')
  w.raw(m.nonce)
  w.u16(m.box.length)
  w.raw(m.box)
}

function readBox(r, m) {
  m.nonce = r.raw(DM_NONCE_BYTES)
  const len = r.u16()
  if (len > DM_BOX_MAX) throw new ProtocolError('box too large')
  m.box = r.raw(len)
}

function writePayload(w, m) {
  switch (m.type) {
    case FT.SALT_REQ:
    case FT.JOIN:
    case FT.LEAVE:
      w.str(m.name, NAME_MAX_LEN)
      break
    case FT.SALT:
      w.str(m.name, NAME_MAX_LEN)
      w.u8(m.found ? 1 : 0)
      w.raw(fixed(m.salt, SALT_LEN, 'salt'))
      break
    case FT.REGISTER:
      w.str(m.name, NAME_MAX_LEN)
      w.raw(fixed(m.salt, SALT_LEN, 'salt'))
      w.raw(fixed(m.authPk, AUTH_PK_LEN, 'authPk'))
      w.raw(fixed(m.key, DM_KEY_BYTES, 'key'))
      w.raw(fixed(m.backup, BACKUP_LEN, 'backup'))
      w.raw(fixed(m.sig, SIG_LEN, 'sig'))
      break
    case FT.LOGIN:
      w.str(m.name, NAME_MAX_LEN)
      w.raw(fixed(m.sig, SIG_LEN, 'sig'))
      break
    case FT.ACCOUNT_KEY:
      w.raw(fixed(m.backup, BACKUP_LEN, 'backup'))
      break
    case FT.WELCOME:
      w.str(m.name, NAME_MAX_LEN)
      w.str(m.text, TEXT_MAX_LEN)
      break
    case FT.MSG:
      w.str(m.text, TEXT_MAX_LEN)
      w.u64(m.replyTo ?? 0)
      break
    case FT.CHAT:
      w.u64(m.id ?? 0)
      w.u64(m.timestamp)
      w.str(m.name, NAME_MAX_LEN)
      w.str(m.text, TEXT_MAX_LEN)
      w.u64(m.replyTo ?? 0)
      w.str(m.replyName ?? '', NAME_MAX_LEN)
      w.str(m.replyText ?? '', REPLY_PREVIEW_MAX)
      break
    case FT.REACT:
      w.u64(m.id)
      w.str(m.emoji, EMOJI_MAX_LEN)
      w.u8(m.on ? 1 : 0)
      break
    case FT.REACTIONS:
      if (m.reactions.length > REACTION_KINDS_MAX) throw new ProtocolError('too many reactions')
      w.u64(m.id)
      w.u8(m.reactions.length)
      for (const r of m.reactions) {
        if (r.names.length > REACTION_NAMES_MAX) throw new ProtocolError('too many names')
        w.str(r.emoji, EMOJI_MAX_LEN)
        w.u16(r.count)
        w.u8(r.names.length)
        for (const n of r.names) w.str(n, NAME_MAX_LEN)
      }
      break
    case FT.USERS:
      if (m.users.length > USERS_MAX) throw new ProtocolError('too many users')
      w.u16(m.users.length)
      for (const u of m.users) w.str(u, NAME_MAX_LEN)
      break
    case FT.ERR:
      w.u16(m.code)
      w.str(m.text, TEXT_MAX_LEN)
      break
    case FT.TYPING:
      w.u8(m.active ? 1 : 0)
      break
    case FT.USER_TYPING:
      w.str(m.name, NAME_MAX_LEN)
      w.u8(m.active ? 1 : 0)
      break
    case FT.PEER_KEY:
      w.str(m.name, NAME_MAX_LEN)
      w.raw(fixed(m.key, DM_KEY_BYTES, 'key'))
      break
    case FT.DM:
      w.str(m.to, NAME_MAX_LEN)
      writeBox(w, m)
      break
    case FT.DM_RECV:
      w.u64(m.timestamp)
      w.str(m.name, NAME_MAX_LEN)
      w.str(m.to, NAME_MAX_LEN)
      writeBox(w, m)
      break
    case FT.HISTORY_REQ:
      w.u64(m.beforeId ?? 0)
      w.u16(m.limit)
      break
    case FT.HISTORY_END:
      w.u8(m.more ? 1 : 0)
      break
    case FT.USERS_REQ:
    case FT.QUIT:
    case FT.PING:
    case FT.PONG:
      break
    default:
      throw new ProtocolError(`unknown frame type ${m.type}`)
  }
}

function readPayload(r, type) {
  const m = { type }
  switch (type) {
    case FT.SALT_REQ:
    case FT.JOIN:
    case FT.LEAVE:
      m.name = r.str(NAME_MAX_LEN)
      break
    case FT.SALT:
      m.name = r.str(NAME_MAX_LEN)
      m.found = r.u8() !== 0
      m.salt = r.raw(SALT_LEN)
      break
    case FT.REGISTER:
      m.name = r.str(NAME_MAX_LEN)
      m.salt = r.raw(SALT_LEN)
      m.authPk = r.raw(AUTH_PK_LEN)
      m.key = r.raw(DM_KEY_BYTES)
      m.backup = r.raw(BACKUP_LEN)
      m.sig = r.raw(SIG_LEN)
      break
    case FT.LOGIN:
      m.name = r.str(NAME_MAX_LEN)
      m.sig = r.raw(SIG_LEN)
      break
    case FT.ACCOUNT_KEY:
      m.backup = r.raw(BACKUP_LEN)
      break
    case FT.WELCOME:
      m.name = r.str(NAME_MAX_LEN)
      m.text = r.str(TEXT_MAX_LEN)
      break
    case FT.MSG:
      m.text = r.str(TEXT_MAX_LEN)
      m.replyTo = Number(r.u64())
      break
    case FT.CHAT:
      m.id = Number(r.u64()) // 0 = the server could not store it
      m.timestamp = Number(r.u64())
      m.name = r.str(NAME_MAX_LEN)
      m.text = r.str(TEXT_MAX_LEN)
      m.replyTo = Number(r.u64()) // 0 = not a reply
      m.replyName = r.str(NAME_MAX_LEN)
      m.replyText = r.str(REPLY_PREVIEW_MAX)
      break
    case FT.REACT:
      m.id = Number(r.u64())
      m.emoji = r.str(EMOJI_MAX_LEN)
      m.on = r.u8() !== 0
      break
    case FT.REACTIONS: {
      m.id = Number(r.u64())
      const n = r.u8()
      if (n > REACTION_KINDS_MAX) throw new ProtocolError('too many reactions')
      m.reactions = []
      for (let i = 0; i < n; i++) {
        const emoji = r.str(EMOJI_MAX_LEN)
        const count = r.u16()
        const k = r.u8()
        if (k > REACTION_NAMES_MAX) throw new ProtocolError('too many names')
        const names = []
        for (let j = 0; j < k; j++) names.push(r.str(NAME_MAX_LEN))
        m.reactions.push({ emoji, count, names })
      }
      break
    }
    case FT.USERS: {
      const count = r.u16()
      if (count > USERS_MAX) throw new ProtocolError('too many users')
      m.users = []
      for (let i = 0; i < count; i++) m.users.push(r.str(NAME_MAX_LEN))
      break
    }
    case FT.ERR:
      m.code = r.u16()
      m.text = r.str(TEXT_MAX_LEN)
      break
    case FT.TYPING:
      m.active = r.u8() !== 0
      break
    case FT.USER_TYPING:
      m.name = r.str(NAME_MAX_LEN)
      m.active = r.u8() !== 0
      break
    case FT.PEER_KEY:
      m.name = r.str(NAME_MAX_LEN)
      m.key = r.raw(DM_KEY_BYTES)
      break
    case FT.DM:
      m.to = r.str(NAME_MAX_LEN)
      readBox(r, m)
      break
    case FT.DM_RECV:
      m.timestamp = Number(r.u64())
      m.name = r.str(NAME_MAX_LEN)
      m.to = r.str(NAME_MAX_LEN)
      readBox(r, m)
      break
    case FT.HISTORY_REQ:
      m.beforeId = Number(r.u64())
      m.limit = r.u16()
      break
    case FT.HISTORY_END:
      m.more = r.u8() !== 0
      break
    default:
      break
  }
  return m
}

/** Encodes a message object ({ type, ...fields }) into a complete frame. */
export function encodeMessage(m, seq = 0) {
  const body = new Writer()
  writePayload(body, m)
  const payload = body.bytes()
  if (payload.length > FRAME_MAX_PAYLOAD) throw new ProtocolError('payload too large')

  const out = new Uint8Array(FRAME_HEADER_SIZE + payload.length)
  const view = new DataView(out.buffer)
  view.setUint8(0, FRAME_VERSION)
  view.setUint8(1, m.type)
  view.setUint8(2, m.flags ?? 0)
  view.setUint8(3, 0) // reserved
  view.setUint32(4, seq >>> 0)
  view.setUint32(8, payload.length)
  out.set(payload, FRAME_HEADER_SIZE)
  return out
}

/** Decodes a complete frame. Strict, like the C decoder. */
export function decodeMessage(frame) {
  if (frame.length < FRAME_HEADER_SIZE) throw new ProtocolError('frame too short')
  const view = new DataView(frame.buffer, frame.byteOffset, frame.byteLength)
  const version = view.getUint8(0)
  const type = view.getUint8(1)
  const flags = view.getUint8(2)
  const reserved = view.getUint8(3)
  const seq = view.getUint32(4)
  const len = view.getUint32(8)

  if (version !== FRAME_VERSION) throw new ProtocolError('unsupported frame version')
  if (reserved !== 0) throw new ProtocolError('reserved byte set')
  if (!KNOWN_TYPES.has(type)) throw new ProtocolError(`unknown frame type ${type}`)
  if (len > FRAME_MAX_PAYLOAD) throw new ProtocolError('payload too large')
  if (frame.length - FRAME_HEADER_SIZE !== len) throw new ProtocolError('length mismatch')

  const r = new Reader(frame.subarray(FRAME_HEADER_SIZE))
  const m = readPayload(r, type)
  if (r.remaining !== 0) throw new ProtocolError('trailing bytes')
  m.seq = seq
  m.flags = flags
  return m
}
