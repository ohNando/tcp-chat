import { test } from 'node:test'
import assert from 'node:assert/strict'
import sodiumModule from 'libsodium-wrappers-sumo'

import {
  nameCanonical, nameCanonicalBytes, nameEqual, nameValid, deriveKeys, keysFromSeed, wipeKeys, sign, backupSeal,
  backupOpen, dmKeyFromSecret, loadSavedLogin, saveLogin, forgetSavedLogin, hasSavedLogin,
  SALT_BYTES, BACKUP_BYTES, SIG_BYTES,
} from './account.js'

await sodiumModule.ready
const sodium = sodiumModule
const hex = (b) => sodium.to_hex(b)
const bytes = (n, f) => Uint8Array.from({ length: n }, (_, i) => f(i))

// The same vector is checked by the C tests (Backend/tests/test_account.c).
const PASSWORD = 'correct horse battery staple'
const salt = bytes(SALT_BYTES, (i) => i)
const binding = bytes(32, (i) => 0xa0 + i)
const VECTOR_AUTH_PK = 'a022eceddf3390ad06d35c17ffe4cb382fa62a94f261779131682270c055ef64'
const VECTOR_SIG = 'de90186b679871507704e4530e30326872a9ac5e82b0b096b3145502d095e0cc532b83577295ce11989e88eb0305ade9' +
                   '9c08d75407155cc6143033279782eb01'
const VECTOR_BACKUP = '060606060606060606060606060606060606060606060606968b42b75693e080ddb3e2009112318d47971cf7ac45d54c' +
                      '4355a6c526f1c93294e5778b2bad02b0cea86493c2d6055a'

// Computed with the C server's name_canonical (Backend/src/validate.c): input, canonical form as hex of UTF-8 bytes.
const CANONICAL = [
  ['I', '69'],
  ['İ', '69'],
  ['ı', '69'],
  ['i', '69'],
  ['ALİ', '616c69'],
  ['ali', '616c69'],
  ['Ali', '616c69'],
  ['ALI', '616c69'],
  ['Alı', '616c69'],
  ['ALı', '616c69'],
  ['Ä', 'c3a4'],
  ['Ö', 'c3b6'],
  ['Ü', 'c3bc'],
  ['ß', 'c39f'],
  ['ÄÖÜ', 'c3a4c3b6c3bc'],
  ['äöü', 'c3a4c3b6c3bc'],
  ['Œ', 'c593'],
  ['œ', 'c593'],
  ['Ł', 'c582'],
  ['ł', 'c582'],
  ['Ş', 'c59f'],
  ['ş', 'c59f'],
  ['Ğ', 'c49f'],
  ['ğ', 'c49f'],
  ['ÿ', 'c3bf'],
  ['Ÿ', 'c3bf'],
  ['Şükrü', 'c59fc3bc6b72c3bc'],
  ['ŞÜKRÜ', 'c59fc3bc6b72c3bc'],
  ['ÇAĞRI', 'c3a761c49f7269'],
  ['çağrı', 'c3a761c49f7269'],
  ['Ç', 'c3a7'],
  ['À', 'c3a0'],
  ['Þ', 'c3be'],
  ['þ', 'c3be'],
  ['×', 'c397'],
  ['÷', 'c3b7'],
  ['Ā', 'c481'],
  ['ā', 'c481'],
  ['Ĳ', 'c4b3'],
  ['ĳ', 'c4b3'],
  ['Ĺ', 'c4ba'],
  ['ĺ', 'c4ba'],
  ['Ň', 'c588'],
  ['ň', 'c588'],
  ['Ŋ', 'c58b'],
  ['ŋ', 'c58b'],
  ['Ŷ', 'c5b7'],
  ['ŷ', 'c5b7'],
  ['Ź', 'c5ba'],
  ['ź', 'c5ba'],
  ['Ž', 'c5be'],
  ['ž', 'c5be'],
  ['ſ', 'c5bf'],
  ['Mixed_Case-1.x', '6d697865645f636173652d312e78'],
  ['BOB.Smith_42', '626f622e736d6974685f3432'],
  ['中', 'e4b8ad'],
  ['中文', 'e4b8ade69687'],
  ['ABC中DEF', '616263e4b8ad646566'],
  ['😀', 'f09f9880'],
  ['A😀B', '61f09f988062'],
  ['Ω', 'cea9'],
  ['ω', 'cf89'],
  ['Ж', 'd096'],
  ['ж', 'd0b6'],
  ['€UR', 'e282ac7572'],
  ['ǅ', 'c785'],
  ['Ǆ', 'c784'],
  ['Ɓ', 'c681'],
]

const keys = deriveKeys(sodium, PASSWORD, salt) // Argon2id, 128 MiB: once for the whole file

test('keys, signature and backup match the C test vector', () => {
  assert.equal(hex(keys.authPk), VECTOR_AUTH_PK)
  assert.equal(hex(sign(sodium, keys, binding, 'Şükrü')), VECTOR_SIG)
  const backup = backupSeal(sodium, keys.backupKey, new Uint8Array(32).fill(5), new Uint8Array(24).fill(6))
  assert.equal(backup.length, BACKUP_BYTES)
  assert.equal(hex(backup), VECTOR_BACKUP)
})

