#ifndef GUARD_H
#define GUARD_H

/*
 * Brakes against password guessing and name squatting, in memory.
 *
 * Failed logins are counted per key (an account, an address). The first
 * `free_fails` cost nothing; after that each failure doubles the wait
 * before the next attempt (1 s, 2 s, 4 s ... at most 5 minutes). Nobody is
 * locked out for good, so a stranger cannot shut someone out of their
 * account, but guessing a password becomes hopeless. A success clears it.
 *
 * New accounts are counted per address in a sliding hour.
 *
 * The tables are small and fixed: a full table forgets its least recently
 * used entry.
 */

#include <stdint.h>

#define GUARD_SLOTS     256
#define GUARD_KEY_MAX   64
#define GUARD_MAX_WAIT_MS (5u * 60 * 1000)
#define GUARD_WINDOW_MS   (60u * 60 * 1000)

typedef struct {
    char key[GUARD_KEY_MAX];
    int count;            /* failures, or accounts made in this window */
    uint64_t since;       /* quota: start of the window */
    uint64_t until;       /* failures: no attempts before this time */
    uint64_t last;        /* last use, for replacing old entries */
} guard_entry_t;

typedef struct {
    guard_entry_t e[GUARD_SLOTS];
    int limit;            /* free failures, or accounts per window; 0 = no limit */
} guard_t;

void guard_init(guard_t* g, int limit);

/* Failures: ms to wait before `key` may try again (0 = go ahead). */
uint64_t guard_wait(guard_t* g, const char* key, uint64_t now);
void guard_fail(guard_t* g, const char* key, uint64_t now);
void guard_ok(guard_t* g, const char* key);

/* Quota: takes one unit for `key`. Returns 0, or -1 when its `limit` for
 * this hour is used up. */
int guard_take(guard_t* g, const char* key, uint64_t now);

#endif
