// Browser smoke test: the real C server serves the built web client, and
// headless Firefox loads it, creates an account, chats, signs out and signs
// in again.
//
//   npm run build && npm run ui
//   SCREENSHOT=chat.png npm run ui     # also save a screenshot
//
// Needs Firefox and ../Backend/bin/server (run `make` in Backend).

import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'

import { launchFirefox } from './firefox.mjs'

const here = dirname(fileURLToPath(import.meta.url))
const SERVER = join(here, '../../Backend/bin/server')
const DIST = join(here, '../dist')
const WS_PORT = 19080 + Math.floor(Math.random() * 1000)

if (!existsSync(join(DIST, 'index.html'))) {
  console.error('dist/ is missing: run `npm run build` first')
  process.exit(2)
}

const work = mkdtempSync(join(tmpdir(), 'tcpchat-ui-'))
// A high rate limit: the test sends 60 messages in a row. No account quota and
// no database file: the accounts the test creates live as long as the server.
const server = spawn(SERVER, ['-p', String(WS_PORT + 1000), '-w', String(WS_PORT), '-d', DIST, '-r', '100',
                              '-A', '0', '-s', ':memory:'],
                     { cwd: work })
let log = ''
server.stdout.on('data', (d) => { log += d })
await new Promise((resolve) => setTimeout(resolve, 400))

const ff = await launchFirefox()
let failed = false
const step = async (name, fn) => {
  if (failed) return
  try {
    await fn()
    console.log(`  PASS ${name}`)
  } catch (e) {
    failed = true
    console.log(`  FAIL ${name}\n       ${e.message}`)
  }
}

const textOf = (sel) => `(document.querySelector('${sel}')?.textContent ?? '')`

// The login screen.
const NAME = '.login-screen [name=username]'
const PASSWORD = '.login-screen [name=password]'
const REPEAT = '.login-screen [name=repeat]'
const REMEMBER = '.login-screen input.toggle'
const SUBMIT = '.login-screen button[type=submit]'
const MODE = '.login-screen button.link'
const SECRET = 'correct horse battery'

// Creates the account (or signs in) on the login screen of `page` and waits
// until the chat is online. "Keep me signed in" is off unless asked for: the
// tabs share localStorage, and a remembered account would sign itself in
// again in the next tab and push this one out.
async function signIn(page, name, { create = false, remember = false } = {}) {
  // The form is locked until the secure connection is up, and a click on a
  // locked control does nothing: wait until it is open.
  await page.waitFor(`document.querySelector('${NAME}')?.disabled === false`)
  if (await page.eval(`!!document.querySelector('${REPEAT}')`) !== create) await page.click(MODE)
  await page.type(NAME, name)
  await page.type(PASSWORD, SECRET)
  if (create) {
    await page.waitFor(`!!document.querySelector('${REPEAT}')`)
    await page.type(REPEAT, SECRET)
  }
  assert.equal(await page.eval(`document.querySelector('${REMEMBER}').checked`), true, 'on by default')
  if (!remember) await page.click(REMEMBER)
  // A click on a disabled button does nothing, so wait for the form to be valid.
  await page.waitFor(`!document.querySelector('${SUBMIT}').disabled`)
  await page.click(SUBMIT)
  // Deriving the keys (Argon2id) takes a moment, longer on a slow machine.
  await page.waitFor(`${textOf('.status')}.includes('Online')`, 20000)
}

await step('page loads and completes the secure handshake', async () => {
  await ff.goto(`http://127.0.0.1:${WS_PORT}/`)
  await ff.waitFor(`document.querySelector('.status')?.textContent.includes('Secure connection')`)
})

await step('the large libsodium bundle was served compressed', async () => {
  assert.match(log, /GET \/assets\/libsodium[^ ]*\.js 200 \(\d+ bytes, (br|gzip)\)/)
})

