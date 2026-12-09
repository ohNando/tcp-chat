/* Nonblocking, single-threaded chat client for the desktop app.
 *
 * Call chat_client_poll() once per UI frame: it finishes a pending
 * connect(), reads and decrypts whatever arrived, and flushes queued output.
 * Nothing blocks, so the UI never freezes and no threads or locks are
 * needed.
 *
 * The UI reads the state straight from struct ChatClient (lines, users,
 * state, ...) and changes it only through the functions below. */
#ifndef CHAT_CLIENT_H
#define CHAT_CLIENT_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "account.h"
#include "dm.h"
#include "framer.h"
#include "identity.h"
#include "known_servers.h"
#include "message.h"
#include "secure.h"

#define CHAT_ERROR_MAX (KNOWN_PATH_MAX + 64) /* last_error: a server error or a message with a path */
#define CHAT_TYPING_MAX 64   /* names shown as typing at once */

enum ConnState {
    CONN_DISCONNECTED,
    CONN_CONNECTING,   /* TCP connect() in progress */
    CONN_HANDSHAKING,  /* secure channel being set up */
    CONN_REGISTERING,  /* signing in: SALT_REQ, the password hash, LOGIN or REGISTER */
    CONN_CHATTING,
};

enum LineKind { LINE_CHAT, LINE_SYSTEM, LINE_ERROR, LINE_DM };

struct ChatLine {
    enum LineKind kind;
    char name[NAME_MAX_LEN + 1];  /* Chat and Dm: the sender */
    char to[NAME_MAX_LEN + 1];    /* Dm only */
    char text[TEXT_MAX_LEN + 1];
    uint64_t timestamp;           /* ms since epoch (for system lines: when received) */
    bool own;
    bool history;                 /* replayed by the server when we joined */
    uint64_t id;                  /* the server's message id (Chat only; 0 = not stored) */
    /* A reply: the quoted message (reply_name is "" if it no longer exists). */
    uint64_t reply_to;
    char reply_name[NAME_MAX_LEN + 1];
    char reply_text[REPLY_PREVIEW_MAX + 1];
};

struct Reaction {
    char emoji[EMOJI_MAX_LEN + 1];
    int count;                    /* everybody who reacted */
    int shown;                    /* names below: the first few of them */
    char names[REACTION_NAMES_MAX][NAME_MAX_LEN + 1];
};

/* The reactions on one message. */
struct Reactions {
    uint64_t id;
    int count;
    struct Reaction* list;
};

struct Peer {                     /* a user's private-message key */
    char name[NAME_MAX_LEN + 1];
    uint8_t key[DM_KEY_BYTES];
};

struct Typing {
    char name[NAME_MAX_LEN + 1];
    double until;                 /* monotonic seconds */
};

/* How to sign in: a password, or the keys remembered from an earlier sign-in
 * on this device ("keep me signed in"). */
struct ChatLogin {
    char name[NAME_MAX_LEN + 1];
    char password[256];            /* wiped once used */
    bool create;                   /* register a new account */
    bool have_seed;                /* auth_seed and dm_sk below are set */
    uint8_t auth_seed[ACCOUNT_SEED_BYTES];
    uint8_t dm_sk[DM_KEY_BYTES];
};

struct ChatClient {
    /* ---- read by the UI ---- */
    enum ConnState state;
    char host[256];
    int port;
    char name[NAME_MAX_LEN + 1];
    char last_error[CHAT_ERROR_MAX];
    /* Sign-in: the login (after WELCOME it holds the keys to sign in again,
     * so reconnecting needs no password), and the error code that ended the
     * last attempt (ERR_WRONG_PASSWORD, ERR_SIGNED_IN_ELSEWHERE ...), 0 if
     * none: then reconnecting by itself would not help. */
    struct ChatLogin login;
    int auth_error;
    bool signed_in;                /* WELCOME came on this connection */

    struct ChatLine* lines;       /* oldest first */
    int line_count;
    uint64_t lines_version;       /* bumps when lines are added at the end */
    /* Bumps when a page of older lines was inserted at the front. */
    uint64_t prepend_version;
    int has_older;                /* older messages on the server: -1 not known, 0 no, 1 yes */
    bool loading_older;

