#include "test.h"
#include "store.h"

#include <sqlite3.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Collects what store_page() hands out. */
typedef struct {
    int n;
    stored_message_t m[STORE_PAGE_MAX];
} page_t;

static void collect(void* ctx, const stored_message_t* m) {
    page_t* p = ctx;
    p->m[p->n++] = *m;
}

static void fill(store_t* s, int count) {
    char text[32];
    for (int i = 1; i <= count; i++) {
        snprintf(text, sizeof(text), "message %d", i);
        store_add(s, 1000u + (uint64_t)i, i % 2 ? "alice" : "bob", text, 0);
    }
}

TEST(ids_grow_and_newest_page_is_oldest_first) {
    store_t s;
    CHECK_EQ_INT(store_open(&s, ":memory:", 0), 0);
    uint64_t a = store_add(&s, 1, "alice", "one", 0);
    uint64_t b = store_add(&s, 2, "bob", "two", 0);
    CHECK(a > 0);
    CHECK(b > a);

    page_t p = { 0 };
    int more = -1;
    CHECK_EQ_INT(store_page(&s, 0, 50, collect, &p, &more), 2);
    CHECK_EQ_INT(more, 0);
    CHECK_EQ_INT(p.m[0].id, a);
    CHECK_EQ_STR(p.m[0].name, "alice");
    CHECK_EQ_STR(p.m[0].text, "one");
    CHECK_EQ_INT(p.m[1].timestamp, 2);
    store_close(&s);
}

TEST(pages_walk_back_without_gaps) {
    store_t s;
    store_open(&s, ":memory:", 0);
    fill(&s, 25);

    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 10, collect, &p, &more), 10);
    CHECK_EQ_INT(more, 1);
    CHECK_EQ_STR(p.m[0].text, "message 16");
    CHECK_EQ_STR(p.m[9].text, "message 25");

    page_t older = { 0 };
    CHECK_EQ_INT(store_page(&s, p.m[0].id, 10, collect, &older, &more), 10);
    CHECK_EQ_INT(more, 1);
    CHECK_EQ_STR(older.m[9].text, "message 15");

    page_t last = { 0 };
    CHECK_EQ_INT(store_page(&s, older.m[0].id, 10, collect, &last, &more), 5);
    CHECK_EQ_INT(more, 0);
    CHECK_EQ_STR(last.m[0].text, "message 1");
    store_close(&s);
}

TEST(page_size_is_capped) {
    store_t s;
    store_open(&s, ":memory:", 0);
    fill(&s, STORE_PAGE_MAX + 20);
    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 100000, collect, &p, &more), STORE_PAGE_MAX);
    CHECK_EQ_INT(more, 1);
    store_close(&s);
}

TEST(text_is_stored_verbatim) {
    /* Bound parameters: quotes and SQL in a message are just text. */
    store_t s;
    store_open(&s, ":memory:", 0);
    const char* evil = "'); DROP TABLE messages; -- Şükrü 👋";
    store_add(&s, 5, "mallory", evil, 0);
    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 10, collect, &p, &more), 1);
    CHECK_EQ_STR(p.m[0].text, evil);
    store_close(&s);
}

TEST(history_survives_reopening) {
    char path[] = "/tmp/tcpchat-store-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);

    store_t s;
    CHECK_EQ_INT(store_open(&s, path, 0), 0);
    fill(&s, 3);
    store_close(&s);

    CHECK_EQ_INT(store_open(&s, path, 0), 0);
    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 10, collect, &p, &more), 3);
    CHECK_EQ_STR(p.m[2].text, "message 3");
    CHECK(store_add(&s, 99, "carol", "after reopen", 0) > p.m[2].id);
    store_close(&s);

    char wal[64], shm[64];
    snprintf(wal, sizeof(wal), "%s-wal", path);
    snprintf(shm, sizeof(shm), "%s-shm", path);
    unlink(path);
    unlink(wal);
    unlink(shm);
}

