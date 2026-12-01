// The message list, drawn the way the web client's MessageList renders it
// (Web/src/App.jsx, App.css): bubbles with tails, avatars, grouping, day
// separators, reply quotes and reaction chips, with the same CSS sizes.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "imgui.h"
#include "chat_client.h"
#include "theme.h"

// What the top of the list shows (web: .history-top).
enum class HistoryTop { None, Load, Loading, Beginning };

struct ChatViewInput {
    const std::vector<ChatLine>& lines;
    const std::map<uint64_t, std::vector<Reaction>>& reactions;
    const std::string& me;        // our name: marks our own reactions
    HistoryTop top = HistoryTop::None;
    uint64_t menu_open = 0;       // message whose reaction menu is open (keeps its buttons shown)
    uint64_t scroll_to = 0;       // bring this message into view (a clicked quote)
    uint64_t flash = 0;           // message to flash, and since when (seconds)
    double flash_since = 0;
    bool interactive = true;      // false while something covers the list
};

struct ChatViewEvents {
    bool load_older = false;
    const ChatLine* reply = nullptr;   // ↩ clicked
    uint64_t react_menu = 0;           // 😊 clicked on this message
    uint64_t toggle_id = 0;            // a reaction chip was clicked
    std::string toggle_emoji;
    bool toggle_on = false;
    uint64_t show_id = 0;              // a quote was clicked
    bool scrolled = false;             // scroll_to was found and applied
    // Where the open menu's buttons are this frame (to place the popup);
    // menu_visible is false if that message is not on screen any more.
    bool menu_visible = false;
    ImVec2 menu_min, menu_max;
    bool menu_left = false;            // the buttons are left of the bubble (own messages)
};

// Draws the lines into the current (scrolling) window, starting at the
// cursor and using the available width.
ChatViewEvents draw_chat_view(const ChatViewInput& in, const Palette& p, bool compact, bool narrow);

// "05:15 PM" or "17:15", following the system locale like the browser's
// toLocaleTimeString(); "Today", "Yesterday" or a date for separators.
std::string clock_text(uint64_t ms);
std::string day_label(uint64_t ms);
