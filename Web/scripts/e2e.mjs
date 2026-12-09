// End-to-end test against the real C server.
//
// Starts Backend/bin/server in a temporary directory, then joins
// the same room with one WebSocket client and one raw TCP client, both using
// the JavaScript protocol, account and secure channel code (accounts: a name
// and a password, protocol version 3). Run: npm run e2e
// (build the server first with `make` in Backend).
//
// The server runs with `-A 0 -s :memory:`: no limit on new accounts and no
// database file, so accounts and history are gone when it restarts.

import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { mkdtempSync, rmSync } from 'node:fs'
import net from 'node:net'
import { tmpdir } from 'node:os'
import { join, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'
import sodiumModule from 'libsodium-wrappers-sumo'

import { FT, ERR, FLAG, SALT_LEN, encodeMessage, decodeMessage } from '../src/protocol/frame.js'
import { SecureChannel, SecureError, fingerprint } from '../src/protocol/secure.js'
import { seal, open, safetyNumber } from '../src/protocol/dm.js'
import {
  deriveKeys, keysFromSeed, sign, backupSeal, backupOpen, dmKeyFromSecret, nameCanonical,
} from '../src/protocol/account.js'

const here = dirname(fileURLToPath(import.meta.url))
const SERVER = join(here, '../../Backend/bin/server')
const TCP_PORT = Number(process.env.E2E_PORT ?? 23411)
const WS_PORT = TCP_PORT + 1

await sodiumModule.ready
const sodium = sodiumModule

/* ---------------- server process ---------------- */

const workDir = mkdtempSync(join(tmpdir(), 'tcpchat-e2e-'))
// A short idle timeout (pings after 1.2 s, drops after 3 s) lets the
// heartbeat be tested quickly.
const IDLE_TIMEOUT_S = 3
const RATE = 20, BURST = RATE * 4
let server
let serverLog = ''
// Started again later in the same directory: same identity key.
function startServer() {
  // 20 frames/s with bursts of 80: enough for the bulk messages below,
  // low enough to test flood protection quickly.
  server = spawn(SERVER, ['-p', String(TCP_PORT), '-w', String(WS_PORT), '-t', String(IDLE_TIMEOUT_S),
                          '-r', String(RATE), '-A', '0', '-s', ':memory:'],
                 { cwd: workDir })
  const startedAt = serverLog.length
  return new Promise((resolve, reject) => {
    server.on('error', reject)
    server.stdout.on('data', (d) => {
      serverLog += d
      const log = serverLog.slice(startedAt)
      const fp = log.match(/server fingerprint: (\S+)/)
      if (fp && log.includes('listening on port')) resolve(fp[1])
    })
    setTimeout(() => reject(new Error('server did not start:\n' + serverLog)), 5000)
  })
}
async function stopServer() {
  server.kill('SIGINT')
  await new Promise((r) => server.on('exit', r))
}
const serverFingerprint = await startServer()

/* ---------------- client helper ---------------- */

// A chat client over either transport. Received messages are queued so the
// test can await them in order.
class Client {
  constructor(name, { pin = serverFingerprint, answerPings = true } = {}) {
    this.name = name
    this.answerPings = answerPings
    this.inbox = []
    this.waiters = []
    this.peers = new Map() // name -> DM public key, from PEER_KEY frames
    this.seq = 0
    this.closed = false
    this.channel = new SecureChannel(sodium, {
      emit: (rec) => this.sendRecord(rec),
      verify: (pk) => fingerprint(sodium, pk) === pin,
    })
  }

  push(item) {
    const w = this.waiters.shift()
    if (w) w(item)
    else this.inbox.push(item)
  }

  next(timeoutMs = 2000) {
    if (this.inbox.length) return Promise.resolve(this.inbox.shift())
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error(`${this.name}: timed out waiting`)), timeoutMs)
      this.waiters.push((item) => { clearTimeout(t); resolve(item) })
    })
  }

  async expect(type) {
    const m = await this.next()
    assert.equal(m.type, type, `${this.name}: expected ${type}, got ${JSON.stringify(m)}`)
    return m
  }

  // Skips other messages until one of `type` arrives.
  async waitFor(type, timeoutMs = 2000) {
    for (;;) {
      const m = await this.next(timeoutMs)
      if (m.type === type) return m
    }
  }

  onRecord(rec) {
    try {
      const plain = this.channel.receive(rec)
      if (plain === null) {
        if (this.channel.established) this.push({ type: 'established' })
        return
      }
      const m = decodeMessage(plain)
      if (m.type === FT.PING) {
        // Real clients answer the server's heartbeat; a "dead" one does not.
        if (this.answerPings) this.send({ type: FT.PONG })
        return
      }
      if (m.type === FT.PEER_KEY) {
        // The server announces every member's DM key on its own (at sign-in
        // and when somebody joins): kept apart, so it never gets in the way.
        this.peers.set(m.name, m.key)
        return
      }
      this.push(m)
    } catch (e) {
      this.push({ type: 'error', error: e })
    }
  }

  // The DM key the server announced for `name`.
  async peerKey(name, timeoutMs = 2000) {
    const start = Date.now()
    while (!this.peers.has(name)) {
      if (Date.now() - start > timeoutMs) throw new Error(`${this.name}: no key for ${name}`)
      await sleep(10)
    }
    return this.peers.get(name)
  }

  send(m, final = false) {
    this.channel.send(encodeMessage(m, this.seq++), final)
  }
}