TEST(flush_commits_the_turns_messages) {
    char path[] = "/tmp/tcpchat-store-XXXXXX";
    int fd = mkstemp(path);
    close(fd);
    store_t writer, reader;
    CHECK_EQ_INT(store_open(&writer, path, 0), 0);
    CHECK_EQ_INT(store_open(&reader, path, 0), 0);

    CHECK(store_add(&writer, 1, "alice", "one", 0) > 0);
    CHECK(store_add(&writer, 2, "alice", "two", 0) > 0);
    page_t p = { 0 };
    int more;
    /* The writer sees its own messages at once (for history requests)... */
    CHECK_EQ_INT(store_page(&writer, 0, 10, collect, &p, &more), 2);
    /* ...others only after the commit. */
    page_t q = { 0 };
    CHECK_EQ_INT(store_page(&reader, 0, 10, collect, &q, &more), 0);
    store_flush(&writer);
    CHECK_EQ_INT(store_page(&reader, 0, 10, collect, &q, &more), 2);

    store_close(&writer);
    store_close(&reader);
    char wal[64], shm[64];
    snprintf(wal, sizeof(wal), "%s-wal", path);
    snprintf(shm, sizeof(shm), "%s-shm", path);
    unlink(path);
    unlink(wal);
    unlink(shm);
}

TEST(replies_come_with_a_preview) {
    store_t s;
    store_open(&s, ":memory:", 0);
    uint64_t q = store_add(&s, 1, "ali", "yarın görüşelim mi?", 0);
    char longer[300];
    memset(longer, 'a', sizeof(longer) - 3);
    strcpy(longer + sizeof(longer) - 3, "ş"); /* a 2-byte letter at the very end */
    uint64_t q2 = store_add(&s, 2, "ali", longer, 0);
    store_add(&s, 3, "veli", "olur", q);
    store_add(&s, 4, "veli", "çok uzun", q2);

    page_t p = { 0 };
    int more;
    store_page(&s, 0, 10, collect, &p, &more);
    CHECK(p.m[2].reply_to == q);
    CHECK_EQ_STR(p.m[2].reply_name, "ali");
    CHECK_EQ_STR(p.m[2].reply_text, "yarın görüşelim mi?");
    CHECK_EQ_INT(strlen(p.m[3].reply_text), REPLY_PREVIEW_MAX);
    CHECK_EQ_INT(p.m[0].reply_to, 0);

    char name[NAME_MAX_LEN + 1], text[REPLY_PREVIEW_MAX + 1];
    CHECK_EQ_INT(store_preview(&s, q, name, text), 1);
    CHECK_EQ_STR(name, "ali");
    CHECK_EQ_INT(store_preview(&s, 9999, name, text), 0);
    store_close(&s);
}

TEST(previews_never_cut_a_character) {
    store_t s;
    store_open(&s, ":memory:", 0);
    char text[REPLY_PREVIEW_MAX + 10] = "";
    while (strlen(text) + 2 < sizeof(text) - 1) strcat(text, "ş"); /* 2 bytes each */
    uint64_t id = store_add(&s, 1, "ali", text, 0);
    char name[NAME_MAX_LEN + 1], preview[REPLY_PREVIEW_MAX + 1];
    store_preview(&s, id, name, preview);
    CHECK_EQ_INT(strlen(preview) % 2, 0);
    CHECK(strlen(preview) >= REPLY_PREVIEW_MAX - 1);
    store_close(&s);
}

TEST(reactions_are_grouped_by_emoji) {
    store_t s;
    store_open(&s, ":memory:", 0);
    uint64_t id = store_add(&s, 1, "ali", "selam", 0);
    CHECK_EQ_INT(store_react(&s, id, "veli", "👍", 1), 0);
    CHECK_EQ_INT(store_react(&s, id, "ayşe", "😂", 1), 0);
    CHECK_EQ_INT(store_react(&s, id, "ayşe", "👍", 1), 0);
    CHECK_EQ_INT(store_react(&s, id, "ayşe", "👍", 1), 0); /* twice counts once */

    static message_t m;
    CHECK_EQ_INT(store_reactions(&s, id, &m), 2);
    CHECK_EQ_INT(m.type, FT_REACTIONS);
    CHECK_EQ_STR(m.reactions[0].emoji, "👍"); /* first used first */
    CHECK_EQ_INT(m.reactions[0].count, 2);
    CHECK_EQ_STR(m.reactions[0].names[1], "ayşe");
    CHECK_EQ_INT(m.reactions[1].count, 1);

    CHECK_EQ_INT(store_react(&s, id, "ayşe", "😂", 0), 0);
    CHECK_EQ_INT(store_reactions(&s, id, &m), 1);
    CHECK_EQ_INT(store_react(&s, 9999, "ali", "👍", 1), STORE_NO_MESSAGE);
    store_close(&s);
}

