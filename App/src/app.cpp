#include "app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <spawn.h>
#include <sys/wait.h>

#include "chat_view.h"
#include "core.h" // name_valid
#include "imgui.h"
#include "ui_compat.h"


extern char** environ;

static double now_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

App::App(const AutoRun& autorun) : autorun_(autorun) {
    chat_client_init(&client_, nullptr);
    wallpaper_init(&wallpaper_);
    settings_defaults(&settings_);
    settings_path(settings_path_, sizeof(settings_path_));
    settings_load(&settings_, settings_path_);
    if (!autorun_.theme.empty()) SETTINGS_SET(settings_.theme, autorun_.theme == "system" ? "" : autorun_.theme.c_str());
    if (!autorun_.wallpaper.empty()) {
        int n;
        const WallpaperInfo* list = wallpaper_list(&n);
        bool builtin = autorun_.wallpaper == "none";
        for (int i = 0; i < n; i++) builtin |= autorun_.wallpaper == list[i].id;
        if (builtin) {
            SETTINGS_SET(settings_.wallpaper, autorun_.wallpaper.c_str());
        } else {
            SETTINGS_SET(settings_.wallpaper, "custom");
            SETTINGS_SET(settings_.wallpaper_path, autorun_.wallpaper.c_str());
        }
    }
    applyLook();
    settings_ui_.open = autorun_.open_settings;
    std::snprintf(host_, sizeof(host_), "%s", settings_.host);
    std::snprintf(port_text_, sizeof(port_text_), "%d", settings_.port);
    std::snprintf(name_, sizeof(name_), "%s", settings_.name);

    if (autorun_.connect) {
        std::snprintf(host_, sizeof(host_), "%s", autorun_.host.c_str());
        std::snprintf(port_text_, sizeof(port_text_), "%d", autorun_.port);
        std::snprintf(name_, sizeof(name_), "%s", autorun_.name.c_str());
        startConnect();
    }
}

void App::applyLook() {
    palette_ = resolve_theme(&settings_);
    apply_style(palette_, settings_);
}

static std::string lower_ascii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// Same rule as isNotable() in the web client: DMs and mentions of our name.
static bool is_notable(const ChatLine& l, const std::string& me) {
    if (l.own || l.history) return false;
    if (l.kind == LINE_DM) return true;
    return l.kind == LINE_CHAT && !me.empty() && lower_ascii(l.text).find(lower_ascii(me)) != std::string::npos;
}

App::~App() {
    chat_client_free(&client_);
    wallpaper_free(&wallpaper_);
}

std::string App::safety(const char* name) const {
    char out[DM_SAFETY_STR_LEN];
    chat_client_safety_with(&client_, name, out);
    return out;
}

void App::countUnread() {
    uint64_t v = client_.lines_version;
    if (focused_) unread_ = 0;
    if (v == unread_version_) return;
    // Each new line bumps the version by one, so the last (v - seen) lines
    // are new (old lines may have been trimmed from the front meanwhile).
    const ChatLine* lines = client_.lines;
    const int count = client_.line_count;
    int fresh = static_cast<int>(std::min<uint64_t>(v - unread_version_, static_cast<uint64_t>(count)));
    unread_version_ = v;
    if (focused_) return;
    for (int i = count - fresh; i < count; i++) {
        const ChatLine& l = lines[i];
        if ((l.kind != LINE_CHAT && l.kind != LINE_DM) || l.own || l.history) continue;
        unread_++;
        if (!is_notable(l, client_.name)) continue;
        attention_ = true;
        std::string name = l.name;
        if (settings_.notifications)
            notify(l.kind == LINE_DM ? "🔒 " + name + " (private)" : name + " mentioned you", l.text);
    }
}

