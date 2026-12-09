import { useEffect, useLayoutEffect, useRef, useState } from 'react'

import { Status, useChat } from './hooks/useChat'
import { useSettings } from './theme/useSettings'
import { wallpaperCss } from './theme/wallpapers'
import { alpha } from './theme/themes'
import { groupMessages } from './chat/groupMessages'
import { useUnread } from './chat/useUnread'
import Avatar from './components/Avatar'
import SettingsPanel from './components/SettingsPanel'
import EmojiPicker from './components/EmojiPicker'
import { nameColor } from './chat/names'
import { parseFormatting } from './chat/format'
import { NAME_MAX_LEN, TEXT_MAX_LEN } from './protocol/frame'
import './App.css'

const STATUS_TEXT = {
  [Status.CONNECTING]: 'Connecting securely…',
  [Status.READY]: 'Secure connection established',
  [Status.SIGNING_IN]: 'Signing in…',
  [Status.CHATTING]: 'Online',
  [Status.DISCONNECTED]: 'Disconnected',
  [Status.UNTRUSTED]: 'Server identity changed',
}

const formatTime = (ts) =>
  new Date(ts).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })

function Fingerprint({ value }) {
  return <code className="fingerprint">{value ?? '…'}</code>
}

function SecurityWarning({ expected, received, onTrust }) {
  return (
    <div className="security-warning" role="alert">
      <h2>Server identity has changed</h2>
      <p>
        The server presented a different key than the one remembered for this
        address. Someone may be intercepting the connection, or the server was
        reinstalled with a new key. The connection was refused.
      </p>
      <dl>
        <dt>Expected</dt>
        <dd><Fingerprint value={expected} /></dd>
        <dt>Received</dt>
        <dd><Fingerprint value={received} /></dd>
      </dl>
      <p>
        Only continue if the server operator confirms the new fingerprint (it is
        printed when the server starts).
      </p>
      <button type="button" className="danger" onClick={onTrust}>
        I verified it, trust the new key
      </button>
    </div>
  )
}

function SettingsButton({ onClick }) {
  return (
    <button type="button" className="icon settings-button" onClick={onClick}
            aria-label="Settings" title="Settings">⚙️</button>
  )
}

// The server does not check the length of a password, every client does.
// Counted in UTF-8 bytes, like the desktop app.
const PASSWORD_MIN = 8
const byteLength = (text) => new TextEncoder().encode(text).length

function LoginScreen({ status, error, autoSignIn, onLogin, onClearError, onOpenSettings }) {
  const [create, setCreate] = useState(false) // creating an account, or signing in
  const [name, setName] = useState('')
  const [password, setPassword] = useState('')
  const [repeat, setRepeat] = useState('')
  const [remember, setRemember] = useState(true)
  const nameInput = useRef(null)
  const passwordInput = useRef(null)

  // Locked until the secure connection is up, and again while signing in.
  const signingIn = autoSignIn || status === Status.SIGNING_IN
  const locked = autoSignIn || status !== Status.READY
  const valid = name.trim().length >= 2 && password.length > 0 &&
    (!create || (byteLength(password) >= PASSWORD_MIN && password === repeat))
  const canSubmit = !locked && valid

  // What is wrong with the form, before asking the server.
  const problem = create && password && byteLength(password) < PASSWORD_MIN
    ? `Use at least ${PASSWORD_MIN} characters for the password.`
    : create && repeat && password !== repeat ? 'The passwords differ.' : null
  const message = problem ?? (signingIn ? null : error)

  // A locked input cannot have the focus: give it when the form opens (to the
  // password after a failed attempt, the name is still there).
  useEffect(() => {
    if (locked) return
    const field = nameInput.current.value ? passwordInput : nameInput
    field.current.focus()
  }, [locked])

  const submit = (e) => {
    e.preventDefault()
    if (!canSubmit) return
    onLogin({ name: name.trim(), password, create, remember })
    setPassword('')
    setRepeat('')
  }

  const switchMode = () => {
    setCreate(!create)
    setRepeat('')
    onClearError()
  }

  return (
    <form className={`login-screen${signingIn ? ' signing-in' : ''}`} onSubmit={submit}>
      <div className="login-corner"><SettingsButton onClick={onOpenSettings} /></div>
      <h2>TCP Chat</h2>
      <p className={`status status-${status}`}>{STATUS_TEXT[autoSignIn ? Status.SIGNING_IN : status]}</p>
      <input
        type="text"
        name="username"
        ref={nameInput}
        value={name}
        maxLength={NAME_MAX_LEN}
        onChange={(e) => setName(e.target.value)}
        placeholder="Your name"
        autoComplete="username"
        disabled={locked}
      />
      <input
        type="password"
        name="password"
        ref={passwordInput}
        value={password}
        onChange={(e) => setPassword(e.target.value)}
        placeholder="Password"
        autoComplete={create ? 'new-password' : 'current-password'}
        disabled={locked}
      />
      {create && (
        <input
          type="password"
          name="repeat"
          value={repeat}
          onChange={(e) => setRepeat(e.target.value)}
          placeholder="Repeat the password"
          autoComplete="new-password"
          disabled={locked}
        />
      )}
      <label className="remember-row">
        <input type="checkbox" className="toggle" checked={remember} disabled={locked}
               onChange={(e) => setRemember(e.target.checked)} />
        <span>Keep me signed in</span>
      </label>
      <button type="submit" disabled={!canSubmit}>{create ? 'Create account' : 'Sign in'}</button>
      <button type="button" className="link" disabled={locked} onClick={switchMode}>
        {create ? 'I already have an account' : 'Create an account'}
      </button>
      {message && <p className="error">{message}</p>}
    </form>
  )
}

