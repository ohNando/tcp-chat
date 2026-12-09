#define _POSIX_C_SOURCE 200809L
#include "chat_client.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "frame.h"
#include "validate.h"

#define CONNECT_TIMEOUT_S 5.0
#define MAX_LINES 3000
#define HISTORY_PAGE 50
#define TYPING_RESEND_S 2.0
#define TYPING_SHOW_S 5.0

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static uint64_t wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Grows *buf to hold at least `need` items of `size` bytes; exits when out
 * of memory (nothing sensible is left to do in a chat client). */
static void* grow(void* buf, int* cap, int need, size_t size) {
    if (need <= *cap) return buf;
    int n = *cap ? *cap : 16;
    while (n < need) n *= 2;
    void* p = realloc(buf, (size_t)n * size);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        abort();
    }
    *cap = n;
    return p;
}

#define COPY(field, value) snprintf((field), sizeof(field), "%s", (value))

/* ------------------------------------------------------------------ */
/* Lines                                                               */
/* ------------------------------------------------------------------ */

/* Makes room for one more line at the end, dropping the oldest tenth when
 * MAX_LINES is reached. */
static struct ChatLine* new_line(struct ChatClient* c) {
    if (c->line_count >= MAX_LINES) {
        int drop = MAX_LINES / 10;
        memmove(c->lines, c->lines + drop, (size_t)(c->line_count - drop) * sizeof(*c->lines));
        c->line_count -= drop;
    }
    c->lines = grow(c->lines, &c->line_cap, c->line_count + 1, sizeof(*c->lines));
    struct ChatLine* l = &c->lines[c->line_count++];
    memset(l, 0, sizeof(*l));
    return l;
}

/* A system, error or DM line. ts 0 = now: system lines have no server
 * timestamp, and the chat view still puts them under the right day. */
static void add_line(struct ChatClient* c, enum LineKind kind, const char* text, const char* name, uint64_t ts,
                     bool own, const char* to) {
    struct ChatLine* l = new_line(c);
    l->kind = kind;
    COPY(l->text, text);
    COPY(l->name, name ? name : "");
    COPY(l->to, to ? to : "");
    l->timestamp = ts ? ts : wall_ms();
    l->own = own;
    c->lines_version++;
}

static void add_error(struct ChatClient* c, const char* text) {
    add_line(c, LINE_ERROR, text, NULL, 0, false, NULL);
}

static void add_system(struct ChatClient* c, const char* text) {
    add_line(c, LINE_SYSTEM, text, NULL, 0, false, NULL);
}

/* ------------------------------------------------------------------ */
/* Small sorted and unsorted sets                                      */
/* ------------------------------------------------------------------ */

/* Index of id in the sorted array, or where it would go (*found = 0). */
static int find_id(const uint64_t* ids, int n, uint64_t id, int* found) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (ids[mid] < id) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < n && ids[lo] == id;
    return lo;
}

static bool seen(const struct ChatClient* c, uint64_t id) {
    int found;
    find_id(c->seen_ids, c->seen_count, id, &found);
    return found;
}

static void mark_seen(struct ChatClient* c, uint64_t id) {
    int found, at = find_id(c->seen_ids, c->seen_count, id, &found);
    if (found) return;
    c->seen_ids = grow(c->seen_ids, &c->seen_cap, c->seen_count + 1, sizeof(*c->seen_ids));
    memmove(c->seen_ids + at + 1, c->seen_ids + at, (size_t)(c->seen_count - at) * sizeof(*c->seen_ids));
    c->seen_ids[at] = id;
    c->seen_count++;
}

