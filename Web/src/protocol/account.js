// Accounts: a name and a password, while private messages stay end-to-end
// encrypted. Mirrors Backend/src/account.c and name_canonical() in
// Backend/src/validate.c byte for byte (a login signature covers the
// canonical name, so a difference here means "wrong password").
//
//   master     = Argon2id(password, salt)           (ops 3, 128 MiB)
//   auth key   = Ed25519 keypair from KDF(master, 1, "TCHTacct")
//   backup key = KDF(master, 2, "TCHTacct")
//   login sig  = Ed25519("TCHT-login-v1" | binding | canonical name)
//   backup     = nonce[24] | secretbox(dm_sk, nonce, backup_key)
//
// `sodium` is a ready libsodium-wrappers-sumo instance (crypto_pwhash is
// only in the sumo build), passed in so this works in the browser and Node.

export const SALT_BYTES = 16
export const SEED_BYTES = 32
export const PK_BYTES = 32
export const SIG_BYTES = 64
export const KEY_BYTES = 32
export const NONCE_BYTES = 24
export const BACKUP_BYTES = NONCE_BYTES + 16 + 32 // nonce | secretbox(dm_sk)
export const PASSWORD_MIN = 8 // bytes; checked by the UI
export const OPSLIMIT = 3 // Argon2id passes
export const MEMLIMIT = 128 << 20 // Argon2id memory, bytes

const KDF_CONTEXT = 'TCHTacct'
const encoder = new TextEncoder()
const LOGIN_CONTEXT = encoder.encode('TCHT-login-v1')
const NAME_MIN_LEN = 2
const NAME_MAX_LEN = 24

/* ---------------- names ---------------- */

/** The lower-case form of a code point (validate.c fold()). */
function fold(cp) {
  if (cp === 0x49 || cp === 0x130 || cp === 0x131) return 0x69 // I, İ, ı -> i
  if (cp >= 0x41 && cp <= 0x5a) return cp + 32
  if (cp >= 0xc0 && cp <= 0xde && cp !== 0xd7) return cp + 32 // À..Þ
  if (cp === 0x178) return 0xff // Ÿ
  if ((cp >= 0x100 && cp <= 0x12f) || (cp >= 0x132 && cp <= 0x137) || (cp >= 0x14a && cp <= 0x177))
    return cp | 1 // even = upper
  if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e))
    return cp & 1 ? cp + 1 : cp // odd = upper
  return cp
}

/**
 * The form a name is compared and stored in (validate.c name_canonical):
 * ASCII, Latin-1 and Latin Extended-A letters lower-cased, and all of
 * I, İ, ı and i folded to 'i'. Works on the UTF-8 bytes, so 3- and 4-byte
 * characters stay as they are. Returns bytes; `name` must be valid UTF-8
 * (a JS string always is).
 */
export function nameCanonicalBytes(name) {
  const s = encoder.encode(name)
  const out = []
  let i = 0
  while (i < s.length) {
    let cp
    let len
    if (s[i] < 0x80) {
      cp = s[i]
      len = 1
    } else if (s[i] >> 5 === 6 && i + 1 < s.length) {
      cp = ((s[i] & 0x1f) << 6) | (s[i + 1] & 0x3f)
      len = 2
    } else {
      // 3- and 4-byte characters are kept as they are
      len = s[i] >> 4 === 14 ? 3 : 4
      cp = 0x110000
    }
    if (cp <= 0x7ff) {
      cp = fold(cp)
      if (cp < 0x80) out.push(cp)
      else out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f))
    } else {
      for (let k = 0; k < len && i + k < s.length; k++) out.push(s[i + k])
    }
    i += len
  }
  return new Uint8Array(out)
}

/** nameCanonicalBytes() as a string. */
export function nameCanonical(name) {
  return new TextDecoder().decode(nameCanonicalBytes(name))
}

/** Same canonical name. */
export function nameEqual(a, b) {
  return nameCanonical(a) === nameCanonical(b)
}

/** validate.c name_valid(): 2..24 UTF-8 bytes, ASCII letters/digits/_-. or any non-ASCII. */
export function nameValid(name) {
  const bytes = encoder.encode(name)
  if (bytes.length < NAME_MIN_LEN || bytes.length > NAME_MAX_LEN) return false
  for (const c of bytes) {
    if (c >= 0x80) continue
    if ((c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5a) || (c >= 0x61 && c <= 0x7a)) continue
    if (c === 0x5f || c === 0x2d || c === 0x2e) continue
    return false
  }
  return true
}

/* ---------------- keys ---------------- */

function authKeys(sodium, authSeed) {
  const kp = sodium.crypto_sign_seed_keypair(authSeed)
  return { authSeed: authSeed.slice(), authPk: kp.publicKey, authSk: kp.privateKey }
}