    char users[USERS_MAX][NAME_MAX_LEN + 1];
    int user_count;

    /* Trust on first use: when the server key is unknown the handshake is
     * refused and the key is kept until the UI decides. */
    bool trust_pending;
    bool identity_changed;
    char server_fp[FINGERPRINT_STR_LEN];
    char pinned_fp[FINGERPRINT_STR_LEN];
    char known_path[KNOWN_PATH_MAX];

    /* ---- internal ---- */
    int line_cap;
    int fd;
    double connect_started;
    char hostport[300];

    framer_t in;
    uint8_t* out;                 /* queued output records */
    size_t out_len, out_cap, out_off;
    secure_t sec;
    uint32_t tx_seq;
    message_t* scratch;           /* ~8.5 KB, kept off the stack */
    uint8_t* plain;

    uint64_t* seen_ids;           /* chats on screen, by server id, sorted */
    int seen_count, seen_cap;
    struct Reactions* reactions;  /* sorted by id */
    int reaction_count, reaction_cap;
    uint64_t oldest_id;
    struct ChatLine* page;        /* an older page being received */
    int page_count, page_cap;

    user_key_t my_key;
    bool have_key;
    struct Peer* peers;
    int peer_count, peer_cap;

    struct Typing typing[CHAT_TYPING_MAX];
    int typing_count;
    bool typing_active;
    double typing_sent_at;

    unsigned char pending_pk[IDENTITY_PK_BYTES];

    /* The password hash runs on its own thread (Argon2id, ~0.1 s). */
    account_keys_t keys;
    uint8_t new_salt[ACCOUNT_SALT_BYTES];
    pthread_t derive_thread;
    int deriving;                  /* 0 no, 1 running, 2 done (atomic) */
    int derive_rc;
    bool registering;              /* the derived keys are for REGISTER */
};

/* `key_file` overrides where the private-message key lives (NULL or "" =
 * ~/.config/tcp-chat/user.key); tests use it for two users. */
void chat_client_init(struct ChatClient* c, const char* key_file);
void chat_client_free(struct ChatClient* c);

/* Starts connecting; signing in follows the handshake by itself. */
bool chat_client_connect(struct ChatClient* c, const char* host, int port, const struct ChatLogin* login);
void chat_client_disconnect(struct ChatClient* c);
void chat_client_poll(struct ChatClient* c);
/* Says goodbye to the server and disconnects. */
void chat_client_quit(struct ChatClient* c);

/* `reply_to`: server id of the message being answered (0 = none). */
bool chat_client_send_text(struct ChatClient* c, const char* text, uint64_t reply_to);
/* Adds (on) or removes our reaction to a stored message. */
bool chat_client_react(struct ChatClient* c, uint64_t id, const char* emoji, bool on);
/* The reactions on a message, or NULL. */
const struct Reactions* chat_client_reactions(const struct ChatClient* c, uint64_t id);
bool chat_client_request_users(struct ChatClient* c);
/* Asks for the page before the oldest message (see has_older). */
bool chat_client_load_older(struct ChatClient* c);

/* End-to-end encrypted private messages. */
bool chat_client_can_dm(const struct ChatClient* c, const char* name);
bool chat_client_send_dm(struct ChatClient* c, const char* to, const char* text);
/* The safety number with a user into out (DM_SAFETY_STR_LEN), or "". */
void chat_client_safety_with(const struct ChatClient* c, const char* name, char* out);

/* Typing indicator. Call on every edit of the input box; it sends TYPING at
 * most every 2 s, and "stopped" when the box is cleared. */
void chat_client_notify_typing(struct ChatClient* c, bool has_text);
/* Members currently typing (indicators expire after 5 s): fills names with
 * pointers valid until the next poll; returns how many. */
int chat_client_typing_names(struct ChatClient* c, const char** names, int max);

void chat_client_accept_pending_key(struct ChatClient* c);  /* saves the key and reconnects */
void chat_client_reject_pending_key(struct ChatClient* c);  /* also dismisses identity_changed */

#ifdef __cplusplus
}
#endif

#endif
