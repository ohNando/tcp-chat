#include "account.h"

#include <sodium.h>
#include <string.h>

#include "message.h"
#include "validate.h"

_Static_assert(ACCOUNT_SALT_BYTES == SALT_LEN, "salt sizes differ");
_Static_assert(ACCOUNT_PK_BYTES == AUTH_PK_LEN, "auth key sizes differ");
_Static_assert(ACCOUNT_SIG_BYTES == SIG_LEN, "signature sizes differ");
_Static_assert(ACCOUNT_BACKUP_BYTES == BACKUP_LEN, "backup sizes differ");

static const char KDF_CONTEXT[crypto_kdf_CONTEXTBYTES] = { 'T', 'C', 'H', 'T', 'a', 'c', 'c', 't' };

int account_derive(const char* password, const uint8_t salt[ACCOUNT_SALT_BYTES], account_keys_t* out) {
    uint8_t master[crypto_kdf_KEYBYTES];
    if (crypto_pwhash(master, sizeof(master), password, strlen(password), salt, ACCOUNT_OPSLIMIT,
                      ACCOUNT_MEMLIMIT, crypto_pwhash_ALG_ARGON2ID13) != 0)
        return -1;
    crypto_kdf_derive_from_key(out->auth_seed, sizeof(out->auth_seed), 1, KDF_CONTEXT, master);
    crypto_kdf_derive_from_key(out->backup_key, sizeof(out->backup_key), 2, KDF_CONTEXT, master);
    crypto_sign_seed_keypair(out->auth_pk, out->auth_sk, out->auth_seed);
    sodium_memzero(master, sizeof(master));
    return 0;
}

void account_keys_from_seed(const uint8_t seed[ACCOUNT_SEED_BYTES], account_keys_t* out) {
    memset(out, 0, sizeof(*out));
    memcpy(out->auth_seed, seed, ACCOUNT_SEED_BYTES);
    crypto_sign_seed_keypair(out->auth_pk, out->auth_sk, out->auth_seed);
}

void account_keys_wipe(account_keys_t* k) {
    sodium_memzero(k, sizeof(*k));
}

/* "TCHT-login-v1" | binding | canonical name */
static size_t login_message(const unsigned char binding[SECURE_BINDING_BYTES], const char* name, uint8_t* out) {
    static const char context[] = "TCHT-login-v1";
    char canon[NAME_MAX_LEN * 2 + 1];
    name_canonical(name, canon, sizeof(canon));
    size_t n = 0;
    memcpy(out + n, context, sizeof(context) - 1);
    n += sizeof(context) - 1;
    memcpy(out + n, binding, SECURE_BINDING_BYTES);
    n += SECURE_BINDING_BYTES;
    memcpy(out + n, canon, strlen(canon));
    return n + strlen(canon);
}

#define LOGIN_MESSAGE_MAX (16 + SECURE_BINDING_BYTES + NAME_MAX_LEN * 2)

void account_sign(const account_keys_t* k, const unsigned char binding[SECURE_BINDING_BYTES], const char* name,
                  uint8_t sig[ACCOUNT_SIG_BYTES]) {
    uint8_t m[LOGIN_MESSAGE_MAX];
    size_t n = login_message(binding, name, m);
    crypto_sign_detached(sig, NULL, m, n, k->auth_sk);
}

int account_check(const uint8_t auth_pk[ACCOUNT_PK_BYTES], const unsigned char binding[SECURE_BINDING_BYTES],
                  const char* name, const uint8_t sig[ACCOUNT_SIG_BYTES]) {
    uint8_t m[LOGIN_MESSAGE_MAX];
    size_t n = login_message(binding, name, m);
    return crypto_sign_verify_detached(sig, m, n, auth_pk) == 0 ? 0 : -1;
}

void account_backup_seal(const uint8_t backup_key[ACCOUNT_KEY_BYTES], const uint8_t dm_sk[DM_KEY_BYTES],
                         const uint8_t nonce[ACCOUNT_NONCE_BYTES], uint8_t out[ACCOUNT_BACKUP_BYTES]) {
    memcpy(out, nonce, ACCOUNT_NONCE_BYTES);
    crypto_secretbox_easy(out + ACCOUNT_NONCE_BYTES, dm_sk, DM_KEY_BYTES, nonce, backup_key);
}

int account_backup_open(const uint8_t backup_key[ACCOUNT_KEY_BYTES], const uint8_t in[ACCOUNT_BACKUP_BYTES],
                        user_key_t* dm) {
    if (crypto_secretbox_open_easy(dm->sk, in + ACCOUNT_NONCE_BYTES, ACCOUNT_BACKUP_BYTES - ACCOUNT_NONCE_BYTES, in,
                                   backup_key) != 0)
        return -1;
    crypto_scalarmult_base(dm->pk, dm->sk);
    return 0;
}
