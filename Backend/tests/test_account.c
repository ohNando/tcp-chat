#include "test.h"
#include "account.h"

#include <sodium.h>
#include <stdio.h>

/* The same vector is checked by the web client (Web/src/protocol/account.test.js). */
#define VECTOR_AUTH_PK "a022eceddf3390ad06d35c17ffe4cb382fa62a94f261779131682270c055ef64"
#define VECTOR_SIG                                                                                        \
    "de90186b679871507704e4530e30326872a9ac5e82b0b096b3145502d095e0cc532b83577295ce11989e88eb0305ade99c08d7" \
    "5407155cc6143033279782eb01"
#define VECTOR_BACKUP                                                                                     \
    "060606060606060606060606060606060606060606060606968b42b75693e080ddb3e2009112318d47971cf7ac45d54c4355a6" \
    "c526f1c93294e5778b2bad02b0cea86493c2d6055a"

static const char PASSWORD[] = "correct horse battery staple";
static uint8_t salt[ACCOUNT_SALT_BYTES];
static unsigned char binding[SECURE_BINDING_BYTES];

static void hex(const uint8_t* b, size_t n, char* out) {
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

TEST(the_same_password_gives_the_same_keys) {
    account_keys_t a, b, c;
    CHECK_EQ_INT(account_derive(PASSWORD, salt, &a), 0);
    CHECK_EQ_INT(account_derive(PASSWORD, salt, &b), 0);
    CHECK_EQ_INT(account_derive("correct horse battery stapler", salt, &c), 0);
    CHECK_EQ_MEM(a.auth_pk, b.auth_pk, ACCOUNT_PK_BYTES);
    CHECK_EQ_MEM(a.backup_key, b.backup_key, ACCOUNT_KEY_BYTES);
    CHECK(memcmp(a.auth_pk, c.auth_pk, ACCOUNT_PK_BYTES) != 0);
    CHECK(memcmp(a.backup_key, a.auth_seed, ACCOUNT_KEY_BYTES) != 0); /* two different subkeys */

    account_keys_t r; /* "remember me": the seed alone signs in */
    account_keys_from_seed(a.auth_seed, &r);
    CHECK_EQ_MEM(r.auth_pk, a.auth_pk, ACCOUNT_PK_BYTES);
}

TEST(a_login_signature_is_for_one_name_on_one_connection) {
    account_keys_t k;
    CHECK_EQ_INT(account_derive(PASSWORD, salt, &k), 0);
    uint8_t sig[ACCOUNT_SIG_BYTES];
    account_sign(&k, binding, "Şükrü", sig);
    CHECK_EQ_INT(account_check(k.auth_pk, binding, "Şükrü", sig), 0);
    CHECK_EQ_INT(account_check(k.auth_pk, binding, "ŞÜKRÜ", sig), 0);   /* the same name */
    CHECK_EQ_INT(account_check(k.auth_pk, binding, "Sukru", sig), -1);  /* another name */
    unsigned char other[SECURE_BINDING_BYTES];
    memcpy(other, binding, sizeof(other));
    other[31] ^= 1;
    CHECK_EQ_INT(account_check(k.auth_pk, other, "Şükrü", sig), -1);    /* replayed elsewhere */
    account_keys_t wrong;
    CHECK_EQ_INT(account_derive("wrong password", salt, &wrong), 0);
    account_sign(&wrong, binding, "Şükrü", sig);
    CHECK_EQ_INT(account_check(k.auth_pk, binding, "Şükrü", sig), -1);  /* wrong password */
}

TEST(the_backup_opens_only_with_the_right_password) {
    account_keys_t k, wrong;
    CHECK_EQ_INT(account_derive(PASSWORD, salt, &k), 0);
    CHECK_EQ_INT(account_derive("wrong password", salt, &wrong), 0);
    user_key_t dm, back;
    crypto_box_keypair(dm.pk, dm.sk);
    uint8_t nonce[ACCOUNT_NONCE_BYTES], backup[ACCOUNT_BACKUP_BYTES];
    randombytes_buf(nonce, sizeof(nonce));
    account_backup_seal(k.backup_key, dm.sk, nonce, backup);
    CHECK_EQ_INT(account_backup_open(k.backup_key, backup, &back), 0);
    CHECK_EQ_MEM(back.sk, dm.sk, DM_KEY_BYTES);
    CHECK_EQ_MEM(back.pk, dm.pk, DM_KEY_BYTES);
    CHECK_EQ_INT(account_backup_open(wrong.backup_key, backup, &back), -1);
    backup[40] ^= 1;
    CHECK_EQ_INT(account_backup_open(k.backup_key, backup, &back), -1);
}

TEST(test_vector) {
    account_keys_t k;
    CHECK_EQ_INT(account_derive(PASSWORD, salt, &k), 0);
    uint8_t sig[ACCOUNT_SIG_BYTES], dm_sk[DM_KEY_BYTES], nonce[ACCOUNT_NONCE_BYTES], backup[ACCOUNT_BACKUP_BYTES];
    account_sign(&k, binding, "Şükrü", sig);
    memset(dm_sk, 5, sizeof(dm_sk));
    memset(nonce, 6, sizeof(nonce));
    account_backup_seal(k.backup_key, dm_sk, nonce, backup);
    char pk_hex[2 * ACCOUNT_PK_BYTES + 1], sig_hex[2 * ACCOUNT_SIG_BYTES + 1], backup_hex[2 * ACCOUNT_BACKUP_BYTES + 1];
    hex(k.auth_pk, ACCOUNT_PK_BYTES, pk_hex);
    hex(sig, ACCOUNT_SIG_BYTES, sig_hex);
    hex(backup, ACCOUNT_BACKUP_BYTES, backup_hex);
    printf("    auth_pk %s\n    sig %s\n    backup %s\n", pk_hex, sig_hex, backup_hex);
    CHECK(strcmp(pk_hex, VECTOR_AUTH_PK) == 0);
    CHECK(strcmp(sig_hex, VECTOR_SIG) == 0);
    CHECK(strcmp(backup_hex, VECTOR_BACKUP) == 0);
}

int main(void) {
    if (sodium_init() < 0) return 1;
    for (size_t i = 0; i < sizeof(salt); i++) salt[i] = (uint8_t)i;
    for (size_t i = 0; i < sizeof(binding); i++) binding[i] = (unsigned char)(0xA0 + i);
    RUN(the_same_password_gives_the_same_keys);
    RUN(a_login_signature_is_for_one_name_on_one_connection);
    RUN(the_backup_opens_only_with_the_right_password);
    RUN(test_vector);
    return TEST_REPORT();
}
