#define _POSIX_C_SOURCE 200809L
#include "saved_login.h"

#include <fcntl.h>
#include <sodium.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "config.h"

#define LINE_MAX_LEN 512

static int logins_path(char* out, size_t cap) {
    return config_path("logins", "TCPCHAT_LOGINS", out, cap);
}

/* Parses "host:port name seed sk"; true when it is for hostport. */
static bool parse(const char* line, const char* hostport, struct ChatLogin* out) {
    char host[300], name[NAME_MAX_LEN + 1], seed[2 * ACCOUNT_SEED_BYTES + 1], sk[2 * DM_KEY_BYTES + 1];
    if (sscanf(line, "%299s %24s %64s %64s", host, name, seed, sk) != 4 || strcmp(host, hostport) != 0) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", name);
    size_t n1 = 0, n2 = 0;
    bool ok = sodium_hex2bin(out->auth_seed, sizeof(out->auth_seed), seed, strlen(seed), NULL, &n1, NULL) == 0 &&
              sodium_hex2bin(out->dm_sk, sizeof(out->dm_sk), sk, strlen(sk), NULL, &n2, NULL) == 0 &&
              n1 == ACCOUNT_SEED_BYTES && n2 == DM_KEY_BYTES;
    sodium_memzero(seed, sizeof(seed));
    sodium_memzero(sk, sizeof(sk));
    out->have_seed = ok;
    return ok;
}

bool saved_login_load(const char* hostport, struct ChatLogin* out) {
    char path[CONFIG_PATH_MAX];
    if (logins_path(path, sizeof(path)) < 0) return false;
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char line[LINE_MAX_LEN];
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) found = parse(line, hostport, out);
    sodium_memzero(line, sizeof(line));
    fclose(f);
    return found;
}

/* Rewrites the file without hostport's line, plus `add` when not NULL. */
static int rewrite(const char* hostport, const struct ChatLogin* add) {
    char path[CONFIG_PATH_MAX], tmp[CONFIG_PATH_MAX + 8];
    if (logins_path(path, sizeof(path)) < 0 || config_make_parent_dirs(path) < 0) return -1;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    FILE* out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        return -1;
    }
    FILE* in = fopen(path, "r");
    char line[LINE_MAX_LEN];
    struct ChatLogin other;
    while (in && fgets(line, sizeof(line), in)) {
        char host[300];
        if (sscanf(line, "%299s", host) == 1 && strcmp(host, hostport) == 0) continue;
        if (parse(line, host, &other)) fputs(line, out); /* only well-formed lines survive */
    }
    if (in) fclose(in);
    if (add) {
        char seed[2 * ACCOUNT_SEED_BYTES + 1], sk[2 * DM_KEY_BYTES + 1];
        sodium_bin2hex(seed, sizeof(seed), add->auth_seed, ACCOUNT_SEED_BYTES);
        sodium_bin2hex(sk, sizeof(sk), add->dm_sk, DM_KEY_BYTES);
        fprintf(out, "%s %s %s %s\n", hostport, add->name, seed, sk);
        sodium_memzero(seed, sizeof(seed));
        sodium_memzero(sk, sizeof(sk));
    }
    sodium_memzero(line, sizeof(line));
    sodium_memzero(&other, sizeof(other));
    if (fclose(out) != 0) {
        unlink(tmp);
        return -1;
    }
    return rename(tmp, path) == 0 ? 0 : -1;
}

int saved_login_store(const char* hostport, const struct ChatLogin* l) {
    return l->have_seed ? rewrite(hostport, l) : -1;
}

int saved_login_forget(const char* hostport) {
    return rewrite(hostport, NULL);
}