function UserList({ users, me, keyedPeers, dmTarget, onPick }) {
  return (
    <aside className="user-list">
      <h3>Online · {users.length}</h3>
      <ul>
        {[...users].sort((a, b) => a.localeCompare(b)).map((u) => {
          const canDm = u !== me && keyedPeers.includes(u)
          const body = (
            <>
              <span className="user-avatar"><Avatar name={u} size={32} /><span className="online-dot" /></span>
              <span className="user-name">{u}{u === me && <span className="you"> (you)</span>}</span>
              {canDm && <span className="lock" aria-hidden>🔒</span>}
            </>
          )
          return (
            <li key={u} className={u === dmTarget ? 'selected' : ''}>
              {canDm ? (
                <button type="button" className="user-row" title={`Private message to ${u}`}
                        onClick={() => onPick(u === dmTarget ? null : u)}>
                  {body}
                </button>
              ) : (
                <div className="user-row">{body}</div>
              )}
            </li>
          )
        })}
      </ul>
      {keyedPeers.length > 0 && <p className="hint">Click a 🔒 name for an encrypted private message.</p>}
    </aside>
  )
}

// Message text with **bold**, *italic*, `code` and links (never HTML).
function Formatted({ text }) {
  return parseFormatting(text).map((s, i) => {
    let node = s.text
    if (s.href) node = <a href={s.href} target="_blank" rel="noopener noreferrer">{node}</a>
    if (s.code) node = <code>{node}</code>
    if (s.italic) node = <em>{node}</em>
    if (s.bold) node = <strong>{node}</strong>
    return <span key={i}>{node}</span>
  })
}

const QUICK_REACTIONS = ['👍', '❤️', '😂', '😮', '😢', '🙏']

// One line of the quote, shown in replies and in the "Replying to" bar.
const oneLine = (text) => text.replace(/\s+/g, ' ')

function Reactions({ list, me, onToggle }) {
  return (
    <div className="reactions">
      {list.map((r) => {
        const mine = r.names.includes(me)
        const more = r.count - r.names.length
        const who = r.names.join(', ') + (more > 0 ? ` and ${more} more` : '')
        return (
          <button key={r.emoji} type="button" className={`reaction${mine ? ' mine' : ''}`} title={who}
                  aria-pressed={mine} onClick={() => onToggle(r.emoji, !mine)}>
            <span className="reaction-emoji">{r.emoji}</span> {r.count}
          </button>
        )
      })}
    </div>
  )
}

// Reply and react buttons shown when the pointer is over a message.
function MessageActions({ onReply, onReact }) {
  const [picking, setPicking] = useState(null) // null | 'quick' | 'all'
  const actions = useRef(null)
  const pick = (emoji) => {
    onReact(emoji)
    setPicking(null)
  }
  // The menu and the picker open above the buttons; near the top of the list
  // there is no room for that, so they open below instead.
  useLayoutEffect(() => {
    const popup = actions.current?.querySelector('.quick-reactions, .reaction-picker')
    const list = actions.current?.closest('.messages-box')
    if (!popup || !list) return
    popup.classList.remove('below')
    if (popup.getBoundingClientRect().top < list.getBoundingClientRect().top) popup.classList.add('below')
  }, [picking])
  return (
    <div className={`msg-actions${picking ? ' open' : ''}`} ref={actions}>
      <button type="button" className="icon" title="Reply" aria-label="Reply" onClick={onReply}>↩</button>
      <button type="button" className="icon" title="React" aria-label="React"
              onClick={() => setPicking((p) => (p ? null : 'quick'))}>😊</button>
      {picking === 'quick' && (
        <div className="quick-reactions" role="menu">
          {QUICK_REACTIONS.map((e) => (
            <button key={e} type="button" className="emoji" aria-label={e} onClick={() => pick(e)}>{e}</button>
          ))}
          <button type="button" className="emoji more" aria-label="More reactions"
                  onClick={() => setPicking('all')}>+</button>
        </div>
      )}
      {picking === 'all' && (
        <EmojiPicker className="reaction-picker" onPick={pick} onClose={() => setPicking(null)} />
      )}
    </div>
  )
}