TEST(reaction_kinds_are_limited) {
    store_t s;
    store_open(&s, ":memory:", 0);
    uint64_t id = store_add(&s, 1, "ali", "selam", 0);
    char e[8];
    for (int i = 0; i < REACTION_KINDS_MAX; i++) {
        snprintf(e, sizeof(e), "e%d", i);
        CHECK_EQ_INT(store_react(&s, id, "veli", e, 1), 0);
    }
    CHECK_EQ_INT(store_react(&s, id, "veli", "new", 1), STORE_TOO_MANY_KINDS);
    CHECK_EQ_INT(store_react(&s, id, "ayşe", "e0", 1), 0); /* an existing kind is fine */
    store_close(&s);
}

TEST(old_databases_get_the_reply_column) {
    char path[] = "/tmp/tcpchat-store-XXXXXX";
    int fd = mkstemp(path);
    close(fd);
    sqlite3* db;
    sqlite3_open(path, &db);
    sqlite3_exec(db, "CREATE TABLE messages (id INTEGER PRIMARY KEY, ts INTEGER NOT NULL, "
                     "name TEXT NOT NULL, text TEXT NOT NULL);"
                     "INSERT INTO messages(ts, name, text) VALUES (1, 'ali', 'eski');", NULL, NULL, NULL);
    sqlite3_close(db);

    store_t s;
    CHECK_EQ_INT(store_open(&s, path, 0), 0);
    uint64_t id = store_add(&s, 2, "veli", "yeni", 1);
    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 10, collect, &p, &more), 2);
    CHECK_EQ_STR(p.m[0].text, "eski");
    CHECK(p.m[1].id == id && p.m[1].reply_to == 1);
    CHECK_EQ_STR(p.m[1].reply_text, "eski");
    store_close(&s);
    char wal[64], shm[64];
    snprintf(wal, sizeof(wal), "%s-wal", path);
    snprintf(shm, sizeof(shm), "%s-shm", path);
    unlink(path);
    unlink(wal);
    unlink(shm);
}

TEST(prune_drops_only_old_messages) {
    const uint64_t day = 24ull * 3600 * 1000, now = 100 * day;
    store_t s;
    store_open(&s, ":memory:", 7);
    store_add(&s, now - 10 * day, "alice", "too old", 0);
    store_add(&s, now - 1 * day, "bob", "recent", 0);
    CHECK_EQ_INT(store_prune(&s, now), 1);

    page_t p = { 0 };
    int more;
    CHECK_EQ_INT(store_page(&s, 0, 10, collect, &p, &more), 1);
    CHECK_EQ_STR(p.m[0].text, "recent");
    store_close(&s);

    store_open(&s, ":memory:", 0); /* 0 = keep forever */
    store_add(&s, 1, "alice", "ancient", 0);
    CHECK_EQ_INT(store_prune(&s, now), 0);
    store_close(&s);
}

TEST(bad_path_fails_cleanly) {
    store_t s;
    CHECK_EQ_INT(store_open(&s, "/nonexistent-dir/x/chat.db", 0), -1);
    CHECK_EQ_INT(store_add(&s, 1, "a", "b", 0), 0);
}

#define DAY_MS (24ull * 3600 * 1000)

/* An account whose keys are all `fill` bytes. */
static account_t account(const char* name, uint8_t fill) {
    account_t a;
    memset(&a, fill, sizeof(a));
    snprintf(a.name, sizeof(a.name), "%s", name);
    a.last_seen = 0;
    return a;
}