class WsClient extends Client {
  connect() {
    this.ws = new WebSocket(`ws://127.0.0.1:${WS_PORT}/`)
    this.ws.binaryType = 'arraybuffer'
    this.ws.onopen = () => this.channel.start()
    this.ws.onmessage = (e) => this.onRecord(new Uint8Array(e.data))
    this.ws.onclose = () => { this.closed = true; this.push({ type: 'closed' }) }
    return this
  }
  sendRecord(rec) { this.ws.send(rec) }
  close() { this.ws.close() }
}

class TcpClient extends Client {
  connect() {
    this.buf = new Uint8Array(0)
    this.sock = net.connect(TCP_PORT, '127.0.0.1', () => this.channel.start())
    this.sock.on('data', (d) => {
      const merged = new Uint8Array(this.buf.length + d.length)
      merged.set(this.buf)
      merged.set(d, this.buf.length)
      this.buf = merged
      // u32 length prefix framing
      while (this.buf.length >= 4) {
        const n = new DataView(this.buf.buffer, this.buf.byteOffset).getUint32(0)
        if (this.buf.length < 4 + n) break
        this.onRecord(this.buf.slice(4, 4 + n))
        this.buf = this.buf.slice(4 + n)
      }
    })
    this.sock.on('close', () => { this.closed = true; this.push({ type: 'closed' }) })
    // A server closing on us while we still send gets a reset: that is a close too.
    this.sock.on('error', () => {})
    return this
  }
  sendRecord(rec) {
    const hdr = new Uint8Array(4)
    new DataView(hdr.buffer).setUint32(0, rec.length)
    this.sock.write(hdr)
    this.sock.write(rec)
  }
  close() { this.sock.end() }
}

/* ---------------- accounts ---------------- */

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms))

// Argon2id (128 MiB) blocks this whole process for about half a second, so
// the accounts of the helper clients share one password and salt, and each
// hash is made once. The accounts under test get a random salt.
const PASSWORD = 'correct horse battery staple'
const TEST_SALT = Uint8Array.from({ length: SALT_LEN }, (_, i) => i + 1)
const hashes = new Map()
async function hashFor(password, salt) {
  const id = `${sodium.to_hex(salt)}|${password}`
  if (!hashes.has(id)) {
    await sleep(20) // let queued pongs go out first: the hash blocks the event loop
    hashes.set(id, deriveKeys(sodium, password, salt))
  }
  return hashes.get(id)
}

// What the web client does (hooks/useChat.js), step by step.
async function saltOf(client, name) {
  client.send({ type: FT.SALT_REQ, name })
  const salt = await client.expect(FT.SALT)
  assert.equal(salt.name, name)
  return salt
}

// Creates the account `name`: sends REGISTER, the answer is left to the caller.
async function register(client, name, { password = PASSWORD, salt = TEST_SALT } = {}) {
  assert.equal((await saltOf(client, name)).found, false, `${name} should be free`)
  const keys = await hashFor(password, salt)
  const dm = sodium.crypto_box_keypair()
  client.keys = keys
  client.dm = dm
  client.send({ type: FT.REGISTER, name, salt, authPk: keys.authPk, key: dm.publicKey,
                backup: backupSeal(sodium, keys.backupKey, dm.privateKey),
                sig: sign(sodium, keys, client.channel.binding, name) })
}