// Scrolls to a quoted message (if it is loaded) and flashes it.
function showMessage(serverId) {
  const el = document.querySelector(`[data-sid="${serverId}"] .bubble`)
  if (!el) return
  el.scrollIntoView({ behavior: 'smooth', block: 'center' })
  el.classList.remove('flash')
  void el.offsetWidth // restart the animation
  el.classList.add('flash')
}

function Bubble({ item, me, reactions, onReply, onReact }) {
  const { m, first, last } = item
  const dm = m.kind === 'dm'
  const showName = first && !m.own && !dm
  // Replies and reactions need a stored room message.
  const actionable = !dm && m.serverId > 0
  const rowClass = ['msg-row', m.own ? 'own' : 'other', first && 'first', last && 'last',
                    m.history && 'history'].filter(Boolean).join(' ')
  const actions = actionable && (
    <MessageActions onReply={() => onReply(m)} onReact={(emoji) => onReact(m.serverId, emoji, true)} />
  )
  return (
    <div className={rowClass} data-sid={m.serverId || undefined}>
      {!m.own && (first ? <Avatar name={m.name} /> : <span className="avatar-spacer" />)}
      {m.own && actions}
      <div className="msg-col">
        <div className={`bubble${dm ? ' dm' : ''}`}>
          {showName && <div className="bubble-name" style={{ color: nameColor(m.name) }}>{m.name}</div>}
          {dm && <div className="bubble-dm">🔒 Private {m.own ? `to ${m.to}` : `from ${m.name}`}</div>}
          {m.replyTo && (
            <button type="button" className="bubble-quote" onClick={() => showMessage(m.replyTo.id)}
                    style={m.own ? undefined : { borderColor: nameColor(m.replyTo.name || '?') }}>
              <span className="bubble-quote-name"
                    style={m.own ? undefined : { color: nameColor(m.replyTo.name || '?') }}>
                {m.replyTo.name || 'Deleted message'}
              </span>
              <span className="bubble-quote-text">{oneLine(m.replyTo.text)}</span>
            </button>
          )}
          <span className="bubble-text"><Formatted text={m.text} /></span>
          <span className="bubble-time">{formatTime(m.ts)}</span>
        </div>
        {reactions?.length > 0 && (
          <Reactions list={reactions} me={me} onToggle={(emoji, on) => onReact(m.serverId, emoji, on)} />
        )}
      </div>
      {!m.own && actions}
    </div>
  )
}

// The wallpaper and its dimming are separate layers behind the messages so
// that blur applies to the picture only, never to the text.
function ChatBackground({ look }) {
  const { settings, palette, customWallpaper } = look
  const background = wallpaperCss(settings.wallpaper, palette, customWallpaper)
  if (!background) return null
  return (
    <>
      <div className="wallpaper" style={{
        background,
        filter: settings.blur ? `blur(${settings.blur}px)` : undefined,
        transform: settings.blur ? 'scale(1.08)' : undefined, // hide blurred edges
      }} />
      <div className="wallpaper-dim" style={{ background: alpha(palette.bg, settings.dim) }} />
    </>
  )
}

