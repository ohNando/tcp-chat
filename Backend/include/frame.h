#ifndef FRAME_H
#define FRAME_H

/*
 * Application frame header (12 bytes, big-endian):
 *
 *   0       1       2       3       4               8               12
 *   +-------+-------+-------+-------+---------------+---------------+---------
 *   |  ver  | type  | flags |  rsv  |   seq (u32)   |   len (u32)   | payload
 *   +-------+-------+-------+-------+---------------+---------------+---------
 *
 * `len` is the payload length. `seq` is a per-sender counter, useful for
 * debugging and ordering checks. `rsv` must be zero.
 */

#include <stddef.h>
#include <stdint.h>

/* 2: CHAT carries a message id and a reply; HISTORY_REQ / HISTORY_END,
 * REACT / REACTIONS added. Version 3: accounts (SALT_REQ, SALT, REGISTER,
 * LOGIN instead of NAME, ACCOUNT_KEY); KEY is gone, the DM key comes with
 * the account. */
#define FRAME_VERSION      3
#define FRAME_HEADER_SIZE  12
#define FRAME_MAX_PAYLOAD  (64 * 1024)
#define FRAME_MAX_SIZE     (FRAME_HEADER_SIZE + FRAME_MAX_PAYLOAD)

typedef enum {
    /* client -> server */
    FT_LOGIN     = 0x01,   /* was NAME in version 2 */
    FT_MSG       = 0x02,
    FT_USERS_REQ = 0x03,
    FT_QUIT      = 0x04,
    FT_PING      = 0x05,
    FT_PONG      = 0x06,
    FT_TYPING    = 0x07,
    /* 0x08 was KEY in version 2 */
    FT_DM        = 0x09,
    FT_HISTORY_REQ = 0x0A,
    FT_REACT     = 0x0B,
    FT_SALT_REQ  = 0x0C,
    FT_REGISTER  = 0x0D,

    /* server -> client */
    FT_WELCOME   = 0x81,
    FT_CHAT      = 0x82,
    FT_JOIN      = 0x83,
    FT_LEAVE     = 0x84,
    FT_USERS     = 0x85,
    FT_ERR       = 0x86,
    FT_USER_TYPING = 0x87,
    FT_PEER_KEY  = 0x88,
    FT_DM_RECV   = 0x89,
    FT_HISTORY_END = 0x8A,
    FT_REACTIONS = 0x8B,
    FT_SALT      = 0x8C,
    FT_ACCOUNT_KEY = 0x8D,
} frame_type_t;

/* Frame flags (header byte 2). Unknown flags are ignored by receivers. */
#define FLAG_HISTORY 0x01   /* CHAT replayed from history, not live */
#define FLAG_PAGE    0x02   /* CHAT answering a HISTORY_REQ (older page) */

typedef struct {
    uint8_t version;
    uint8_t type;
    uint8_t flags;
    uint32_t seq;
    uint32_t len;
} frame_header_t;

int frame_type_known(uint8_t type);
const char* frame_type_name(uint8_t type);

/* Writes exactly FRAME_HEADER_SIZE bytes. Returns 0 or -1. */
int frame_header_encode(const frame_header_t* h, uint8_t* out, size_t cap);

/* Parses and validates a header (version, reserved byte, known type,
 * payload limit). Returns 0 or -1. */
int frame_header_decode(const uint8_t* in, size_t len, frame_header_t* h);

#endif