// Signs in to an existing account: sends LOGIN, the answer is left to the caller.
// `keys` skips the password (remembered keys: the auth seed alone signs in).
async function login(client, name, { password = PASSWORD, keys = null } = {}) {
  const salt = await saltOf(client, name)
  assert.equal(salt.found, true, `${name} should exist`)
  client.keys = keys ?? await hashFor(password, salt.salt)
  client.send({ type: FT.LOGIN, name, sig: sign(sodium, client.keys, client.channel.binding, name) })
}

// After a LOGIN the server sends the account's encrypted DM key, then history and WELCOME.
async function openAccountKey(client) {
  const { backup } = await client.expect(FT.ACCOUNT_KEY)
  const sk = backupOpen(sodium, client.keys.backupKey, backup)
  assert.ok(sk, 'the backup opens with the password')
  client.dm = dmKeyFromSecret(sodium, sk)
  return client.dm
}

// Skips history until the WELCOME and returns it; the member list follows.
async function welcomed(client) {
  const w = await client.waitFor(FT.WELCOME)
  await client.expect(FT.USERS)
  return w
}

/* ---------------- scenario ---------------- */

const steps = []
const step = (name, fn) => steps.push([name, fn])

const alice = new WsClient('alice')
const bob = new TcpClient('bob')
const firstIds = [] // ids of the first two chats, checked after a restart

step('websocket client completes the handshake', async () => {
  alice.connect()
  await alice.expect('established')
})

step('websocket client creates an account', async () => {
  await register(alice, 'alice')
  // Empty history: just its end marker, then the welcome.
  const end = await alice.expect(FT.HISTORY_END)
  assert.deepEqual([end.more, end.flags], [false, FLAG.HISTORY])
  const w = await alice.expect(FT.WELCOME)
  assert.match(w.text, /Welcome, alice/)
  assert.deepEqual((await alice.expect(FT.USERS)).users, ['alice'])
})

step('tcp client creates an account and joins the same room', async () => {
  bob.connect()
  await bob.expect('established')
  await register(bob, 'bob')
  await bob.expect(FT.HISTORY_END)
  await bob.expect(FT.WELCOME)
  assert.deepEqual((await bob.expect(FT.USERS)).users, ['alice', 'bob'])
  assert.equal((await alice.expect(FT.JOIN)).name, 'bob')
})

step('chat crosses transports and reaches the sender too', async () => {
  alice.send({ type: FT.MSG, text: 'merhaba from the browser 🌍' })
  for (const c of [alice, bob]) {
    const m = await c.expect(FT.CHAT)
    if (c === alice) firstIds.push(m.id)
    assert.equal(m.name, 'alice')
    assert.equal(m.text, 'merhaba from the browser 🌍')
    assert.ok(Math.abs(Date.now() - m.timestamp) < 5000)
  }
  bob.send({ type: FT.MSG, text: 'hi from the terminal' })
  const second = await alice.expect(FT.CHAT)
  assert.equal(second.text, 'hi from the terminal')
  assert.equal((await bob.expect(FT.CHAT)).id, second.id, 'everybody sees the same id')
  assert.ok(second.id > 0)
  firstIds.push(second.id)
})

step('a new member receives recent history before the welcome', async () => {
  const erin = new WsClient('erin').connect()
  await erin.expect('established')
  await register(erin, 'erin')
  const first = await erin.expect(FT.CHAT)
  const second = await erin.expect(FT.CHAT)
  assert.deepEqual([first.name, first.text, first.flags], ['alice', 'merhaba from the browser 🌍', FLAG.HISTORY])
  assert.deepEqual([second.name, second.text, second.flags], ['bob', 'hi from the terminal', FLAG.HISTORY])
  assert.deepEqual([first.id, second.id], firstIds, 'history keeps the original ids')
  assert.equal((await erin.expect(FT.HISTORY_END)).more, false)
  await erin.expect(FT.WELCOME)
  erin.send({ type: FT.QUIT }, true)
  await erin.waitFor('closed')
  assert.equal((await alice.expect(FT.JOIN)).name, 'erin')
  assert.equal((await alice.expect(FT.LEAVE)).name, 'erin')
  await bob.waitFor(FT.LEAVE)
})

