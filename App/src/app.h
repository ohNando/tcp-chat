/* The desktop UI: draws one ImGui frame from the chat client's state, laid
 * out like the web client's screens (Web/src/App.jsx).
 * C++ only because ImGui is; written like C. */
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chat_client.h"
#include "imgui.h"
#include "settings.h"
#include "settings_ui.h"
#include "theme.h"
#include "wallpaper.h"

/* Optional start-up actions from the command line (also used for automated
 * screenshots). All zero = none. */
struct AutoRun {
    bool connect;
    char host[256];
    int port;
    char name[NAME_MAX_LEN + 1];
    char password[256];
    bool create;                             /* register the account */
    char say[TEXT_MAX_LEN + 1];
    bool open_settings;
    bool open_emoji;
    char dm[NAME_MAX_LEN + 1];               /* open a private chat with this user once possible */
    char theme[32];                          /* overrides the saved look for this run */
    char wallpaper[SETTINGS_PATH_MAX];       /* wallpaper id, or an image path */
};

/* The message being answered; id 0 = not replying. */
struct ReplyTarget {
    uint64_t id;
    char name[NAME_MAX_LEN + 1];
    char text[TEXT_MAX_LEN + 1];
};

struct App {
    struct ChatClient client;
    struct AutoRun autorun;
    struct Settings settings;
    char settings_path[SETTINGS_PATH_MAX];
    struct Palette palette;
    struct SettingsUi settings_ui;
    struct Wallpaper wallpaper;
    struct ImagePick image_pick;   /* file dialog running on a thread */
    bool look_dirty;               /* re-apply the style before the next frame */
    bool said;
    bool tried;                    /* connected at least once (for the login status line) */

    /* Set once we got into the room; while set, a dropped connection is
     * retried with exponential backoff instead of going back to login. */
    bool joined;
    int reconnect_attempt;
    double reconnect_at;

    /* The login form and the message box. */
    char host[256];
    char port_text[8];
    char name[NAME_MAX_LEN + 1];
    char password[256];
    char password2[256];           /* repeated, when creating an account */
    bool create_mode;              /* the form creates an account */
    bool remember;                 /* "Keep me signed in" */
    bool login_saved;              /* remembered (or forgotten) after this sign-in */
    char input[TEXT_MAX_LEN + 1];
    int input_cursor;              /* byte offset of the text cursor */
    bool focus_input;
    bool emoji_open;
    char dm_target[NAME_MAX_LEN + 1];  /* private-message recipient, "" = room */

    /* Unread messages while the window is not focused: shown in the title. */
    bool focused;
    int unread;
    bool attention;
    uint64_t unread_version;       /* lines version counted last */

    /* Replies and reactions. */
    struct ReplyTarget reply;
    uint64_t menu_id;              /* message whose reaction menu is open */
    int menu_mode;                 /* 1 quick reactions, 2 all emoji */
    bool menu_left;                /* buttons left of the bubble (own message) */
    float menu_x0, menu_y0, menu_x1, menu_y1;  /* where its buttons are this frame */
    float msgs_top;                /* top of the message list: menus above it open below instead */
    uint64_t scroll_to, flash_id;
    double flash_since;

    /* Scrolling of the message list. */
    float last_msgs_h;             /* to stay at the bottom when bars open */
    bool was_at_bottom;
    uint64_t seen_version;         /* lines version drawn last frame */
    uint64_t seen_prepend;         /* prepend version handled */
    bool prepend_settled;
    float restore_from_bottom;     /* scroll distance from the bottom to keep, -1 = none */
};

/* Loads the settings and applies them; connects when autorun says so. Needs
 * the ImGui context and fonts. */
void app_init(struct App* app, const struct AutoRun* autorun);
/* Frees the textures too: call it while the GL context still exists. */
void app_free(struct App* app);

void app_poll(struct App* app);
void app_draw(struct App* app);
struct Color app_clear_color(const struct App* app);

void app_set_focused(struct App* app, bool focused);
/* "TCP Chat", or "(3) TCP Chat" with unread messages. */
void app_window_title(const struct App* app, char* out, size_t cap);
/* True once per DM or mention that arrived unfocused: the window should ask
 * for attention (taskbar flash). */
bool app_take_attention_request(struct App* app);

#endif