// Desktop notification through notify-send (libnotify), like the web's
// Notification. Arguments go straight to exec: no shell sees the text.
void App::notify(const std::string& title, const std::string& body) {
    const char* argv[] = { "notify-send", "--app-name=TCP Chat", title.c_str(), body.c_str(), nullptr };
    pid_t pid;
    if (posix_spawnp(&pid, "notify-send", nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0) {
        int status;
        waitpid(pid, &status, WNOHANG); // reaped later if still running
    }
}

std::string App::windowTitle() const {
    return unread_ > 0 ? "(" + std::to_string(unread_) + ") TCP Chat" : "TCP Chat";
}

bool App::takeAttentionRequest() {
    bool a = attention_;
    attention_ = false;
    return a;
}

// The file dialog is a separate program; run it on a thread so the window
// keeps drawing (and the connection keeps its heartbeat) meanwhile.
void App::pollImagePicker() {
    if (settings_ui_.pick_image && !settings_ui_.picking && image_pick_start(&image_pick_))
        settings_ui_.picking = true;
    settings_ui_.pick_image = false;
    if (image_pick_poll(&image_pick_)) {
        settings_ui_.picking = false;
        settings_ui_.no_dialog = image_pick_.no_dialog;
        if (image_pick_.path[0]) {
            SETTINGS_SET(settings_.wallpaper_path, image_pick_.path);
            SETTINGS_SET(settings_.wallpaper, "custom");
            look_dirty_ = true;
        }
    }
}

void App::saveSettings() {
    settings_save(&settings_, settings_path_);
}

void App::startConnect() {
    int port = std::atoi(port_text_);
    // Remember what the user typed for next time (not for scripted runs).
    if (!autorun_.connect) {
        SETTINGS_SET(settings_.host, host_);
        settings_.port = port;
        SETTINGS_SET(settings_.name, name_);
        saveSettings();
    }
    tried_ = true;
    chat_client_connect(&client_, host_, port, name_);
}

void App::leave() {
    chat_client_quit(&client_);
    joined_ = false;
    reconnect_at_ = 0;
    reconnect_attempt_ = 0;
}

void App::poll() {
    // Style changes take effect between frames, never in the middle of one.
    if (look_dirty_) {
        applyLook();
        saveSettings();
        look_dirty_ = false;
    }
    chat_client_poll(&client_);

    if (client_.state == CONN_CHATTING) {
        joined_ = true;
        reconnect_attempt_ = 0;
        reconnect_at_ = 0;
    }

    // Lost the connection while in the room: retry 1s, 2s, 4s ... 15s.
    bool blocked = client_.trust_pending || client_.identity_changed;
    if (joined_ && client_.state == CONN_DISCONNECTED && !blocked) {
        if (reconnect_at_ == 0) {
            double delay = std::min(15.0, std::pow(2.0, reconnect_attempt_));
            reconnect_at_ = now_s() + delay;
            reconnect_attempt_++;
        } else if (now_s() >= reconnect_at_) {
            reconnect_at_ = 0;
            startConnect();
        }
    }

    countUnread();

    // Trust on first use, like the web client: a new server is remembered
    // silently (its fingerprint is in Settings); a changed key is refused.
    if (client_.trust_pending) chat_client_accept_pending_key(&client_);
    if (!said_ && !autorun_.say.empty() && client_.state == CONN_CHATTING) {
        chat_client_send_text(&client_, autorun_.say.c_str(), 0);
        said_ = true;
    }
    if (!autorun_.dm.empty() && chat_client_can_dm(&client_, autorun_.dm.c_str())) {
        dm_target_ = autorun_.dm;
        autorun_.dm.clear();
    }
}

// STATUS_TEXT in App.jsx.
std::string App::statusText() const {
    switch (client_.state) {
        case CONN_CONNECTING:
        case CONN_HANDSHAKING: return "Connecting securely…";
        case CONN_REGISTERING: return "Joining…";
        case CONN_CHATTING: return "Online";
        case CONN_DISCONNECTED: break;
    }
    return tried_ ? "Disconnected" : "Not connected";
}

const char* App::dmTarget() const {
    // The recipient may have left (or lost their key) since we picked them.
    return !dm_target_.empty() && chat_client_can_dm(&client_, dm_target_.c_str()) ? dm_target_.c_str() : nullptr;
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */
/* ------------------------------------------------------------------ */

void App::draw() {
    // One borderless window covering the whole viewport, in the page color.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    if (joined_)
        drawChat();
    else
        drawLogin();
    drawIdentityWarning();
    ImGui::End();

    if (draw_settings_panel(&settings_ui_, &settings_, &palette_, &wallpaper_, client_.server_fp))
        look_dirty_ = true;
    pollImagePicker();
}

/* ------------------------------------------------------------------ */
/* Login (LoginScreen)                                                 */
/* ------------------------------------------------------------------ */

void App::drawLogin() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;

    // .login-corner: the settings button, fixed 12px from the top right.
    ImGui::SetCursorScreenPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12 - 38, vp->WorkPos.y + 12));
    if (ui_icon_button("settings", "⚙️", p)) settings_ui_.open = true;

    // .login-screen: max-width 360px, padding 24px, a centered column with
    // 12px gaps. The desktop also asks for the server (the web page knows it).
    const float width = std::min(360.0f, vp->WorkSize.x) - 48, gap = 12;
    Font h2 = font(fonts.bold, rem(1.9f));
    Font st = font(fonts.regular, rem(0.85f));
    Font err = font(fonts.regular, rem(0.9f));
    const float input_h = ui_input_height(), button_h = rem(1) * 1.45f + 20;
    const std::string error = client_.last_error;
    bool busy = client_.state != CONN_DISCONNECTED;
    std::vector<UiLineView> err_lines = !busy && !error.empty() ? ui_wrap(err, error, width) : std::vector<UiLineView>();

    float total = font_line(h2) + gap + font_line(st) + gap + input_h + gap + input_h + gap + button_h;
    if (!err_lines.empty()) total += gap + err_lines.size() * font_line(err);
    float x = std::round(vp->WorkPos.x + (vp->WorkSize.x - width) / 2);
    float y = std::round(vp->WorkPos.y + std::max(24.0f, (vp->WorkSize.y - total) / 2));

    float tw = ui_text_width(h2, "TCP Chat");
    ui_text(dl, ImVec2(x + (width - tw) / 2, y), h2, col(p.text), "TCP Chat");
    y += font_line(h2) + gap;

    ConnState s = client_.state;
    ImVec4 dot = s == CONN_CHATTING ? p.ok : (s == CONN_DISCONNECTED && tried_) ? p.danger : p.warn;
    std::string status = statusText();
    float sw = ui_status(nullptr, ImVec2(), p, dot, status);
    ui_status(dl, ImVec2(x + (width - sw) / 2, y), p, dot, status);
    y += font_line(st) + gap;

    // Server and port on one row.
    const float port_w = 96;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ui_input("##host", "Server", host_, sizeof(host_), width - port_w - 8, p, false);
    ImGui::SetCursorScreenPos(ImVec2(x + width - port_w, y));
    ui_input("##port", "Port", port_text_, sizeof(port_text_), port_w, p, false, ImGuiInputTextFlags_CharsDecimal);
    y += input_h + gap;

    ImGui::SetCursorScreenPos(ImVec2(x, y));
    bool enter = ui_input("##name", "Your name", name_, sizeof(name_), width, p, false,
                           ImGuiInputTextFlags_EnterReturnsTrue);
    y += input_h + gap;

    int port = std::atoi(port_text_);
    bool valid = name_valid(name_) && port > 0 && port < 65536 && host_[0];
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ButtonOpts o = ui_button_opts();
    o.width = width;
    o.disabled = busy || !valid;
    if (ui_button("Join chat", p, UI_BUTTON_PRIMARY, o) || (enter && valid && !busy)) startConnect();
    y += button_h;

    if (!err_lines.empty()) {
        y += gap;
        for (auto& l : err_lines) {
            ui_text(dl, ImVec2(x, y), err, col(p.danger), l.text);
            y += font_line(err);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Chat (ChatScreen)                                                   */
/* ------------------------------------------------------------------ */

void App::drawChat() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;

    // .chat-layout: max-width 1200px, centered, panel color, 1px side borders;
    // a 250px user list column unless the window is narrow.
    const bool narrow = vp->WorkSize.x <= 720;
    float w = std::min(1200.0f, vp->WorkSize.x);
    float x0 = std::round(vp->WorkPos.x + (vp->WorkSize.x - w) / 2), y0 = vp->WorkPos.y;
    float x1 = x0 + w, y1 = vp->WorkPos.y + vp->WorkSize.y;
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col(p.panel));
    dl->AddLine(ImVec2(x0 + 0.5f, y0), ImVec2(x0 + 0.5f, y1), col(p.border));
    dl->AddLine(ImVec2(x1 - 0.5f, y0), ImVec2(x1 - 0.5f, y1), col(p.border));

    float left = x0 + 1, right = narrow ? x1 - 1 : x1 - 1 - 250;
    float cw = right - left;

    float header_h = drawHeader(ImVec2(left, y0), cw);
    float form_h = inputFormHeight();
    float banner_h = dmBannerHeight(cw);
    float reply_h = replyBarHeight();
    float form_y = y1 - form_h, reply_y = form_y - reply_h, banner_y = reply_y - banner_h;
    drawChatArea(ImVec2(left, y0 + header_h), ImVec2(right, banner_y));
    if (banner_h > 0) drawDmBanner(ImVec2(left, banner_y), cw);
    if (reply_h > 0) drawReplyBar(ImVec2(left, reply_y), cw);
    drawInputForm(ImVec2(left, form_y), cw);
    if (!narrow) drawUsers(ImVec2(right, y0), ImVec2(x1 - 1, y1));
}

