import { test } from 'node:test'
import assert from 'node:assert/strict'

import { FT, ERR, FLAG, FRAME_HEADER_SIZE, encodeMessage, decodeMessage, ProtocolError } from './frame.js'

const roundTrip = (m) => decodeMessage(encodeMessage(m, 7))

test('header has the same wire layout as the C server', () => {
  const f = encodeMessage({ type: FT.JOIN, name: 'ali' }, 0x01020304)
  assert.deepEqual([...f.subarray(0, FRAME_HEADER_SIZE)],
    [3, FT.JOIN, 0, 0, 1, 2, 3, 4, 0, 0, 0, 5])
  assert.deepEqual([...f.subarray(FRAME_HEADER_SIZE)], [0, 3, 0x61, 0x6c, 0x69])
})

test('every message type round-trips', () => {
  assert.equal(roundTrip({ type: FT.SALT_REQ, name: 'Şükrü' }).name, 'Şükrü')
  assert.equal(roundTrip({ type: FT.MSG, text: 'merhaba dünya 😀' }).text, 'merhaba dünya 😀')
  const welcome = roundTrip({ type: FT.WELCOME, name: 'Ali', text: 'hi' })
  assert.deepEqual([welcome.name, welcome.text], ['Ali', 'hi'])

  const chat = roundTrip({ type: FT.CHAT, id: 99, timestamp: 1763900000123, name: 'ali', text: 'selam' })
  assert.deepEqual([chat.id, chat.timestamp, chat.name, chat.text, chat.seq], [99, 1763900000123, 'ali', 'selam', 7])

  assert.deepEqual(roundTrip({ type: FT.USERS, users: ['a', 'bb'] }).users, ['a', 'bb'])
  const err = roundTrip({ type: FT.ERR, code: ERR.NAME_TAKEN, text: 'taken' })
  assert.deepEqual([err.code, err.text], [ERR.NAME_TAKEN, 'taken'])

  for (const type of [FT.USERS_REQ, FT.QUIT, FT.PING, FT.PONG])
    assert.equal(encodeMessage({ type }).length, FRAME_HEADER_SIZE)
})

test('decoder rejects malformed frames', () => {
  const good = encodeMessage({ type: FT.SALT_REQ, name: 'ali' })

  assert.throws(() => decodeMessage(good.subarray(0, good.length - 1)), ProtocolError)

  const withTrailing = new Uint8Array(good.length + 1)
  withTrailing.set(good)
  withTrailing[11] += 1
  assert.throws(() => decodeMessage(withTrailing), ProtocolError)

  const badVersion = good.slice(); badVersion[0] = 9
  assert.throws(() => decodeMessage(badVersion), ProtocolError)

  const badType = good.slice(); badType[1] = 0x7f
  assert.throws(() => decodeMessage(badType), ProtocolError)

  const badUtf8 = encodeMessage({ type: FT.SALT_REQ, name: 'ab' })
  badUtf8[FRAME_HEADER_SIZE + 2] = 0xff
  assert.throws(() => decodeMessage(badUtf8), ProtocolError)
})

test('length limits match the server', () => {
  assert.throws(() => encodeMessage({ type: FT.SALT_REQ, name: 'x'.repeat(25) }), ProtocolError)
  assert.doesNotThrow(() => encodeMessage({ type: FT.SALT_REQ, name: 'x'.repeat(24) }))
  assert.throws(() => encodeMessage({ type: FT.MSG, text: 'x'.repeat(2001) }), ProtocolError)
})

test('flags round-trip and default to zero', () => {
  const h = roundTrip({ type: FT.CHAT, flags: FLAG.HISTORY, timestamp: 1, name: 'ali', text: 'eski' })
  assert.equal(h.flags, FLAG.HISTORY)
  assert.equal(roundTrip({ type: FT.CHAT, timestamp: 1, name: 'ali', text: 'yeni' }).flags, 0)
})

test('typing messages round-trip', () => {
  assert.equal(roundTrip({ type: FT.TYPING, active: true }).active, true)
  const t = roundTrip({ type: FT.USER_TYPING, name: 'ayşe', active: false })
  assert.deepEqual([t.name, t.active], ['ayşe', false])
})