await step('the form checks the password before asking the server', async () => {
  const state = (sel) => ff.eval(`(() => { const e = document.querySelector('${sel}')
    return e ? [e.textContent, e.disabled].join('|') : null })()`)
  assert.equal(await state(SUBMIT), 'Sign in|true', 'nothing typed yet')
  await ff.type(NAME, 'Ayşe')
  await ff.type(PASSWORD, 'short')
  await ff.waitFor(`!document.querySelector('${SUBMIT}').disabled`)

  await ff.click(MODE)
  await ff.waitFor(`!!document.querySelector('${REPEAT}')`)
  assert.equal(await state(SUBMIT), 'Create account|true')
  assert.equal(await ff.eval(textOf('.login-screen .error')), 'Use at least 8 characters for the password.')

  await ff.type(PASSWORD, SECRET)
  await ff.type(REPEAT, SECRET + '!')
  await ff.waitFor(`${textOf('.login-screen .error')} === 'The passwords differ.'`)
  assert.equal(await state(SUBMIT), 'Create account|true')

  await ff.click(MODE) // back to signing in: no repeat field, no error
  await ff.waitFor(`!document.querySelector('${REPEAT}')`)
  assert.equal(await state(SUBMIT), 'Sign in|false')
  assert.equal(await ff.eval(`!!document.querySelector('.login-screen .error')`), false)
})

await step('creates an account with a Turkish name and joins the chat', async () => {
  await signIn(ff, 'Ayşe', { create: true })
  assert.equal(await ff.eval(`document.querySelector('.user-list .user-name')?.textContent`), 'Ayşe (you)')
})

await step('a sent message comes back from the server', async () => {
  await ff.type('.input-form input', 'Merhaba <b>dünya</b>')
  await ff.click('.input-form button[type=submit]')
  await ff.waitFor(`[...document.querySelectorAll('.msg-row.own .bubble')].some(e => e.textContent.includes('dünya'))`)
  // Rendered as text, never as HTML.
  assert.equal(await ff.eval(`!!document.querySelector('.bubble b')`), false)
})

await step('message formatting is rendered, links open safely', async () => {
  await ff.type('.input-form input', '**kalın** ve `kod` https://example.com/a')
  await ff.click('.input-form button[type=submit]')
  await ff.waitFor(`!!document.querySelector('.bubble-text strong')`)
  assert.equal(await ff.eval(`document.querySelector('.bubble-text strong').textContent`), 'kalın')
  assert.equal(await ff.eval(`document.querySelector('.bubble-text code').textContent`), 'kod')
  const link = await ff.eval(`(() => { const a = document.querySelector('.bubble-text a')
    return [a.getAttribute('href'), a.target, a.rel].join(' ') })()`)
  assert.equal(link, 'https://example.com/a _blank noopener noreferrer')
})

let other
await step('a second tab sees "is typing" while the first one types', async () => {
  other = await ff.newPage()
  await other.goto(`http://127.0.0.1:${WS_PORT}/`)
  await other.waitFor(`${textOf('.status')}.includes('Secure connection')`)
  await signIn(other, 'Mehmet', { create: true })

  await ff.type('.input-form input', 'yazıyorum')
  await other.waitFor(`${textOf('.typing')}.includes('Ayşe is typing')`)
})

await step('the indicator disappears when the message is sent', async () => {
  await ff.click('.input-form button[type=submit]')
  await other.waitFor(`[...document.querySelectorAll('.msg-row.other .bubble')].some(e => e.textContent.includes('yazıyorum'))`)
  await other.waitFor(`!${textOf('.typing')}.includes('typing')`)
})

await step('a private message reaches only its recipient, marked as encrypted', async () => {
  // Mehmet picks Ayşe in the user list and writes to her.
  await other.waitFor(`!!document.querySelector('button.user-row')`)
  await other.click('button.user-row')
  await other.waitFor(`${textOf('.dm-banner')}.includes('Ayşe')`)
  await other.type('.input-form input', 'sadece sana')
  await other.click('.input-form button[type=submit]')

  await ff.waitFor(`[...document.querySelectorAll('.bubble.dm')].some(e =>
    e.textContent.includes('sadece sana') && e.textContent.includes('Private from Mehmet'))`)
  await other.waitFor(`[...document.querySelectorAll('.msg-row.own .bubble.dm')].some(e =>
    e.textContent.includes('Private to Ayşe'))`)
  assert.ok(!log.includes('sadece sana'), 'the server must not see the text')
})

