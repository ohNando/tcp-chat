#include "guard.h"

#include <stdio.h>
#include <string.h>

void guard_init(guard_t* g, int limit) {
    memset(g, 0, sizeof(*g));
    g->limit = limit;
}

static guard_entry_t* find(guard_t* g, const char* key) {
    for (int i = 0; i < GUARD_SLOTS; i++)
        if (g->e[i].key[0] && strcmp(g->e[i].key, key) == 0) return &g->e[i];
    return NULL;
}

/* The entry for `key`, made in an empty slot or the least recently used. */
static guard_entry_t* entry(guard_t* g, const char* key, uint64_t now) {
    guard_entry_t* e = find(g, key);
    if (!e) {
        e = &g->e[0];
        for (int i = 0; i < GUARD_SLOTS && e->key[0]; i++)
            if (!g->e[i].key[0] || g->e[i].last < e->last) e = &g->e[i];
        memset(e, 0, sizeof(*e));
        snprintf(e->key, sizeof(e->key), "%s", key);
    }
    e->last = now;
    return e;
}

uint64_t guard_wait(guard_t* g, const char* key, uint64_t now) {
    if (g->limit <= 0) return 0;
    guard_entry_t* e = find(g, key);
    return e && e->until > now ? e->until - now : 0;
}

void guard_fail(guard_t* g, const char* key, uint64_t now) {
    if (g->limit <= 0) return;
    guard_entry_t* e = entry(g, key, now);
    e->count++;
    int extra = e->count - g->limit; /* failures past the free ones */
    if (extra <= 0) return;
    uint64_t wait = extra > 20 ? GUARD_MAX_WAIT_MS : 1000ull << (extra - 1);
    if (wait > GUARD_MAX_WAIT_MS) wait = GUARD_MAX_WAIT_MS;
    e->until = now + wait;
}

void guard_ok(guard_t* g, const char* key) {
    guard_entry_t* e = find(g, key);
    if (e) memset(e, 0, sizeof(*e));
}

int guard_take(guard_t* g, const char* key, uint64_t now) {
    if (g->limit <= 0) return 0;
    guard_entry_t* e = entry(g, key, now);
    if (now - e->since >= GUARD_WINDOW_MS) {
        e->since = now;
        e->count = 0;
    }
    if (e->count >= g->limit) return -1;
    e->count++;
    return 0;
}