test('peer key and dm messages round-trip', () => {
  const key = new Uint8Array(32).map((_, i) => i)
  const pk = roundTrip({ type: FT.PEER_KEY, name: 'veli', key })
  assert.equal(pk.name, 'veli')
  assert.deepEqual([...pk.key], [...key])

  const nonce = new Uint8Array(24).fill(7)
  const box = new Uint8Array(40).fill(9)
  const dm = roundTrip({ type: FT.DM_RECV, timestamp: 42, name: 'ali', to: 'veli', nonce, box })
  assert.deepEqual([dm.timestamp, dm.name, dm.to], [42, 'ali', 'veli'])
  assert.deepEqual([...dm.nonce], [...nonce])
  assert.deepEqual([...dm.box], [...box])

  assert.throws(() => encodeMessage({ type: FT.PEER_KEY, name: 'veli', key: new Uint8Array(31) }), ProtocolError)
})

test('history request and end round-trip, with the same bytes as the C codec', () => {
  const req = encodeMessage({ type: FT.HISTORY_REQ, beforeId: 0x0102, limit: 50 })
  // header: version 3, type 0x0a, flags 0, rsv 0, seq 0, len 10
  assert.deepEqual([...req.subarray(0, 12)], [3, 0x0a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10])
  assert.deepEqual([...req.subarray(12)], [0, 0, 0, 0, 0, 0, 1, 2, 0, 50])
  const back = decodeMessage(req)
  assert.deepEqual([back.beforeId, back.limit], [0x0102, 50])

  const end = decodeMessage(encodeMessage({ type: FT.HISTORY_END, flags: FLAG.HISTORY | FLAG.PAGE, more: true }))
  assert.equal(end.more, true)
  assert.equal(end.flags, FLAG.HISTORY | FLAG.PAGE)
})

test('frames from the old protocol versions are refused', () => {
  for (const old of [1, 2]) {
    const frame = encodeMessage({ type: FT.PING })
    frame[0] = old
    assert.throws(() => decodeMessage(frame), ProtocolError)
  }
})

test('the version 2 NAME and KEY frames are gone', () => {
  const frame = encodeMessage({ type: FT.PING })
  frame[1] = 0x08 // KEY
  assert.throws(() => decodeMessage(frame), ProtocolError)
  assert.equal(FT.NAME, undefined)
  assert.equal(FT.KEY, undefined)
  assert.equal(FT.LOGIN, 0x01)
})

// Frames made by the C encoder (Backend/src/message.c) from patterned bytes:
// pat(base) = base, base+1, base+2 ...
const pat = (n, base) => Uint8Array.from({ length: n }, (_, i) => base + i)
const hex = (b) => Buffer.from(b).toString('hex')

test('account frames are byte for byte the ones the C codec writes', () => {
  const login = { type: FT.LOGIN, name: 'Şükrü', sig: pat(64, 0x40) }
  assert.equal(hex(encodeMessage(login, 1)),
    '03010000000000010000004a0008c59ec3bc6b72c3bc' + hex(pat(64, 0x40)))

  assert.equal(hex(encodeMessage({ type: FT.SALT_REQ, name: 'ali' }, 2)), '030c000000000002000000050003616c69')

  assert.equal(hex(encodeMessage({ type: FT.SALT, name: 'ali', found: true, salt: pat(16, 0x10) }, 3)),
    '038c000000000003000000160003616c6901' + hex(pat(16, 0x10)))

  const register = { type: FT.REGISTER, name: 'ali', salt: pat(16, 0x10), authPk: pat(32, 0x20),
                     key: pat(32, 0x30), backup: pat(72, 0x50), sig: pat(64, 0x80) }
  assert.equal(hex(encodeMessage(register, 4)),
    '030d000000000004000000dd0003616c69' + hex(pat(16, 0x10)) + hex(pat(32, 0x20)) + hex(pat(32, 0x30)) +
    hex(pat(72, 0x50)) + hex(pat(64, 0x80)))

  assert.equal(hex(encodeMessage({ type: FT.ACCOUNT_KEY, backup: pat(72, 0x50) }, 5)),
    '038d00000000000500000048' + hex(pat(72, 0x50)))

  assert.equal(hex(encodeMessage({ type: FT.ERR, code: ERR.SIGNED_IN_ELSEWHERE, text: 'You signed in somewhere else.' }, 6)),
    '0386000000000006000000210010001d' + hex(new TextEncoder().encode('You signed in somewhere else.')))
})

