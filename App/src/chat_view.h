/* The message list, drawn the way the web client's MessageList renders it
 * (Web/src/App.jsx, App.css): bubbles with tails, avatars, grouping, day
 * separators, reply quotes and reaction chips, with the same CSS sizes.
 * C++ only because ImGui is; written like C. */
#ifndef CHAT_VIEW_H
#define CHAT_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chat_client.h"
#include "imgui.h"
#include "theme.h"

/* What the top of the list shows (web: .history-top). */
enum HistoryTop { HISTORY_NONE, HISTORY_LOAD, HISTORY_LOADING, HISTORY_BEGINNING };

struct ChatViewInput {
    const struct ChatClient* client;  /* its lines and reactions */
    const char* me;                   /* our name: marks our own reactions */
    enum HistoryTop top;
    uint64_t menu_open;               /* message whose reaction menu is open (keeps its buttons shown) */
    uint64_t scroll_to;               /* bring this message into view (a clicked quote) */
    uint64_t flash;                   /* message to flash, and since when (seconds) */
    double flash_since;
    bool interactive;                 /* false while something covers the list */
};

struct ChatViewEvents {
    bool load_older;
    const struct ChatLine* reply;     /* ↩ clicked */
    uint64_t react_menu;              /* 😊 clicked on this message */
    uint64_t toggle_id;               /* a reaction chip was clicked */
    char toggle_emoji[EMOJI_MAX_LEN + 1];
    bool toggle_on;
    uint64_t show_id;                 /* a quote was clicked */
    bool scrolled;                    /* scroll_to was found and applied */
    /* Where the open menu's buttons are this frame (to place the popup);
     * menu_visible is false if that message is not on screen any more. */
    bool menu_visible;
    ImVec2 menu_min, menu_max;
    bool menu_left;                   /* the buttons are left of the bubble (own messages) */
};

/* Draws the lines into the current (scrolling) window, starting at the
 * cursor and using the available width; fills *ev. */
void draw_chat_view(const struct ChatViewInput* in, const struct Palette* p, bool compact, bool narrow,
                    struct ChatViewEvents* ev);

/* "05:15 PM" or "17:15", following the system locale like the browser's
 * toLocaleTimeString(); "Today", "Yesterday" or a date for separators. */
void clock_text(uint64_t ms, char* out, size_t cap);
void day_label(uint64_t ms, char* out, size_t cap);

#endif