/* Index of the message's reactions in the sorted array, or where they go. */
static int find_reactions(const struct ChatClient* c, uint64_t id, int* found) {
    int lo = 0, hi = c->reaction_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (c->reactions[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < c->reaction_count && c->reactions[lo].id == id;
    return lo;
}

const struct Reactions* chat_client_reactions(const struct ChatClient* c, uint64_t id) {
    int found, at = find_reactions(c, id, &found);
    return found ? &c->reactions[at] : NULL;
}

/* Replaces the reactions on a message (an empty list removes them). */
static void set_reactions(struct ChatClient* c, const message_t* m) {
    int found, at = find_reactions(c, m->id, &found);
    if (found) {
        free(c->reactions[at].list);
        if (m->reaction_count == 0) {
            memmove(c->reactions + at, c->reactions + at + 1,
                    (size_t)(c->reaction_count - at - 1) * sizeof(*c->reactions));
            c->reaction_count--;
            return;
        }
    } else {
        if (m->reaction_count == 0) return;
        c->reactions = grow(c->reactions, &c->reaction_cap, c->reaction_count + 1, sizeof(*c->reactions));
        memmove(c->reactions + at + 1, c->reactions + at, (size_t)(c->reaction_count - at) * sizeof(*c->reactions));
        c->reaction_count++;
    }
    struct Reactions* r = &c->reactions[at];
    r->id = m->id;
    r->count = m->reaction_count;
    r->list = calloc((size_t)r->count, sizeof(*r->list));
    if (!r->list) abort();
    for (int i = 0; i < r->count; i++) {
        const reaction_t* in = &m->reactions[i];
        struct Reaction* out = &r->list[i];
        COPY(out->emoji, in->emoji);
        out->count = in->count;
        out->shown = in->shown < REACTION_NAMES_MAX ? in->shown : REACTION_NAMES_MAX;
        for (int k = 0; k < out->shown; k++) COPY(out->names[k], in->names[k]);
    }
}

static void clear_reactions(struct ChatClient* c) {
    for (int i = 0; i < c->reaction_count; i++) free(c->reactions[i].list);
    c->reaction_count = 0;
}

static struct Peer* find_peer(const struct ChatClient* c, const char* name) {
    for (int i = 0; i < c->peer_count; i++)
        if (!strcmp(c->peers[i].name, name)) return &c->peers[i];
    return NULL;
}

static void set_peer(struct ChatClient* c, const char* name, const uint8_t key[DM_KEY_BYTES]) {
    struct Peer* p = find_peer(c, name);
    if (!p) {
        c->peers = grow(c->peers, &c->peer_cap, c->peer_count + 1, sizeof(*c->peers));
        p = &c->peers[c->peer_count++];
        COPY(p->name, name);
    }
    memcpy(p->key, key, DM_KEY_BYTES);
}

static void remove_peer(struct ChatClient* c, const char* name) {
    struct Peer* p = find_peer(c, name);
    if (p) *p = c->peers[--c->peer_count];
}

/* Typing names are kept sorted, so the indicator does not jump around. */
static void stop_typing(struct ChatClient* c, const char* name) {
    for (int i = 0; i < c->typing_count; i++)
        if (!strcmp(c->typing[i].name, name)) {
            memmove(c->typing + i, c->typing + i + 1, (size_t)(c->typing_count - i - 1) * sizeof(*c->typing));
            c->typing_count--;
            return;
        }
}

static void start_typing(struct ChatClient* c, const char* name) {
    int i = 0;
    while (i < c->typing_count && strcmp(c->typing[i].name, name) < 0) i++;
    if (i < c->typing_count && !strcmp(c->typing[i].name, name)) {
        c->typing[i].until = now_s() + TYPING_SHOW_S;
        return;
    }
    if (c->typing_count == CHAT_TYPING_MAX) return;
    memmove(c->typing + i + 1, c->typing + i, (size_t)(c->typing_count - i) * sizeof(*c->typing));
    COPY(c->typing[i].name, name);
    c->typing[i].until = now_s() + TYPING_SHOW_S;
    c->typing_count++;
}

static void add_user(struct ChatClient* c, const char* name) {
    for (int i = 0; i < c->user_count; i++)
        if (!strcmp(c->users[i], name)) return;
    if (c->user_count < USERS_MAX) COPY(c->users[c->user_count++], name);
}

static void remove_user(struct ChatClient* c, const char* name) {
    for (int i = 0; i < c->user_count; i++)
        if (!strcmp(c->users[i], name)) {
            memmove(c->users + i, c->users + i + 1, (size_t)(c->user_count - i - 1) * sizeof(c->users[0]));
            c->user_count--;
            return;
        }
}

/* ------------------------------------------------------------------ */
/* Connection lifecycle                                                */
/* ------------------------------------------------------------------ */

static int emit(void* ctx, const uint8_t* body, size_t len);
static int verify(void* ctx, const unsigned char pk[IDENTITY_PK_BYTES]);
static void flush_output(struct ChatClient* c);

void chat_client_init(struct ChatClient* c, const char* key_file) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->has_older = -1;
    c->scratch = malloc(sizeof(*c->scratch));
    c->plain = malloc(RECORD_MAX_BODY);
    if (!c->scratch || !c->plain) abort();
    framer_init(&c->in, RECORD_MAX_BODY);
    if (known_servers_path(c->known_path, sizeof(c->known_path)) != 0) c->known_path[0] = '\0';

    char key_path[CONFIG_PATH_MAX];
    int created = 0;
    if (key_file && key_file[0])
        COPY(key_path, key_file);
    else if (user_key_path(key_path, sizeof(key_path)) < 0)
        key_path[0] = '\0';
    c->have_key = key_path[0] && user_key_load_or_create(&c->my_key, key_path, &created) == 0;
    if (!c->have_key) add_error(c, "Cannot load the private-message key; DMs are disabled.");
}

/* Waits for a running password hash (at most a fraction of a second). */
static void stop_derive(struct ChatClient* c) {
    if (c->deriving) pthread_join(c->derive_thread, NULL);
    c->deriving = 0;
}

static void close_socket(struct ChatClient* c) {
    stop_derive(c);
    account_keys_wipe(&c->keys);
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    secure_wipe(&c->sec);
    c->out_len = c->out_off = 0;
    framer_free(&c->in);
    framer_init(&c->in, RECORD_MAX_BODY);
    c->tx_seq = 0;
    c->page_count = 0; /* a page cut off by the drop is asked for again later */
    c->loading_older = false;
    c->user_count = 0;
    c->peer_count = 0;
    c->typing_count = 0;
    c->typing_active = false;
}

void chat_client_free(struct ChatClient* c) {
    close_socket(c);
    sodium_memzero(&c->login, sizeof(c->login));
    framer_free(&c->in);
    user_key_wipe(&c->my_key);
    clear_reactions(c);
    free(c->reactions);
    free(c->lines);
    free(c->page);
    free(c->seen_ids);
    free(c->peers);
    free(c->out);
    free(c->scratch);
    free(c->plain);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

void chat_client_disconnect(struct ChatClient* c) {
    close_socket(c);
    c->state = CONN_DISCONNECTED;
}

/* Remembers and shows an error, and drops the connection. */
static void fail(struct ChatClient* c, const char* why) {
    COPY(c->last_error, why);
    add_error(c, why);
    chat_client_disconnect(c);
}

/* fail() with "what: strerror(err)". */
static void fail_errno(struct ChatClient* c, const char* what, int err) {
    char buf[CHAT_ERROR_MAX];
    snprintf(buf, sizeof(buf), "%s: %s", what, strerror(err));
    fail(c, buf);
}

bool chat_client_connect(struct ChatClient* c, const char* host, int port, const struct ChatLogin* login) {
    chat_client_disconnect(c);
    if (c->host != host) COPY(c->host, host);
    if (&c->login != login) c->login = *login;
    COPY(c->name, c->login.name);
    c->auth_error = 0;
    c->signed_in = false;
    c->port = port;
    snprintf(c->hostport, sizeof(c->hostport), "%s:%d", c->host, port);
    c->last_error[0] = '\0';
    c->trust_pending = c->identity_changed = false;

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = NULL;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);
    /* Note: getaddrinfo() itself blocks; fine for localhost and IP literals. */
    int rc = getaddrinfo(c->host, port_str, &hints, &res);
    if (rc != 0) {
        char buf[CHAT_ERROR_MAX];
        snprintf(buf, sizeof(buf), "Cannot resolve host: %s", gai_strerror(rc));
        fail(c, buf);
        return false;
    }

    c->fd = socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
    if (c->fd < 0) {
        freeaddrinfo(res);
        fail_errno(c, "socket", errno);
        return false;
    }
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL, 0) | O_NONBLOCK);
    int one = 1; /* small, latency sensitive messages: no Nagle */
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    rc = connect(c->fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (rc < 0 && errno != EINPROGRESS) {
        fail_errno(c, "connect", errno);
        return false;
    }

    c->state = CONN_CONNECTING;
    c->connect_started = now_s();
    return true;
}