float App::drawHeader(ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;
    Font h1 = font(fonts.bold, rem(1.05f));
    Font st = font(fonts.regular, rem(0.85f));
    const float titles_h = font_line(h1) + font_line(st);
    const float inner = std::max({ 40.0f, 38.0f, titles_h });
    const float h = 10 + inner + 10 + 1;
    const float mid = at.y + 10 + inner / 2;

    // .room-icon: 40px accent circle with "#" (1.3rem, 700)
    ImVec2 c(at.x + 16 + 20, mid);
    dl->AddCircleFilled(c, 20, col(p.accent), 48);
    Font icon = font(fonts.bold, rem(1.3f));
    float iw = ui_text_width(icon, "#");
    ui_text(dl, ImVec2(c.x - iw / 2, c.y - font_line(icon) / 2), icon, col(p.accent_text), "#");

    float tx = at.x + 16 + 40 + 12, ty = mid - titles_h / 2;
    ui_text(dl, ImVec2(tx, ty), h1, col(p.text), "TCP Chat");
    std::string status = statusText() + " · " + std::to_string(client_.user_count) + " online · signed in as " +
                         client_.name;
    if (client_.state == CONN_DISCONNECTED && reconnect_at_ > 0) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), " · retrying in %.0fs", std::ceil(std::max(0.0, reconnect_at_ - now_s())));
        status += buf;
    }
    ConnState s = client_.state;
    ImVec4 dot = s == CONN_CHATTING ? p.ok : s == CONN_DISCONNECTED ? p.danger : p.warn;
    ui_status(dl, ImVec2(tx, ty + font_line(h1)), p, dot, status);

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 16 - 38, mid - 19));
    if (ui_icon_button("settings", "⚙️", p)) settings_ui_.open = true;

    dl->AddLine(ImVec2(at.x, at.y + h - 0.5f), ImVec2(at.x + width, at.y + h - 0.5f), col(p.border));
    return h;
}

