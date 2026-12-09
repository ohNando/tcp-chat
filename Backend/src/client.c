#include "client.h"
#include "account.h"
#include "config.h"
#include "dm.h"
#include "framer.h"
#include "known_servers.h"
#include "message.h"
#include "network.h"
#include "secure.h"
#include "utility.h"
#include "validate.h"

#include <sodium.h>

#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int sockfd = -1;
static framer_t in;
static client_state_t state = CLIENT_HANDSHAKE;
static uint32_t tx_seq = 0;
static secure_t sec;

/* stdin is read with read(), not fgets(): stdio buffering does not mix
 * with poll(). Complete lines are cut out of this buffer. */
static char line_buf[CLIENT_LINE_MAX];
static size_t line_len = 0;
static int line_overflow = 0;
static int stdin_eof = 0;

static char my_name[NAME_MAX_LEN + 1];
static uint64_t oldest_id;  /* oldest message shown, for /history */
static uint8_t history_more; /* the server has messages older than oldest_id */
static int use_color = 0;
static char hostport[300];

/* Signing in: the account's salt from the server, the keys derived from
 * the password (kept until WELCOME, to open the DM key backup) and the new
 * password while it is typed a second time. */
static uint8_t account_salt[ACCOUNT_SALT_BYTES];
static account_keys_t account_keys;
static char new_password[256];

/* Private messages: our long-term key and the keys the server announced. */
static user_key_t my_key;
static struct {
    char name[NAME_MAX_LEN + 1];
    uint8_t pk[DM_KEY_BYTES];
} peers[USERS_MAX];
static size_t npeers;

/* ANSI colors, only used when stdout is a terminal. */
#define C_RESET  (use_color ? "\033[0m"  : "")
#define C_DIM    (use_color ? "\033[2m"  : "")
#define C_SELF   (use_color ? "\033[1;32m" : "")
#define C_OTHER  (use_color ? "\033[1;36m" : "")
#define C_INFO   (use_color ? "\033[33m" : "")
#define C_ERROR  (use_color ? "\033[1;31m" : "")
#define C_DM     (use_color ? "\033[1;35m" : "")

/* ---------------------------------------------------------------- */
/* Output                                                            */
/* ---------------------------------------------------------------- */

static void prompt(void) {
    switch (state) {
        case CLIENT_HANDSHAKE: return;
        case CLIENT_NAMING: printToConsole("Name: ", 0); return;
        case CLIENT_PASSWORD: printToConsole("Password: ", 0); return;
        case CLIENT_NEW_PASSWORD: printToConsole("New password: ", 0); return;
        case CLIENT_REPEAT_PASSWORD: printToConsole("Repeat it: ", 0); return;
        default: printToConsole(PROMPT, 0); return;
    }
}

/* While waiting for the server, typed lines stay buffered. */
static int input_blocked(void) {
    return state == CLIENT_HANDSHAKE || state == CLIENT_ASKING || state == CLIENT_REGISTERING ||
           state == CLIENT_QUITTING;
}

/* Passwords are not shown while typed (when stdin is a terminal). The
 * terminal's own settings are put back on exit, also on Ctrl-C. */
static struct termios saved_tty;
static int have_saved_tty = 0;

static void restore_tty(int sig) {
    if (have_saved_tty) tcsetattr(STDIN_FILENO, TCSANOW, &saved_tty);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void set_echo(int on) {
    struct termios t;
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &t) < 0) return;
    if (!have_saved_tty) {
        saved_tty = t;
        have_saved_tty = 1;
        signal(SIGINT, restore_tty);
        signal(SIGTERM, restore_tty);
    }
    if (on) t.c_lflag |= ECHO;
    else t.c_lflag &= ~(tcflag_t)ECHO;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
}

static void set_state(client_state_t s) {
    state = s;
    set_echo(s != CLIENT_PASSWORD && s != CLIENT_NEW_PASSWORD && s != CLIENT_REPEAT_PASSWORD);
}