step('live messages are not flagged as history', async () => {
  alice.send({ type: FT.MSG, text: 'live' })
  assert.equal((await alice.expect(FT.CHAT)).flags, 0)
  await bob.waitFor(FT.CHAT)
})

step('typing notifications reach everybody but the typist', async () => {
  alice.send({ type: FT.TYPING, active: true })
  const t = await bob.expect(FT.USER_TYPING)
  assert.deepEqual([t.name, t.active], ['alice', true])
  alice.send({ type: FT.TYPING, active: false })
  assert.equal((await bob.expect(FT.USER_TYPING)).active, false)
  // alice must not get her own notifications back
  alice.send({ type: FT.USERS_REQ })
  assert.equal((await alice.next()).type, FT.USERS)
})

step('a taken name is refused, in any case', async () => {
  const carol = new WsClient('carol').connect()
  await carol.expect('established')
  // The server answers for the account, whatever the case: same salt, found.
  const salt = await saltOf(carol, 'ALICE')
  assert.equal(salt.found, true)
  assert.deepEqual([...salt.salt], [...TEST_SALT])
  // A new account under that name is refused...
  carol.send({ type: FT.REGISTER, name: 'ALICE', salt: TEST_SALT, authPk: alice.keys.authPk, key: alice.dm.publicKey,
               backup: new Uint8Array(72), sig: sign(sodium, alice.keys, carol.channel.binding, 'ALICE') })
  const err = await carol.expect(FT.ERR)
  assert.equal(err.code, ERR.NAME_TAKEN)
  assert.match(err.text, /name is taken/)
  // ...and so is a name nobody has, but with a signature of another name.
  carol.send({ type: FT.REGISTER, name: 'carol', salt: TEST_SALT, authPk: alice.keys.authPk, key: alice.dm.publicKey,
               backup: new Uint8Array(72), sig: sign(sodium, alice.keys, carol.channel.binding, 'dave') })
  assert.equal((await carol.expect(FT.ERR)).code, ERR.WRONG_PASSWORD)
  carol.close()
  await carol.expect('closed')
})

step('users request lists both members', async () => {
  bob.send({ type: FT.USERS_REQ })
  assert.deepEqual((await bob.expect(FT.USERS)).users, ['alice', 'bob'])
})

let quoted // the message replied to and reacted on below
step('a reply carries a preview of the quoted message', async () => {
  alice.send({ type: FT.MSG, text: 'yarın görüşelim mi?' })
  quoted = await alice.expect(FT.CHAT)
  await bob.expect(FT.CHAT)
  bob.send({ type: FT.MSG, text: 'olur', replyTo: quoted.id })
  for (const c of [alice, bob]) {
    const r = await c.expect(FT.CHAT)
    assert.deepEqual([r.text, r.replyTo, r.replyName, r.replyText], ['olur', quoted.id, 'alice', 'yarın görüşelim mi?'])
  }
  // A reply to a message that does not exist is just a message.
  bob.send({ type: FT.MSG, text: 'boşa', replyTo: 999999 })
  assert.deepEqual([(await alice.expect(FT.CHAT)).replyTo, (await bob.expect(FT.CHAT)).replyTo], [0, 0])
})

step('reactions are grouped and sent to everybody', async () => {
  bob.send({ type: FT.REACT, id: quoted.id, emoji: '👍', on: true })
  for (const c of [alice, bob])
    assert.deepEqual((await c.expect(FT.REACTIONS)).reactions, [{ emoji: '👍', count: 1, names: ['bob'] }])
  alice.send({ type: FT.REACT, id: quoted.id, emoji: '👍', on: true })
  const two = await bob.expect(FT.REACTIONS)
  assert.deepEqual([two.id, two.reactions[0].count, two.reactions[0].names], [quoted.id, 2, ['bob', 'alice']])
  await alice.expect(FT.REACTIONS)
  bob.send({ type: FT.REACT, id: quoted.id, emoji: '👍', on: false })
  assert.deepEqual((await alice.expect(FT.REACTIONS)).reactions[0].names, ['alice'])
  await bob.expect(FT.REACTIONS)

  bob.send({ type: FT.REACT, id: quoted.id, emoji: 'a b', on: true })
  assert.equal((await bob.expect(FT.ERR)).code, ERR.REACTION_INVALID)
  bob.send({ type: FT.REACT, id: 999999, emoji: '👍', on: true })
  assert.equal((await bob.expect(FT.ERR)).code, ERR.NO_SUCH_MESSAGE)
})