void App::drawChatArea(ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;
    // Wallpaper and dim behind everything in .chat-area, else panel-alt.
    if (!draw_wallpaper(dl, &wallpaper_, a, b, settings_, p)) dl->AddRectFilled(a, b, col(p.panel_alt));

    // .typing at the bottom: min-height 1.6em of 0.8rem, padding 2px 20px.
    Font typing = font(fonts.italic, rem(0.8f));
    const float typing_h = std::max(typing.px * 1.6f, font_line(typing)) + 4;
    const char* typing_names[CHAT_TYPING_MAX];
    int typing_count = chat_client_typing_names(&client_, typing_names, CHAT_TYPING_MAX);
    std::vector<std::string> names(typing_names, typing_names + typing_count);
    std::string t;
    if (names.size() == 1) t = names[0] + " is typing…";
    else if (names.size() == 2) t = names[0] + " and " + names[1] + " are typing…";
    else if (names.size() > 2) t = std::to_string(names.size()) + " people are typing…";
    if (!t.empty()) {
        float box = typing_h - 4;
        ui_text(dl, ImVec2(a.x + 20, b.y - typing_h + 2 + (box - font_line(typing)) / 2), typing, col(p.muted), t);
    }

    // .messages-box: scrolls, padding 12px 16px 8px.
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 0));
    const float msgs_h = b.y - a.y - typing_h;
    ImGui::BeginChild("messages", ImVec2(b.x - a.x, msgs_h), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    // Follow new messages only if the user is already at the bottom, so
    // scrolling up to read history is not interrupted.
    bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;

    // An older page was inserted above: once its height is known (the frame
    // after), scroll so the same messages stay in view.
    if (restore_from_bottom_ >= 0 && client_.prepend_version != seen_prepend_ && prepend_settled_) {
        ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollMaxY() - restore_from_bottom_));
        restore_from_bottom_ = -1;
        seen_prepend_ = client_.prepend_version;
        prepend_settled_ = false;
    } else if (client_.prepend_version != seen_prepend_) {
        prepend_settled_ = true;
    }

    HistoryTop top = HISTORY_NONE;
    if (client_.has_older == 1) top = client_.loading_older ? HISTORY_LOADING : HISTORY_LOAD;
    else if (client_.has_older == 0) top = HISTORY_BEGINNING;
    ChatViewInput in;
    in.client = &client_;
    in.me = client_.name;
    in.top = top;
    in.menu_open = menu_id_;
    in.scroll_to = scroll_to_;
    in.flash = flash_id_;
    in.flash_since = flash_since_;
    in.interactive = !settings_ui_.open;
    ChatViewEvents ev;
    draw_chat_view(&in, &p, settings_.compact, ImGui::GetMainViewport()->WorkSize.x <= 720, &ev);
    scroll_to_ = 0; // applied, or the message is not loaded: nothing to do

    // Near the top (or the link clicked): ask for the page before it.
    if ((ev.load_older || (ImGui::GetScrollY() < 80 && ImGui::GetScrollMaxY() > 0)) && chat_client_load_older(&client_))
        restore_from_bottom_ = ImGui::GetScrollMaxY() - ImGui::GetScrollY();
    if (ev.reply) startReply(*ev.reply);
    if (ev.react_menu) { // the 😊 button toggles the menu
        bool same = menu_id_ == ev.react_menu;
        menu_id_ = same ? 0 : ev.react_menu;
        menu_mode_ = same ? 0 : 1;
    }
    if (ev.toggle_id) chat_client_react(&client_, ev.toggle_id, ev.toggle_emoji, ev.toggle_on);
    if (ev.show_id) {
        scroll_to_ = flash_id_ = ev.show_id;
        flash_since_ = ImGui::GetTime();
    }
    if (menu_id_) {
        if (ev.menu_visible) {
            menu_min_ = ev.menu_min;
            menu_max_ = ev.menu_max;
            menu_left_ = ev.menu_left;
        } else if (!ev.react_menu) {
            menu_id_ = 0; // its message scrolled away
        }
    }

    uint64_t v = client_.lines_version;
    if (v != seen_version_) {
        const ChatLine* last = client_.line_count ? &client_.lines[client_.line_count - 1] : nullptr;
        if (at_bottom || (last && last->own)) ImGui::SetScrollHereY(1.0f);
        seen_version_ = v;
    }
    // A bar opened or closed below (reply, private message): stay at the
    // bottom if that is where the user was.
    if (last_msgs_h_ >= 0 && msgs_h != last_msgs_h_ && was_at_bottom_) ImGui::SetScrollHereY(1.0f);
    last_msgs_h_ = msgs_h;
    was_at_bottom_ = at_bottom;
    ImGui::EndChild();
}

// .dm-banner: dm color, white .85rem text, padding 6px 16px, a "×" button.
static std::vector<UiRunS> banner_runs(const std::string& to, const std::string& safety) {
    Font base = font(fonts.regular, rem(0.85f));
    Font strong = font(fonts.bold, rem(0.85f));
    Font code = font(fonts.mono, rem(0.8f));
    ImU32 white = IM_COL32_WHITE;
    return {
        { base, white, "🔒 Private message to " },
        { strong, white, to },
        { base, white, ", end-to-end encrypted. Safety number " },
        { code, white, safety },
    };
}

float App::dmBannerHeight(float width) const {
    const char* to = dmTarget();
    if (!to) return 0;
    Font close = font(fonts.semibold, rem(1.2f));
    float close_w = ui_text_width(close, "×") + 12;
    ImVec2 size = ui_flow(nullptr, ImVec2(), banner_runs(to, safety(to)), width - 32 - 12 - close_w,
                           rem(0.85f) * 1.45f);
    return 6 + std::max(size.y, font_line(close)) + 6;
}

void App::drawDmBanner(ImVec2 at, float width) {
    const char* to = dmTarget();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = dmBannerHeight(width);
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(palette_.dm));
    Font close = font(fonts.semibold, rem(1.2f));
    float close_w = ui_text_width(close, "×") + 12;
    float text_w = width - 32 - 12 - close_w;
    std::vector<UiRunS> runs = banner_runs(to, safety(to));
    ImVec2 size = ui_flow(nullptr, ImVec2(), runs, text_w, rem(0.85f) * 1.45f);
    ui_flow(dl, ImVec2(at.x + 16, at.y + (h - size.y) / 2), runs, text_w, rem(0.85f) * 1.45f);

    // The close button: transparent, white "×", padding 0 6px.
    ImVec2 ba(at.x + width - 16 - close_w, at.y + (h - font_line(close)) / 2);
    ImGui::SetCursorScreenPos(ba);
    if (ImGui::InvisibleButton("##dm-close", ImVec2(close_w, font_line(close)))) dm_target_.clear();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to the room");
    ui_text(dl, ImVec2(ba.x + 6, ba.y), close, IM_COL32_WHITE, "×");
}

float App::inputFormHeight() const {
    return 1 + 10 + std::max({ 38.0f, ui_input_height(), rem(1) * 1.45f + 20 }) + 10;
}

