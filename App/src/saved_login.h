/* "Keep me signed in": the keys of the last sign-in per server, in
 * ~/.config/tcp-chat/logins (mode 0600, or $TCPCHAT_LOGINS). One line per
 * server: "host:port name auth_seed dm_sk" (hex). They sign in without the
 * password and open private messages, so the file is as sensitive as one:
 * "Sign out" deletes the line. */
#ifndef SAVED_LOGIN_H
#define SAVED_LOGIN_H

#include <stdbool.h>

#include "chat_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The remembered login for host:port, or false. */
bool saved_login_load(const char* hostport, struct ChatLogin* out);
/* Remembers l (name and keys; never a password). Returns 0 or -1. */
int saved_login_store(const char* hostport, const struct ChatLogin* l);
/* Forgets host:port. Returns 0 or -1. */
int saved_login_forget(const char* hostport);

#ifdef __cplusplus
}
#endif

#endif