step('history brings replies and reactions along', async () => {
  const henry = new WsClient('henry').connect()
  await henry.expect('established')
  await register(henry, 'henry')
  const seen = []
  for (let m; (m = await henry.next()).type !== FT.HISTORY_END;) seen.push(m)
  const i = seen.findIndex((m) => m.type === FT.CHAT && m.id === quoted.id)
  assert.deepEqual([seen[i + 1].type, seen[i + 1].flags, seen[i + 1].reactions[0].emoji],
                   [FT.REACTIONS, FLAG.HISTORY, '👍'], 'reactions right after their message')
  assert.ok(seen.some((m) => m.type === FT.CHAT && m.replyTo === quoted.id && m.replyName === 'alice'))
  henry.send({ type: FT.QUIT }, true)
  await henry.waitFor('closed')
  await alice.waitFor(FT.LEAVE)
  await bob.waitFor(FT.LEAVE)
})

step('private messages are end-to-end encrypted', async () => {
  // Each account's DM key came with its REGISTER and is announced by the server.
  const aliceKey = alice.dm
  const bobKey = bob.dm
  assert.deepEqual([...await bob.peerKey('alice')], [...aliceKey.publicKey])
  assert.deepEqual([...await alice.peerKey('bob')], [...bobKey.publicKey])

  const secret = 'sadece Bob okuyabilir 🔐'
  const { nonce, box } = seal(sodium, aliceKey.privateKey, bobKey.publicKey, Date.now(), secret)
  alice.send({ type: FT.DM, to: 'BOB', nonce, box }) // names are case-insensitive

  const got = await bob.waitFor(FT.DM_RECV)
  assert.deepEqual([got.name, got.to], ['alice', 'bob'])
  assert.deepEqual([...got.box], [...box], 'the server relays the box unchanged')
  assert.equal(open(sodium, bobKey.privateKey, aliceKey.publicKey, got.nonce, got.box).text, secret)

  const echo = await alice.waitFor(FT.DM_RECV)
  assert.equal(open(sodium, aliceKey.privateKey, bobKey.publicKey, echo.nonce, echo.box).text, secret)
  assert.ok(!serverLog.includes('sadece Bob'), 'the server never sees or logs the text')
})

step('a private message to an unknown user is refused', async () => {
  alice.send({ type: FT.DM, to: 'nobody', nonce: new Uint8Array(24), box: new Uint8Array(20) })
  assert.equal((await alice.expect(FT.ERR)).code, ERR.NO_SUCH_USER)
})

step('quit ends the stream and others see LEAVE', async () => {
  bob.send({ type: FT.QUIT }, true)
  await bob.expect('closed')
  assert.equal((await alice.expect(FT.LEAVE)).name, 'bob')
})

step('a client that stops answering is dropped by the heartbeat', async () => {
  const dave = new TcpClient('dave', { answerPings: false }).connect()
  await dave.expect('established')
  await register(dave, 'dave')
  await dave.waitFor(FT.WELCOME) // after the replayed history
  assert.equal((await alice.expect(FT.JOIN)).name, 'dave')
  // alice answers pings and must survive; dave goes silent and must not.
  const left = await alice.next((IDLE_TIMEOUT_S + 3) * 1000)
  assert.deepEqual([left.type, left.name], [FT.LEAVE, 'dave'])
  await dave.waitFor('closed')
})

step('a client that answers pings stays connected past the timeout', async () => {
  alice.send({ type: FT.MSG, text: 'still here' })
  assert.equal((await alice.expect(FT.CHAT)).text, 'still here')
})