void App::drawInputForm(ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;
    const float h = inputFormHeight();
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(p.panel));
    dl->AddLine(ImVec2(at.x, at.y + 0.5f), ImVec2(at.x + width, at.y + 0.5f), col(p.border));
    const bool online = client_.state == CONN_CHATTING;
    const float mid = at.y + 1 + (h - 1) / 2;

    // Emoji button, the pill input, and "Send" (gap 8px, padding 10px 14px).
    float x = at.x + 14;
    ImGui::SetCursorScreenPos(ImVec2(x, mid - 19));
    if (ui_icon_button("emoji", "😊", p, !online) || autorun_.open_emoji) {
        emoji_open_ = !emoji_open_;
        autorun_.open_emoji = false;
    }
    x += 38 + 8;

    Font send_f = font(fonts.semibold, rem(1));
    float send_w = ui_text_width(send_f, "Send") + 36, send_h = font_line(send_f) + 20;
    float input_w = at.x + width - 14 - send_w - 8 - x;

    ImGui::SetCursorScreenPos(ImVec2(x, mid - ui_input_height() / 2));
    if (focus_input_ && online) {
        ImGui::SetKeyboardFocusHere();
        focus_input_ = false;
    }
    // The callback remembers the cursor so emoji are inserted where it was.
    auto track_cursor = [](ImGuiInputTextCallbackData* d) {
        *static_cast<int*>(d->UserData) = d->CursorPos;
        return 0;
    };
    // Escape cancels a reply (when no popup is there to close first).
    if (reply_.id && !emoji_open_ && !menu_id_ && !settings_ui_.open && ImGui::IsKeyPressed(ImGuiKey_Escape))
        reply_ = ReplyTarget();
    std::string hint = dmTarget() ? std::string("Private message to ") + dmTarget() + "…" : "Type a message…";
    ImGui::BeginDisabled(!online);
    bool enter = ui_input("##message", hint.c_str(), input_, sizeof(input_), input_w, p, true,
                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways, track_cursor,
                           &input_cursor_);
    if (ImGui::IsItemEdited()) {
        bool has_text = std::strspn(input_, " \t") != std::strlen(input_);
        if (!dmTarget()) chat_client_notify_typing(&client_, has_text); // never announce typing a DM
    }
    ImGui::EndDisabled();

    bool has_text = std::strspn(input_, " \t") != std::strlen(input_);
    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 14 - send_w, mid - send_h / 2));
    ButtonOpts o = ui_button_opts();
    o.radius = send_h / 2;
    o.disabled = !online || !has_text;
    if (ui_button("Send", p, UI_BUTTON_PRIMARY, o) || (enter && online)) submitInput();

    // The message box's picker: left 10px, 6px above the form; stays open
    // so several emoji can be added in a row.
    if (emoji_open_)
        emoji_open_ = drawEmojiPicker("input", at.x + 10, at.y - 6, false, [this](const std::string& e) {
            insertIntoInput(e.c_str());
            focus_input_ = true;
        }, true);
    if (menu_id_) drawReactionMenu();
}

// Common emoji: the same list as the web client's EmojiPicker.jsx.
static const char* const EMOJI_GROUPS[][2] = {
    { "Smileys", "😀 😃 😄 😁 😆 😅 😂 🤣 😊 😇 🙂 😉 😍 🥰 😘 😋 😜 🤪 😎 🤩 🥳 😏 😌 🤔 🤨 😐 😴 🥱 😮 😲 😳 🥺 "
                 "😢 😭 😤 😡 🤯 😱 🤗 🤭 🙄 😬" },
    { "Gestures", "👍 👎 👌 ✌️ 🤞 🤟 🤘 👏 🙌 👐 🤝 🙏 💪 👋 🤙 ☝️ 👉 👈 👆 👇 ✋ 🫶" },
    { "Hearts", "❤️ 🧡 💛 💚 💙 💜 🖤 🤍 💔 💕 💖 💯 ✨ 🔥 ⭐ 🌟 ⚡ 🎉 🎊 🎈" },
    { "Things", "☕ 🍕 🍔 🍟 🍰 🎂 🍿 🍺 🍷 ⚽ 🏀 🎮 🎧 🎵 📷 💻 📱 💡 📌 🔒 🔑 ⏰ 📅 ✅ ❌ ⚠️ 🚀 🌍 🌙 ☀️ 🌧️ 🌈 "
               "🐱 🐶 🌸 🌳" },
};

void App::insertIntoInput(const char* text) {
    size_t len = std::strlen(input_), add = std::strlen(text);
    if (len + add >= sizeof(input_)) return;
    size_t at = std::min(static_cast<size_t>(std::max(0, input_cursor_)), len);
    std::memmove(input_ + at + add, input_ + at, len - at + 1);
    std::memcpy(input_ + at, text, add);
    input_cursor_ = static_cast<int>(at + add);
}

