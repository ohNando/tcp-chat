#ifndef MESSAGE_H
#define MESSAGE_H

/*
 * Typed messages carried inside frames. Payload layouts (str = u16 len + bytes):
 *
 *   SALT_REQ     str name                    (client -> server, before LOGIN)
 *   SALT         str name | u8 found | salt[16]
 *   REGISTER     str name | salt[16] | auth_pk[32] | dm_pk[32] | backup[72] | sig[64]
 *   LOGIN        str name | sig[64]
 *   ACCOUNT_KEY  backup[72]                  (server -> client, after LOGIN)
 *                (see account.h: sig signs the connection's binding)
 *   MSG       str text | u64 reply_to (0 = not a reply)
 *   USERS_REQ (empty)
 *   QUIT      (empty)
 *   PING/PONG (empty)
 *   WELCOME   str text
 *   CHAT      u64 id | u64 timestamp_ms | str name | str text
 *             | u64 reply_to | str reply_name | str reply_text (preview)
 *   JOIN      str name
 *   LEAVE     str name
 *   USERS     u16 count | count x str name
 *   ERR       u16 code | str text
 *   TYPING       u8 active                  (client -> server)
 *   USER_TYPING  str name | u8 active       (server -> client)
 *   PEER_KEY     str name | key[32]         (server -> client)
 *   DM           str to | nonce[24] | u16 len | box[len]          (client -> server)
 *   DM_RECV      u64 ts | str from | str to | nonce[24] | u16 len | box[len]
 *   HISTORY_REQ  u64 before_id | u16 limit   (client -> server; before_id 0 = newest)
 *   HISTORY_END  u8 more                     (server -> client, ends a history batch)
 *   REACT        u64 msg_id | str emoji | u8 on              (client -> server)
 *   REACTIONS    u64 msg_id | u8 n | n x (str emoji | u16 count | u8 k | k x str name)
 *
 * DM boxes are end-to-end encrypted between the two users (see dm.h); the
 * server only relays them.
 *
 * Decoding is strict: truncated payloads and trailing bytes are rejected.
 */

#include <stddef.h>
#include <stdint.h>

#include "frame.h"

#define NAME_MAX_LEN  24
#define TEXT_MAX_LEN  2000
#define USERS_MAX     256

/* Replies carry a short preview of the quoted message. */
#define REPLY_PREVIEW_MAX 120
/* Reactions: one emoji (a short string), a limited number of different
 * ones per message, and up to REACTION_NAMES_MAX names shown per emoji
 * (the count is exact). */
#define EMOJI_MAX_LEN       32
#define REACTION_KINDS_MAX  20
#define REACTION_NAMES_MAX  32

#define DM_KEY_BYTES   32
#define DM_NONCE_BYTES 24
/* Account fields (account.h has the same sizes). */
#define SALT_LEN    16
#define AUTH_PK_LEN 32
#define SIG_LEN     64
#define BACKUP_LEN  72
/* Box = Poly1305 tag (16) + plaintext (u64 sent_at + str text). */
#define DM_BOX_MAX     (16 + 8 + 2 + TEXT_MAX_LEN)

typedef enum {
    ERR_PROTOCOL          = 1,
    ERR_NAME_INVALID      = 2,
    ERR_NAME_TAKEN        = 3,
    ERR_NOT_REGISTERED    = 4,
    ERR_ALREADY_REGISTERED = 5,
    ERR_ROOM_FULL         = 6,
    ERR_TEXT_INVALID      = 7,
    ERR_NO_SUCH_USER      = 8,
    ERR_NO_KEY            = 9,
    ERR_RATE_LIMITED      = 10,
    ERR_NO_SUCH_MESSAGE   = 11,
    ERR_REACTION_INVALID  = 12,
    ERR_NO_SUCH_ACCOUNT   = 13,  /* LOGIN for a name nobody registered */
    ERR_WRONG_PASSWORD    = 14,  /* the login signature does not check out */
    ERR_SLOW_DOWN         = 15,  /* too many failed logins: wait and retry */
    ERR_SIGNED_IN_ELSEWHERE = 16, /* a newer login of the same account took over */
    ERR_ACCOUNT_LIMIT     = 17,  /* too many new accounts from this address */
} error_code_t;

typedef struct {
    char emoji[EMOJI_MAX_LEN + 1];
    uint16_t count;                          /* everybody who reacted */
    uint8_t shown;                           /* names below (<= REACTION_NAMES_MAX) */
    char names[REACTION_NAMES_MAX][NAME_MAX_LEN + 1];
} reaction_t;

typedef struct {
    uint8_t type;
    uint8_t flags;                           /* FLAG_* from frame.h */
    uint64_t id;                             /* CHAT (0 = not stored), HISTORY_REQ (before), REACT(IONS) */
    uint64_t reply_to;                       /* MSG, CHAT */
    char reply_name[NAME_MAX_LEN + 1];       /* CHAT */
    char reply_text[REPLY_PREVIEW_MAX + 1];  /* CHAT */
    char emoji[EMOJI_MAX_LEN + 1];           /* REACT */
    uint8_t on;                              /* REACT: 1 add, 0 remove */
    uint8_t reaction_count;                  /* REACTIONS */
    reaction_t reactions[REACTION_KINDS_MAX];/* REACTIONS */
    uint64_t timestamp;                      /* CHAT, DM_RECV */
    uint16_t limit;                          /* HISTORY_REQ */
    uint8_t more;                            /* HISTORY_END: older messages exist */
    uint16_t code;                           /* ERR */
    uint8_t active;                          /* TYPING, USER_TYPING */
    char name[NAME_MAX_LEN + 1];             /* NAME, CHAT, JOIN, LEAVE, PEER_KEY, DM_RECV (from) */
    char to[NAME_MAX_LEN + 1];               /* DM, DM_RECV */
    uint8_t key[DM_KEY_BYTES];               /* REGISTER (DM key), PEER_KEY */
    uint8_t salt[SALT_LEN];                  /* SALT, REGISTER */
    uint8_t found;                           /* SALT: the account exists */
    uint8_t auth_pk[AUTH_PK_LEN];            /* REGISTER */
    uint8_t backup[BACKUP_LEN];              /* REGISTER, ACCOUNT_KEY */
    uint8_t sig[SIG_LEN];                    /* REGISTER, LOGIN */
    uint8_t nonce[DM_NONCE_BYTES];           /* DM, DM_RECV */
    uint16_t box_len;                        /* DM, DM_RECV */
    uint8_t box[DM_BOX_MAX];                 /* DM, DM_RECV */
    char text[TEXT_MAX_LEN + 1];             /* MSG, WELCOME, CHAT, ERR */
    uint16_t user_count;                     /* USERS */
    char users[USERS_MAX][NAME_MAX_LEN + 1]; /* USERS */
} message_t;

/* Zeroes the message and sets its type. */
void message_init(message_t* m, uint8_t type);

/* Encodes header + payload into `out`. Returns total bytes or -1. */
int message_encode(const message_t* m, uint32_t seq, uint8_t* out, size_t cap);

/* Decodes a complete frame (header + payload). Returns 0 or -1.
 * `seq` may be NULL. */
int message_decode(const uint8_t* frame, size_t len, message_t* m, uint32_t* seq);

#endif