/* Prints a line above the prompt. */
static void show(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void show(const char* fmt, ...) {
    char buf[TEXT_MAX_LEN + 256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    size_t n = strlen(buf);
    if (n + 1 < sizeof(buf)) {
        buf[n] = '\n';
        buf[n + 1] = '\0';
    }
    printToConsole(buf, 0);
    prompt();
}

/* Never trust the server with raw terminal bytes. */
static void sanitize(char* s) {
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7F) *s = '?';
}

/* ---------------------------------------------------------------- */
/* Network                                                           */
/* ---------------------------------------------------------------- */

static int send_all(const uint8_t* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(sockfd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* secure_t emit callback: one record = length prefix + body. */
static int emit_record(void* ctx, const uint8_t* body, size_t len) {
    (void)ctx;
    uint8_t hdr[RECORD_HEADER_SIZE];
    record_put_header(hdr, (uint32_t)len);
    if (send_all(hdr, sizeof(hdr)) < 0) return -1;
    return send_all(body, len);
}

/* secure_t verify callback: trust on first use, refuse changed keys. */
static int verify_server(void* ctx, const unsigned char pk[IDENTITY_PK_BYTES]) {
    const char* hostport = ctx;
    char path[KNOWN_PATH_MAX];
    char fp[FINGERPRINT_STR_LEN];
    unsigned char pinned[IDENTITY_PK_BYTES];

    identity_fingerprint(pk, fp);
    if (known_servers_path(path, sizeof(path)) < 0) {
        show("%s! Cannot locate known_servers file (is HOME set?).%s", C_ERROR, C_RESET);
        return -1;
    }

    int found = known_servers_lookup(path, hostport, pinned);
    if (found < 0) {
        show("%s! Cannot read %s: %s%s", C_ERROR, path, strerror(errno), C_RESET);
        return -1;
    }

    if (found == 0) {
        if (known_servers_add(path, hostport, pk) < 0) {
            show("%s! Cannot write %s: %s%s", C_ERROR, path, strerror(errno), C_RESET);
            return -1;
        }
        show("%s* New server %s\n* Fingerprint: %s\n* Saved to %s%s",
             C_INFO, hostport, fp, path, C_RESET);
        return 0;
    }

    if (sodium_memcmp(pinned, pk, IDENTITY_PK_BYTES) == 0) return 0;

    char old_fp[FINGERPRINT_STR_LEN];
    identity_fingerprint(pinned, old_fp);
    show("%s"
         "!!! WARNING: SERVER IDENTITY HAS CHANGED !!!\n"
         "! Someone may be intercepting this connection, or the server was\n"
         "! reinstalled with a new key. Connection refused.\n"
         "! Expected: %s\n"
         "! Received: %s\n"
         "! If the change is legitimate, remove the line for %s from\n"
         "! %s%s",
         C_ERROR, old_fp, fp, hostport, path, C_RESET);
    return -1;
}

/* Encodes, encrypts and sends. `final` ends our side of the stream. */
static int send_message_ex(const message_t* m, int final) {
    static uint8_t frame[FRAME_MAX_SIZE];
    int n = message_encode(m, tx_seq++, frame, sizeof(frame));
    if (n < 0) return -1;
    return secure_send(&sec, frame, (size_t)n, final);
}

static int send_message(const message_t* m) {
    return send_message_ex(m, 0);
}

/* ---------------------------------------------------------------- */
/* Private messages                                                  */
/* ---------------------------------------------------------------- */

static const uint8_t* peer_key(const char* name) {
    for (size_t i = 0; i < npeers; i++)
        if (name_equal(peers[i].name, name)) return peers[i].pk;
    return NULL;
}

static void forget_peer(const char* name) {
    for (size_t i = 0; i < npeers; i++)
        if (name_equal(peers[i].name, name)) {
            peers[i] = peers[--npeers];
            return;
        }
}

/* Remembers a member's key. Keys are pinned per server and name in
 * known_peers; a different key for the same name gets a loud warning. */
static void on_peer_key(const message_t* m) {
    char path[CONFIG_PATH_MAX], who[sizeof(hostport) + NAME_MAX_LEN + 2];
    uint8_t pinned[DM_KEY_BYTES];
    snprintf(who, sizeof(who), "%s/%s", hostport, m->name);

    if (config_path("known_peers", "TCPCHAT_KNOWN_PEERS", path, sizeof(path)) == 0) {
        int found = known_servers_lookup(path, who, pinned);
        if (found == 0) {
            known_servers_add(path, who, m->key);
        } else if (found == 1 && sodium_memcmp(pinned, m->key, DM_KEY_BYTES) != 0) {
            char safety[DM_SAFETY_STR_LEN];
            dm_safety_number(my_key.pk, m->key, safety);
            show("%s! The private-message key of %s has CHANGED.\n"
                 "! They may have a new device, or the server is intercepting.\n"
                 "! Compare the new safety number with them: %s%s",
                 C_ERROR, m->name, safety, C_RESET);
            known_servers_add(path, who, m->key); /* last entry wins */
        }
    }

    forget_peer(m->name);
    if (npeers < USERS_MAX) {
        snprintf(peers[npeers].name, sizeof(peers[npeers].name), "%s", m->name);
        memcpy(peers[npeers].pk, m->key, DM_KEY_BYTES);
        npeers++;
    }
}

static void on_dm(const message_t* m) {
    /* Our own echo is "to" someone else; their key opens it too. */
    const char* other = name_equal(m->name, my_name) ? m->to : m->name;
    const uint8_t* pk = peer_key(other);
    uint64_t sent_at;
    static char text[TEXT_MAX_LEN + 1];

    if (!pk || dm_open(&my_key, pk, m->nonce, m->box, m->box_len, &sent_at, text) < 0) {
        show("%s! Could not decrypt a private message from %s.%s", C_ERROR, m->name, C_RESET);
        return;
    }
    sanitize(text);
    char stamp[8];
    time_t t = (time_t)(m->timestamp / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(stamp, sizeof(stamp), "%H:%M", &tm);
    show("%s[%s] [private] %s -> %s: %s%s", C_DM, stamp, m->name, m->to, text, C_RESET);
}

/* /msg name text */
static int send_dm(const char* args) {
    static message_t m;
    char to[NAME_MAX_LEN + 1];
    const char* sp = strchr(args, ' ');
    size_t n = sp ? (size_t)(sp - args) : strlen(args);
    if (!sp || n == 0 || n > NAME_MAX_LEN || !sp[1]) {
        show("! Usage: /msg <name> <text>");
        return 0;
    }
    memcpy(to, args, n);
    to[n] = '\0';

    const uint8_t* pk = peer_key(to);
    if (!pk) {
        show("! No key for %s: not online, or their client has no private messages.", to);
        return 0;
    }
    message_init(&m, FT_DM);
    snprintf(m.to, sizeof(m.to), "%s", to);
    if (dm_seal(&my_key, pk, (uint64_t)time(NULL) * 1000u, sp + 1, m.nonce, m.box, &m.box_len) < 0) {
        show("! Message is empty, too long or has control characters.");
        return 0;
    }
    return send_message(&m);
}

/* /safety name */
static void show_safety(const char* name) {
    const uint8_t* pk = peer_key(name);
    if (!pk) {
        show("! No key for %s.", name);
        return;
    }
    char safety[DM_SAFETY_STR_LEN];
    dm_safety_number(my_key.pk, pk, safety);
    show("%s* Safety number with %s: %s\n* It must be the same on their screen.%s",
         C_INFO, name, safety, C_RESET);
}

static void handle_server_message(message_t* m) {
    sanitize(m->name);
    sanitize(m->text);
    for (uint16_t i = 0; i < m->user_count; i++) sanitize(m->users[i]);

    switch (m->type) {
        case FT_SALT:
            if (state != CLIENT_ASKING) break;
            memcpy(account_salt, m->salt, sizeof(account_salt));
            if (m->found) {
                set_state(CLIENT_PASSWORD);
                prompt();
            } else {
                set_state(CLIENT_NEW_PASSWORD);
                show("%s* There is no account named %s yet. Choose a password (at least %d characters) to "
                     "create it.%s",
                     C_INFO, my_name, ACCOUNT_PASSWORD_MIN, C_RESET); /* show() prompts */
            }
            break;
        case FT_ACCOUNT_KEY:
            /* Our DM key, from the account: the same on every device. */
            if (account_backup_open(account_keys.backup_key, m->backup, &my_key) < 0)
                show("%s! Could not open your private-message key.%s", C_ERROR, C_RESET);
            break;
        case FT_WELCOME:
            snprintf(my_name, sizeof(my_name), "%s", m->name); /* the account's spelling */
            set_state(CLIENT_CHATTING);
            account_keys_wipe(&account_keys);
            show("%s* %s%s", C_INFO, m->text, C_RESET);
            break;
        case FT_PEER_KEY:
            on_peer_key(m);
            break;
        case FT_DM_RECV:
            on_dm(m);
            break;
        case FT_HISTORY_END:
            /* Our /history request ran out of older messages. */
            if ((m->flags & FLAG_PAGE) && !m->more) show("%s* that was the beginning of the chat%s", C_INFO, C_RESET);
            history_more = m->more;
            break;
        case FT_CHAT: {
            char stamp[8];
            /* Remember the oldest message we have seen, for /history. */
            if ((m->flags & FLAG_HISTORY) && m->id && (!oldest_id || m->id < oldest_id)) oldest_id = m->id;
            time_t t = (time_t)(m->timestamp / 1000);
            struct tm tm;
            localtime_r(&t, &tm);
            strftime(stamp, sizeof(stamp), "%H:%M", &tm);
            int self = strcmp(m->name, my_name) == 0;
            /* A reply: the quoted message first, dimmed and shortened. */
            if (m->reply_to && m->reply_name[0]) {
                char quote[64];
                size_t n = strlen(m->reply_text);
                int cut = n >= sizeof(quote);
                if (cut) { /* never in the middle of a character */
                    n = sizeof(quote) - 1;
                    while (n > 0 && ((unsigned char)m->reply_text[n] & 0xC0) == 0x80) n--;
                }
                memcpy(quote, m->reply_text, n);
                quote[n] = '\0';
                for (char* q = quote; *q; q++) if (*q == '\n') *q = ' ';
                show("%s  ↪ %s: %s%s%s", C_DIM, m->reply_name, quote, cut ? "…" : "", C_RESET);
            }
            if (m->flags & FLAG_HISTORY) /* replayed: the whole line dimmed */
                show("%s[%s] %s: %s%s", C_DIM, stamp, m->name, m->text, C_RESET);
            else
                show("%s[%s]%s %s%s%s: %s", C_DIM, stamp, C_RESET,
                     self ? C_SELF : C_OTHER, m->name, C_RESET, m->text);
            break;
        }
        case FT_JOIN:
            show("%s* %s joined the chat%s", C_INFO, m->name, C_RESET);
            break;
        case FT_LEAVE:
            forget_peer(m->name);
            show("%s* %s left the chat%s", C_INFO, m->name, C_RESET);
            break;
        case FT_USERS: {
            char list[USERS_MAX * (NAME_MAX_LEN + 2)] = "";
            for (uint16_t i = 0; i < m->user_count; i++) {
                if (i) strcat(list, ", ");
                strcat(list, m->users[i]);
            }
            show("%s* online (%u): %s%s", C_INFO, m->user_count, list, C_RESET);
            break;
        }
        case FT_PING: {
            /* Heartbeat: the server drops connections that stay silent. */
            static message_t pong;
            message_init(&pong, FT_PONG);
            send_message(&pong);
            break;
        }
        case FT_ERR:
            if (state == CLIENT_ASKING || state == CLIENT_REGISTERING) set_state(CLIENT_NAMING);
            show("%s! %s%s", C_ERROR, m->text, C_RESET);
            break;
        default:
            break;
    }
}

/* Returns -1 when the connection is gone. */
static int handle_socket(void) {
    size_t avail;
    uint8_t* space = framer_space(&in, &avail);
    ssize_t n = recv(sockfd, space, avail, 0);
    if (n == 0) {
        if (state == CLIENT_QUITTING)
            printToConsole("* Bye!\n", 0);
        else
            show("! Server closed the connection.");
        return -1;
    }
    if (n < 0) {
        if (errno == EINTR || errno == EAGAIN) return 0;
        show("! Read error: %s", strerror(errno));
        return -1;
    }
    framer_commit(&in, (size_t)n);

    const uint8_t* body;
    size_t len;
    int r;
    static uint8_t plain[RECORD_MAX_BODY];
    static message_t m;
    while ((r = framer_next(&in, &body, &len)) == 1) {
        size_t plen;
        int s = secure_recv(&sec, body, len, plain, sizeof(plain), &plen);
        if (s == SECURE_ERR) {
            show("%s! Secure channel error: %s%s", C_ERROR, sec.error, C_RESET);
            return -1;
        }
        if (s == SECURE_NONE) {
            if (state == CLIENT_HANDSHAKE && secure_established(&sec)) {
                set_state(CLIENT_NAMING);
                show("%s* Secure connection established.%s", C_INFO, C_RESET);
            }
            continue;
        }
        if (message_decode(plain, plen, &m, NULL) < 0) {
            show("! Malformed frame from server.");
            return -1;
        }
        handle_server_message(&m);
    }
    if (r < 0) {
        show("! Oversized record from server.");
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* User input                                                        */
/* ---------------------------------------------------------------- */

static int handle_line(const char* line) {
    static message_t m;

    if (line[0] == '\0') {
        prompt();
        return 0;
    }

    if (state == CLIENT_NAMING) {
        if (strlen(line) > NAME_MAX_LEN) {
            show("! Name is too long (max %d bytes).", NAME_MAX_LEN);
            return 0;
        }
        /* Is there an account? Its salt comes back in SALT. */
        message_init(&m, FT_SALT_REQ);
        strcpy(m.name, line);
        strcpy(my_name, line);
        set_state(CLIENT_ASKING);
        return send_message(&m);
    }
    if (state == CLIENT_PASSWORD) {
        printToConsole("\n", 0);
        if (account_derive(line, account_salt, &account_keys) < 0) {
            show("! Not enough memory to check the password.");
            return 0;
        }
        message_init(&m, FT_LOGIN);
        strcpy(m.name, my_name);
        account_sign(&account_keys, sec.binding, my_name, m.sig);
        set_state(CLIENT_REGISTERING);
        return send_message(&m);
    }
    if (state == CLIENT_NEW_PASSWORD) {
        printToConsole("\n", 0);
        if (strlen(line) < ACCOUNT_PASSWORD_MIN || strlen(line) >= sizeof(new_password)) {
            show("! The password must be %d to %zu characters.", ACCOUNT_PASSWORD_MIN, sizeof(new_password) - 1);
            return 0;
        }
        snprintf(new_password, sizeof(new_password), "%s", line);
        set_state(CLIENT_REPEAT_PASSWORD);
        prompt();
        return 0;
    }
    if (state == CLIENT_REPEAT_PASSWORD) {
        printToConsole("\n", 0);
        int same = strcmp(line, new_password) == 0;
        if (!same) {
            sodium_memzero(new_password, sizeof(new_password));
            set_state(CLIENT_NEW_PASSWORD);
            show("! The passwords differ. Choose one again.");
            return 0;
        }
        /* A new account: a fresh salt, and this device's DM key, kept on the
         * server encrypted with the password. */
        message_init(&m, FT_REGISTER);
        strcpy(m.name, my_name);
        randombytes_buf(m.salt, sizeof(m.salt));
        int rc = account_derive(new_password, m.salt, &account_keys);
        sodium_memzero(new_password, sizeof(new_password));
        if (rc < 0) {
            show("! Not enough memory to set the password.");
            return 0;
        }
        uint8_t nonce[ACCOUNT_NONCE_BYTES];
        randombytes_buf(nonce, sizeof(nonce));
        account_backup_seal(account_keys.backup_key, my_key.sk, nonce, m.backup);
        memcpy(m.auth_pk, account_keys.auth_pk, sizeof(m.auth_pk));
        memcpy(m.key, my_key.pk, sizeof(m.key));
        account_sign(&account_keys, sec.binding, my_name, m.sig);
        set_state(CLIENT_REGISTERING);
        return send_message(&m);
    }

    if (line[0] == '/') {
        if (strcmp(line, "/quit") == 0 || strcmp(line, "/exit") == 0) {
            message_init(&m, FT_QUIT);
            set_state(CLIENT_QUITTING);
            /* Last record of our stream; the server closes, recv() sees EOF. */
            return send_message_ex(&m, 1);
        }
        if (strcmp(line, "/users") == 0) {
            message_init(&m, FT_USERS_REQ);
            return send_message(&m);
        }
        if (strncmp(line, "/msg ", 5) == 0) return send_dm(line + 5);
        if (strcmp(line, "/history") == 0) {
            if (!history_more) {
                show("%s* no earlier messages%s", C_INFO, C_RESET);
                return 0;
            }
            /* The terminal cannot insert above what is printed, so older
             * messages come out here, under a heading. */
            show("%s* earlier messages:%s", C_INFO, C_RESET);
            message_init(&m, FT_HISTORY_REQ);
            m.id = oldest_id;
            m.limit = 20;
            return send_message(&m);
        }
        if (strncmp(line, "/safety ", 8) == 0) {
            show_safety(line + 8);
            return 0;
        }
        if (strcmp(line, "/help") == 0) {
            show("* Commands: /users               list online users\n"
                 "*           /msg <name> <text>   end-to-end encrypted private message\n"
                 "*           /safety <name>       safety number to compare with <name>\n"
                 "*           /history             show 20 earlier messages\n"
                 "*           /quit                leave the chat\n"
                 "*           /help                show this help");
            return 0;
        }
        show("! Unknown command '%s'. Type /help.", line);
        return 0;
    }

    if (strlen(line) > TEXT_MAX_LEN) {
        show("! Message is too long (max %d bytes).", TEXT_MAX_LEN);
        return 0;
    }
    message_init(&m, FT_MSG);
    strcpy(m.text, line);
    if (send_message(&m) < 0) return -1;
    prompt();
    return 0;
}

/* Handles buffered complete lines. While a NAME is in flight, lines wait
 * in the buffer: otherwise text typed (or pasted) quickly would be sent
 * as another NAME before the server's answer arrives. */
static int process_lines(void) {
    char* nl;
    while (!input_blocked() &&
           (nl = memchr(line_buf, '\n', line_len)) != NULL) {
        *nl = '\0';
        if (nl > line_buf && nl[-1] == '\r') nl[-1] = '\0';

        if (line_overflow)
            line_overflow = 0; /* tail of an over-long line: drop it */
        else if (handle_line(line_buf) < 0)
            return -1;

        size_t used = (size_t)(nl - line_buf) + 1;
        memmove(line_buf, nl + 1, line_len - used);
        line_len -= used;
    }

    return 0;
}

/* Returns -1 to quit. */
static int handle_stdin(void) {
    ssize_t n = read(STDIN_FILENO, line_buf + line_len, sizeof(line_buf) - line_len);
    if (n <= 0) {
        stdin_eof = 1; /* Ctrl+D or closed pipe; finish pending lines first */
        return 0;
    }
    line_len += (size_t)n;
    if (process_lines() < 0) return -1;

    if (line_len == sizeof(line_buf) && !input_blocked()) {
        show("! Line too long, ignored.");
        line_overflow = 1;
        line_len = 0;
    }
    return 0;
}

/* ---------------------------------------------------------------- */

int main(int argc, char** argv) {
    const char* host = argc > 1 ? argv[1] : CLIENT_DEFAULT_HOST;
    int port = argc > 2 ? atoi(argv[2]) : CLIENT_DEFAULT_PORT;

    /* send() uses MSG_NOSIGNAL; this guards any other write path. */
    signal(SIGPIPE, SIG_IGN);

    if (sodium_init() < 0) {
        fprintf(stderr, "libsodium initialization failed\n");
        return 1;
    }
    use_color = isatty(STDOUT_FILENO);

    sockfd = connectToServer(host, port);
    if (sockfd < 0) return 1;
    if (framer_init(&in, RECORD_MAX_BODY) < 0) return 1;
    snprintf(hostport, sizeof(hostport), "%s:%d", host, port);

    char key_path[CONFIG_PATH_MAX];
    int created = 0;
    if (user_key_path(key_path, sizeof(key_path)) < 0 ||
        user_key_load_or_create(&my_key, key_path, &created) < 0) {
        fprintf(stderr, "(-)| Cannot load or create the private-message key.\n");
        return 1;
    }
    if (created) printf("(+)| Created your private-message key in %s\n", key_path);
    if (secure_client_init(&sec, verify_server, emit_record, hostport) < 0) {
        fprintf(stderr, "(-)| Cannot start handshake.\n");
        return 1;
    }

    struct pollfd fds[2] = {
        { .fd = STDIN_FILENO, .events = POLLIN },
        { .fd = sockfd, .events = POLLIN },
    };

    for (;;) {
        /* Negative fd: poll() ignores it. */
        fds[0].fd = stdin_eof ? -1 : STDIN_FILENO;
        fds[0].events = input_blocked() ? 0 : POLLIN;

        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (handle_socket() < 0) break;
            if (process_lines() < 0) break; /* state may have changed */
        }
        if (fds[0].revents & (POLLIN | POLLHUP)) {
            if (handle_stdin() < 0) break;
        }
        if (stdin_eof && !input_blocked() &&
            !memchr(line_buf, '\n', line_len))
            break;
    }

    printf("\n");
    set_echo(1);
    framer_free(&in);
    secure_wipe(&sec);
    user_key_wipe(&my_key);
    account_keys_wipe(&account_keys);
    close(sockfd);
    return 0;
}