// Messages scroll; older pages are loaded when the user nears the top.
function MessageList({ messages, hasOlder, loadingOlder, onLoadOlder, me, reactions, onReply, onReact }) {
  const box = useRef(null)
  const atBottom = useRef(true)
  const firstId = useRef(null)
  const lastId = useRef(null)
  const anchor = useRef(null) // distance from the bottom when an older page was asked for

  const loadOlder = () => {
    const el = box.current
    if (!el || !onLoadOlder()) return
    anchor.current = el.scrollHeight - el.scrollTop
  }

  const onScroll = () => {
    const el = box.current
    atBottom.current = el.scrollHeight - el.scrollTop - el.clientHeight < 40
    if (el.scrollTop < 80 && hasOlder && !loadingOlder) loadOlder()
  }

  useLayoutEffect(() => {
    const el = box.current
    if (!el) return
    const first = messages[0]?.id ?? null
    const last = messages.at(-1)
    if (anchor.current !== null && first !== firstId.current) {
      // An older page went in above: keep the same messages in view.
      el.scrollTop = el.scrollHeight - anchor.current
      anchor.current = null
    } else if (last && last.id !== lastId.current && (atBottom.current || last.own)) {
      // Follow new messages, unless the user scrolled up to read.
      el.scrollTo({ top: el.scrollHeight, behavior: lastId.current === null ? 'auto' : 'smooth' })
    }
    firstId.current = first
    lastId.current = last?.id ?? null
  }, [messages])

  // The box gets shorter when a bar opens below it (reply, private
  // message): stay at the bottom if that is where the user was.
  useEffect(() => {
    const el = box.current
    if (!el || typeof ResizeObserver === 'undefined') return
    const ro = new ResizeObserver(() => {
      if (atBottom.current) el.scrollTop = el.scrollHeight
    })
    ro.observe(el)
    return () => ro.disconnect()
  }, [])

  const items = groupMessages(messages)
  return (
    <div className="messages-box" ref={box} onScroll={onScroll}>
      {hasOlder ? (
        <div className="history-top">
          <button type="button" className="link" disabled={loadingOlder} onClick={loadOlder}>
            {loadingOlder ? 'Loading…' : 'Load earlier messages'}
          </button>
        </div>
      ) : hasOlder === false && (
        <div className="history-top"><span>This is the beginning of the chat</span></div>
      )}
      {items.map((it) => {
        if (it.type === 'date') return <div key={it.key} className="day-separator"><span>{it.label}</span></div>
        if (it.type === 'line')
          return (
            <div key={it.m.id} className={`system-line${it.m.kind === 'error' ? ' error-line' : ''}`}>
              <span>{it.m.text}</span>
            </div>
          )
        return <Bubble key={it.m.id} item={it} me={me} reactions={reactions[it.m.serverId]}
                       onReply={onReply} onReact={onReact} />
      })}
    </div>
  )
}

function typingText(names) {
  if (names.length === 0) return '\u00a0' // keep the line's height
  if (names.length === 1) return `${names[0]} is typing…`
  if (names.length === 2) return `${names[0]} and ${names[1]} are typing…`
  return `${names.length} people are typing…`
}

