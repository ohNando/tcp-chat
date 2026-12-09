import { useCallback, useEffect, useRef, useState } from 'react'

import { FT, ERR, FLAG, encodeMessage, decodeMessage } from '../protocol/frame.js'
import { SecureChannel, fingerprint } from '../protocol/secure.js'
import { Pin, PEER_PINS, checkPin, forgetPin, pinnedFingerprint } from '../protocol/pins.js'
import { storedUserKey, forgetStoredUserKey, seal, open, safetyNumber } from '../protocol/dm.js'
import {
  SALT_BYTES, nameValid, nameCanonical, deriveKeys, keysFromSeed, wipeKeys, sign, backupSeal, backupOpen,
  dmKeyFromSecret, loadSavedLogin, saveLogin, forgetSavedLogin, hasSavedLogin,
} from '../protocol/account.js'

export const Status = Object.freeze({
  CONNECTING: 'connecting',   // socket opening / handshake running
  READY: 'ready',             // secure channel up, not signed in
  SIGNING_IN: 'signing_in',   // asking for the salt, hashing the password, waiting for WELCOME or ERR
  CHATTING: 'chatting',
  DISCONNECTED: 'disconnected',
  UNTRUSTED: 'untrusted',     // pinned fingerprint changed: refuse
})

// Kept in memory; older ones can be loaded again from the server.
const MAX_MESSAGES = 2000
const HISTORY_PAGE = 50
const TYPING_RESEND_MS = 2000 // refresh our own indicator at most this often
const TYPING_SHOW_MS = 5000   // hide someone else's indicator after this
const RECONNECT_MIN_MS = 1000
const RECONNECT_MAX_MS = 15000
// Let "Signing in..." be painted before the blocking Argon2 hash starts.
const YIELD_MS = 30
const NAME_RULES = "Name must be 2-24 characters: letters, digits, '_', '-' or '.'."
let nextId = 1    // local ids of new messages, counting up
let olderId = 0   // local ids of loaded older messages, counting down: they
                  // sort before everything and never look "new"

// Copy of `obj` without `key` (for the typing map).
function without(obj, key) {
  if (!(key in obj)) return obj
  const copy = { ...obj }
  delete copy[key]
  return copy
}

function wsUrl() {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:'
  return `${proto}//${window.location.host}/ws`
}

// localStorage can be unavailable (private mode, disabled): then nothing is remembered.
function tryStorage(fn) {
  try {
    return fn(window.localStorage)
  } catch {
    return null
  }
}

/**
 * Encrypted chat over WebSocket. The server is the single source of truth:
 * our own messages are shown only when the server broadcasts them back.
 *
 * Signing in follows App/src/chat_client.c: SALT_REQ -> SALT -> (Argon2id on
 * the password) -> LOGIN or REGISTER -> ACCOUNT_KEY -> WELCOME. The password
 * is never kept: after WELCOME only the derived keys stay in memory (to sign
 * in again after a dropped connection) and, if the user asked for it, in
 * localStorage ("Keep me signed in").
 */