step('a client that has not signed in yet is kept alive by answering pings', async () => {
  // The web client's login screen stays connected while someone types.
  const idle = new WsClient('idle').connect()
  await idle.expect('established')
  await sleep((IDLE_TIMEOUT_S + 2) * 1000)
  assert.equal(idle.closed, false, 'still connected past the timeout')
  assert.ok(idle.inbox.every((m) => m.type === FT.PING), 'only pings, no error')
  idle.inbox.length = 0
  await register(idle, 'idler') // and it can still sign in
  await welcomed(idle)
  idle.send({ type: FT.QUIT }, true)
  await idle.waitFor('closed')
  assert.equal((await alice.expect(FT.JOIN)).name, 'idler')
  assert.equal((await alice.expect(FT.LEAVE)).name, 'idler')
})

step('older messages come page by page', async () => {
  // 7 chats so far + 60 = 67 in the store.
  for (let i = 1; i <= 60; i++) alice.send({ type: FT.MSG, text: `bulk ${i}` })
  for (let i = 1; i <= 60; i++) await alice.expect(FT.CHAT)

  const frank = new WsClient('frank').connect()
  await frank.expect('established')
  await register(frank, 'frank')
  const recent = []
  for (let i = 0; i < 50; i++) recent.push(await frank.expect(FT.CHAT))
  assert.equal(recent.at(-1).text, 'bulk 60')
  assert.ok(recent.every((m, i) => i === 0 || m.id > recent[i - 1].id), 'oldest first')
  assert.equal((await frank.expect(FT.HISTORY_END)).more, true)
  await frank.expect(FT.WELCOME)

  frank.send({ type: FT.HISTORY_REQ, beforeId: recent[0].id, limit: 50 })
  const older = [await frank.waitFor(FT.CHAT)] // after USERS and PEER_KEY
  const reactions = []
  let m
  while ((m = await frank.next()).type !== FT.HISTORY_END) (m.type === FT.CHAT ? older : reactions).push(m)
  assert.deepEqual([m.more, m.flags], [false, FLAG.HISTORY | FLAG.PAGE])
  assert.equal(older.length, 17)
  assert.deepEqual(reactions.map((r) => [r.type, r.flags]), [[FT.REACTIONS, FLAG.HISTORY | FLAG.PAGE]])
  assert.equal(older[0].text, 'merhaba from the browser 🌍')
  assert.ok(older.every((c) => c.flags === (FLAG.HISTORY | FLAG.PAGE)))
  assert.ok(older.at(-1).id < recent[0].id, 'no overlap with what frank already has')

  frank.send({ type: FT.QUIT }, true)
  await frank.waitFor('closed')
  await alice.waitFor(FT.LEAVE)
})

// Without a database file (-s :memory:) neither history nor accounts survive a
// restart: what is left to check is the server's identity.
step('the server identity survives a restart, accounts and history do not', async () => {
  alice.close()
  await alice.waitFor('closed')
  await stopServer()
  assert.equal(await startServer(), serverFingerprint, 'same identity after restart')

  const gina = new TcpClient('gina').connect()
  await gina.expect('established')
  assert.equal((await saltOf(gina, 'alice')).found, false, 'the account is gone')
  await register(gina, 'gina')
  const end = await gina.waitFor(FT.HISTORY_END)
  assert.deepEqual([end.more, end.flags], [false, FLAG.HISTORY], 'no history either')
  await welcomed(gina)
  gina.send({ type: FT.QUIT }, true)
  await gina.waitFor('closed')
})

step('a flooding client is warned, then disconnected', async () => {
  const mallet = new TcpClient('mallet').connect()
  await mallet.expect('established')
  await register(mallet, 'mallet')
  await mallet.waitFor(FT.WELCOME)
  for (let i = 0; i < 3 * BURST; i++) mallet.send({ type: FT.MSG, text: `spam ${i}` })

  let chats = 0
  const errors = []
  for (;;) {
    const m = await mallet.next(5000)
    if (m.type === FT.CHAT) chats++
    else if (m.type === FT.ERR) errors.push(m)
    else if (m.type === 'closed') break
  }
  assert.ok(chats < BURST + 5, `only about a burst gets through (${chats})`)
  assert.equal(errors[0]?.code, ERR.RATE_LIMITED)
  assert.match(errors[0].text, /too fast/)
  // The final "flooding" error may be lost: closing a socket the client is
  // still writing to resets it. The server log shows why it was closed.
  assert.match(serverLog, /kept flooding, disconnecting/)
})

/* ---- accounts (each step brings its own accounts: the server was restarted) ---- */