await step('both sides show the same safety number', async () => {
  await ff.click('button.user-row')
  await ff.waitFor(`!!document.querySelector('.dm-banner code')`)
  const a = await ff.eval(`document.querySelector('.dm-banner code').textContent`)
  const b = await other.eval(`document.querySelector('.dm-banner code').textContent`)
  assert.match(a, /^(\d{5} ){7}\d{5}$/)
  assert.equal(a, b)
})

const cssVar = (page, name) => page.eval(`getComputedStyle(document.documentElement).getPropertyValue('${name}').trim()`)
const closeSettings = (page) => page.eval(`document.querySelector('.settings-backdrop')?.click(), true`)

await step('the emoji picker inserts at the cursor', async () => {
  await ff.type('.input-form input', 'selam ')
  await ff.click('.emoji-button')
  await ff.waitFor(`!!document.querySelector('.emoji-picker')`)
  await ff.click('.emoji-picker button.emoji')
  assert.equal(await ff.eval(`document.querySelector('.input-form input').value`), 'selam 😀')
})

await step('a theme picked in the settings is applied', async () => {
  await ff.click('.settings-button')
  await ff.waitFor(`!!document.querySelector('.settings-panel')`)
  await ff.eval(`[...document.querySelectorAll('.theme-card')].find(c => c.textContent.includes('Ocean')).click(), true`)
  assert.equal(await cssVar(ff, '--accent'), '#14b8a6')
  assert.equal(await ff.eval(`document.documentElement.dataset.theme`), 'ocean')
})