export function useChat() {
  const [status, setStatus] = useState(Status.CONNECTING)
  const [messages, setMessages] = useState([])
  const [users, setUsers] = useState([])
  const [me, setMe] = useState('')
  const [error, setError] = useState(null)
  // The ERR code that ended the last sign-in (0 = none), see ERR in frame.js.
  const [authError, setAuthError] = useState(0)
  // True from page load while remembered keys sign in by themselves.
  const [autoSignIn, setAutoSignIn] = useState(() => tryStorage(hasSavedLogin) === true)
  const [serverFingerprint, setServerFingerprint] = useState(null)
  const [reconnectIn, setReconnectIn] = useState(null)
  const [typing, setTyping] = useState({}) // name -> expiry time (ms)
  const [keyedPeers, setKeyedPeers] = useState([]) // members we can DM
  // Older messages on the server: null = not known yet.
  const [hasOlder, setHasOlder] = useState(null)
  const [loadingOlder, setLoadingOlder] = useState(false)
  // Reactions by server message id: [{ emoji, count, names }].
  const [reactions, setReactions] = useState({})

  const conn = useRef(null) // { ws, channel, seq, signedIn }: signedIn = the server knows us by name
  // Our name as we know it (typed, then the account's spelling from WELCOME)
  // and its canonical form: history arrives before WELCOME, and names that
  // differ only in case are one name.
  const meRef = useRef('')
  const meCanon = useRef('')
  // Chats already on screen (by server id), so history replayed after a
  // reconnect does not show them twice. Messages the server could not
  // store have id 0 and fall back to their content.
  const seenChats = useRef(new Set())
  const oldestId = useRef(0)   // oldest server id we have
  const page = useRef([])      // an older page being received
  const typingSent = useRef({ active: false, at: 0 })
  // End-to-end encrypted DMs: our key pair (the account's) and the members' public keys.
  const sodiumRef = useRef(null)
  const userKey = useRef(null)
  const peers = useRef(new Map())
  // The sign-in in progress, or null:
  //   { name, create, remember, password, fromKeys, authSeed, dmSk,
  //     stage: 'queued' | 'salt' | 'login', conn, salt, registering, keys, dm }
  const attempt = useRef(null)
  // After WELCOME: { name, authSeed, dmSk, remember }. The keys sign in again
  // after a dropped connection, without the password. Forgotten on sign out
  // and when the server refuses them.
  const session = useRef(null)
  // Set synchronously when the server refuses a sign-in, so the onclose that
  // follows does not carry on as if the connection had merely dropped.
  const stopped = useRef(false)
  // Functions of the connection effect, for the callbacks below.
  const actions = useRef(null)

  const addMessage = useCallback((m) => {
    // `at`: when we received it, used for date separators of system lines.
    setMessages((prev) => [...prev.slice(-(MAX_MESSAGES - 1)), { id: nextId++, at: Date.now(), ...m }])
  }, [])

  const send = useCallback((m, final = false) => {
    const c = conn.current
    if (!c?.channel.established) return false
    // Before sign-in (a connection being restored, for one) the server refuses
    // everything but QUIT with "Sign in first.", which would end the sign-in.
    if (!c.signedIn && m.type !== FT.QUIT) return false
    c.channel.send(encodeMessage(m, c.seq++), final)
    return true
  }, [])

  // Forgets everything about the room: for a new sign-in, never for a reconnect.
  const resetRoom = useCallback(() => {
    setMessages([])
    setUsers([])
    setReactions({})
    setTyping({})
    setHasOlder(null)
    setLoadingOlder(false)
    seenChats.current.clear()
    oldestId.current = 0
    page.current = []
    typingSent.current = { active: false, at: 0 }
    peers.current.clear()
    setKeyedPeers([])
  }, [])

  const setOwnName = useCallback((name) => {
    meRef.current = name
    meCanon.current = name ? nameCanonical(name) : ''
  }, [])

  useEffect(() => {
    let cancelled = false
    let untrusted = false
    let connecting = false
    let attemptNo = 0
    let timer = null

    const sendRaw = (m) => {
      const c = conn.current
      if (c?.channel.established) c.channel.send(encodeMessage(m, c.seq++))
    }

    const setPeer = (name, key) => {
      if (key) peers.current.set(name, key)
      else peers.current.delete(name)
      setKeyedPeers([...peers.current.keys()])
    }

    const onPeerKey = (m) => {
      const sodium = sodiumRef.current
      const who = `${window.location.host}/${m.name}`
      const hex = sodium.to_hex(m.key)
      if (checkPin(window.localStorage, who, hex, PEER_PINS) === Pin.MISMATCH) {
        const mine = userKey.current?.publicKey
        addMessage({
          kind: 'error',
          text: `The private-message key of ${m.name} has CHANGED. They may have a new ` +
                'device, or the server is intercepting.' +
                (mine ? ` Compare the new safety number: ${safetyNumber(sodium, mine, m.key)}` : ''),
        })
        forgetPin(window.localStorage, who, PEER_PINS)
        checkPin(window.localStorage, who, hex, PEER_PINS)
      }
      setPeer(m.name, m.key)
    }

    const onDm = (m) => {
      // Our own echo is "to" someone else; their key opens it too.
      const own = nameCanonical(m.name) === meCanon.current
      const key = peers.current.get(own ? m.to : m.name)
      try {
        if (!key || !userKey.current) throw new Error('no key')
        const { text } = open(sodiumRef.current, userKey.current.privateKey, key, m.nonce, m.box)
        addMessage({ kind: 'dm', name: m.name, to: m.to, text, ts: m.timestamp, own })
      } catch {
        addMessage({ kind: 'error', text: `Could not decrypt a private message from ${m.name}.` })
      }
    }

    /* ---------------- signing in ---------------- */

    // Ends the sign-in in progress (if any) and goes back to the login
    // screen with `text`. The connection stays up unless the server closes it.
    const failSignIn = (code, text) => {
      stopped.current = true // before anything async: the onclose may follow at once
      if (conn.current) conn.current.signedIn = false
      const a = attempt.current
      attempt.current = null
      if (a) {
        a.password = ''
        wipeKeys(sodiumRef.current, a.keys)
      }
      // Remembered keys the server does not accept (any more) are useless.
      if (a?.fromKeys && (code === ERR.WRONG_PASSWORD || code === ERR.NO_SUCH_ACCOUNT))
        tryStorage(forgetSavedLogin)
      session.current = null
      userKey.current = null
      setOwnName('')
      resetRoom()
      setMe('')
      setAutoSignIn(false)
      setAuthError(code)
      setError(text)
      setStatus(conn.current?.channel.established ? Status.READY : Status.DISCONNECTED)
    }

    const sendLogin = (a) => {
      sendRaw({ type: FT.LOGIN, name: a.name, sig: sign(sodiumRef.current, a.keys, a.conn.channel.binding, a.name) })
      a.stage = 'login'
    }

    // A new account: our DM key goes to the server sealed with the password.
    // The key this browser had before accounts is reused (safety numbers stay).
    const sendRegister = (a) => {
      const sodium = sodiumRef.current
      a.dm = tryStorage((s) => storedUserKey(sodium, s)) ?? sodium.crypto_box_keypair()
      userKey.current = a.dm
      sendRaw({
        type: FT.REGISTER, name: a.name, salt: a.salt, authPk: a.keys.authPk, key: a.dm.publicKey,
        backup: backupSeal(sodium, a.keys.backupKey, a.dm.privateKey),
        sig: sign(sodium, a.keys, a.conn.channel.binding, a.name),
      })
      a.stage = 'login'
    }

    // The password hash blocks the page for a moment: show "Signing in..." first.
    const derive = async (a) => {
      await new Promise((resolve) => setTimeout(resolve, YIELD_MS))
      const stale = () => cancelled || attempt.current !== a || conn.current !== a.conn || !a.conn.channel.established
      if (stale()) return
      try {
        a.keys = deriveKeys(sodiumRef.current, a.password, a.salt)
      } catch {
        a.password = ''
        failSignIn(ERR.PROTOCOL, 'Not enough memory to check the password.')
        return
      }
      a.password = '' // not kept past the hash (a JS string cannot be wiped, but is not referenced any more)
      if (stale()) return
      try {
        if (a.registering) sendRegister(a)
        else sendLogin(a)
      } catch (err) {
        failSignIn(ERR.PROTOCOL, err.message)
      }
    }

    // The account exists (salt) or not: sign in, or register.
    const onSalt = (m) => {
      const a = attempt.current
      if (!a || a.stage !== 'salt') return // not asked for
      a.stage = 'hash'
      if (a.fromKeys) { // remembered: no password hash needed
        if (!m.found) {
          failSignIn(ERR.NO_SUCH_ACCOUNT, 'This account does not exist any more.')
          return
        }
        a.keys = keysFromSeed(sodiumRef.current, a.authSeed)
        sendLogin(a)
        return
      }
      if (m.found && a.create) {
        failSignIn(ERR.NAME_TAKEN, 'That name is taken. Sign in if it is yours, or pick another.')
        return
      }
      if (!m.found && !a.create) {
        failSignIn(ERR.NO_SUCH_ACCOUNT, 'There is no account with that name.')
        return
      }
      a.registering = !m.found
      a.salt = m.found ? m.salt : sodiumRef.current.randombytes_buf(SALT_BYTES)
      derive(a)
    }

    // Our DM key, from the account: the same on every device.
    const onAccountKey = (m) => {
      const a = attempt.current
      if (!a || a.stage !== 'login') return
      const sodium = sodiumRef.current
      const sk = a.fromKeys ? a.dmSk : backupOpen(sodium, a.keys.backupKey, m.backup)
      if (sk) {
        userKey.current = dmKeyFromSecret(sodium, sk)
      } else {
        addMessage({ kind: 'error', text: 'Could not open your private-message key.' })
      }
    }

    const onWelcome = (m) => {
      const a = attempt.current
      attempt.current = null
      if (conn.current) conn.current.signedIn = true
      // The account's own spelling of the name: signing in as "ali" gives
      // the account "Ali", and chats name it so.
      const name = m.name || a?.name || meRef.current
      if (a?.keys) {
        // From now on the keys sign in again, no password needed.
        session.current = {
          name, authSeed: a.keys.authSeed.slice(), dmSk: userKey.current?.privateKey.slice() ?? null,
          remember: a.remember,
        }
        wipeKeys(sodiumRef.current, a.keys)
      }
      if (a) a.password = ''
      const s = session.current
      if (s?.remember && s.dmSk) tryStorage((st) => saveLogin(sodiumRef.current, st, s))
      else tryStorage(forgetSavedLogin)
      // The account's key has replaced the one this browser had.
      tryStorage(forgetStoredUserKey)

      setOwnName(name)
      setMe(name)
      setStatus(Status.CHATTING)
      setError(null)
      setAuthError(0)
      setAutoSignIn(false)
      addMessage({ kind: 'system', text: m.text })
    }

    // Starts the queued sign-in, or one from the keys of the last one.
    // Returns false when there is nothing to sign in with.
    const beginSignIn = () => {
      const c = conn.current
      if (!c?.channel.established) return false
      let a = attempt.current
      const s = session.current
      if (!a && s) {
        a = attempt.current = {
          name: s.name, create: false, remember: s.remember, fromKeys: true, authSeed: s.authSeed, dmSk: s.dmSk,
        }
      }
      if (!a) return false
      a.stage = 'salt'
      a.conn = c
      setStatus(Status.SIGNING_IN)
      try {
        sendRaw({ type: FT.SALT_REQ, name: a.name })
      } catch (err) {
        failSignIn(ERR.PROTOCOL, err.message)
      }
      return true
    }

    /* ---------------- frames ---------------- */

    const handle = (m) => {
      switch (m.type) {
        case FT.SALT:
          onSalt(m)
          break
        case FT.ACCOUNT_KEY:
          onAccountKey(m)
          break
        case FT.WELCOME:
          onWelcome(m)
          break
        case FT.PEER_KEY:
          onPeerKey(m)
          break
        case FT.DM_RECV:
          onDm(m)
          break
        case FT.CHAT: {
          const history = (m.flags & FLAG.HISTORY) !== 0
          const key = m.id ? m.id : `${m.timestamp}|${m.name}|${m.text}`
          if (seenChats.current.has(key)) break
          seenChats.current.add(key)
          if (m.id && (!oldestId.current || m.id < oldestId.current)) oldestId.current = m.id
          const chat = { kind: 'chat', serverId: m.id, name: m.name, text: m.text, ts: m.timestamp,
                         own: nameCanonical(m.name) === meCanon.current, history,
                         replyTo: m.replyTo ? { id: m.replyTo, name: m.replyName, text: m.replyText } : null }
          if (m.flags & FLAG.PAGE) {
            page.current.push(chat) // shown all at once on HISTORY_END
            break
          }
          if (!history) setTyping((t) => without(t, m.name))
          addMessage(chat)
          break
        }
        case FT.REACTIONS:
          setReactions((r) => {
            const next = { ...r }
            if (m.reactions.length) next[m.id] = m.reactions
            else delete next[m.id]
            return next
          })
          break
        case FT.HISTORY_END:
          if (m.flags & FLAG.PAGE) {
            const older = page.current
            page.current = []
            if (older.length) {
              const firstId = olderId - older.length
              olderId = firstId
              const stamped = older.map((c, i) => ({ id: firstId + i, at: Date.now(), ...c }))
              setMessages((prev) => [...stamped, ...prev])
            }
            setLoadingOlder(false)
          }
          setHasOlder(m.more)
          break
        case FT.JOIN:
          setUsers((u) => (u.includes(m.name) ? u : [...u, m.name]))
          addMessage({ kind: 'system', text: `${m.name} joined the chat` })
          break
        case FT.LEAVE:
          setUsers((u) => u.filter((n) => n !== m.name))
          setPeer(m.name, null)
          setTyping((t) => without(t, m.name))
          addMessage({ kind: 'system', text: `${m.name} left the chat` })
          break
        case FT.USERS:
          setUsers(m.users)
          break
        case FT.USER_TYPING:
          setTyping((t) =>
            m.active ? { ...t, [m.name]: Date.now() + TYPING_SHOW_MS } : without(t, m.name))
          break
        case FT.PING: {
          // Heartbeat: the server drops connections that stay silent.
          const c = conn.current
          if (c?.channel.established) c.channel.send(encodeMessage({ type: FT.PONG }, c.seq++))
          break
        }
        case FT.ERR:
          // A refused sign-in ends this attempt (trying again by itself would
          // not help), and so does a newer sign-in of the account elsewhere.
          if (attempt.current || m.code === ERR.SIGNED_IN_ELSEWHERE) failSignIn(m.code || ERR.PROTOCOL, m.text)
          else setError(m.text)
          break
        default:
          break
      }
    }

    const connect = async () => {
      if (conn.current || connecting) return
      connecting = true
      // libsodium is large (~500 KB): load it in its own chunk so the page
      // renders before the crypto code has arrived.
      const sodium = (await import('libsodium-wrappers-sumo')).default
      await sodium.ready
      if (cancelled) return
      if (!sodiumRef.current) {
        sodiumRef.current = sodium
        // Keys remembered by "Keep me signed in": sign in with them at page load.
        const saved = tryStorage((s) => loadSavedLogin(sodium, s))
        if (saved) {
          session.current = { ...saved, remember: true }
          setOwnName(saved.name)
        } else {
          tryStorage(forgetSavedLogin) // damaged: do not trip over it again
          setAutoSignIn(false)
        }
      }

      const ws = new WebSocket(wsUrl())
      ws.binaryType = 'arraybuffer'

      const channel = new SecureChannel(sodium, {
        emit: (rec) => ws.send(rec),
        verify: (pk) => {
          const fp = fingerprint(sodium, pk)
          setServerFingerprint(fp)
          const pin = checkPin(window.localStorage, window.location.host, fp)
          if (pin === Pin.MISMATCH) {
            untrusted = true
            setStatus(Status.UNTRUSTED)
            return false
          }
          // A new server is remembered silently (trust on first use); its
          // fingerprint is shown in Settings for those who want to check it.
          return true
        },
      })
      conn.current = { ws, channel, seq: 0, signedIn: false }
      connecting = false

      ws.onopen = () => channel.start()

      ws.onmessage = (e) => {
        try {
          const plain = channel.receive(new Uint8Array(e.data))
          if (plain === null) {
            if (!channel.established) return
            attemptNo = 0
            setReconnectIn(null)
            // Back after a drop (or at page load with remembered keys): sign
            // in again with the keys. Otherwise wait for the login screen.
            if (!beginSignIn()) setStatus(Status.READY)
            return
          }
          handle(decodeMessage(plain))
        } catch (err) {
          setError(err.message)
          ws.close()
        }
      }

      ws.onclose = () => {
        connecting = false
        if (conn.current?.ws === ws) conn.current = null
        page.current = []
        setLoadingOlder(false)
        setUsers([])
        peers.current.clear()
        setKeyedPeers([])
        if (cancelled || untrusted) return
        setAutoSignIn(false)

        // A sign-in with a typed password cannot go on over a new connection
        // (the password is not kept): the user tries again. One with keys is
        // started again by the next connection; one still queued waits for it.
        const a = attempt.current
        if (a && a.stage !== 'queued') {
          attempt.current = null
          wipeKeys(sodium, a.keys)
          if (!a.fromKeys) {
            a.password = ''
            setError('The connection was lost while signing in. Try again.')
            setAuthError(0)
          }
        }

        // The server refused the sign-in (or kicked us) and closed: a fresh
        // connection for the login screen right away, no automatic sign-in.
        if (stopped.current) {
          stopped.current = false
          setStatus(Status.CONNECTING)
          connect()
          return
        }
        setStatus(Status.DISCONNECTED)

        // Exponential backoff with jitter: 1s, 2s, 4s ... capped at 15s.
        const delay = Math.min(RECONNECT_MAX_MS, RECONNECT_MIN_MS * 2 ** attemptNo)
        const jittered = Math.round(delay * (0.75 + Math.random() * 0.5))
        attemptNo++
        setReconnectIn(jittered)
        timer = setTimeout(() => {
          setStatus(Status.CONNECTING)
          connect()
        }, jittered)
      }
    }

    // Connects now instead of after the backoff (the user wants to sign in).
    const connectNow = () => {
      if (conn.current || connecting) return
      clearTimeout(timer)
      setReconnectIn(null)
      setStatus(Status.CONNECTING)
      connect()
    }

    actions.current = { beginSignIn, connectNow }
    connect()
    return () => {
      cancelled = true
      clearTimeout(timer)
      conn.current?.ws.close()
      actions.current = null
    }
  }, [addMessage, resetRoom, setOwnName])

  /**
   * Signs in to an account, or creates it. The password is used once and not
   * kept; with `remember` the derived keys stay in this browser's storage.
   * Progress is in `status` (SIGNING_IN, then CHATTING), a refusal in
   * `authError` and `error`.
   */
  const login = useCallback(({ name, password, create = false, remember = false }) => {
    if (!sodiumRef.current || attempt.current || !actions.current) return false
    stopped.current = false
    session.current = null
    userKey.current = null
    resetRoom()
    setError(null)
    setAuthError(0)
    setAutoSignIn(false)
    setMe('')
    if (!nameValid(name) || !password) {
      setAuthError(ERR.NAME_INVALID)
      setError(nameValid(name) ? 'Enter your password.' : NAME_RULES)
      return false
    }
    setOwnName(name)
    attempt.current = { name, password, create, remember, fromKeys: false, stage: 'queued' }
    setStatus(Status.SIGNING_IN)
    // Over the connection we have, or over the next one.
    if (!actions.current.beginSignIn()) actions.current.connectNow()
    return true
  }, [resetRoom, setOwnName])

  /** Forgets this device's sign-in (remembered and in-memory keys), leaves, back to the login screen. */
  const signOut = useCallback(() => {
    tryStorage(forgetSavedLogin)
    const a = attempt.current
    attempt.current = null
    if (a) {
      a.password = ''
      wipeKeys(sodiumRef.current, a.keys)
    }
    session.current = null
    userKey.current = null
    setOwnName('')
    resetRoom()
    setMe('')
    setError(null)
    setAuthError(0)
    setAutoSignIn(false)
    const c = conn.current
    if (c?.channel.established) {
      // The connection ends with the account; the next one is for the login screen.
      stopped.current = true
      setStatus(Status.CONNECTING)
      send({ type: FT.QUIT }, true)
      c.ws.close()
    } else {
      actions.current?.connectNow()
    }
  }, [resetRoom, send, setOwnName])

  // Forget indicators that were not refreshed in time (the sender may have
  // closed the tab mid-sentence).
  useEffect(() => {
    const timer = setInterval(() => {
      const now = Date.now()
      setTyping((t) => {
        const live = Object.entries(t).filter(([, expiry]) => expiry > now)
        return live.length === Object.keys(t).length ? t : Object.fromEntries(live)
      })
    }, 1000)
    return () => clearInterval(timer)
  }, [])

  /** Call on every input change: tells the others we are (still) typing. */
  const notifyTyping = useCallback((text) => {
    const sent = typingSent.current
    const now = Date.now()
    if (text.trim()) {
      if (!sent.active || now - sent.at > TYPING_RESEND_MS) {
        if (send({ type: FT.TYPING, active: true })) typingSent.current = { active: true, at: now }
      }
    } else if (sent.active) {
      send({ type: FT.TYPING, active: false })
      typingSent.current = { active: false, at: now }
    }
  }, [send])

  /** Sends a room message; `replyTo` is the server id of a quoted message. */
  const sendText = useCallback((text, replyTo = 0) => {
    const ok = send({ type: FT.MSG, text, replyTo })
    // The message itself ends "typing" for the others; just reset our state.
    if (ok) typingSent.current = { active: false, at: 0 }
    return ok
  }, [send])

  /** Sends an end-to-end encrypted private message. */
  const sendDm = useCallback((to, text) => {
    const key = peers.current.get(to)
    if (!key || !userKey.current) return false
    try {
      const { nonce, box } = seal(sodiumRef.current, userKey.current.privateKey, key, Date.now(), text)
      return send({ type: FT.DM, to, nonce, box })
    } catch (e) {
      setError(e.message)
      return false
    }
  }, [send])

  /** Safety number to compare with `name` out of band. */
  const safetyWith = useCallback((name) => {
    const key = peers.current.get(name)
    if (!key || !userKey.current) return null
    return safetyNumber(sodiumRef.current, userKey.current.publicKey, key)
  }, [])

  /** Adds (on) or removes our `emoji` reaction to message `id`. */
  const react = useCallback((id, emoji, on) => send({ type: FT.REACT, id, emoji, on }), [send])

  /** Asks for the page of messages before the oldest one we have. */
  const loadOlder = useCallback(() => {
    if (loadingOlder || !hasOlder || !oldestId.current) return false
    const ok = send({ type: FT.HISTORY_REQ, beforeId: oldestId.current, limit: HISTORY_PAGE })
    if (ok) setLoadingOlder(true)
    return ok
  }, [send, loadingOlder, hasOlder])

  const clearError = useCallback(() => {
    setError(null)
    setAuthError(0)
  }, [])

  // After the user confirmed out of band that the key change is legitimate.
  const trustNewServerKey = useCallback(() => {
    forgetPin(window.localStorage, window.location.host)
    window.location.reload()
  }, [])

  const pinned = pinnedFingerprint(window.localStorage, window.location.host)

  return {
    status, messages, users, me, error, authError, autoSignIn, serverFingerprint, pinnedFingerprint: pinned,
    reconnectIn, typing: Object.keys(typing), keyedPeers, login, signOut, sendText, sendDm, safetyWith,
    notifyTyping, clearError, trustNewServerKey, hasOlder, loadingOlder, loadOlder, reactions, react,
  }
}