const ACCOUNT_PASSWORD = 'a different password'

step('an account signs in again with its password, from any connection', async () => {
  // Own random salt, own password: nothing shared with the helper accounts.
  const first = new WsClient('nora1').connect()
  await first.expect('established')
  const salt = sodium.randombytes_buf(SALT_LEN)
  await register(first, 'nora', { password: ACCOUNT_PASSWORD, salt })
  assert.match((await welcomed(first)).text, /Welcome, nora/)
  first.send({ type: FT.QUIT }, true)
  await first.waitFor('closed')

  const second = new TcpClient('nora2').connect()
  await second.expect('established')
  const answered = await saltOf(second, 'nora')
  assert.deepEqual([answered.found, [...answered.salt]], [true, [...salt]])
  await login(second, 'NORA', { password: ACCOUNT_PASSWORD }) // another case: same account
  await openAccountKey(second)
  assert.deepEqual([...second.dm.publicKey], [...first.dm.publicKey], 'the same DM key on a new connection')
  assert.match((await welcomed(second)).text, /Welcome, nora/)
  second.send({ type: FT.QUIT }, true)
  await second.waitFor('closed')
})

step('a wrong password, an unknown account and a replayed signature are refused', async () => {
  const owner = new WsClient('wendy').connect()
  await owner.expect('established')
  await register(owner, 'wendy')
  await welcomed(owner)

  const c = new WsClient('wrong').connect()
  await c.expect('established')
  await login(c, 'wendy', { password: 'not the password' })
  const bad = await c.expect(FT.ERR)
  assert.equal(bad.code, ERR.WRONG_PASSWORD)
  assert.match(bad.text, /Wrong name or password/)

  // The connection stays up: the right password works on it right away
  // (the web client goes back to the login screen without reconnecting).
  await login(c, 'wendy')
  await openAccountKey(c)
  await c.waitFor(FT.WELCOME)
  assert.equal((await owner.waitFor(FT.ERR)).code, ERR.SIGNED_IN_ELSEWHERE) // the newer login won
  c.send({ type: FT.QUIT }, true)
  await c.waitFor('closed')

  const ghost = new WsClient('ghost').connect()
  await ghost.expect('established')
  assert.equal((await saltOf(ghost, 'ghost')).found, false)
  const keys = await hashFor(PASSWORD, TEST_SALT)
  ghost.send({ type: FT.LOGIN, name: 'ghost', sig: sign(sodium, keys, ghost.channel.binding, 'ghost') })
  assert.equal((await ghost.expect(FT.ERR)).code, ERR.NO_SUCH_ACCOUNT)

  // A signature is for one connection: wendy's, made for another one, fails.
  const here = new WsClient('here').connect()
  const there = new WsClient('there').connect()
  await here.expect('established')
  await there.expect('established')
  const sig = sign(sodium, keys, here.channel.binding, 'wendy')
  there.send({ type: FT.LOGIN, name: 'wendy', sig })
  assert.equal((await there.expect(FT.ERR)).code, ERR.WRONG_PASSWORD)
  here.send({ type: FT.LOGIN, name: 'wendy', sig }) // and on the right one it is fine
  await openAccountKey(Object.assign(here, { keys }))
  for (const x of [ghost, here, there]) x.close()
})

step('names are compared like the server does, Turkish included', async () => {
  // "Şükrü" is one account for "ŞÜKRÜ" and "şükrü"; "ALİ", "Ali", "alı" and "ali" are one name.
  assert.equal(nameCanonical('ALİ'), nameCanonical('alı'))
  const first = new WsClient('sukru1').connect()
  await first.expect('established')
  await register(first, 'Şükrü')
  assert.match((await welcomed(first)).text, /Welcome, Şükrü!/)

  const second = new WsClient('sukru2').connect()
  await second.expect('established')
  await login(second, 'ŞÜKRÜ') // signed over the canonical name: the server must agree on it
  await openAccountKey(second)
  // The account's own spelling is what the server calls us (useChat.js adopts it).
  assert.match((await second.waitFor(FT.WELCOME)).text, /Welcome, Şükrü!/)
  assert.equal((await first.waitFor(FT.ERR)).code, ERR.SIGNED_IN_ELSEWHERE)

  const ali = new WsClient('ali').connect()
  await ali.expect('established')
  await register(ali, 'ali')
  await welcomed(ali)
  for (const same of ['ALİ', 'Alı', 'ALI', 'ALı']) {
    const other = new WsClient(`other-${same}`).connect()
    await other.expect('established')
    assert.equal((await saltOf(other, same)).found, true, `${same} is the account ali`)
    other.send({ type: FT.REGISTER, name: same, salt: TEST_SALT, authPk: ali.keys.authPk, key: ali.dm.publicKey,
                 backup: new Uint8Array(72), sig: sign(sodium, ali.keys, other.channel.binding, same) })
    assert.equal((await other.expect(FT.ERR)).code, ERR.NAME_TAKEN, same)
    other.close()
  }
  second.close()
  ali.close()
})

