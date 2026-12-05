#include "store.h"
#include "utility.h"
#include "validate.h"

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

static int fail(store_t* s, const char* what) {
    log_info("history store: %s: %s", what, s->db ? sqlite3_errmsg(s->db) : "out of memory");
    return -1;
}

/* Copies at most cap - 1 bytes of UTF-8 text without splitting a
 * character. */
static void copy_utf8(char* out, size_t cap, const char* in) {
    size_t n = in ? strlen(in) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) n--; /* continuation byte */
    }
    if (n) memcpy(out, in, n);
    out[n] = '\0';
}

/* Databases made before replies existed get the new column. */
static int add_reply_column(store_t* s) {
    sqlite3_stmt* st;
    int found = 0;
    if (sqlite3_prepare_v2(s->db, "PRAGMA table_info(messages)", -1, &st, NULL) != SQLITE_OK) return -1;
    while (sqlite3_step(st) == SQLITE_ROW)
        if (strcmp((const char*)sqlite3_column_text(st, 1), "reply_to") == 0) found = 1;
    sqlite3_finalize(st);
    if (found) return 0;
    return sqlite3_exec(s->db, "ALTER TABLE messages ADD COLUMN reply_to INTEGER NOT NULL DEFAULT 0", NULL,
                        NULL, NULL) == SQLITE_OK ? 0 : -1;
}

int store_open(store_t* s, const char* path, int retention_days) {
    memset(s, 0, sizeof(*s));
    s->retention_days = retention_days;

    if (sqlite3_open(path, &s->db) != SQLITE_OK) {
        fail(s, "cannot open");
        store_close(s);
        return -1;
    }
    /* Another process holding a lock should not stall the event loop. */
    sqlite3_busy_timeout(s->db, 100);

    const char* setup =
        "PRAGMA journal_mode=WAL;"
        "PRAGMA synchronous=NORMAL;"
        "CREATE TABLE IF NOT EXISTS messages ("
        "  id       INTEGER PRIMARY KEY,"
        "  ts       INTEGER NOT NULL,"
        "  name     TEXT NOT NULL,"
        "  text     TEXT NOT NULL,"
        "  reply_to INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS messages_ts ON messages(ts);"
        /* One row per person and emoji; rowid keeps the order of use. */
        "CREATE TABLE IF NOT EXISTS reactions ("
        "  msg_id INTEGER NOT NULL,"
        "  name   TEXT NOT NULL,"
        "  emoji  TEXT NOT NULL,"
        "  UNIQUE (msg_id, name, emoji)"
        ");"
        /* Who owns a name: its canonical form, as last written, and the
         * owner's public key. */
        "CREATE TABLE IF NOT EXISTS names ("
        "  canon     TEXT PRIMARY KEY,"
        "  name      TEXT NOT NULL,"
        "  key       BLOB NOT NULL,"
        "  created   INTEGER NOT NULL,"
        "  last_seen INTEGER NOT NULL"
        ");";
    if (sqlite3_exec(s->db, setup, NULL, NULL, NULL) != SQLITE_OK || add_reply_column(s) < 0) {
        fail(s, "cannot create the tables");
        store_close(s);
        return -1;
    }

    /* Prepared once: values are bound, never pasted into SQL. */
    struct { sqlite3_stmt** st; const char* sql; } q[] = {
        { &s->insert, "INSERT INTO messages(ts, name, text, reply_to) VALUES (?, ?, ?, ?)" },
        { &s->page, "SELECT m.id, m.ts, m.name, m.text, m.reply_to, r.name, r.text "
                    "FROM messages m LEFT JOIN messages r ON r.id = m.reply_to "
                    "WHERE m.id < ? ORDER BY m.id DESC LIMIT ?" },
        { &s->prune, "DELETE FROM messages WHERE ts < ?" },
        { &s->prune_reactions, "DELETE FROM reactions WHERE msg_id NOT IN (SELECT id FROM messages)" },
        { &s->preview, "SELECT name, text FROM messages WHERE id = ?" },
        { &s->kinds, "SELECT COUNT(DISTINCT emoji) FROM reactions WHERE msg_id = ?" },
        { &s->has_kind, "SELECT 1 FROM reactions WHERE msg_id = ? AND emoji = ? LIMIT 1" },
        { &s->react_add, "INSERT OR IGNORE INTO reactions(msg_id, name, emoji) VALUES (?, ?, ?)" },
        { &s->react_del, "DELETE FROM reactions WHERE msg_id = ? AND name = ? AND emoji = ?" },
        { &s->reactions, "SELECT emoji, name FROM reactions WHERE msg_id = ? ORDER BY rowid" },
        { &s->name_get, "SELECT key, last_seen FROM names WHERE canon = ?" },
        { &s->name_put, "INSERT INTO names(canon, name, key, created, last_seen) VALUES (?1, ?2, ?3, ?4, ?4) "
                        "ON CONFLICT(canon) DO UPDATE SET name = ?2, key = ?3, created = ?4, last_seen = ?4" },
        { &s->name_seen, "UPDATE names SET name = ?2, last_seen = ?3 WHERE canon = ?1" },
        { &s->name_del, "DELETE FROM names WHERE canon = ?" },
    };
    for (size_t i = 0; i < sizeof(q) / sizeof(q[0]); i++)
        if (sqlite3_prepare_v2(s->db, q[i].sql, -1, q[i].st, NULL) != SQLITE_OK) {
            fail(s, "cannot prepare statements");
            store_close(s);
            return -1;
        }
    return 0;
}