test('the same password gives the same keys, another one does not', () => {
  const again = deriveKeys(sodium, PASSWORD, salt)
  assert.deepEqual(again.authPk, keys.authPk)
  assert.deepEqual(again.backupKey, keys.backupKey)
  const other = deriveKeys(sodium, 'correct horse battery stapler', salt)
  assert.notDeepEqual(other.authPk, keys.authPk)
  assert.notDeepEqual(keys.backupKey, keys.authSeed) // two different subkeys
})

test('remembered seed signs exactly like the password-derived keys', () => {
  const r = keysFromSeed(sodium, keys.authSeed)
  assert.deepEqual(r.authPk, keys.authPk)
  assert.deepEqual(sign(sodium, r, binding, 'Şükrü'), sign(sodium, keys, binding, 'Şükrü'))
  wipeKeys(sodium, r) // must not touch the caller's seed
  assert.notDeepEqual(keys.authSeed, new Uint8Array(32))
})

test('a login signature is for one name on one connection', () => {
  const sig = sign(sodium, keys, binding, 'Şükrü')
  assert.equal(sig.length, SIG_BYTES)
  const check = (s, b, name) =>
    sodium.crypto_sign_verify_detached(s, Uint8Array.from([...new TextEncoder().encode('TCHT-login-v1'), ...b,
                                                           ...nameCanonicalBytes(name)]), keys.authPk)
  assert.ok(check(sig, binding, 'ŞÜKRÜ'), 'the same name in another case')
  assert.ok(!check(sig, binding, 'Sukru'), 'another name')
  const other = binding.slice()
  other[31] ^= 1
  assert.ok(!check(sig, other, 'Şükrü'), 'replayed on another connection')
  // I, İ, ı and i are one letter: the signature must be the same
  assert.deepEqual(sign(sodium, keys, binding, 'ALİ'), sign(sodium, keys, binding, 'alı'))
})

test('the backup opens only with the right password and an intact box', () => {
  const dm = sodium.crypto_box_keypair()
  const backup = backupSeal(sodium, keys.backupKey, dm.privateKey)
  assert.deepEqual(backupOpen(sodium, keys.backupKey, backup), dm.privateKey)
  const wrong = deriveKeys(sodium, 'wrong password', salt)
  assert.equal(backupOpen(sodium, wrong.backupKey, backup), null)
  const damaged = backup.slice()
  damaged[40] ^= 1
  assert.equal(backupOpen(sodium, keys.backupKey, damaged), null)
  assert.equal(backupOpen(sodium, keys.backupKey, backup.subarray(1)), null)
  // the public key is derived from the secret one, as in account_backup_open()
  assert.deepEqual(dmKeyFromSecret(sodium, dm.privateKey).publicKey, dm.publicKey)
})

test('canonical names are the same as the C server computes', () => {
  for (const [name, expected] of CANONICAL) assert.equal(hex(nameCanonicalBytes(name)), expected, name)
})

test('Turkish and Latin names fold like the server', () => {
  for (const n of ['ALİ', 'ali', 'Ali', 'ALI', 'Alı', 'ALı']) assert.equal(nameCanonical(n), 'ali', n)
  assert.ok(nameEqual('ÇAĞRI', 'çağrı'))
  assert.ok(nameEqual('ŞÜKRÜ', 'şükrü'))
  assert.ok(nameEqual('Ÿ', 'ÿ'))
  assert.ok(!nameEqual('ß', 'ss'))
  assert.equal(nameCanonical('中文'), '中文') // 3-byte characters are kept
  assert.equal(nameCanonical('A😀B'), 'a😀b') // and 4-byte ones
})

test('name rules match name_valid()', () => {
  for (const ok of ['ab', 'Ali_1.x-y', 'Şükrü', '中文', 'x'.repeat(24)]) assert.ok(nameValid(ok), ok)
  for (const bad of ['a', '', 'x'.repeat(25), 'a b', 'a!', 'a\u0001b']) assert.ok(!nameValid(bad), JSON.stringify(bad))
  assert.ok(!nameValid('ş'.repeat(13)), 'the limit counts bytes')
})

test('a remembered sign-in is stored and forgotten again', () => {
  const data = new Map()
  const storage = {
    getItem: (k) => data.get(k) ?? null, setItem: (k, v) => data.set(k, v), removeItem: (k) => data.delete(k),
  }
  assert.equal(hasSavedLogin(storage), false)
  assert.equal(loadSavedLogin(sodium, storage), null)

  const dmSk = sodium.randombytes_buf(32)
  saveLogin(sodium, storage, { name: 'Ali', authSeed: keys.authSeed, dmSk })
  assert.equal(hasSavedLogin(storage), true)
  const back = loadSavedLogin(sodium, storage)
  assert.equal(back.name, 'Ali')
  assert.deepEqual(back.authSeed, keys.authSeed)
  assert.deepEqual(back.dmSk, dmSk)
  assert.ok(!JSON.stringify([...data.values()]).includes(PASSWORD), 'no password is stored')

  data.set('tcpchat.account', '{"name":"Ali","authSeed":"AAAA","dmSk":"AAAA"}') // wrong sizes
  assert.equal(loadSavedLogin(sodium, storage), null)
  data.set('tcpchat.account', 'not json')
  assert.equal(loadSavedLogin(sodium, storage), null)

  saveLogin(sodium, storage, { name: 'Ali', authSeed: keys.authSeed, dmSk })
  forgetSavedLogin(storage)
  assert.equal(hasSavedLogin(storage), false)
})