step('a second sign-in takes over, and the DM key comes back on the new device', async () => {
  const kai = new WsClient('kai').connect()
  const lea = new TcpClient('lea').connect()
  await kai.expect('established')
  await lea.expect('established')
  await register(kai, 'kai')
  await welcomed(kai)
  await register(lea, 'lea')
  await welcomed(lea)
  await kai.waitFor(FT.JOIN)
  const kaiKey = kai.dm
  const before = safetyNumber(sodium, kaiKey.publicKey, await lea.peerKey('kai'))

  // A new device: only the name and the password.
  const device = new WsClient('kai-device').connect()
  await device.expect('established')
  await login(device, 'kai')
  assert.equal((await kai.expect(FT.ERR)).code, ERR.SIGNED_IN_ELSEWHERE)
  await kai.waitFor('closed')
  const restored = await openAccountKey(device)
  assert.deepEqual([...restored.privateKey], [...kaiKey.privateKey])
  assert.deepEqual([...restored.publicKey], [...kaiKey.publicKey])
  await welcomed(device)
  assert.equal(safetyNumber(sodium, restored.publicKey, await lea.peerKey('kai')), before, 'same safety number')
  // The others saw no leave and no join: the account never left.
  lea.send({ type: FT.USERS_REQ })
  assert.deepEqual((await lea.expect(FT.USERS)).users.sort(), ['kai', 'lea'])

  // A private message to kai opens on the new device.
  const { nonce, box } = seal(sodium, lea.dm.privateKey, await lea.peerKey('kai'), Date.now(), 'yeni cihaz 📱')
  lea.send({ type: FT.DM, to: 'kai', nonce, box })
  const got = await device.waitFor(FT.DM_RECV)
  assert.equal(open(sodium, restored.privateKey, await device.peerKey('lea'), got.nonce, got.box).text, 'yeni cihaz 📱')

  // "Keep me signed in": the auth seed alone signs in again, no password and no
  // hashing (the web client's silent reconnect and page-load sign-in).
  const remembered = keysFromSeed(sodium, device.keys.authSeed)
  const again = new WsClient('kai-remembered').connect()
  await again.expect('established')
  await login(again, 'kai', { keys: remembered })
  assert.equal((await device.waitFor(FT.ERR)).code, ERR.SIGNED_IN_ELSEWHERE)
  const key = await again.expect(FT.ACCOUNT_KEY)
  assert.deepEqual([...dmKeyFromSecret(sodium, backupOpen(sodium, device.keys.backupKey, key.backup)).publicKey],
                   [...kaiKey.publicKey])
  await again.waitFor(FT.WELCOME)
  again.close()
  lea.close()
})

step('a wrong pinned fingerprint is refused', async () => {
  const mallory = new WsClient('mallory', { pin: 'NOT-THE-SERVER' }).connect()
  const e = await mallory.expect('error')
  assert.ok(e.error instanceof SecureError)
  assert.match(e.error.message, /not trusted/)
  mallory.close()
})

/* ---------------- run ---------------- */

let failed = 0
for (const [name, fn] of steps) {
  try {
    await fn()
    console.log(`  PASS ${name}`)
  } catch (e) {
    failed++
    console.log(`  FAIL ${name}\n       ${e.message}`)
    break
  }
}

if (!alice.closed) alice.close()
await stopServer()
rmSync(workDir, { recursive: true, force: true })

if (failed) {
  console.log('\nserver log:\n' + serverLog)
  process.exit(1)
}
console.log(`  ${steps.length} steps passed`)