static bool send_message(struct ChatClient* c, const message_t* m, bool final) {
    static uint8_t frame[FRAME_MAX_SIZE];
    if (!secure_established(&c->sec)) return false;
    int n = message_encode(m, c->tx_seq++, frame, sizeof(frame));
    if (n < 0) return false;
    if (secure_send(&c->sec, frame, (size_t)n, final) < 0) return false;
    flush_output(c);
    return true;
}

void chat_client_quit(struct ChatClient* c) {
    if (c->state == CONN_CHATTING) {
        message_init(c->scratch, FT_QUIT);
        send_message(c, c->scratch, true);
        flush_output(c);
    }
    chat_client_disconnect(c);
    add_system(c, "You left the chat.");
}

/* ------------------------------------------------------------------ */
/* Per-frame pump                                                      */
/* ------------------------------------------------------------------ */

static void finish_connect(struct ChatClient* c) {
    int err = 0;
    socklen_t len = sizeof(err);
    getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err != 0) {
        fail_errno(c, "Cannot connect", err);
        return;
    }
    c->state = CONN_HANDSHAKING;
    if (secure_client_init(&c->sec, verify, emit, c) < 0) fail(c, "Cannot start the handshake.");
}

static void handle_record(struct ChatClient* c, const uint8_t* body, size_t len);
static void derive_done(struct ChatClient* c);

