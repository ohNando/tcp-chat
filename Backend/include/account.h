#ifndef ACCOUNT_H
#define ACCOUNT_H

/*
 * Accounts: a name and a password, while private messages stay end-to-end
 * encrypted (see PROTOCOL.md, "Accounts").
 *
 * The password never leaves the client. From it and the account's random
 * salt the client derives, with Argon2id (fixed parameters below):
 *
 *   master     = Argon2id(password, salt)
 *   auth key   = Ed25519 keypair from KDF(master, 1, "TCHTacct")
 *   backup key = KDF(master, 2, "TCHTacct")
 *
 * The server stores the auth public key and checks a signature with it at
 * each login, over the connection's binding (secure.h), so nothing it sees
 * can be replayed or used elsewhere. The account's DM secret key is kept
 * on the server encrypted with the backup key, which never leaves the
 * client: any device that knows the password gets the same DM key back,
 * and the server still cannot read private messages.
 */

#include <stdint.h>

#include "dm.h"
#include "secure.h"

#define ACCOUNT_SALT_BYTES   16
#define ACCOUNT_OPSLIMIT     3                  /* Argon2id passes */
#define ACCOUNT_MEMLIMIT     (128u << 20)       /* Argon2id memory, bytes */
#define ACCOUNT_PK_BYTES     32
#define ACCOUNT_SEED_BYTES   32
#define ACCOUNT_SIG_BYTES    64
#define ACCOUNT_KEY_BYTES    32
#define ACCOUNT_NONCE_BYTES  24
#define ACCOUNT_BACKUP_BYTES (ACCOUNT_NONCE_BYTES + 16 + DM_KEY_BYTES) /* nonce | secretbox(dm_sk) */
#define ACCOUNT_PASSWORD_MIN 8                  /* bytes; checked by clients */

typedef struct {
    uint8_t auth_seed[ACCOUNT_SEED_BYTES];  /* enough to sign in again ("remember me") */
    uint8_t auth_pk[ACCOUNT_PK_BYTES];
    uint8_t auth_sk[64];
    uint8_t backup_key[ACCOUNT_KEY_BYTES];
} account_keys_t;

/* The keys for a password. Slow on purpose (Argon2id, ~0.1-0.5 s and
 * 128 MiB): clients run it off the UI thread, the server never. Returns 0,
 * or -1 when out of memory. */
int account_derive(const char* password, const uint8_t salt[ACCOUNT_SALT_BYTES], account_keys_t* out);

/* The sign-in key alone, from a remembered auth_seed (no backup key). */
void account_keys_from_seed(const uint8_t seed[ACCOUNT_SEED_BYTES], account_keys_t* out);

void account_keys_wipe(account_keys_t* k);

/* Login signature over "TCHT-login-v1" | binding | name_canonical(name). */
void account_sign(const account_keys_t* k, const unsigned char binding[SECURE_BINDING_BYTES], const char* name,
                  uint8_t sig[ACCOUNT_SIG_BYTES]);

/* Server: 0 if `sig` was made by the owner of auth_pk for `name` on this
 * connection, -1 otherwise. */
int account_check(const uint8_t auth_pk[ACCOUNT_PK_BYTES], const unsigned char binding[SECURE_BINDING_BYTES],
                  const char* name, const uint8_t sig[ACCOUNT_SIG_BYTES]);

/* The DM secret key encrypted with the backup key; nonce must be fresh. */
void account_backup_seal(const uint8_t backup_key[ACCOUNT_KEY_BYTES], const uint8_t dm_sk[DM_KEY_BYTES],
                         const uint8_t nonce[ACCOUNT_NONCE_BYTES], uint8_t out[ACCOUNT_BACKUP_BYTES]);

/* Opens a backup into a DM key. Returns 0, or -1 (wrong key or damaged). */
int account_backup_open(const uint8_t backup_key[ACCOUNT_KEY_BYTES], const uint8_t in[ACCOUNT_BACKUP_BYTES],
                        user_key_t* dm);

#endif