void store_close(store_t* s) {
    store_flush(s);
    sqlite3_stmt* all[] = { s->insert, s->page, s->prune, s->prune_reactions, s->preview, s->kinds,
                            s->has_kind, s->react_add, s->react_del, s->reactions, s->name_get,
                            s->name_put, s->name_seen, s->name_del };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) sqlite3_finalize(all[i]);
    sqlite3_close(s->db);
    memset(s, 0, sizeof(*s));
}

/* Writes are grouped into one transaction per event-loop turn. */
static int begin(store_t* s) {
    if (s->in_tx) return 0;
    if (sqlite3_exec(s->db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK) return fail(s, "cannot begin a transaction");
    s->in_tx = 1;
    return 0;
}

uint64_t store_add(store_t* s, uint64_t timestamp, const char* name, const char* text, uint64_t reply_to) {
    if (!s->db || begin(s) < 0) return 0;
    sqlite3_reset(s->insert);
    sqlite3_bind_int64(s->insert, 1, (sqlite3_int64)timestamp);
    sqlite3_bind_text(s->insert, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(s->insert, 3, text, -1, SQLITE_STATIC);
    sqlite3_bind_int64(s->insert, 4, (sqlite3_int64)reply_to);
    int rc = sqlite3_step(s->insert);
    sqlite3_clear_bindings(s->insert);
    if (rc != SQLITE_DONE) {
        fail(s, "cannot save a message");
        return 0;
    }
    return (uint64_t)sqlite3_last_insert_rowid(s->db);
}

int store_preview(store_t* s, uint64_t id, char name[NAME_MAX_LEN + 1], char text[REPLY_PREVIEW_MAX + 1]) {
    name[0] = text[0] = '\0';
    if (!s->db || !id) return 0;
    sqlite3_reset(s->preview);
    sqlite3_bind_int64(s->preview, 1, (sqlite3_int64)id);
    int found = sqlite3_step(s->preview) == SQLITE_ROW;
    if (found) {
        copy_utf8(name, NAME_MAX_LEN + 1, (const char*)sqlite3_column_text(s->preview, 0));
        copy_utf8(text, REPLY_PREVIEW_MAX + 1, (const char*)sqlite3_column_text(s->preview, 1));
    }
    sqlite3_reset(s->preview);
    return found;
}

int store_page(store_t* s, uint64_t before_id, int limit,
               void (*cb)(void* ctx, const stored_message_t* m), void* ctx, int* more) {
    *more = 0;
    if (!s->db) return 0;
    if (limit < 1) limit = 1;
    if (limit > STORE_PAGE_MAX) limit = STORE_PAGE_MAX;

    /* Newest first from SQL, one extra row to learn whether more exist;
     * then handed out oldest first so clients can simply append. */
    static stored_message_t rows[STORE_PAGE_MAX];
    sqlite3_reset(s->page);
    sqlite3_bind_int64(s->page, 1, before_id ? (sqlite3_int64)before_id : INT64_MAX);
    sqlite3_bind_int(s->page, 2, limit + 1);

    int n = 0, rc;
    while ((rc = sqlite3_step(s->page)) == SQLITE_ROW) {
        if (n == limit) {
            *more = 1;
            break;
        }
        stored_message_t* m = &rows[n++];
        m->id = (uint64_t)sqlite3_column_int64(s->page, 0);
        m->timestamp = (uint64_t)sqlite3_column_int64(s->page, 1);
        copy_utf8(m->name, sizeof(m->name), (const char*)sqlite3_column_text(s->page, 2));
        copy_utf8(m->text, sizeof(m->text), (const char*)sqlite3_column_text(s->page, 3));
        m->reply_to = (uint64_t)sqlite3_column_int64(s->page, 4);
        copy_utf8(m->reply_name, sizeof(m->reply_name), (const char*)sqlite3_column_text(s->page, 5));
        copy_utf8(m->reply_text, sizeof(m->reply_text), (const char*)sqlite3_column_text(s->page, 6));
    }
    sqlite3_reset(s->page);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) return fail(s, "cannot read history");

    for (int i = n - 1; i >= 0; i--) cb(ctx, &rows[i]);
    return n;
}

int store_react(store_t* s, uint64_t id, const char* name, const char* emoji, int on) {
    if (!s->db) return -1;
    char pn[NAME_MAX_LEN + 1], pt[REPLY_PREVIEW_MAX + 1];
    if (!store_preview(s, id, pn, pt)) return STORE_NO_MESSAGE;
    if (begin(s) < 0) return -1;

    if (on) {
        /* A new kind of emoji only while there is room for one. */
        sqlite3_reset(s->has_kind);
        sqlite3_bind_int64(s->has_kind, 1, (sqlite3_int64)id);
        sqlite3_bind_text(s->has_kind, 2, emoji, -1, SQLITE_STATIC);
        int known = sqlite3_step(s->has_kind) == SQLITE_ROW;
        sqlite3_reset(s->has_kind);
        if (!known) {
            sqlite3_reset(s->kinds);
            sqlite3_bind_int64(s->kinds, 1, (sqlite3_int64)id);
            int kinds = sqlite3_step(s->kinds) == SQLITE_ROW ? sqlite3_column_int(s->kinds, 0) : 0;
            sqlite3_reset(s->kinds);
            if (kinds >= REACTION_KINDS_MAX) return STORE_TOO_MANY_KINDS;
        }
    }
    sqlite3_stmt* st = on ? s->react_add : s->react_del;
    sqlite3_reset(st);
    sqlite3_bind_int64(st, 1, (sqlite3_int64)id);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, emoji, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_reset(st);
    return rc == SQLITE_DONE ? 0 : fail(s, "cannot save a reaction");
}

int store_reactions(store_t* s, uint64_t id, message_t* out) {
    message_init(out, FT_REACTIONS);
    out->id = id;
    if (!s->db) return 0;
    sqlite3_reset(s->reactions);
    sqlite3_bind_int64(s->reactions, 1, (sqlite3_int64)id);
    while (sqlite3_step(s->reactions) == SQLITE_ROW) {
        const char* emoji = (const char*)sqlite3_column_text(s->reactions, 0);
        const char* name = (const char*)sqlite3_column_text(s->reactions, 1);
        reaction_t* r = NULL;
        for (uint8_t i = 0; i < out->reaction_count; i++)
            if (strcmp(out->reactions[i].emoji, emoji) == 0) r = &out->reactions[i];
        if (!r) {
            if (out->reaction_count == REACTION_KINDS_MAX) continue;
            r = &out->reactions[out->reaction_count++];
            copy_utf8(r->emoji, sizeof(r->emoji), emoji);
        }
        r->count++;
        if (r->shown < REACTION_NAMES_MAX) copy_utf8(r->names[r->shown++], NAME_MAX_LEN + 1, name);
    }
    sqlite3_reset(s->reactions);
    return out->reaction_count;
}

void store_flush(store_t* s) {
    if (!s->db || !s->in_tx) return;
    s->in_tx = 0;
    if (sqlite3_exec(s->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
        fail(s, "cannot commit messages");
        sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    }
}

int store_prune(store_t* s, uint64_t now_ms) {
    store_flush(s);
    if (!s->db || s->retention_days <= 0) return 0;
    uint64_t cutoff = now_ms - (uint64_t)s->retention_days * 24 * 3600 * 1000;
    sqlite3_reset(s->prune);
    sqlite3_bind_int64(s->prune, 1, (sqlite3_int64)cutoff);
    if (sqlite3_step(s->prune) != SQLITE_DONE) return fail(s, "cannot delete old messages");
    int n = sqlite3_changes(s->db);
    sqlite3_reset(s->prune);
    if (n > 0) {
        sqlite3_reset(s->prune_reactions);
        if (sqlite3_step(s->prune_reactions) != SQLITE_DONE) fail(s, "cannot delete old reactions");
        sqlite3_reset(s->prune_reactions);
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Name ownership                                                      */
/* ------------------------------------------------------------------ */

#define CANON_MAX (NAME_MAX_LEN * 2 + 1)

/* Updates the name as written and when it was last used. */
static int name_seen(store_t* s, const char* canon, const char* name, uint64_t now_ms) {
    sqlite3_reset(s->name_seen);
    sqlite3_bind_text(s->name_seen, 1, canon, -1, SQLITE_STATIC);
    sqlite3_bind_text(s->name_seen, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_int64(s->name_seen, 3, (sqlite3_int64)now_ms);
    int rc = sqlite3_step(s->name_seen);
    sqlite3_clear_bindings(s->name_seen);
    return rc == SQLITE_DONE ? 0 : fail(s, "cannot update a name");
}

int store_claim_name(store_t* s, const char* name, const uint8_t key[STORE_KEY_BYTES], uint64_t now_ms,
                     int expiry_days) {
    if (!s->db || begin(s) < 0) return -1;
    char canon[CANON_MAX];
    name_canonical(name, canon, sizeof(canon));

    sqlite3_reset(s->name_get);
    sqlite3_bind_text(s->name_get, 1, canon, -1, SQLITE_STATIC);
    int rc = sqlite3_step(s->name_get);
    if (rc == SQLITE_ROW) {
        const void* owner = sqlite3_column_blob(s->name_get, 0);
        int owner_len = sqlite3_column_bytes(s->name_get, 0);
        uint64_t last_seen = (uint64_t)sqlite3_column_int64(s->name_get, 1);
        int same = owner_len == STORE_KEY_BYTES && memcmp(owner, key, STORE_KEY_BYTES) == 0;
        uint64_t idle = now_ms > last_seen ? now_ms - last_seen : 0;
        int expired = expiry_days > 0 && idle > (uint64_t)expiry_days * 24 * 3600 * 1000;
        sqlite3_reset(s->name_get);
        if (same) return name_seen(s, canon, name, now_ms);
        if (!expired) return STORE_NAME_OWNED;
    } else if (rc != SQLITE_DONE) {
        sqlite3_reset(s->name_get);
        return fail(s, "cannot look up a name");
    }

    /* Free, or unused for too long: it is theirs now. */
    sqlite3_reset(s->name_put);
    sqlite3_bind_text(s->name_put, 1, canon, -1, SQLITE_STATIC);
    sqlite3_bind_text(s->name_put, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_blob(s->name_put, 3, key, STORE_KEY_BYTES, SQLITE_STATIC);
    sqlite3_bind_int64(s->name_put, 4, (sqlite3_int64)now_ms);
    rc = sqlite3_step(s->name_put);
    sqlite3_clear_bindings(s->name_put);
    return rc == SQLITE_DONE ? 0 : fail(s, "cannot save a name");
}

void store_touch_name(store_t* s, const char* name, uint64_t now_ms) {
    if (!s->db || begin(s) < 0) return;
    char canon[CANON_MAX];
    name_canonical(name, canon, sizeof(canon));
    name_seen(s, canon, name, now_ms);
}

int store_release_name(store_t* s, const char* name) {
    if (!s->db || begin(s) < 0) return -1;
    char canon[CANON_MAX];
    name_canonical(name, canon, sizeof(canon));
    sqlite3_reset(s->name_del);
    sqlite3_bind_text(s->name_del, 1, canon, -1, SQLITE_STATIC);
    int rc = sqlite3_step(s->name_del);
    sqlite3_clear_bindings(s->name_del);
    if (rc != SQLITE_DONE) return fail(s, "cannot release a name");
    return sqlite3_changes(s->db) > 0 ? 1 : 0;
}