// .emoji-picker: 340px wide, at most 300px tall, 6px above the input form.
bool App::drawEmojiPicker(const char* id, float x, float bottom, bool align_right,
                          const std::function<void(const std::string&)>& pick, bool keep_open) {
    const Palette& p = palette_;
    Font h4 = font(fonts.bold, rem(0.72f));
    Font emoji = font_lh(fonts.regular, rem(1.35f), 1.3f);
    const float width = std::min(340.0f, ImGui::GetMainViewport()->WorkSize.x - 20);
    const float cell_w = (width - 2 - 20) / 8, cell_h = font_line(emoji) + 8;

    std::vector<std::pair<const char*, std::vector<std::string>>> groups;
    float content_h = 8;
    for (auto& g : EMOJI_GROUPS) {
        std::vector<std::string> list;
        std::string all = g[1];
        for (size_t i = 0; i < all.size();) {
            size_t sp = all.find(' ', i);
            if (sp == std::string::npos) sp = all.size();
            if (sp > i) list.push_back(all.substr(i, sp - i));
            i = sp + 1;
        }
        content_h += 6 + font_line(h4) + 4 + ((list.size() + 7) / 8) * cell_h;
        groups.push_back({ g[0], list });
    }
    content_h += 10;
    const float height = std::min(300.0f, content_h + 2);
    ImVec2 pos(align_right ? x - width : x, bottom - height);

    // Shadow (0 10px 28px rgba(0, 0, 0, 0.3)) in its own window under the picker.
    ImGui::SetNextWindowPos(ImVec2(pos.x - 30, pos.y - 20));
    ImGui::SetNextWindowSize(ImVec2(width + 60, height + 60));
    ImGui::PushID(id);
    ImGui::Begin("##emoji-shadow", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ui_shadow(ImGui::GetWindowDrawList(), ImVec2(pos.x + 4, pos.y + 4), ImVec2(pos.x + width - 4, pos.y + height),
               14, 10, 28, 0.3f);
    ImGui::End();

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, p.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::Begin("##emoji-grid", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    bool hovered_picker = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 w0 = ImGui::GetWindowPos();
    float scroll = ImGui::GetScrollY();
    float y = 8;
    for (auto& [name, list] : groups) {
        y += 6;
        std::string upper(name);
        for (char& ch : upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        ui_spaced(dl, ImVec2(w0.x + 1 + 10 + 2, w0.y + y - scroll), h4, col(p.muted), upper, h4.px * 0.06f);
        y += font_line(h4) + 4;
        for (size_t i = 0; i < list.size(); i++) {
            ImVec2 a(w0.x + 1 + 10 + (i % 8) * cell_w, w0.y + y + (i / 8) * cell_h - scroll);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(list[i].c_str());
            bool picked = ImGui::InvisibleButton("##e", ImVec2(cell_w, cell_h));
            bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (hovered) dl->AddRectFilled(a, ImVec2(a.x + cell_w, a.y + cell_h), col(p.accent_soft), 8);
            float ew = ui_text_width(emoji, list[i]);
            ui_text(dl, ImVec2(a.x + (cell_w - ew) / 2, a.y + 4), emoji, col(p.text), list[i]);
            if (picked) {
                pick(list[i]);
                if (!keep_open) { // a reaction: one pick closes it
                    ImGui::End();
                    ImGui::PopID();
                    return false;
                }
            }
        }
        y += ((list.size() + 7) / 8) * cell_h;
    }
    ImGui::SetCursorPos(ImVec2(0, content_h));
    ImGui::Dummy(ImVec2(1, 0));
    ImGui::End();
    ImGui::PopID();

    // Closes on Escape or a click outside (like the web picker).
    bool clicked_outside = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered_picker;
    return !(ImGui::IsKeyPressed(ImGuiKey_Escape) || clicked_outside);
}

/* ------------------------------------------------------------------ */
/* Users (UserList)                                                    */
/* ------------------------------------------------------------------ */

// localeCompare-like order: letters with Turkish marks sort with their base.
static std::string sort_key(const std::string& s) {
    static const char* fold[][2] = {
        { "ç", "c~" }, { "Ç", "c~" }, { "ğ", "g~" }, { "Ğ", "g~" }, { "ı", "i~" }, { "İ", "i" },
        { "ö", "o~" }, { "Ö", "o~" }, { "ş", "s~" }, { "Ş", "s~" }, { "ü", "u~" }, { "Ü", "u~" },
    };
    std::string out;
    for (size_t i = 0; i < s.size();) {
        bool done = false;
        for (auto& f : fold) {
            size_t n = std::strlen(f[0]);
            if (s.compare(i, n, f[0]) == 0) {
                out += f[1];
                i += n;
                done = true;
                break;
            }
        }
        if (done) continue;
        char c = s[i++];
        out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    return out;
}

void App::drawUsers(ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;
    dl->AddLine(ImVec2(a.x + 0.5f, a.y), ImVec2(a.x + 0.5f, b.y), col(p.border)); // border-left

    std::vector<std::string> users(client_.users, client_.users + client_.user_count);
    std::sort(users.begin(), users.end(),
              [](const std::string& x, const std::string& y) { return sort_key(x) < sort_key(y); });

    // .user-list: padding 14px 10px; scrolls.
    ImGui::SetCursorScreenPos(ImVec2(a.x + 1, a.y));
    ImGui::BeginChild("users", ImVec2(b.x - a.x - 1, b.y - a.y));
    dl = ImGui::GetWindowDrawList();
    ImVec2 w0 = ImGui::GetWindowPos();
    float scroll = ImGui::GetScrollY();
    const float x = w0.x + 10, width = b.x - a.x - 1 - 20;
    float y = w0.y + 14 - scroll;

    Font h3 = font(fonts.bold, rem(0.78f));
    ui_spaced(dl, ImVec2(x + 8, y), h3, col(p.muted), "ONLINE · " + std::to_string(users.size()), h3.px * 0.06f);
    y += font_line(h3) + 8;

    Font name_f = font(fonts.medium, rem(1));
    Font you_f = font(fonts.regular, rem(0.85f));
    Font lock_f = font(fonts.regular, rem(0.8f));
    bool any_dm = false;
    for (const std::string& u : users) {
        bool self = u == client_.name;
        bool dm = !self && chat_client_can_dm(&client_, u.c_str());
        any_dm |= dm;
        const float row_h = 6 + 32 + 6;
        ImVec2 ra(x, y), rb(x + width, y + row_h);

        ImGui::SetCursorScreenPos(ra);
        ImGui::PushID(u.c_str());
        bool clicked = ImGui::InvisibleButton("##row", ImVec2(width, row_h)) && dm;
        bool hovered = ImGui::IsItemHovered() && dm;
        ImGui::PopID();
        if (hovered) ImGui::SetTooltip("Private message to %s", u.c_str());
        if (clicked) {
            dm_target_ = dm_target_ == u ? "" : u;
            focus_input_ = true;
        }
        bool selected = dmTarget() && dm_target_ == u;
        if (selected || hovered) dl->AddRectFilled(ra, rb, col(p.accent_soft), 10);
        if (selected) { // box-shadow: inset 3px 0 0 var(--dm)
            dl->PushClipRect(ra, ImVec2(ra.x + 3, rb.y), true);
            dl->AddRectFilled(ra, rb, col(p.dm), 10);
            dl->PopClipRect();
        }

        ImVec2 av(x + 8, y + 6);
        ui_avatar(dl, av, 32, u);
        // .online-dot: 10px with a 2px panel-colored ring, at right/bottom -1px
        ImVec2 dc(av.x + 32 + 1 - 5, av.y + 32 + 1 - 5);
        dl->AddCircleFilled(dc, 5, col(p.panel), 16);
        dl->AddCircleFilled(dc, 3, col(p.ok), 16);

        float tx = av.x + 32 + 10, ty = y + (row_h - font_line(name_f)) / 2;
        ui_text(dl, ImVec2(tx, ty), name_f, col(p.text), u);
        if (self) {
            float nw = ui_text_width(name_f, u) + ui_text_width(you_f, " ");
            Font you = you_f;
            you.lh = font_line(name_f) / you.px; // same line box: baselines line up
            ui_text(dl, ImVec2(tx + nw, ty), you, col(p.muted), "(you)");
        } else if (dm) {
            float lw = ui_text_width(lock_f, "🔒");
            ui_text(dl, ImVec2(rb.x - 8 - lw, y + (row_h - font_line(lock_f)) / 2), lock_f, col(p.text, 0.8f), "🔒");
        }
        y += row_h + 2;
    }

    if (any_dm) {
        Font hint = font(fonts.regular, rem(0.75f));
        y += 12 - 2;
        for (auto& l : ui_wrap(hint, "Click a 🔒 name for an encrypted private message.", width - 16)) {
            ui_text(dl, ImVec2(x + 8, y), hint, col(p.muted), l.text);
            y += font_line(hint);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(w0.x, y + 14));
    ImGui::Dummy(ImVec2(1, 0));
    ImGui::EndChild();
}

// Replies are for room messages: starting one leaves a private chat.
void App::startReply(const ChatLine& l) {
    dm_target_.clear();
    reply_.id = l.id;
    reply_.name = l.name;
    reply_.text = l.text;
    focus_input_ = true;
}

// .reply-bar: padding 6px 14px 6px 16px, gap 10px, a "×" icon button.
float App::replyBarHeight() const {
    if (!reply_.id || dmTarget()) return 0;
    Font title = font(fonts.bold, rem(0.8f)), text = font(fonts.regular, rem(0.82f));
    return 1 + 6 + std::max(font_line(title) + font_line(text), 38.0f) + 6;
}

void App::drawReplyBar(ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Palette& p = palette_;
    const float h = replyBarHeight();
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(p.panel));
    dl->AddLine(ImVec2(at.x, at.y + 0.5f), ImVec2(at.x + width, at.y + 0.5f), col(p.border));
    Font title = font(fonts.bold, rem(0.8f)), text = font(fonts.regular, rem(0.82f));
    const float body_h = font_line(title) + font_line(text);
    const float mid = at.y + 1 + (h - 1) / 2;
    const float bx = at.x + 16, body_w = width - 16 - 14 - 38 - 10;
    // .reply-bar-body: border-left 3px accent, padding-left 8px
    dl->AddRectFilled(ImVec2(bx, mid - body_h / 2), ImVec2(bx + 3, mid + body_h / 2), col(p.accent));
    float tx = bx + 3 + 8, tw = body_w - 11;
    ui_text(dl, ImVec2(tx, mid - body_h / 2), title, col(p.accent), "Replying to " + reply_.name);
    // white-space: nowrap; text-overflow: ellipsis (after collapsing lines)
    std::string line;
    for (char ch : reply_.text) line += (ch == '\n' || ch == '\t' || ch == '\r') ? ' ' : ch;
    if (ui_text_width(text, line) > tw) {
        while (!line.empty() && ui_text_width(text, line + "…") > tw) {
            size_t n = line.size() - 1;
            while (n > 0 && (static_cast<unsigned char>(line[n]) & 0xC0) == 0x80) n--;
            line.resize(n);
        }
        line += "…";
    }
    ui_text(dl, ImVec2(tx, mid - body_h / 2 + font_line(title)), text, col(p.muted), line);
    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 14 - 38, mid - 19));
    if (ui_icon_button("cancel-reply", "×", p)) reply_ = ReplyTarget();
}

// .quick-reactions: six emoji and "+", 4px above the ↩ 😊 buttons.
static const char* const QUICK_REACTIONS[] = { "👍", "❤️", "😂", "😮", "😢", "🙏" };

void App::drawReactionMenu() {
    const Palette& p = palette_;
    const uint64_t id = menu_id_;
    auto react = [this, id](const std::string& e) { chat_client_react(&client_, id, e.c_str(), true); };

    if (menu_mode_ == 2) { // .emoji-picker.reaction-picker
        float x = menu_left_ ? menu_max_.x : menu_min_.x;
        bool keep = drawEmojiPicker("reaction", x, menu_min_.y - 4, menu_left_, react, false);
        // A press on the ↩ 😊 buttons is left to them (😊 toggles the menu).
        bool on_buttons = ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                          ImGui::IsMouseHoveringRect(menu_min_, menu_max_, false);
        if (!keep && !on_buttons) menu_id_ = 0;
        return;
    }
    const float cell = 32, gap = 2, pad = 4;
    const int n = 7;
    const float w = pad * 2 + n * cell + (n - 1) * gap + 2, h = pad * 2 + cell + 2;
    ImVec2 pos(menu_left_ ? menu_max_.x - w : menu_min_.x, menu_min_.y - 4 - h);

    // box-shadow: 0 6px 18px rgba(0, 0, 0, 0.25), in a window under the menu
    ImGui::SetNextWindowPos(ImVec2(pos.x - 24, pos.y - 16));
    ImGui::SetNextWindowSize(ImVec2(w + 48, h + 48));
    ImGui::Begin("##quick-shadow", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ui_shadow(ImGui::GetWindowDrawList(), ImVec2(pos.x + 4, pos.y + 2), ImVec2(pos.x + w - 4, pos.y + h), h / 2, 6,
               18, 0.25f);
    ImGui::End();

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, p.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, h / 2);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::Begin("##quick-reactions", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    bool hovered_menu = ImGui::IsWindowHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    Font emoji = font_lh(fonts.regular, rem(1.2f), 1.0f), plus = font_lh(fonts.bold, rem(1), 1.0f);
    for (int i = 0; i < n; i++) {
        ImVec2 a(pos.x + 1 + pad + i * (cell + gap), pos.y + 1 + pad);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("##q", ImVec2(cell, cell));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImVec2 c(a.x + cell / 2, a.y + cell / 2);
        if (hovered) dl->AddCircleFilled(c, cell / 2, col(p.accent_soft), 32);
        const bool more = i == n - 1;
        const Font& f = more ? plus : emoji;
        const char* glyph = more ? "+" : QUICK_REACTIONS[i];
        float gw = ui_text_width(f, glyph);
        ui_text(dl, ImVec2(c.x - gw / 2, c.y - font_line(f) / 2), f, col(more ? p.muted : p.text), glyph);
        if (clicked) {
            if (more) {
                menu_mode_ = 2;
            } else {
                react(glyph);
                menu_id_ = 0;
            }
        }
    }
    ImGui::End();

    // A press outside closes it; the ↩ 😊 buttons themselves toggle it.
    bool on_buttons = ImGui::IsMouseHoveringRect(menu_min_, menu_max_, false);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered_menu && !on_buttons))
        menu_id_ = 0;
}

void App::submitInput() {
    std::string text = input_;
    // Trim surrounding whitespace.
    size_t b = text.find_first_not_of(" \t");
    size_t e = text.find_last_not_of(" \t");
    text = b == std::string::npos ? "" : text.substr(b, e - b + 1);
    focus_input_ = true; // Enter takes focus away from the field; give it back

    if (text.empty()) return;
    if (text == "/quit" || text == "/exit")
        leave();
    else if (text == "/users")
        chat_client_request_users(&client_);
    else if (const char* to = dmTarget()) {
        if (!chat_client_send_dm(&client_, to, text.c_str())) return;
    } else if (!chat_client_send_text(&client_, text.c_str(), reply_.id))
        return; // keep the text so the user can fix it
    else
        reply_ = ReplyTarget(); // sent: the reply is done
    input_[0] = '\0';
    input_cursor_ = 0;
}

/* ------------------------------------------------------------------ */
/* Server identity dialogs (like .security-warning)                    */
/* ------------------------------------------------------------------ */

namespace {

// A dialog body laid out top to bottom at a fixed width.
struct Dialog {
    ImDrawList* dl;
    ImVec2 at;
    float width;
    float y = 0;

    void heading(const char* t, const ImVec4& color) {
        Font f = font(fonts.bold, rem(1.5f));
        ui_text(dl, ImVec2(at.x, at.y + y), f, col(color), t);
        y += font_line(f) + 14;
    }
    void para(const std::string& t, const ImVec4& color, Font f = font(fonts.regular, rem(1))) {
        for (auto& l : ui_wrap(f, t, width)) {
            ui_text(dl, ImVec2(at.x, at.y + y), f, col(color), l.text);
            y += font_line(f);
        }
        y += 14;
    }
    // A "dt / dd" pair: bold label and a monospace fingerprint.
    void field(const char* label, const std::string& value, const Palette& p) {
        Font dt = font(fonts.semibold, rem(1));
        Font code = font(fonts.mono, rem(0.8f));
        float lw = ui_text_width(dt, label) + 12;
        ui_text(dl, ImVec2(at.x, at.y + y), dt, col(p.text), label);
        // word-break: break-all
        std::string rest = value;
        float yy = y + (font_line(dt) - font_line(code)) / 2;
        while (!rest.empty()) {
            size_t n = rest.size();
            while (n > 1 && ui_text_width(code, std::string_view(rest).substr(0, n)) > width - lw) n--;
            ui_text(dl, ImVec2(at.x + lw, at.y + yy), code, col(p.text), std::string_view(rest).substr(0, n));
            rest.erase(0, n);
            yy += font_line(code);
        }
        y = std::max(y + font_line(dt), yy) + 6;
    }
};

// Opens a modal sized to its content (measured in the previous frame).
bool begin_dialog(const char* id, bool want_open, float width, float* height, const ImVec4& border,
                  const Palette& p) {
    if (want_open && !ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowSize(ImVec2(width, *height));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, p.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2);
    bool open = ImGui::BeginPopupModal(id, nullptr,
                                       ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return open;
}

} // namespace

void App::drawIdentityWarning() {
    static float height = 360;
    const Palette& p = palette_;
    if (!begin_dialog("Server identity has changed", client_.identity_changed, 560, &height, p.danger, p)) return;
    Dialog d{ ImGui::GetWindowDrawList(), ImVec2(ImGui::GetWindowPos().x + 28, ImGui::GetWindowPos().y + 28), 504 };
    d.heading("Server identity has changed", p.danger);
    d.para("The server presented a different key than the one remembered for this address. Someone may be "
           "intercepting the connection, or the server was reinstalled with a new key. The connection was refused.",
           p.text);
    d.field("Expected", client_.pinned_fp, p);
    d.field("Received", client_.server_fp, p);
    d.y += 8;
    d.para("If the server operator confirms the new fingerprint, remove the line for " + std::string(client_.host) +
               ":" + std::to_string(client_.port) + " from " + client_.known_path + ".",
           p.text);
    ImGui::SetCursorScreenPos(ImVec2(d.at.x, d.at.y + d.y));
    if (ui_button("Close", p, UI_BUTTON_PRIMARY)) {
        chat_client_reject_pending_key(&client_); // clears the warning state
        ImGui::CloseCurrentPopup();
    }
    height = d.y + rem(1) * 1.45f + 20 + 56;
    ImGui::EndPopup();
}
