/* Headless smoke test for the chat client against a running server.
 *   client_smoke <host> <port>
 * Uses temporary key and known_servers files (TCPCHAT_KNOWN_SERVERS, ...)
 * so it never touches the user's real ones. */

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "chat_client.h"
#include "saved_login.h"

/* Every client of the test; all are polled while waiting. */
static struct ChatClient c, c2, partner, reader, late, c3, d2, d3;
static struct ChatClient* clients[8];
static int client_count;

static void start(struct ChatClient* who, const char* key_file) {
    chat_client_init(who, key_file);
    clients[client_count++] = who;
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void poll_all(void) {
    for (int i = 0; i < client_count; i++) chat_client_poll(clients[i]);
    struct timespec pause = { 0, 5 * 1000 * 1000 };
    nanosleep(&pause, NULL);
}

#define REQUIRE(cond, msg)                                                             \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "FAIL: %s (last error: %s)\n", msg, c.last_error);        \
            return 1;                                                                  \
        }                                                                              \
        printf("  PASS %s\n", msg);                                                    \
    } while (0)

/* Polls every client until cond holds (at most 3 s), then checks it. */
#define EVENTUALLY(cond, msg)                                                          \
    do {                                                                               \
        double end_ = now_s() + 3.0;                                                   \
        while (!(cond) && now_s() < end_) poll_all();                                  \
        REQUIRE(cond, msg);                                                            \
    } while (0)

static bool has_line(const struct ChatClient* who, enum LineKind kind, int own, const char* text) {
    for (int i = 0; i < who->line_count; i++) {
        const struct ChatLine* l = &who->lines[i];
        if (l->kind == kind && (own < 0 || l->own == own) && !strcmp(l->text, text)) return true;
    }
    return false;
}

static int chats(const struct ChatClient* who) {
    int n = 0;
    for (int i = 0; i < who->line_count; i++) n += who->lines[i].kind == LINE_CHAT;
    return n;
}

static const char* last_text(const struct ChatClient* who) {
    return who->line_count ? who->lines[who->line_count - 1].text : "";
}

static uint64_t first_id;

static bool reply_seen(const struct ChatClient* who) {
    for (int i = 0; i < who->line_count; i++) {
        const struct ChatLine* l = &who->lines[i];
        if (l->kind == LINE_CHAT && !strcmp(l->text, "cevap"))
            return l->reply_to == first_id && !strcmp(l->reply_name, "desktop") &&
                   !strcmp(l->reply_text, "merhaba from the desktop app");
    }
    return false;
}

/* The same bytes as the web's quick reaction (with U+FE0F). */
static const char HEART[] = "\xE2\x9D\xA4\xEF\xB8\x8F";

static int hearts(const struct ChatClient* who) {
    const struct Reactions* r = chat_client_reactions(who, first_id);
    for (int i = 0; r && i < r->count; i++)
        if (!strcmp(r->list[i].emoji, HEART)) return r->list[i].count;
    return 0;
}

/* A sign-in with a password; create = register the account. */
static struct ChatLogin login(const char* name, const char* password, bool create) {
    struct ChatLogin l;
    memset(&l, 0, sizeof(l));
    snprintf(l.name, sizeof(l.name), "%s", name);
    snprintf(l.password, sizeof(l.password), "%s", password);
    l.create = create;
    return l;
}