TEST(accounts_belong_to_whoever_made_them_first) {
    store_t s;
    CHECK_EQ_INT(store_open(&s, ":memory:", 0), 0);
    account_t a = account("Şükrü", 1), m = account("şükrü", 2), got;

    CHECK_EQ_INT(store_get_account(&s, "Şükrü", &got), 0);
    CHECK_EQ_INT(store_create_account(&s, &a, 1000, 0), 0);
    CHECK_EQ_INT(store_create_account(&s, &m, 2000, 0), STORE_NAME_OWNED); /* case folded */
    CHECK_EQ_INT(store_get_account(&s, "ŞÜKRÜ", &got), 1);
    CHECK(strcmp(got.name, "Şükrü") == 0);                                  /* as its owner wrote it */
    CHECK_EQ_MEM(got.salt, a.salt, STORE_SALT_BYTES);
    CHECK_EQ_MEM(got.auth_pk, a.auth_pk, STORE_KEY_BYTES);
    CHECK_EQ_MEM(got.dm_pk, a.dm_pk, STORE_KEY_BYTES);
    CHECK_EQ_MEM(got.backup, a.backup, STORE_BACKUP_BYTES);
    CHECK_EQ_INT(got.last_seen, 1000);

    CHECK_EQ_INT(store_release_name(&s, "SÜKRÜ"), 0);                       /* a different name */
    CHECK_EQ_INT(store_release_name(&s, "şükrü"), 1);
    CHECK_EQ_INT(store_create_account(&s, &m, 3000, 0), 0);                 /* free again */
    CHECK_EQ_INT(store_get_account(&s, "Şükrü", &got), 1);
    CHECK_EQ_MEM(got.auth_pk, m.auth_pk, STORE_KEY_BYTES);
    store_close(&s);
}

TEST(unused_accounts_expire_only_when_asked) {
    store_t s;
    CHECK_EQ_INT(store_open(&s, ":memory:", 0), 0);
    account_t a = account("ali", 1), b = account("ali", 2), got;
    CHECK_EQ_INT(store_create_account(&s, &a, 0, 30), 0);
    store_touch_name(&s, "ALI", 10 * DAY_MS);                                 /* left after a long stay */
    CHECK_EQ_INT(store_create_account(&s, &b, 39 * DAY_MS, 30), STORE_NAME_OWNED);
    CHECK_EQ_INT(store_create_account(&s, &b, 41 * DAY_MS, 0), STORE_NAME_OWNED); /* no expiry */
    CHECK_EQ_INT(store_create_account(&s, &b, 41 * DAY_MS, 30), 0);         /* 31 days unused */
    CHECK_EQ_INT(store_get_account(&s, "ali", &got), 1);
    CHECK_EQ_MEM(got.auth_pk, b.auth_pk, STORE_KEY_BYTES);
    store_close(&s);
}

TEST(accounts_survive_a_restart) {
    char path[] = "/tmp/tcpchat_accounts_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    account_t a = account("ali", 1), b = account("ALI", 2), got;
    store_t s;
    CHECK_EQ_INT(store_open(&s, path, 0), 0);
    CHECK_EQ_INT(store_create_account(&s, &a, 1, 0), 0);
    store_close(&s);
    CHECK_EQ_INT(store_open(&s, path, 0), 0);
    CHECK_EQ_INT(store_create_account(&s, &b, 2, 0), STORE_NAME_OWNED);
    CHECK_EQ_INT(store_get_account(&s, "ali", &got), 1);
    CHECK_EQ_MEM(got.auth_pk, a.auth_pk, STORE_KEY_BYTES);
    store_close(&s);
    unlink(path);
    char extra[64];
    snprintf(extra, sizeof(extra), "%s-wal", path);
    unlink(extra);
    snprintf(extra, sizeof(extra), "%s-shm", path);
    unlink(extra);
}

int main(void) {
    RUN(ids_grow_and_newest_page_is_oldest_first);
    RUN(pages_walk_back_without_gaps);
    RUN(page_size_is_capped);
    RUN(text_is_stored_verbatim);
    RUN(history_survives_reopening);
    RUN(flush_commits_the_turns_messages);
    RUN(replies_come_with_a_preview);
    RUN(previews_never_cut_a_character);
    RUN(reactions_are_grouped_by_emoji);
    RUN(reaction_kinds_are_limited);
    RUN(old_databases_get_the_reply_column);
    RUN(prune_drops_only_old_messages);
    RUN(bad_path_fails_cleanly);
    RUN(accounts_belong_to_whoever_made_them_first);
    RUN(unused_accounts_expire_only_when_asked);
    RUN(accounts_survive_a_restart);
    return TEST_REPORT();
}