/**
 * The keys for a password and the account's salt. Slow on purpose (Argon2id,
 * ~0.3-0.6 s and 128 MiB) and blocking: yield a frame before calling it.
 * Returns { authSeed, authPk, authSk, backupKey }.
 */
export function deriveKeys(sodium, password, salt) {
  const master = sodium.crypto_pwhash(KEY_BYTES, password, salt, OPSLIMIT, MEMLIMIT,
                                      sodium.crypto_pwhash_ALG_ARGON2ID13)
  const authSeed = sodium.crypto_kdf_derive_from_key(SEED_BYTES, 1, KDF_CONTEXT, master)
  const backupKey = sodium.crypto_kdf_derive_from_key(KEY_BYTES, 2, KDF_CONTEXT, master)
  sodium.memzero(master)
  const keys = { ...authKeys(sodium, authSeed), backupKey }
  sodium.memzero(authSeed) // authKeys() holds its own copy
  return keys
}

/** The sign-in key alone, from a remembered auth seed (no backup key). */
export function keysFromSeed(sodium, authSeed) {
  return authKeys(sodium, authSeed)
}

/** Wipes the secret parts of `keys`. */
export function wipeKeys(sodium, keys) {
  for (const k of ['authSeed', 'authSk', 'backupKey']) if (keys?.[k]) sodium.memzero(keys[k])
}

/** Login signature over "TCHT-login-v1" | binding | canonical name. */
export function sign(sodium, keys, binding, name) {
  const canon = nameCanonicalBytes(name)
  const msg = new Uint8Array(LOGIN_CONTEXT.length + binding.length + canon.length)
  msg.set(LOGIN_CONTEXT)
  msg.set(binding, LOGIN_CONTEXT.length)
  msg.set(canon, LOGIN_CONTEXT.length + binding.length)
  return sodium.crypto_sign_detached(msg, keys.authSk)
}

/* ---------------- DM key ---------------- */

/** The account's DM key pair from its secret key (the public key is derived, as in C). */
export function dmKeyFromSecret(sodium, sk) {
  return { publicKey: sodium.crypto_scalarmult_base(sk), privateKey: sk, keyType: 'x25519' }
}

/** The DM secret key encrypted with the backup key. `nonce` must be fresh (tests may pass one). */
export function backupSeal(sodium, backupKey, dmSk, nonce = sodium.randombytes_buf(NONCE_BYTES)) {
  const out = new Uint8Array(BACKUP_BYTES)
  out.set(nonce)
  out.set(sodium.crypto_secretbox_easy(dmSk, nonce, backupKey), NONCE_BYTES)
  return out
}

/** Opens a backup into the DM secret key, or null (wrong key or damaged). */
export function backupOpen(sodium, backupKey, backup) {
  if (!(backup instanceof Uint8Array) || backup.length !== BACKUP_BYTES) return null
  try {
    return sodium.crypto_secretbox_open_easy(backup.subarray(NONCE_BYTES), backup.subarray(0, NONCE_BYTES), backupKey)
  } catch {
    return null
  }
}

/* ---------------- remembered sign-in ---------------- */

// Only written when the user chose "Keep me signed in": the keys, never the
// password. The auth seed signs in again; the DM secret key is what the
// account's encrypted backup would otherwise give back.
export const SAVED_LOGIN_KEY = 'tcpchat.account'

/** { name, authSeed, dmSk } from `storage`, or null (nothing saved, or damaged). */
export function loadSavedLogin(sodium, storage) {
  try {
    const saved = JSON.parse(storage.getItem(SAVED_LOGIN_KEY) ?? 'null')
    if (!saved || typeof saved.name !== 'string' || !saved.name) return null
    const authSeed = sodium.from_base64(saved.authSeed)
    const dmSk = sodium.from_base64(saved.dmSk)
    if (authSeed.length !== SEED_BYTES || dmSk.length !== KEY_BYTES) return null
    return { name: saved.name, authSeed, dmSk }
  } catch {
    return null
  }
}

export function saveLogin(sodium, storage, { name, authSeed, dmSk }) {
  storage.setItem(SAVED_LOGIN_KEY, JSON.stringify({
    name, authSeed: sodium.to_base64(authSeed), dmSk: sodium.to_base64(dmSk),
  }))
}

export function forgetSavedLogin(storage) {
  storage.removeItem(SAVED_LOGIN_KEY)
}

/** True when `storage` holds something under the saved-login key (no libsodium needed). */
export function hasSavedLogin(storage) {
  try {
    return Boolean(storage.getItem(SAVED_LOGIN_KEY))
  } catch {
    return false
  }
}