await step('a built-in wallpaper and an uploaded image become the background', async () => {
  await ff.eval(`[...document.querySelectorAll('.wallpaper-swatch')].find(c => c.title === 'Dots').click(), true`)
  await ff.waitFor(`!!document.querySelector('.chat-area.has-wallpaper .wallpaper')`)

  // A tiny 2x2 PNG to upload.
  const png = join(work, 'wall.png')
  writeFileSync(png, Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAFklEQVR4nGP4z8DwHwyBNAMDAwMDAwD1mAj4dW9y0QAAAABJRU5ErkJggg==', 'base64'))
  await ff.setFiles('.wallpaper-actions input[type=file]', [png])
  await ff.waitFor(`(document.querySelector('.wallpaper')?.style.background ?? '').includes('data:image/jpeg')`)
})

await step('text size and compact mode are applied', async () => {
  await ff.eval(`document.querySelector('.segmented button:last-child').click(), true`)
  await ff.eval(`document.querySelectorAll('.settings-panel input.toggle')[0].click(), true`)
  assert.equal(await ff.eval(`document.documentElement.dataset.fontSize`), 'large')
  assert.equal(await ff.eval(`document.documentElement.dataset.compact`), 'true')
  await closeSettings(ff)
})

if (process.env.SCREENSHOT && !failed) await ff.screenshot(process.env.SCREENSHOT)

await step('settings survive a reload', async () => {
  await other.goto(`http://127.0.0.1:${WS_PORT}/`) // the second tab shares localStorage
  await other.waitFor(`document.documentElement.dataset.theme === 'ocean'`)
  assert.equal(await other.eval(`document.documentElement.dataset.fontSize`), 'large')
  const saved = await other.eval(`JSON.parse(localStorage.getItem('tcpchat.settings')).wallpaper`)
  assert.equal(saved, 'custom')
})

await step('scrolling to the top loads older messages', async () => {
  // 60 more messages: a newcomer gets the last 50 and can load the rest.
  for (let i = 1; i <= 60; i++) {
    await ff.type('.input-form input', `yığın ${i}`)
    await ff.click('.input-form button[type=submit]')
  }
  await ff.waitFor(`[...document.querySelectorAll('.bubble-text')].some(e => e.textContent === 'yığın 60')`)

  await other.waitFor(`${textOf('.status')}.includes('Secure connection')`)
  await signIn(other, 'Mehmet') // the account exists since the reload
  await other.waitFor(`${textOf('.history-top')}.includes('Load earlier messages')`)
  const bubbles = `document.querySelectorAll('.bubble').length`
  assert.equal(await other.eval(bubbles), 50)

  await other.eval(`(document.querySelector('.messages-box').scrollTop = 0, true)`)
  await other.waitFor(`${textOf('.history-top')}.includes('beginning of the chat')`)
  assert.ok(await other.eval(bubbles) > 50)
  assert.match(await other.eval(`document.querySelector('.bubble-text').textContent`), /Merhaba/)
  // The view stays on what was being read instead of jumping to the top.
  assert.ok(await other.eval(`document.querySelector('.messages-box').scrollTop`) > 100)
})

await step('a reply quotes its message and reactions reach both tabs', async () => {
  // Mehmet (second tab) answers Ayşe's last message...
  await other.eval(`([...document.querySelectorAll('.msg-row')].findLast(r =>
    r.textContent.includes('yığın 60')).querySelector('button[title=Reply]').click(), true)`)
  await other.waitFor(`${textOf('.reply-bar')}.includes('Replying to Ayşe')`)
  await other.type('.input-form input', 'cevabım bu')
  await other.click('.input-form button[type=submit]')
  const reply = `[...document.querySelectorAll('.msg-row')].findLast(r => r.textContent.includes('cevabım bu'))`
  await ff.waitFor(`(${reply}?.querySelector('.bubble-quote')?.textContent ?? '').includes('yığın 60')`)
  assert.equal(await other.eval(`!!document.querySelector('.reply-bar')`), false, 'the bar closes after sending')

  // ...and Ayşe reacts to the reply.
  await ff.eval(`(${reply}.querySelector('button[title=React]').click(), true)`)
  await ff.eval(`([...${reply}.querySelectorAll('.quick-reactions button')].find(b => b.textContent === '👍').click(), true)`)
  await other.waitFor(`(${reply}?.querySelector('.reaction')?.textContent ?? '').includes('👍 1')`)
  assert.equal(await other.eval(`${reply}.querySelector('.reaction').title`), 'Ayşe')
  assert.equal(await ff.eval(`${reply}.querySelector('.reaction').classList.contains('mine')`), true)

  // Clicking her own chip takes it back.
  await ff.eval(`(${reply}.querySelector('.reaction').click(), true)`)
  await other.waitFor(`!${reply}.querySelector('.reaction')`)
})

await step('Sign out in the settings returns to the login screen', async () => {
  await ff.click('.settings-button')
  await ff.waitFor(`!!document.querySelector('.settings-panel')`)
  assert.match(await ff.eval(textOf('.settings-panel')), /Signed in as Ayşe/)
  await ff.eval(`([...document.querySelectorAll('.settings-panel button.link')]
    .find(b => b.textContent === 'Sign out').click(), true)`)
  await ff.waitFor(`!document.querySelector('.settings-panel') && !!document.querySelector('${NAME}')`)
  assert.equal(await ff.eval(`!!document.querySelector('.user-list')`), false)
  await ff.waitFor(`${textOf('.status')}.includes('Secure connection')`)
})

await step('a wrong password is refused with the server\'s message', async () => {
  await ff.type(NAME, 'Ayşe')
  await ff.type(PASSWORD, 'not the password')
  await ff.waitFor(`!document.querySelector('${SUBMIT}').disabled`)
  await ff.click(SUBMIT)
  await ff.waitFor(`${textOf('.login-screen .error')}.includes('Wrong name or password')`)
  assert.equal(await ff.eval(`document.querySelector('${PASSWORD}').value`), '', 'the password field is cleared')
  assert.equal(await ff.eval(`!!document.querySelector('.user-list')`), false)
})

await step('signing in again with the password works, and a reload keeps the sign-in', async () => {
  await ff.waitFor(`${textOf('.status')}.includes('Secure connection')`)
  await signIn(ff, 'Ayşe', { remember: true })
  assert.equal(await ff.eval(`document.querySelector('.user-list .user-name')?.textContent`), 'Ayşe (you)')

  // Remembered: the page signs in by itself, without the password.
  await ff.goto(`http://127.0.0.1:${WS_PORT}/`)
  await ff.waitFor(`${textOf('.status')}.includes('Online')`, 20000)
  assert.match(await ff.eval(textOf('.status')), /signed in as Ayşe/)
})

await ff.close()
server.kill('SIGINT')
await new Promise((resolve) => server.on('exit', resolve))
rmSync(work, { recursive: true, force: true })

if (failed) {
  console.log('\nserver log:\n' + log)
  process.exit(1)
}
console.log('  browser smoke test passed')