test('account messages round-trip', () => {
  const login = roundTrip({ type: FT.LOGIN, name: 'Şükrü', sig: pat(64, 1) })
  assert.deepEqual([login.name, [...login.sig]], ['Şükrü', [...pat(64, 1)]])

  const salt = roundTrip({ type: FT.SALT, name: 'ali', found: false, salt: new Uint8Array(16) })
  assert.deepEqual([salt.name, salt.found, [...salt.salt]], ['ali', false, new Array(16).fill(0)])
  assert.equal(roundTrip({ type: FT.SALT, name: 'ali', found: true, salt: pat(16, 3) }).found, true)

  const reg = roundTrip({ type: FT.REGISTER, name: 'ali', salt: pat(16, 1), authPk: pat(32, 2), key: pat(32, 3),
                          backup: pat(72, 4), sig: pat(64, 5) })
  assert.equal(reg.name, 'ali')
  for (const [field, n, base] of [['salt', 16, 1], ['authPk', 32, 2], ['key', 32, 3], ['backup', 72, 4], ['sig', 64, 5]])
    assert.deepEqual([...reg[field]], [...pat(n, base)], field)

  assert.deepEqual([...roundTrip({ type: FT.ACCOUNT_KEY, backup: pat(72, 9) }).backup], [...pat(72, 9)])
  assert.equal(roundTrip({ type: FT.SALT_REQ, name: 'ali' }).name, 'ali')
})

test('account fields have fixed sizes', () => {
  assert.throws(() => encodeMessage({ type: FT.LOGIN, name: 'ali', sig: new Uint8Array(63) }), ProtocolError)
  assert.throws(() => encodeMessage({ type: FT.ACCOUNT_KEY, backup: new Uint8Array(71) }), ProtocolError)
  assert.throws(() => encodeMessage({ type: FT.SALT, name: 'ali', found: true, salt: new Uint8Array(15) }), ProtocolError)
  const ok = { type: FT.REGISTER, name: 'ali', salt: pat(16, 1), authPk: pat(32, 2), key: pat(32, 3),
               backup: pat(72, 4), sig: pat(64, 5) }
  assert.throws(() => encodeMessage({ ...ok, authPk: new Uint8Array(31) }), ProtocolError)
  assert.throws(() => encodeMessage({ ...ok, key: new Uint8Array(33) }), ProtocolError)
  // a truncated frame is refused, like trailing bytes
  const frame = encodeMessage(ok)
  assert.throws(() => decodeMessage(frame.subarray(0, frame.length - 1)), ProtocolError)
})

test('the account error codes match the server', () => {
  assert.deepEqual([ERR.NO_SUCH_ACCOUNT, ERR.WRONG_PASSWORD, ERR.SLOW_DOWN, ERR.SIGNED_IN_ELSEWHERE, ERR.ACCOUNT_LIMIT],
                   [13, 14, 15, 16, 17])
})

test('replies and reactions round-trip', () => {
  assert.equal(roundTrip({ type: FT.MSG, text: 'aynen', replyTo: 42 }).replyTo, 42)
  assert.equal(roundTrip({ type: FT.MSG, text: 'yeni' }).replyTo, 0)
  const chat = roundTrip({ type: FT.CHAT, id: 43, timestamp: 1, name: 'veli', text: 'aynen',
                           replyTo: 42, replyName: 'ali', replyText: 'yarın?' })
  assert.deepEqual([chat.replyTo, chat.replyName, chat.replyText], [42, 'ali', 'yarın?'])

  const react = roundTrip({ type: FT.REACT, id: 7, emoji: '👍', on: true })
  assert.deepEqual([react.id, react.emoji, react.on], [7, '👍', true])

  const reactions = [{ emoji: '👍', count: 2, names: ['ali', 'veli'] }, { emoji: '😂', count: 100, names: ['ayşe'] }]
  assert.deepEqual(roundTrip({ type: FT.REACTIONS, id: 7, reactions }).reactions, reactions)
})

test('reaction limits are enforced', () => {
  const many = Array.from({ length: 21 }, (_, i) => ({ emoji: `e${i}`, count: 1, names: ['a'] }))
  assert.throws(() => encodeMessage({ type: FT.REACTIONS, id: 1, reactions: many }), ProtocolError)
  const frame = encodeMessage({ type: FT.REACTIONS, id: 1, reactions: [] })
  frame[FRAME_HEADER_SIZE + 8] = 21 // patch the group count
  assert.throws(() => decodeMessage(frame), ProtocolError)
})