static void read_socket(struct ChatClient* c) {
    size_t avail;
    uint8_t* space = framer_space(&c->in, &avail);
    ssize_t n = recv(c->fd, space, avail, 0);
    if (n == 0) {
        if (!c->trust_pending && !c->identity_changed) fail(c, "Server closed the connection.");
        else chat_client_disconnect(c);
        return;
    }
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) fail_errno(c, "Read error", errno);
        return;
    }
    framer_commit(&c->in, (size_t)n);

    const uint8_t* body;
    size_t len;
    int r = 0;
    while (c->fd >= 0 && (r = framer_next(&c->in, &body, &len)) == 1) handle_record(c, body, len);
    if (c->fd >= 0 && r < 0) fail(c, "Oversized record from server.");
}

static void flush_output(struct ChatClient* c) {
    while (c->fd >= 0 && c->out_off < c->out_len) {
        ssize_t n = send(c->fd, c->out + c->out_off, c->out_len - c->out_off, MSG_NOSIGNAL);
        if (n > 0) {
            c->out_off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        fail_errno(c, "Write error", errno);
        return;
    }
    c->out_len = c->out_off = 0;
}

void chat_client_poll(struct ChatClient* c) {
    if (c->fd < 0) return;

    struct pollfd p = { c->fd, POLLIN, 0 };
    if (c->state == CONN_CONNECTING || c->out_off < c->out_len) p.events |= POLLOUT;
    if (poll(&p, 1, 0) < 0) return; /* zero timeout: never blocks the UI */

    if (__atomic_load_n(&c->deriving, __ATOMIC_ACQUIRE) == 2) derive_done(c);
    if (c->fd < 0) return;

    if (c->state == CONN_CONNECTING) {
        if (p.revents & (POLLOUT | POLLERR | POLLHUP))
            finish_connect(c);
        else if (now_s() - c->connect_started > CONNECT_TIMEOUT_S)
            fail(c, "Connection timed out.");
        return;
    }

    if (p.revents & (POLLIN | POLLERR | POLLHUP)) read_socket(c);
    if (c->fd >= 0 && (p.revents & POLLOUT)) flush_output(c);
}

/* ------------------------------------------------------------------ */
/* Secure channel callbacks                                            */
/* ------------------------------------------------------------------ */

/* Queues one record (header + body) for sending. */
static int emit(void* ctx, const uint8_t* body, size_t len) {
    struct ChatClient* c = ctx;
    size_t need = c->out_len + RECORD_HEADER_SIZE + len;
    if (need > c->out_cap) {
        size_t cap = c->out_cap ? c->out_cap : 4096;
        while (cap < need) cap *= 2;
        uint8_t* p = realloc(c->out, cap);
        if (!p) return -1;
        c->out = p;
        c->out_cap = cap;
    }
    record_put_header(c->out + c->out_len, (uint32_t)len);
    memcpy(c->out + c->out_len + RECORD_HEADER_SIZE, body, len);
    c->out_len = need;
    return 0;
}

static int verify(void* ctx, const unsigned char pk[IDENTITY_PK_BYTES]) {
    struct ChatClient* c = ctx;
    identity_fingerprint(pk, c->server_fp);
    if (!c->known_path[0]) {
        COPY(c->last_error, "Cannot locate the known_servers file (is HOME set?).");
        return -1;
    }

    unsigned char pinned[IDENTITY_PK_BYTES];
    int found = known_servers_lookup(c->known_path, c->hostport, pinned);
    if (found < 0) {
        snprintf(c->last_error, sizeof(c->last_error), "Cannot read %s", c->known_path);
        return -1;
    }
    if (found == 1) {
        if (sodium_memcmp(pinned, pk, IDENTITY_PK_BYTES) == 0) return 0;
        identity_fingerprint(pinned, c->pinned_fp);
        c->identity_changed = true;
        return -1;
    }

    /* Unknown server: refuse for now; the UI decides (the desktop app
     * remembers it right away, trust on first use like the web client). */
    memcpy(c->pending_pk, pk, IDENTITY_PK_BYTES);
    c->trust_pending = true;
    return -1;
}

void chat_client_accept_pending_key(struct ChatClient* c) {
    if (!c->trust_pending) return;
    c->trust_pending = false;
    if (known_servers_add(c->known_path, c->hostport, c->pending_pk) < 0) {
        char buf[CHAT_ERROR_MAX];
        snprintf(buf, sizeof(buf), "Cannot write %s", c->known_path);
        fail(c, buf);
        return;
    }
    chat_client_connect(c, c->host, c->port, &c->login);
}

void chat_client_reject_pending_key(struct ChatClient* c) {
    c->trust_pending = c->identity_changed = false;
    chat_client_disconnect(c);
}

/* ------------------------------------------------------------------ */
/* Records and messages                                                */
/* ------------------------------------------------------------------ */

static void handle_message(struct ChatClient* c, const message_t* m);

static void handle_record(struct ChatClient* c, const uint8_t* body, size_t len) {
    size_t plen;
    int r = secure_recv(&c->sec, body, len, c->plain, RECORD_MAX_BODY, &plen);
    if (r == SECURE_ERR) {
        if (c->trust_pending || c->identity_changed) {
            chat_client_disconnect(c); /* the UI explains what happened */
            return;
        }
        char buf[CHAT_ERROR_MAX];
        snprintf(buf, sizeof(buf), "Secure channel error: %s", c->sec.error ? c->sec.error : "unknown");
        fail(c, buf);
        return;
    }
    if (r == SECURE_NONE) {
        if (c->state == CONN_HANDSHAKING && secure_established(&c->sec)) {
            /* Signing in starts with the account's salt (account.h). */
            c->state = CONN_REGISTERING;
            message_init(c->scratch, FT_SALT_REQ);
            COPY(c->scratch->name, c->name);
            send_message(c, c->scratch, false);
        }
        return;
    }
    if (message_decode(c->plain, plen, c->scratch, NULL) < 0) {
        fail(c, "Malformed frame from server.");
        return;
    }
    handle_message(c, c->scratch);
}

/* History replayed after a reconnect must not repeat lines. */
static bool already_shown(const struct ChatClient* c, const message_t* m) {
    if (m->id) return seen(c, m->id);
    /* Timestamps are not unique on their own (two messages can share a
     * millisecond), so compare the whole message. */
    for (int i = 0; i < c->line_count; i++) {
        const struct ChatLine* l = &c->lines[i];
        if (l->kind == LINE_CHAT && l->timestamp == m->timestamp && !strcmp(l->name, m->name) &&
            !strcmp(l->text, m->text))
            return true;
    }
    return false;
}

static void fill_chat(struct ChatClient* c, struct ChatLine* l, const message_t* m) {
    memset(l, 0, sizeof(*l));
    l->kind = LINE_CHAT;
    COPY(l->name, m->name);
    COPY(l->text, m->text);
    l->timestamp = m->timestamp;
    l->own = !strcmp(c->name, m->name);
    l->history = (m->flags & FLAG_HISTORY) != 0;
    l->id = m->id;
    l->reply_to = m->reply_to;
    COPY(l->reply_name, m->reply_name);
    COPY(l->reply_text, m->reply_text);
}

static void on_chat(struct ChatClient* c, const message_t* m) {
    if (already_shown(c, m)) return;
    if (m->id) {
        mark_seen(c, m->id);
        if (!c->oldest_id || m->id < c->oldest_id) c->oldest_id = m->id;
    }
    if (m->flags & FLAG_PAGE) { /* an older page: shown at once on HISTORY_END */
        c->page = grow(c->page, &c->page_cap, c->page_count + 1, sizeof(*c->page));
        fill_chat(c, &c->page[c->page_count++], m);
        return;
    }
    if (!(m->flags & FLAG_HISTORY)) stop_typing(c, m->name); /* the message ends their typing */
    fill_chat(c, new_line(c), m);
    c->lines_version++;
}

/* The older page goes in front of everything. */
static void on_history_end(struct ChatClient* c, const message_t* m) {
    if ((m->flags & FLAG_PAGE) && c->page_count) {
        int n = c->page_count;
        c->lines = grow(c->lines, &c->line_cap, c->line_count + n, sizeof(*c->lines));
        memmove(c->lines + n, c->lines, (size_t)c->line_count * sizeof(*c->lines));
        memcpy(c->lines, c->page, (size_t)n * sizeof(*c->lines));
        c->line_count += n;
        c->page_count = 0;
        c->prepend_version++;
    }
    if (m->flags & FLAG_PAGE) c->loading_older = false;
    c->has_older = m->more ? 1 : 0;
}

/* Keys are pinned per server and name (known_peers); a different key for
 * the same name gets a warning with the new safety number. */
static void on_peer_key(struct ChatClient* c, const message_t* m) {
    char path[CONFIG_PATH_MAX];
    char who[sizeof(c->hostport) + NAME_MAX_LEN + 2];
    snprintf(who, sizeof(who), "%s/%s", c->hostport, m->name);
    if (config_path("known_peers", "TCPCHAT_KNOWN_PEERS", path, sizeof(path)) == 0) {
        unsigned char pinned[DM_KEY_BYTES];
        int found = known_servers_lookup(path, who, pinned);
        if (found == 0) {
            known_servers_add(path, who, m->key);
        } else if (found == 1 && sodium_memcmp(pinned, m->key, DM_KEY_BYTES) != 0) {
            set_peer(c, m->name, m->key);
            char safety[DM_SAFETY_STR_LEN];
            chat_client_safety_with(c, m->name, safety);
            char buf[CHAT_ERROR_MAX];
            snprintf(buf, sizeof(buf),
                     "The private-message key of %s has CHANGED. They may have a new device, or the server is "
                     "intercepting. Compare the new safety number: %s",
                     m->name, safety);
            add_error(c, buf);
            known_servers_add(path, who, m->key);
        }
    }
    set_peer(c, m->name, m->key);
}

static void on_dm(struct ChatClient* c, const message_t* m) {
    /* Our own echo is "to" someone else; their key opens it too. */
    bool own = !strcmp(c->name, m->name);
    const struct Peer* p = find_peer(c, own ? m->to : m->name);
    uint64_t sent_at;
    static char text[TEXT_MAX_LEN + 1];
    if (!c->have_key || !p || dm_open(&c->my_key, p->key, m->nonce, m->box, m->box_len, &sent_at, text) < 0) {
        char buf[CHAT_ERROR_MAX];
        snprintf(buf, sizeof(buf), "Could not decrypt a private message from %s.", m->name);
        add_error(c, buf);
        return;
    }
    add_line(c, LINE_DM, text, m->name, m->timestamp, own, m->to);
}

/* ------------------------------------------------------------------ */
/* Signing in                                                          */
/* ------------------------------------------------------------------ */

/* Ends a sign-in attempt that cannot work as it is. */
static void auth_fail(struct ChatClient* c, int code, const char* why) {
    c->auth_error = code;
    fail(c, why);
}

static void* derive_main(void* arg) {
    struct ChatClient* c = arg;
    c->derive_rc = account_derive(c->login.password, c->new_salt, &c->keys);
    __atomic_store_n(&c->deriving, 2, __ATOMIC_RELEASE);
    return NULL;
}

static void send_login(struct ChatClient* c) {
    message_init(c->scratch, FT_LOGIN);
    COPY(c->scratch->name, c->name);
    account_sign(&c->keys, c->sec.binding, c->name, c->scratch->sig);
    send_message(c, c->scratch, false);
}

/* A new account: our DM key goes to the server sealed with the password. */
static void send_register(struct ChatClient* c) {
    message_t* m = c->scratch;
    message_init(m, FT_REGISTER);
    COPY(m->name, c->name);
    memcpy(m->salt, c->new_salt, SALT_LEN);
    memcpy(m->auth_pk, c->keys.auth_pk, AUTH_PK_LEN);
    memcpy(m->key, c->my_key.pk, DM_KEY_BYTES);
    uint8_t nonce[ACCOUNT_NONCE_BYTES];
    randombytes_buf(nonce, sizeof(nonce));
    account_backup_seal(c->keys.backup_key, c->my_key.sk, nonce, m->backup);
    account_sign(&c->keys, c->sec.binding, c->name, m->sig);
    send_message(c, m, false);
}

/* The account exists (salt) or not: sign in, or register. */
static void on_salt(struct ChatClient* c, const message_t* m) {
    if (c->state != CONN_REGISTERING || c->deriving) return;
    if (c->login.have_seed) { /* remembered: no password hash needed */
        if (!m->found) {
            auth_fail(c, ERR_NO_SUCH_ACCOUNT, "This account does not exist any more.");
            return;
        }
        account_keys_from_seed(c->login.auth_seed, &c->keys);
        send_login(c);
        return;
    }
    if (m->found && c->login.create) {
        auth_fail(c, ERR_NAME_TAKEN, "That name is taken. Sign in if it is yours, or pick another.");
        return;
    }
    if (!m->found && !c->login.create) {
        auth_fail(c, ERR_NO_SUCH_ACCOUNT, "There is no account with that name.");
        return;
    }
    c->registering = !m->found;
    if (m->found) memcpy(c->new_salt, m->salt, SALT_LEN);
    else randombytes_buf(c->new_salt, SALT_LEN);
    c->deriving = 1;
    if (pthread_create(&c->derive_thread, NULL, derive_main, c) != 0) {
        c->deriving = 0;
        auth_fail(c, ERR_PROTOCOL, "Cannot check the password.");
    }
}

/* The password hash is done: send LOGIN or REGISTER. */
static void derive_done(struct ChatClient* c) {
    pthread_join(c->derive_thread, NULL);
    c->deriving = 0;
    sodium_memzero(c->login.password, sizeof(c->login.password));
    if (c->derive_rc < 0) {
        auth_fail(c, ERR_PROTOCOL, "Not enough memory to check the password.");
        return;
    }
    if (c->registering) send_register(c);
    else send_login(c);
}

/* Our DM key, from the account: the same on every device. */
static void on_account_key(struct ChatClient* c, const message_t* m) {
    if (c->login.have_seed) { /* remembered on this device already */
        memcpy(c->my_key.sk, c->login.dm_sk, DM_KEY_BYTES);
        crypto_scalarmult_base(c->my_key.pk, c->my_key.sk);
        c->have_key = true;
        return;
    }
    if (account_backup_open(c->keys.backup_key, m->backup, &c->my_key) < 0) {
        add_error(c, "Could not open your private-message key.");
        return;
    }
    c->have_key = true;
}

static void handle_message(struct ChatClient* c, const message_t* m) {
    char buf[NAME_MAX_LEN + 32];
    switch (m->type) {
        case FT_SALT:
            on_salt(c, m);
            break;
        case FT_ACCOUNT_KEY:
            on_account_key(c, m);
            break;
        case FT_WELCOME:
            c->state = CONN_CHATTING;
            snprintf(c->name, sizeof(c->name), "%s", m->name); /* the account's spelling */
            snprintf(c->login.name, sizeof(c->login.name), "%s", m->name);
            c->last_error[0] = '\0';
            /* From now on the keys sign in again, no password needed. */
            c->signed_in = true;
            c->login.have_seed = true;
            memcpy(c->login.auth_seed, c->keys.auth_seed, ACCOUNT_SEED_BYTES);
            memcpy(c->login.dm_sk, c->my_key.sk, DM_KEY_BYTES);
            sodium_memzero(c->login.password, sizeof(c->login.password));
            c->login.create = false;
            account_keys_wipe(&c->keys);
            add_system(c, m->text);
            break;
        case FT_PEER_KEY:
            on_peer_key(c, m);
            break;
        case FT_DM_RECV:
            on_dm(c, m);
            break;
        case FT_CHAT:
            on_chat(c, m);
            break;
        case FT_REACTIONS:
            set_reactions(c, m);
            break;
        case FT_HISTORY_END:
            on_history_end(c, m);
            break;
        case FT_USER_TYPING:
            if (m->active) start_typing(c, m->name);
            else stop_typing(c, m->name);
            break;
        case FT_JOIN:
            add_user(c, m->name);
            snprintf(buf, sizeof(buf), "%s joined the chat", m->name);
            add_system(c, buf);
            break;
        case FT_LEAVE:
            stop_typing(c, m->name);
            remove_peer(c, m->name);
            remove_user(c, m->name);
            snprintf(buf, sizeof(buf), "%s left the chat", m->name);
            add_system(c, buf);
            break;
        case FT_USERS:
            c->user_count = 0;
            for (int i = 0; i < m->user_count && i < USERS_MAX; i++) COPY(c->users[c->user_count++], m->users[i]);
            break;
        case FT_PING: {
            /* Heartbeat: the server drops connections that stay silent. */
            static message_t pong;
            message_init(&pong, FT_PONG);
            send_message(c, &pong, false);
            break;
        }
        case FT_ERR:
            COPY(c->last_error, m->text);
            add_error(c, m->text);
            /* A refused sign-in ends this attempt (trying again by itself
             * would not help), and so does a newer sign-in elsewhere. */
            if (c->state == CONN_REGISTERING || m->code == ERR_SIGNED_IN_ELSEWHERE) {
                c->auth_error = m->code ? m->code : ERR_PROTOCOL;
                chat_client_disconnect(c);
            }
            break;
        default:
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */
/* ------------------------------------------------------------------ */

bool chat_client_send_text(struct ChatClient* c, const char* text, uint64_t reply_to) {
    if (c->state != CONN_CHATTING) return false;
    if (!text_valid(text)) {
        add_error(c, "Message is empty, too long or has control characters.");
        return false;
    }
    message_init(c->scratch, FT_MSG);
    COPY(c->scratch->text, text);
    c->scratch->reply_to = reply_to;
    c->typing_active = false; /* the message itself tells others we stopped */
    return send_message(c, c->scratch, false);
}

bool chat_client_react(struct ChatClient* c, uint64_t id, const char* emoji, bool on) {
    if (c->state != CONN_CHATTING || !id || !emoji_valid(emoji)) return false;
    message_init(c->scratch, FT_REACT);
    c->scratch->id = id;
    COPY(c->scratch->emoji, emoji);
    c->scratch->on = on ? 1 : 0;
    return send_message(c, c->scratch, false);
}

bool chat_client_can_dm(const struct ChatClient* c, const char* name) {
    return find_peer(c, name) != NULL;
}

bool chat_client_send_dm(struct ChatClient* c, const char* to, const char* text) {
    const struct Peer* p = find_peer(c, to);
    if (c->state != CONN_CHATTING || !c->have_key || !p) return false;
    message_init(c->scratch, FT_DM);
    COPY(c->scratch->to, to);
    if (dm_seal(&c->my_key, p->key, (uint64_t)time(NULL) * 1000u, text, c->scratch->nonce, c->scratch->box,
                &c->scratch->box_len) < 0) {
        add_error(c, "Message is empty, too long or has control characters.");
        return false;
    }
    return send_message(c, c->scratch, false);
}

void chat_client_safety_with(const struct ChatClient* c, const char* name, char* out) {
    const struct Peer* p = find_peer(c, name);
    out[0] = '\0';
    if (c->have_key && p) dm_safety_number(c->my_key.pk, p->key, out);
}

void chat_client_notify_typing(struct ChatClient* c, bool has_text) {
    if (c->state != CONN_CHATTING) return;
    double now = now_s();
    if (has_text && c->typing_active && now - c->typing_sent_at < TYPING_RESEND_S) return;
    if (!has_text && !c->typing_active) return;

    static message_t m;
    message_init(&m, FT_TYPING);
    m.active = has_text ? 1 : 0;
    if (send_message(c, &m, false)) {
        c->typing_active = has_text;
        c->typing_sent_at = now;
    }
}

int chat_client_typing_names(struct ChatClient* c, const char** names, int max) {
    double now = now_s();
    int n = 0;
    for (int i = 0; i < c->typing_count;) {
        if (c->typing[i].until <= now) {
            stop_typing(c, c->typing[i].name);
            continue;
        }
        if (n < max) names[n++] = c->typing[i].name;
        i++;
    }
    return n;
}

bool chat_client_request_users(struct ChatClient* c) {
    if (c->state != CONN_CHATTING) return false;
    message_init(c->scratch, FT_USERS_REQ);
    return send_message(c, c->scratch, false);
}

bool chat_client_load_older(struct ChatClient* c) {
    if (c->loading_older || c->has_older != 1 || !c->oldest_id || c->state != CONN_CHATTING) return false;
    if (c->line_count + HISTORY_PAGE > MAX_LINES) return false; /* keep what is on screen */
    message_init(c->scratch, FT_HISTORY_REQ);
    c->scratch->id = c->oldest_id;
    c->scratch->limit = HISTORY_PAGE;
    if (!send_message(c, c->scratch, false)) return false;
    c->loading_older = true;
    return true;
}