static bool same_safety(void) {
    char a[DM_SAFETY_STR_LEN], b[DM_SAFETY_STR_LEN];
    chat_client_safety_with(&c, "partner", a);
    chat_client_safety_with(&partner, "desktop", b);
    return a[0] && !strcmp(a, b);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s host port\n", argv[0]);
        return 2;
    }
    if (sodium_init() < 0) return 1;
    char dir[] = "/tmp/tcpchat_smoke_XXXXXX";
    if (!mkdtemp(dir)) return 1;
    char known[64], peers[64], key_a[64], key_b[64], key_c[64], logins[64];
    snprintf(known, sizeof(known), "%s/known_servers", dir);
    snprintf(peers, sizeof(peers), "%s/known_peers", dir);
    snprintf(key_a, sizeof(key_a), "%s/a.key", dir);
    snprintf(key_b, sizeof(key_b), "%s/b.key", dir);
    snprintf(key_c, sizeof(key_c), "%s/c.key", dir);
    snprintf(logins, sizeof(logins), "%s/logins", dir);
    setenv("TCPCHAT_LOGINS", logins, 1);
    setenv("TCPCHAT_KNOWN_SERVERS", known, 1);
    /* Never touch the user's real key or pinned peers. */
    setenv("TCPCHAT_KNOWN_PEERS", peers, 1);
    setenv("TCPCHAT_USER_KEY", key_a, 1);

    const char* host = argv[1];
    const int port = atoi(argv[2]);

    struct ChatLogin l;
    start(&c, NULL);
    l = login("desktop", "parola123", true);
    chat_client_connect(&c, host, port, &l);
    EVENTUALLY(c.trust_pending, "unknown server key asks for trust");
    REQUIRE(c.state == CONN_DISCONNECTED, "nothing is sent before the key is trusted");

    chat_client_accept_pending_key(&c);
    EVENTUALLY(c.state == CONN_CHATTING, "creates an account and joins after trusting");
    REQUIRE(c.login.have_seed && !c.login.password[0], "keeps the keys to sign in again, not the password");
    EVENTUALLY(c.user_count > 0, "receives the user list");

    chat_client_send_text(&c, "merhaba from the desktop app", 0);
    EVENTUALLY(has_line(&c, LINE_CHAT, 1, "merhaba from the desktop app"), "own message comes back from the server");

    /* Accounts: names are taken for good, and need their password. */
    start(&c2, NULL);
    l = login("DESKTOP", "baska12345", true);
    chat_client_connect(&c2, host, port, &l);
    EVENTUALLY(c2.auth_error == ERR_NAME_TAKEN && c2.state == CONN_DISCONNECTED,
               "an account cannot be created with a taken name");
    printf("    (%s)\n", c2.last_error);
    l = login("desktop", "yanlis123", false);
    chat_client_connect(&c2, host, port, &l);
    EVENTUALLY(c2.auth_error == ERR_WRONG_PASSWORD && c2.state == CONN_DISCONNECTED,
               "a wrong password is refused");
    l = login("nobody", "parola123", false);
    chat_client_connect(&c2, host, port, &l);
    EVENTUALLY(c2.auth_error == ERR_NO_SUCH_ACCOUNT, "signing in to a missing account is refused");

    start(&partner, key_b);
    l = login("partner", "parola456", true);
    chat_client_connect(&partner, host, port, &l);
    EVENTUALLY(partner.state == CONN_CHATTING, "a second user joins");
    EVENTUALLY(chat_client_can_dm(&c, "partner") && chat_client_can_dm(&partner, "desktop"),
               "both learn each other's private-message key");
    REQUIRE(same_safety(), "both see the same safety number");

    chat_client_send_dm(&c, "partner", "sadece sana, sifreli");
    EVENTUALLY(has_line(&partner, LINE_DM, 0, "sadece sana, sifreli"), "the recipient decrypts the DM");
    EVENTUALLY(has_line(&c, LINE_DM, 1, "sadece sana, sifreli"), "the sender decrypts its own echo");

    /* History: someone joining later gets the last 50 messages and can load
     * the older ones page by page. */
    for (int i = 1; i <= 60; i++) {
        char text[16];
        snprintf(text, sizeof(text), "bulk %d", i);
        chat_client_send_text(&partner, text, 0);
    }
    EVENTUALLY(!strcmp(last_text(&c), "bulk 60"), "sixty more messages arrive");

    start(&reader, NULL);
    l = login("reader", "parola789", true);
    chat_client_connect(&reader, host, port, &l);
    EVENTUALLY(reader.state == CONN_CHATTING && reader.has_older == 1, "a newcomer is told that older messages exist");
    REQUIRE(chats(&reader) == 50, "and receives the last 50");
    REQUIRE(chat_client_load_older(&reader), "asks for the page before them");
    EVENTUALLY(!reader.loading_older && reader.prepend_version == 1, "the older page arrives");
    REQUIRE(chats(&reader) == 61 && !strcmp(reader.lines[0].text, "merhaba from the desktop app"),
            "it goes above the others, oldest first");
    REQUIRE(reader.has_older == 0, "and that was the beginning of the chat");

    /* Replies and reactions. */
    for (int i = 0; i < c.line_count; i++)
        if (c.lines[i].kind == LINE_CHAT && !strcmp(c.lines[i].text, "merhaba from the desktop app"))
            first_id = c.lines[i].id;
    REQUIRE(first_id > 0, "stored messages carry their id");
    chat_client_send_text(&partner, "cevap", first_id);
    EVENTUALLY(reply_seen(&c) && reply_seen(&partner), "a reply arrives with the quoted message on both sides");

    REQUIRE(chat_client_react(&partner, first_id, HEART, true), "a reaction is sent");
    EVENTUALLY(hearts(&c) == 1 && hearts(&partner) == 1, "both see the reaction");
    REQUIRE(chat_client_react(&c, first_id, HEART, true), "a second person reacts the same way");
    EVENTUALLY(hearts(&c) == 2 && hearts(&partner) == 2, "the count goes up on both sides");

    start(&late, key_b);
    l = login("late", "parola000", true);
    chat_client_connect(&late, host, port, &l);
    EVENTUALLY(late.state == CONN_CHATTING && late.has_older == 1, "a newcomer joins");
    REQUIRE(chat_client_load_older(&late), "and asks for the older page");
    EVENTUALLY(!late.loading_older, "which arrives");
    EVENTUALLY(hearts(&late) == 2 && reply_seen(&late), "history brings the reply and the reactions");
    chat_client_quit(&late);

    REQUIRE(chat_client_react(&partner, first_id, HEART, false) && chat_client_react(&c, first_id, HEART, false),
            "both take it back");
    EVENTUALLY(!chat_client_reactions(&c, first_id) && !chat_client_reactions(&partner, first_id),
               "an empty list removes the reactions everywhere");
    chat_client_quit(&reader);

    /* The same account on another device (another local key file): the
     * newer sign-in takes over, with the same private-message key. */
    char safety_before[DM_SAFETY_STR_LEN], safety_after[DM_SAFETY_STR_LEN];
    chat_client_safety_with(&partner, "desktop", safety_before);
    start(&d2, key_c);
    l = login("Desktop", "parola123", false);
    chat_client_connect(&d2, host, port, &l);
    EVENTUALLY(d2.state == CONN_CHATTING, "the account signs in on a second device");
    EVENTUALLY(c.auth_error == ERR_SIGNED_IN_ELSEWHERE && c.state == CONN_DISCONNECTED,
               "the first device is told it signed in elsewhere");
    REQUIRE(!memcmp(d2.my_key.pk, c.my_key.pk, DM_KEY_BYTES), "the second device has the same DM key");
    chat_client_safety_with(&partner, "desktop", safety_after);
    REQUIRE(!strcmp(safety_before, safety_after), "so the safety number stays the same");
    chat_client_send_dm(&partner, "desktop", "yeni cihaza");
    EVENTUALLY(has_line(&d2, LINE_DM, 0, "yeni cihaza"), "and it reads private messages");

    /* "Keep me signed in": the remembered keys sign in without the password. */
    REQUIRE(saved_login_store("srv:1", &d2.login) == 0 && saved_login_store("other:2", &c.login) == 0,
            "the keys are written to the logins file");
    chat_client_quit(&d2);
    memset(&l, 0, sizeof(l));
    REQUIRE(saved_login_load("srv:1", &l) && l.have_seed && !strcmp(l.name, "desktop") && !l.password[0],
            "and read back for the same server, with the account's spelling and no password");
    start(&d3, key_c);
    chat_client_connect(&d3, host, port, &l);
    EVENTUALLY(d3.state == CONN_CHATTING, "remembered keys sign in without the password");
    REQUIRE(saved_login_forget("srv:1") == 0 && !saved_login_load("srv:1", &l) && saved_login_load("other:2", &l),
            "signing out forgets only that server");
    chat_client_quit(&d3);
    chat_client_quit(&partner);

    chat_client_quit(&c);
    REQUIRE(c.state == CONN_DISCONNECTED, "quit disconnects");

    /* Simulate a reinstalled server by pinning a different key for it. */
    FILE* f = fopen(known, "w");
    if (!f) return 1;
    fprintf(f, "%s:%d %064d\n", host, port, 0);
    fclose(f);
    start(&c3, NULL);
    l = login("desktop", "parola123", false);
    chat_client_connect(&c3, host, port, &l);
    EVENTUALLY(c3.identity_changed, "changed server key is detected");
    EVENTUALLY(c3.state == CONN_DISCONNECTED, "and the connection is refused");

    for (int i = 0; i < client_count; i++) chat_client_free(clients[i]);
    remove(known);
    remove(peers);
    remove(key_a);
    remove(key_b);
    remove(key_c);
    remove(logins);
    rmdir(dir);
    printf("  all passed\n");
    return 0;
}