function ChatScreen({ status, me, messages, users, typing, keyedPeers, error, reconnectIn,
                      onSend, onSendDm, safetyWith, onTyping, onDismissError, onOpenSettings, look,
                      history, reactions, onReact }) {
  const [input, setInput] = useState('')
  const [replyTo, setReplyTo] = useState(null) // the message being answered
  const [dmTarget, setDmTarget] = useState(null)
  const [emojiOpen, setEmojiOpen] = useState(false)
  const inputRef = useRef(null)
  // The person may have left (or lost their key) since we picked them.
  const target = dmTarget && keyedPeers.includes(dmTarget) ? dmTarget : null

  const submit = (e) => {
    e.preventDefault()
    const text = input.trim()
    if (!text) return
    if (target ? onSendDm(target, text) : onSend(text, replyTo?.serverId ?? 0)) {
      setInput('')
      setReplyTo(null)
    }
  }

  const startReply = (m) => {
    setDmTarget(null) // replies are for room messages
    setReplyTo(m)
    requestAnimationFrame(() => inputRef.current?.focus())
  }

  const online = status === Status.CHATTING

  const changeInput = (value) => {
    setInput(value)
    if (!target) onTyping(value) // never announce typing a DM
  }

  // Puts the emoji where the cursor is, then puts the cursor after it.
  const insertEmoji = (emoji) => {
    const el = inputRef.current
    const start = el?.selectionStart ?? input.length
    const end = el?.selectionEnd ?? start
    changeInput(input.slice(0, start) + emoji + input.slice(end))
    requestAnimationFrame(() => {
      el?.focus()
      el?.setSelectionRange(start + emoji.length, start + emoji.length)
    })
  }

  return (
    <div className="chat-layout">
      <div className="chat-container">
        <header className="header">
          <span className="room-icon" aria-hidden>#</span>
          <div className="header-titles">
            <h1>TCP Chat</h1>
            <p className={`status status-${status}`}>
              {STATUS_TEXT[status]} · {users.length} online · signed in as {me}
              {status === Status.DISCONNECTED && reconnectIn !== null &&
                ` · retrying in ${Math.ceil(reconnectIn / 1000)}s`}
            </p>
          </div>
          <SettingsButton onClick={onOpenSettings} />
        </header>

        {error && (
          <div className="error-banner" role="alert">
            <span>{error}</span>
            <button type="button" onClick={onDismissError} aria-label="Dismiss">×</button>
          </div>
        )}

        <div className={`chat-area${look.settings.wallpaper !== 'none' ? ' has-wallpaper' : ''}`}>
          <ChatBackground look={look} />
          <MessageList messages={messages} hasOlder={history.hasOlder}
                       loadingOlder={history.loadingOlder} onLoadOlder={history.loadOlder}
                       me={me} reactions={reactions} onReply={startReply} onReact={onReact} />
          <div className="typing" aria-live="polite">{typingText(typing)}</div>
        </div>

        {target && (
          <div className="dm-banner">
            <span>
              🔒 Private message to <strong>{target}</strong>, end-to-end encrypted.
              Safety number <code>{safetyWith(target)}</code>
            </span>
            <button type="button" onClick={() => setDmTarget(null)} aria-label="Back to the room">×</button>
          </div>
        )}

        {replyTo && !target && (
          <div className="reply-bar">
            <div className="reply-bar-body">
              <div className="reply-bar-title">Replying to {replyTo.name}</div>
              <div className="reply-bar-text">{oneLine(replyTo.text)}</div>
            </div>
            <button type="button" className="icon" onClick={() => setReplyTo(null)} aria-label="Cancel reply">×</button>
          </div>
        )}

        <form onSubmit={submit} className="input-form">
          {emojiOpen && <EmojiPicker onPick={insertEmoji} onClose={() => setEmojiOpen(false)} />}
          <button type="button" className="icon emoji-button" aria-label="Emoji" title="Emoji"
                  disabled={!online} onClick={() => setEmojiOpen((o) => !o)}>😊</button>
          <input
            ref={inputRef}
            type="text"
            value={input}
            maxLength={TEXT_MAX_LEN}
            onChange={(e) => changeInput(e.target.value)}
            onKeyDown={(e) => { if (e.key === 'Escape') setReplyTo(null) }}
            placeholder={target ? `Private message to ${target}…` : 'Type a message…'}
            disabled={!online}
          />
          <button type="submit" disabled={!online || !input.trim()}>Send</button>
        </form>
      </div>
      <UserList users={users} me={me} keyedPeers={keyedPeers} dmTarget={target} onPick={setDmTarget} />
    </div>
  )
}

export default function App() {
  const chat = useChat()
  const look = useSettings() // also applies the saved theme
  const [settingsOpen, setSettingsOpen] = useState(false)
  useUnread(chat.messages, chat.me, look.settings.notifications)
  const openSettings = () => setSettingsOpen(true)
  const panel = settingsOpen && (
    <SettingsPanel settings={look.settings} update={look.update} palette={look.palette}
                   customWallpaper={look.customWallpaper} setCustomWallpaper={look.setCustomWallpaper}
                   serverFingerprint={chat.serverFingerprint} me={chat.me} onSignOut={chat.signOut}
                   onClose={() => setSettingsOpen(false)} />
  )

  if (chat.status === Status.UNTRUSTED) {
    return (
      <SecurityWarning expected={chat.pinnedFingerprint} received={chat.serverFingerprint}
                       onTrust={chat.trustNewServerKey} />
    )
  }

  // Stay on the chat screen while a dropped connection is being restored.
  const inRoom = Boolean(chat.me) && chat.status !== Status.READY && !chat.autoSignIn

  return (
    <>
      {inRoom ? (
        <ChatScreen status={chat.status} me={chat.me} messages={chat.messages} users={chat.users}
                    typing={chat.typing} keyedPeers={chat.keyedPeers} error={chat.error}
                    reconnectIn={chat.reconnectIn} onSend={chat.sendText} onSendDm={chat.sendDm}
                    safetyWith={chat.safetyWith} onTyping={chat.notifyTyping}
                    onDismissError={chat.clearError} onOpenSettings={openSettings} look={look}
                    history={{ hasOlder: chat.hasOlder, loadingOlder: chat.loadingOlder,
                               loadOlder: chat.loadOlder }}
                    reactions={chat.reactions} onReact={chat.react} />
      ) : (
        <LoginScreen status={chat.status} error={chat.error} autoSignIn={chat.autoSignIn}
                     onLogin={chat.login} onClearError={chat.clearError} onOpenSettings={openSettings} />
      )}
      {panel}
    </>
  )
}
