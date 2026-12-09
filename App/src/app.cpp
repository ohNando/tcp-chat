#include "app.h"

#include <ctype.h>
#include <math.h>
#include <sodium.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>

#include "chat_view.h"
#include "imgui.h"
#include "saved_login.h"
#include "ui.h"

extern "C" {
#include "validate.h" /* name_valid */
}

extern char** environ;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static float maxf(float a, float b) {
    return a > b ? a : b;
}

static float minf(float a, float b) {
    return a < b ? a : b;
}

static void apply_look(struct App* app);
static void sign_in(struct App* app);
static void reconnect(struct App* app);

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

void app_init(struct App* app, const struct AutoRun* autorun) {
    memset(app, 0, sizeof(*app));
    app->autorun = *autorun;
    chat_client_init(&app->client, NULL);
    wallpaper_init(&app->wallpaper);
    settings_defaults(&app->settings);
    settings_path(app->settings_path, sizeof(app->settings_path));
    settings_load(&app->settings, app->settings_path);
    app->focused = true;
    app->focus_input = true;
    app->was_at_bottom = true;
    app->last_msgs_h = -1;
    app->restore_from_bottom = -1;
    app->remember = !autorun->connect; /* scripted runs never keep a sign-in */

    const struct AutoRun* a = &app->autorun;
    if (a->theme[0]) SETTINGS_SET(app->settings.theme, strcmp(a->theme, "system") ? a->theme : "");
    if (a->wallpaper[0]) {
        int n;
        const struct WallpaperInfo* list = wallpaper_list(&n);
        const char* builtin = !strcmp(a->wallpaper, "none") ? "none" : NULL;
        for (int i = 0; i < n; i++)
            if (!strcmp(a->wallpaper, list[i].id)) builtin = list[i].id;
        if (builtin) {
            SETTINGS_SET(app->settings.wallpaper, builtin);
        } else {
            SETTINGS_SET(app->settings.wallpaper, "custom");
            SETTINGS_SET(app->settings.wallpaper_path, a->wallpaper);
        }
    }
    apply_look(app);
    app->settings_ui.open = a->open_settings;
    snprintf(app->host, sizeof(app->host), "%s", app->settings.host);
    snprintf(app->port_text, sizeof(app->port_text), "%d", app->settings.port);
    snprintf(app->name, sizeof(app->name), "%s", app->settings.name);

    if (a->connect) {
        snprintf(app->host, sizeof(app->host), "%s", a->host);
        snprintf(app->port_text, sizeof(app->port_text), "%d", a->port);
        snprintf(app->name, sizeof(app->name), "%s", a->name);
        snprintf(app->password, sizeof(app->password), "%s", a->password);
        snprintf(app->password2, sizeof(app->password2), "%s", a->password);
        app->create_mode = a->create;
        sign_in(app);
        return;
    }
    /* Kept signed in on this server: straight into the chat, like Discord. */
    char hostport[300];
    snprintf(hostport, sizeof(hostport), "%s:%s", app->host, app->port_text);
    struct ChatLogin saved;
    if (saved_login_load(hostport, &saved)) {
        snprintf(app->name, sizeof(app->name), "%s", saved.name);
        app->tried = true;
        app->login_saved = false;
        chat_client_connect(&app->client, app->host, atoi(app->port_text), &saved);
        sodium_memzero(&saved, sizeof(saved));
    }
}

void app_free(struct App* app) {
    chat_client_free(&app->client);
    wallpaper_free(&app->wallpaper);
}

static void apply_look(struct App* app) {
    app->palette = resolve_theme(&app->settings);
    ui_apply_style(&app->palette, &app->settings);
}

struct Color app_clear_color(const struct App* app) {
    return app->palette.bg;
}

void app_set_focused(struct App* app, bool focused) {
    app->focused = focused;
}

/* ASCII letters lower-cased into out. */
static void lower_ascii(const char* s, char* out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap; s++) out[n++] = (char)(*s >= 'A' && *s <= 'Z' ? *s - 'A' + 'a' : *s);
    out[n] = '\0';
}

/* Same rule as isNotable() in the web client: DMs and mentions of our name. */
static bool is_notable(const struct ChatLine* l, const char* me) {
    if (l->own || l->history) return false;
    if (l->kind == LINE_DM) return true;
    if (l->kind != LINE_CHAT || !me[0]) return false;
    char text[TEXT_MAX_LEN + 1], name[NAME_MAX_LEN + 1];
    lower_ascii(l->text, text, sizeof(text));
    lower_ascii(me, name, sizeof(name));
    return strstr(text, name) != NULL;
}

/* Desktop notification through notify-send (libnotify), like the web's
 * Notification. Arguments go straight to exec: no shell sees the text. */
static void notify(const char* title, const char* body) {
    char* argv[] = { (char*)"notify-send", (char*)"--app-name=TCP Chat", (char*)title, (char*)body, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "notify-send", NULL, NULL, argv, environ) == 0) {
        int status;
        waitpid(pid, &status, WNOHANG); /* reaped later if still running */
    }
}

static void count_unread(struct App* app) {
    uint64_t v = app->client.lines_version;
    if (app->focused) app->unread = 0;
    if (v == app->unread_version) return;
    /* Each new line bumps the version by one, so the last (v - seen) lines
     * are new (old lines may have been trimmed from the front meanwhile). */
    const int count = app->client.line_count;
    uint64_t diff = v - app->unread_version;
    int fresh = diff < (uint64_t)count ? (int)diff : count;
    app->unread_version = v;
    if (app->focused) return;
    for (int i = count - fresh; i < count; i++) {
        const struct ChatLine* l = &app->client.lines[i];
        if ((l->kind != LINE_CHAT && l->kind != LINE_DM) || l->own || l->history) continue;
        app->unread++;
        if (!is_notable(l, app->client.name)) continue;
        app->attention = true;
        if (app->settings.notifications) {
            char title[NAME_MAX_LEN + 32];
            if (l->kind == LINE_DM) snprintf(title, sizeof(title), "🔒 %s (private)", l->name);
            else snprintf(title, sizeof(title), "%s mentioned you", l->name);
            notify(title, l->text);
        }
    }
}

void app_window_title(const struct App* app, char* out, size_t cap) {
    if (app->unread > 0) snprintf(out, cap, "(%d) TCP Chat", app->unread);
    else snprintf(out, cap, "TCP Chat");
}

bool app_take_attention_request(struct App* app) {
    bool a = app->attention;
    app->attention = false;
    return a;
}

/* The file dialog is a separate program; it runs on a thread so the window
 * keeps drawing (and the connection keeps its heartbeat) meanwhile. */
static void poll_image_picker(struct App* app) {
    struct SettingsUi* ui = &app->settings_ui;
    if (ui->pick_image && !ui->picking && image_pick_start(&app->image_pick)) ui->picking = true;
    ui->pick_image = false;
    if (image_pick_poll(&app->image_pick)) {
        ui->picking = false;
        ui->no_dialog = app->image_pick.no_dialog;
        if (app->image_pick.path[0]) {
            SETTINGS_SET(app->settings.wallpaper_path, app->image_pick.path);
            SETTINGS_SET(app->settings.wallpaper, "custom");
            app->look_dirty = true;
        }
    }
}

static void save_settings(struct App* app) {
    settings_save(&app->settings, app->settings_path);
}

/* Signs in with what the login form holds (the password is not kept). */
static void sign_in(struct App* app) {
    int port = atoi(app->port_text);
    /* Remember the server and name for next time (not for scripted runs). */
    if (!app->autorun.connect) {
        SETTINGS_SET(app->settings.host, app->host);
        app->settings.port = port;
        SETTINGS_SET(app->settings.name, app->name);
        save_settings(app);
    }
    struct ChatLogin l;
    memset(&l, 0, sizeof(l));
    snprintf(l.name, sizeof(l.name), "%s", app->name);
    snprintf(l.password, sizeof(l.password), "%s", app->password);
    l.create = app->create_mode;
    sodium_memzero(app->password, sizeof(app->password));
    sodium_memzero(app->password2, sizeof(app->password2));
    app->tried = true;
    app->login_saved = false;
    chat_client_connect(&app->client, app->host, port, &l);
    sodium_memzero(&l, sizeof(l));
}

/* After a dropped connection: the keys from the last sign-in, no password. */
static void reconnect(struct App* app) {
    app->login_saved = false;
    chat_client_connect(&app->client, app->host, atoi(app->port_text), &app->client.login);
}

/* Settings → Connection → Sign out: forget this device's sign-in. */
static void sign_out(struct App* app) {
    saved_login_forget(app->client.hostport);
    chat_client_quit(&app->client);
    sodium_memzero(&app->client.login, sizeof(app->client.login));
    app->joined = false;
    app->tried = false; /* signing out is not a lost connection */
    app->reconnect_at = 0;
    app->reconnect_attempt = 0;
    app->settings_ui.open = false;
}

static void leave(struct App* app) {
    chat_client_quit(&app->client);
    app->joined = false;
    app->reconnect_at = 0;
    app->reconnect_attempt = 0;
}

void app_poll(struct App* app) {
    /* Style changes take effect between frames, never in the middle of one. */
    if (app->look_dirty) {
        apply_look(app);
        save_settings(app);
        app->look_dirty = false;
    }
    struct ChatClient* client = &app->client;
    chat_client_poll(client);

    if (client->state == CONN_CHATTING) {
        app->joined = true;
        app->reconnect_attempt = 0;
        app->reconnect_at = 0;
    }
    /* Signed in: keep the keys for next time, or forget an old sign-in. */
    if (client->signed_in && !app->login_saved) {
        if (app->remember) saved_login_store(client->hostport, &client->login);
        else saved_login_forget(client->hostport);
        app->login_saved = true;
    }
    /* Refused (wrong password, signed in elsewhere ...): back to the login
     * screen. Remembered keys that no longer work are forgotten. */
    if (client->auth_error && client->state == CONN_DISCONNECTED) {
        if (client->login.have_seed &&
            (client->auth_error == ERR_WRONG_PASSWORD || client->auth_error == ERR_NO_SUCH_ACCOUNT)) {
            saved_login_forget(client->hostport);
            sodium_memzero(&client->login, sizeof(client->login));
        }
        app->joined = false;
        app->reconnect_at = 0;
    }

    /* Lost the connection while in the room: retry 1s, 2s, 4s ... 15s. */
    bool blocked = client->trust_pending || client->identity_changed || client->auth_error;
    if (app->joined && client->state == CONN_DISCONNECTED && !blocked) {
        if (app->reconnect_at == 0) {
            double delay = fmin(15.0, pow(2.0, app->reconnect_attempt));
            app->reconnect_at = now_s() + delay;
            app->reconnect_attempt++;
        } else if (now_s() >= app->reconnect_at) {
            app->reconnect_at = 0;
            reconnect(app);
        }
    }

    count_unread(app);

    /* Trust on first use, like the web client: a new server is remembered
     * silently (its fingerprint is in Settings); a changed key is refused. */
    if (client->trust_pending) chat_client_accept_pending_key(client);
    if (!app->said && app->autorun.say[0] && client->state == CONN_CHATTING) {
        chat_client_send_text(client, app->autorun.say, 0);
        app->said = true;
    }
    if (app->autorun.dm[0] && chat_client_can_dm(client, app->autorun.dm)) {
        snprintf(app->dm_target, sizeof(app->dm_target), "%s", app->autorun.dm);
        app->autorun.dm[0] = '\0';
    }
}

/* STATUS_TEXT in App.jsx. */
static const char* status_text(const struct App* app) {
    switch (app->client.state) {
        case CONN_CONNECTING:
        case CONN_HANDSHAKING: return "Connecting securely…";
        case CONN_REGISTERING: return "Joining…";
        case CONN_CHATTING: return "Online";
        case CONN_DISCONNECTED: break;
    }
    return app->tried ? "Disconnected" : "Not connected";
}

/* The private-chat recipient, or NULL: they may have left (or lost their
 * key) since they were picked. */
static const char* dm_target(const struct App* app) {
    return app->dm_target[0] && chat_client_can_dm(&app->client, app->dm_target) ? app->dm_target : NULL;
}

/* ------------------------------------------------------------------ */
/* Login (LoginScreen)                                                 */
/* ------------------------------------------------------------------ */

static void draw_login(struct App* app) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;

    /* .login-corner: the settings button, fixed 12px from the top right. */
    ImGui::SetCursorScreenPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12 - 38, vp->WorkPos.y + 12));
    if (ui_icon_button("settings", "⚙️", p, false, 0)) app->settings_ui.open = true;

    /* .login-screen: max-width 360px, padding 24px, a centered column with
     * 12px gaps. The desktop also asks for the server (the web page knows it). */
    const float width = minf(360.0f, vp->WorkSize.x) - 48, gap = 12;
    struct Font h2 = font(fonts.bold, rem(1.9f));
    struct Font st = font(fonts.regular, rem(0.85f));
    struct Font err = font(fonts.regular, rem(0.9f));
    const float input_h = ui_input_height(), button_h = rem(1) * 1.45f + 20;
    const char* error = app->client.last_error;
    bool busy = app->client.state != CONN_DISCONNECTED;
    struct UiLine err_lines[32];
    /* What is wrong with the form, before asking the server. */
    const bool create = app->create_mode;
    const char* problem = "";
    if (create && app->password[0] && strlen(app->password) < ACCOUNT_PASSWORD_MIN)
        problem = "Use at least 8 characters for the password.";
    else if (create && app->password2[0] && strcmp(app->password, app->password2) != 0)
        problem = "The passwords differ.";
    if (!problem[0] && !busy) problem = error;
    int err_count = problem[0] ? ui_wrap(err, problem, NULL, width, err_lines, 32) : 0;
    if (err_count > 32) err_count = 32;

    struct Font small = font(fonts.regular, rem(0.9f));
    struct Font link_f = font(fonts.medium, rem(0.85f));
    const float row_h = maxf(22.0f, font_line(small)), link_h = font_line(link_f) + 8;
    const int inputs = create ? 4 : 3; /* server row, name, password(s) */
    float total = font_line(h2) + gap + font_line(st) + gap + inputs * (input_h + gap) + row_h + gap + button_h + 8 +
                  link_h;
    if (err_count) total += gap + err_count * font_line(err);
    float x = roundf(vp->WorkPos.x + (vp->WorkSize.x - width) / 2);
    float y = roundf(vp->WorkPos.y + maxf(24.0f, (vp->WorkSize.y - total) / 2));

    float tw = ui_text_width(h2, "TCP Chat", NULL);
    ui_text(dl, ImVec2(x + (width - tw) / 2, y), h2, col(p->text, 1), "TCP Chat", NULL);
    y += font_line(h2) + gap;

    enum ConnState s = app->client.state;
    ImVec4 dot = s == CONN_CHATTING ? p->ok : (s == CONN_DISCONNECTED && app->tried) ? p->danger : p->warn;
    const char* status = status_text(app);
    float sw = ui_status(NULL, ImVec2(), p, dot, status);
    ui_status(dl, ImVec2(x + (width - sw) / 2, y), p, dot, status);
    y += font_line(st) + gap;

    /* Server and port on one row. */
    const float port_w = 96;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ui_input("##host", "Server", app->host, sizeof(app->host), width - port_w - 8, p, false, 0, NULL, NULL);
    ImGui::SetCursorScreenPos(ImVec2(x + width - port_w, y));
    ui_input("##port", "Port", app->port_text, sizeof(app->port_text), port_w, p, false,
             ImGuiInputTextFlags_CharsDecimal, NULL, NULL);
    y += input_h + gap;

    const ImGuiInputTextFlags enter_flag = ImGuiInputTextFlags_EnterReturnsTrue;
    const ImGuiInputTextFlags secret = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_Password;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    bool enter = ui_input("##name", "Your name", app->name, sizeof(app->name), width, p, false, enter_flag, NULL, NULL);
    y += input_h + gap;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    enter |= ui_input("##password", "Password", app->password, sizeof(app->password), width, p, false, secret, NULL,
                      NULL);
    y += input_h + gap;
    if (create) {
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        enter |= ui_input("##password2", "Repeat the password", app->password2, sizeof(app->password2), width, p,
                          false, secret, NULL, NULL);
        y += input_h + gap;
    }

    /* "Keep me signed in": a switch and its label. */
    ImGui::SetCursorScreenPos(ImVec2(x, y + (row_h - 22) / 2));
    ui_toggle("remember", &app->remember, p);
    ui_text(dl, ImVec2(x + 40 + 10, y + (row_h - font_line(small)) / 2), small, col(p->text, 1), "Keep me signed in",
            NULL);
    y += row_h + gap;

    int port = atoi(app->port_text);
    bool valid = name_valid(app->name) && port > 0 && port < 65536 && app->host[0] && app->password[0] &&
                 (!create || (strlen(app->password) >= ACCOUNT_PASSWORD_MIN && !strcmp(app->password, app->password2)));
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    struct ButtonOpts o = ui_button_opts();
    o.width = width;
    o.disabled = busy || !valid;
    if (ui_button(create ? "Create account" : "Sign in", p, UI_BUTTON_PRIMARY, &o) || (enter && valid && !busy))
        sign_in(app);
    y += button_h + 8;

    /* Switches between signing in and creating an account. */
    const char* other = create ? "I already have an account" : "Create an account";
    struct ButtonOpts lo = ui_button_opts();
    lo.px = link_f.px;
    lo.pad = ImVec2(6, 4);
    float lw = ui_text_width(link_f, other, NULL) + 12;
    ImGui::SetCursorScreenPos(ImVec2(x + (width - lw) / 2, y));
    if (ui_button(other, p, UI_BUTTON_LINK, &lo)) {
        app->create_mode = !create;
        sodium_memzero(app->password2, sizeof(app->password2));
        app->client.last_error[0] = '\0';
    }
    y += link_h;

    if (err_count) {
        y += gap;
        for (int i = 0; i < err_count; i++) {
            ui_text(dl, ImVec2(x, y), err, col(p->danger, 1), err_lines[i].text, err_lines[i].text + err_lines[i].len);
            y += font_line(err);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Chat (ChatScreen): header and message list                          */
/* ------------------------------------------------------------------ */

static float draw_header(struct App* app, ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;
    struct Font h1 = font(fonts.bold, rem(1.05f));
    struct Font st = font(fonts.regular, rem(0.85f));
    const float titles_h = font_line(h1) + font_line(st);
    const float inner = maxf(maxf(40.0f, 38.0f), titles_h);
    const float h = 10 + inner + 10 + 1;
    const float mid = at.y + 10 + inner / 2;

    /* .room-icon: 40px accent circle with "#" (1.3rem, 700) */
    ImVec2 c(at.x + 16 + 20, mid);
    dl->AddCircleFilled(c, 20, col(p->accent, 1), 48);
    struct Font icon = font(fonts.bold, rem(1.3f));
    float iw = ui_text_width(icon, "#", NULL);
    ui_text(dl, ImVec2(c.x - iw / 2, c.y - font_line(icon) / 2), icon, col(p->accent_text, 1), "#", NULL);

    float tx = at.x + 16 + 40 + 12, ty = mid - titles_h / 2;
    ui_text(dl, ImVec2(tx, ty), h1, col(p->text, 1), "TCP Chat", NULL);
    char status[160];
    int len = snprintf(status, sizeof(status), "%s · %d online · signed in as %s", status_text(app),
                       app->client.user_count, app->client.name);
    if (app->client.state == CONN_DISCONNECTED && app->reconnect_at > 0 && len < (int)sizeof(status))
        snprintf(status + len, sizeof(status) - (size_t)len, " · retrying in %.0fs",
                 ceil(fmax(0.0, app->reconnect_at - now_s())));
    enum ConnState s = app->client.state;
    ImVec4 dot = s == CONN_CHATTING ? p->ok : s == CONN_DISCONNECTED ? p->danger : p->warn;
    ui_status(dl, ImVec2(tx, ty + font_line(h1)), p, dot, status);

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 16 - 38, mid - 19));
    if (ui_icon_button("settings", "⚙️", p, false, 0)) app->settings_ui.open = true;

    dl->AddLine(ImVec2(at.x, at.y + h - 0.5f), ImVec2(at.x + width, at.y + h - 0.5f), col(p->border, 1));
    return h;
}

/* Replies are for room messages: starting one leaves a private chat. */
static void start_reply(struct App* app, const struct ChatLine* l) {
    app->dm_target[0] = '\0';
    app->reply.id = l->id;
    snprintf(app->reply.name, sizeof(app->reply.name), "%s", l->name);
    snprintf(app->reply.text, sizeof(app->reply.text), "%s", l->text);
    app->focus_input = true;
}

/* What the chat view reported this frame. */
static void handle_view_events(struct App* app, const struct ChatViewEvents* ev) {
    if (ev->reply) start_reply(app, ev->reply);
    if (ev->react_menu) { /* the 😊 button toggles the menu */
        bool same = app->menu_id == ev->react_menu;
        app->menu_id = same ? 0 : ev->react_menu;
        app->menu_mode = same ? 0 : 1;
    }
    if (ev->toggle_id) chat_client_react(&app->client, ev->toggle_id, ev->toggle_emoji, ev->toggle_on);
    if (ev->show_id) {
        app->scroll_to = app->flash_id = ev->show_id;
        app->flash_since = ImGui::GetTime();
    }
    if (app->menu_id) {
        if (ev->menu_visible) {
            app->menu_x0 = ev->menu_min.x, app->menu_y0 = ev->menu_min.y;
            app->menu_x1 = ev->menu_max.x, app->menu_y1 = ev->menu_max.y;
            app->menu_left = ev->menu_left;
        } else if (!ev->react_menu) {
            app->menu_id = 0; /* its message scrolled away */
        }
    }
}

static void draw_chat_area(struct App* app, ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;
    struct ChatClient* client = &app->client;
    /* Wallpaper and dim behind everything in .chat-area, else panel-alt. */
    if (!ui_wallpaper(dl, &app->wallpaper, a, b, &app->settings, p, true, 0))
        dl->AddRectFilled(a, b, col(p->panel_alt, 1));

    /* .typing at the bottom: min-height 1.6em of 0.8rem, padding 2px 20px. */
    struct Font typing = font(fonts.italic, rem(0.8f));
    const float typing_h = maxf(typing.px * 1.6f, font_line(typing)) + 4;
    const char* names[CHAT_TYPING_MAX];
    int n = chat_client_typing_names(client, names, CHAT_TYPING_MAX);
    char t[2 * NAME_MAX_LEN + 32] = "";
    if (n == 1) snprintf(t, sizeof(t), "%s is typing…", names[0]);
    else if (n == 2) snprintf(t, sizeof(t), "%s and %s are typing…", names[0], names[1]);
    else if (n > 2) snprintf(t, sizeof(t), "%d people are typing…", n);
    if (t[0]) {
        float box = typing_h - 4;
        ui_text(dl, ImVec2(a.x + 20, b.y - typing_h + 2 + (box - font_line(typing)) / 2), typing, col(p->muted, 1), t,
                NULL);
    }

    /* .messages-box: scrolls, padding 12px 16px 8px. */
    app->msgs_top = a.y;
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 0));
    const float msgs_h = b.y - a.y - typing_h;
    ImGui::BeginChild("messages", ImVec2(b.x - a.x, msgs_h), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    /* Follow new messages only if the user is already at the bottom, so
     * scrolling up to read history is not interrupted. */
    bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;

    /* An older page was inserted above: once its height is known (the frame
     * after), scroll so the same messages stay in view. */
    if (app->restore_from_bottom >= 0 && client->prepend_version != app->seen_prepend && app->prepend_settled) {
        ImGui::SetScrollY(maxf(0.0f, ImGui::GetScrollMaxY() - app->restore_from_bottom));
        app->restore_from_bottom = -1;
        app->seen_prepend = client->prepend_version;
        app->prepend_settled = false;
    } else if (client->prepend_version != app->seen_prepend) {
        app->prepend_settled = true;
    }

    struct ChatViewInput in;
    in.client = client;
    in.me = client->name;
    in.top = client->has_older == 1   ? (client->loading_older ? HISTORY_LOADING : HISTORY_LOAD)
             : client->has_older == 0 ? HISTORY_BEGINNING
                                      : HISTORY_NONE;
    in.menu_open = app->menu_id;
    in.scroll_to = app->scroll_to;
    in.flash = app->flash_id;
    in.flash_since = app->flash_since;
    in.interactive = !app->settings_ui.open;
    struct ChatViewEvents ev;
    draw_chat_view(&in, p, app->settings.compact, ImGui::GetMainViewport()->WorkSize.x <= 720, &ev);
    app->scroll_to = 0; /* applied, or the message is not loaded: nothing to do */

    /* Near the top (or the link clicked): ask for the page before it. */
    if ((ev.load_older || (ImGui::GetScrollY() < 80 && ImGui::GetScrollMaxY() > 0)) && chat_client_load_older(client))
        app->restore_from_bottom = ImGui::GetScrollMaxY() - ImGui::GetScrollY();
    handle_view_events(app, &ev);

    uint64_t v = client->lines_version;
    if (v != app->seen_version) {
        const struct ChatLine* last = client->line_count ? &client->lines[client->line_count - 1] : NULL;
        if (at_bottom || (last && last->own)) ImGui::SetScrollHereY(1.0f);
        app->seen_version = v;
    }
    /* A bar opened or closed below (reply, private message): stay at the
     * bottom if that is where the user was. */
    if (app->last_msgs_h >= 0 && msgs_h != app->last_msgs_h && app->was_at_bottom) ImGui::SetScrollHereY(1.0f);
    app->last_msgs_h = msgs_h;
    app->was_at_bottom = at_bottom;
    ImGui::EndChild();
}

/* ------------------------------------------------------------------ */
/* Bars above the message box                                          */
/* ------------------------------------------------------------------ */

/* .dm-banner: dm color, white .85rem text, padding 6px 16px, a "×" button.
 * The runs point at `to` and `safety`. */
static void banner_runs(const char* to, const char* safety, struct UiRun runs[4]) {
    struct Font base = font(fonts.regular, rem(0.85f));
    struct Font strong = font(fonts.bold, rem(0.85f));
    struct Font code = font(fonts.mono, rem(0.8f));
    ImU32 white = IM_COL32_WHITE;
    runs[0].font = base, runs[0].color = white, runs[0].text = "🔒 Private message to ";
    runs[1].font = strong, runs[1].color = white, runs[1].text = to;
    runs[2].font = base, runs[2].color = white, runs[2].text = ", end-to-end encrypted. Safety number ";
    runs[3].font = code, runs[3].color = white, runs[3].text = safety;
}

static float dm_banner_height(const struct App* app, float width) {
    const char* to = dm_target(app);
    if (!to) return 0;
    struct Font close = font(fonts.semibold, rem(1.2f));
    float close_w = ui_text_width(close, "×", NULL) + 12;
    char safety[DM_SAFETY_STR_LEN];
    chat_client_safety_with(&app->client, to, safety);
    struct UiRun runs[4];
    banner_runs(to, safety, runs);
    ImVec2 size = ui_flow(NULL, ImVec2(), runs, 4, width - 32 - 12 - close_w, rem(0.85f) * 1.45f);
    return 6 + maxf(size.y, font_line(close)) + 6;
}

static void draw_dm_banner(struct App* app, ImVec2 at, float width) {
    const char* to = dm_target(app);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = dm_banner_height(app, width);
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(app->palette.dm, 1));
    struct Font close = font(fonts.semibold, rem(1.2f));
    float close_w = ui_text_width(close, "×", NULL) + 12;
    float text_w = width - 32 - 12 - close_w;
    char safety[DM_SAFETY_STR_LEN];
    chat_client_safety_with(&app->client, to, safety);
    struct UiRun runs[4];
    banner_runs(to, safety, runs);
    ImVec2 size = ui_flow(NULL, ImVec2(), runs, 4, text_w, rem(0.85f) * 1.45f);
    ui_flow(dl, ImVec2(at.x + 16, at.y + (h - size.y) / 2), runs, 4, text_w, rem(0.85f) * 1.45f);

    /* The close button: transparent, white "×", padding 0 6px. */
    ImVec2 ba(at.x + width - 16 - close_w, at.y + (h - font_line(close)) / 2);
    ImGui::SetCursorScreenPos(ba);
    if (ImGui::InvisibleButton("##dm-close", ImVec2(close_w, font_line(close)))) app->dm_target[0] = '\0';
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to the room");
    ui_text(dl, ImVec2(ba.x + 6, ba.y), close, IM_COL32_WHITE, "×", NULL);
}

/* .reply-bar: padding 6px 14px 6px 16px, gap 10px, a "×" icon button. */
static float reply_bar_height(const struct App* app) {
    if (!app->reply.id || dm_target(app)) return 0;
    struct Font title = font(fonts.bold, rem(0.8f)), text = font(fonts.regular, rem(0.82f));
    return 1 + 6 + maxf(font_line(title) + font_line(text), 38.0f) + 6;
}

static void draw_reply_bar(struct App* app, ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;
    const float h = reply_bar_height(app);
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(p->panel, 1));
    dl->AddLine(ImVec2(at.x, at.y + 0.5f), ImVec2(at.x + width, at.y + 0.5f), col(p->border, 1));
    struct Font title = font(fonts.bold, rem(0.8f)), text = font(fonts.regular, rem(0.82f));
    const float body_h = font_line(title) + font_line(text);
    const float mid = at.y + 1 + (h - 1) / 2;
    const float bx = at.x + 16, body_w = width - 16 - 14 - 38 - 10;
    /* .reply-bar-body: border-left 3px accent, padding-left 8px */
    dl->AddRectFilled(ImVec2(bx, mid - body_h / 2), ImVec2(bx + 3, mid + body_h / 2), col(p->accent, 1));
    float tx = bx + 3 + 8, tw = body_w - 11;
    char heading[NAME_MAX_LEN + 16];
    snprintf(heading, sizeof(heading), "Replying to %s", app->reply.name);
    ui_text(dl, ImVec2(tx, mid - body_h / 2), title, col(p->accent, 1), heading, NULL);
    /* white-space: nowrap; text-overflow: ellipsis (after collapsing lines) */
    char line[TEXT_MAX_LEN + 8];
    size_t len = 0;
    for (const char* c = app->reply.text; *c && len < TEXT_MAX_LEN; c++)
        line[len++] = (*c == '\n' || *c == '\t' || *c == '\r') ? ' ' : *c;
    line[len] = '\0';
    if (ui_text_width(text, line, NULL) > tw) {
        for (;;) {
            snprintf(line + len, sizeof(line) - len, "…");
            if (len == 0 || ui_text_width(text, line, NULL) <= tw) break;
            size_t n = len - 1;
            while (n > 0 && ((unsigned char)line[n] & 0xC0) == 0x80) n--;
            len = n;
        }
    }
    ui_text(dl, ImVec2(tx, mid - body_h / 2 + font_line(title)), text, col(p->muted, 1), line, NULL);
    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 14 - 38, mid - 19));
    if (ui_icon_button("cancel-reply", "×", p, false, 0)) memset(&app->reply, 0, sizeof(app->reply));
}

/* ------------------------------------------------------------------ */
/* Emoji picker and reaction menu                                      */
/* ------------------------------------------------------------------ */

/* Common emoji: the same list as the web client's EmojiPicker.jsx. */
static const char* const EMOJI_GROUPS[][2] = {
    { "Smileys", "😀 😃 😄 😁 😆 😅 😂 🤣 😊 😇 🙂 😉 😍 🥰 😘 😋 😜 🤪 😎 🤩 🥳 😏 😌 🤔 🤨 😐 😴 🥱 😮 😲 😳 🥺 "
                 "😢 😭 😤 😡 🤯 😱 🤗 🤭 🙄 😬" },
    { "Gestures", "👍 👎 👌 ✌️ 🤞 🤟 🤘 👏 🙌 👐 🤝 🙏 💪 👋 🤙 ☝️ 👉 👈 👆 👇 ✋ 🫶" },
    { "Hearts", "❤️ 🧡 💛 💚 💙 💜 🖤 🤍 💔 💕 💖 💯 ✨ 🔥 ⭐ 🌟 ⚡ 🎉 🎊 🎈" },
    { "Things", "☕ 🍕 🍔 🍟 🍰 🎂 🍿 🍺 🍷 ⚽ 🏀 🎮 🎧 🎵 📷 💻 📱 💡 📌 🔒 🔑 ⏰ 📅 ✅ ❌ ⚠️ 🚀 🌍 🌙 ☀️ 🌧️ 🌈 "
               "🐱 🐶 🌸 🌳" },
};
#define GROUP_COUNT (sizeof(EMOJI_GROUPS) / sizeof(EMOJI_GROUPS[0]))
#define GROUP_EMOJI_MAX 64

struct EmojiGroup {
    char title[16];                       /* upper-cased */
    char emoji[GROUP_EMOJI_MAX][EMOJI_MAX_LEN + 1];
    int count;
};

/* EMOJI_GROUPS split at spaces, once. */
static const struct EmojiGroup* emoji_groups(void) {
    static struct EmojiGroup groups[GROUP_COUNT];
    static bool ready = false;
    if (ready) return groups;
    for (size_t g = 0; g < GROUP_COUNT; g++) {
        struct EmojiGroup* out = &groups[g];
        snprintf(out->title, sizeof(out->title), "%s", EMOJI_GROUPS[g][0]);
        for (char* c = out->title; *c; c++) *c = (char)toupper((unsigned char)*c);
        out->count = 0;
        const char* s = EMOJI_GROUPS[g][1];
        while (*s && out->count < GROUP_EMOJI_MAX) {
            const char* sp = strchr(s, ' ');
            size_t len = sp ? (size_t)(sp - s) : strlen(s);
            if (len > 0) snprintf(out->emoji[out->count++], EMOJI_MAX_LEN + 1, "%.*s", (int)len, s);
            s += len;
            if (*s == ' ') s++;
        }
    }
    ready = true;
    return groups;
}

static void insert_into_input(struct App* app, const char* text) {
    size_t len = strlen(app->input), add = strlen(text);
    if (len + add >= sizeof(app->input)) return;
    size_t at = app->input_cursor < 0 ? 0 : (size_t)app->input_cursor;
    if (at > len) at = len;
    memmove(app->input + at + add, app->input + at, len - at + 1);
    memcpy(app->input + at, text, add);
    app->input_cursor = (int)(at + add);
}

/* Where a picked emoji goes. */
enum PickTarget { PICK_INPUT, PICK_REACTION };

static void picked(struct App* app, enum PickTarget target, const char* emoji) {
    if (target == PICK_INPUT) {
        insert_into_input(app, emoji);
        app->focus_input = true;
    } else {
        chat_client_react(&app->client, app->menu_id, emoji, true);
    }
}

/* .emoji-picker: 340px wide, at most 300px tall, above `bottom`, from `x`
 * (or ending at `x` when align_right). Without room for it above `top_limit`
 * it opens at `flip_top` instead. The message box's picker stays open so
 * several emoji can be added in a row; a reaction closes it. Returns false
 * when it should close. */
static bool draw_emoji_picker(struct App* app, const char* id, float x, float bottom, float top_limit,
                              float flip_top, bool align_right, enum PickTarget target) {
    const struct Palette* p = &app->palette;
    const bool keep_open = target == PICK_INPUT;
    struct Font h4 = font(fonts.bold, rem(0.72f));
    struct Font emoji = font_lh(fonts.regular, rem(1.35f), 1.3f);
    const float width = minf(340.0f, ImGui::GetMainViewport()->WorkSize.x - 20);
    const float cell_w = (width - 2 - 20) / 8, cell_h = font_line(emoji) + 8;

    const struct EmojiGroup* groups = emoji_groups();
    float content_h = 8;
    for (size_t g = 0; g < GROUP_COUNT; g++) content_h += 6 + font_line(h4) + 4 + ((groups[g].count + 7) / 8) * cell_h;
    content_h += 10;
    const float height = minf(300.0f, content_h + 2);
    ImVec2 pos(align_right ? x - width : x, bottom - height < top_limit ? flip_top : bottom - height);

    /* Shadow (0 10px 28px rgba(0, 0, 0, 0.3)) in its own window under the picker. */
    ImGui::SetNextWindowPos(ImVec2(pos.x - 30, pos.y - 20));
    ImGui::SetNextWindowSize(ImVec2(width + 60, height + 60));
    ImGui::PushID(id);
    ImGui::Begin("##emoji-shadow", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ui_shadow(ImGui::GetWindowDrawList(), ImVec2(pos.x + 4, pos.y + 4), ImVec2(pos.x + width - 4, pos.y + height), 14,
              10, 28, 0.3f);
    ImGui::End();

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p->panel);
    ImGui::PushStyleColor(ImGuiCol_Border, p->border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::Begin("##emoji-grid", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    bool hovered_picker = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 w0 = ImGui::GetWindowPos();
    float scroll = ImGui::GetScrollY();
    float y = 8;
    for (size_t g = 0; g < GROUP_COUNT; g++) {
        const struct EmojiGroup* group = &groups[g];
        y += 6;
        ui_spaced(dl, ImVec2(w0.x + 1 + 10 + 2, w0.y + y - scroll), h4, col(p->muted, 1), group->title,
                  h4.px * 0.06f);
        y += font_line(h4) + 4;
        for (int i = 0; i < group->count; i++) {
            ImVec2 a(w0.x + 1 + 10 + (i % 8) * cell_w, w0.y + y + (i / 8) * cell_h - scroll);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(group->emoji[i]);
            bool clicked = ImGui::InvisibleButton("##e", ImVec2(cell_w, cell_h));
            bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (hovered) dl->AddRectFilled(a, ImVec2(a.x + cell_w, a.y + cell_h), col(p->accent_soft, 1), 8);
            float ew = ui_text_width(emoji, group->emoji[i], NULL);
            ui_text(dl, ImVec2(a.x + (cell_w - ew) / 2, a.y + 4), emoji, col(p->text, 1), group->emoji[i], NULL);
            if (clicked) {
                picked(app, target, group->emoji[i]);
                if (!keep_open) { /* a reaction: one pick closes it */
                    ImGui::End();
                    ImGui::PopID();
                    return false;
                }
            }
        }
        y += ((group->count + 7) / 8) * cell_h;
    }
    ImGui::SetCursorPos(ImVec2(0, content_h));
    ImGui::Dummy(ImVec2(1, 0));
    ImGui::End();
    ImGui::PopID();

    /* Closes on Escape or a click outside (like the web picker). */
    bool clicked_outside = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered_picker;
    return !(ImGui::IsKeyPressed(ImGuiKey_Escape) || clicked_outside);
}

/* .quick-reactions: six emoji and "+", 4px above the ↩ 😊 buttons. */
static const char* const QUICK_REACTIONS[] = { "👍", "❤️", "😂", "😮", "😢", "🙏" };

static void draw_reaction_menu(struct App* app) {
    const struct Palette* p = &app->palette;
    const ImVec2 menu_min(app->menu_x0, app->menu_y0), menu_max(app->menu_x1, app->menu_y1);

    if (app->menu_mode == 2) { /* .emoji-picker.reaction-picker */
        float x = app->menu_left ? menu_max.x : menu_min.x;
        bool keep = draw_emoji_picker(app, "reaction", x, menu_min.y - 4, app->msgs_top, menu_max.y + 4,
                                      app->menu_left, PICK_REACTION);
        /* A press on the ↩ 😊 buttons is left to them (😊 toggles the menu). */
        bool on_buttons =
            ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(menu_min, menu_max, false);
        if (!keep && !on_buttons) app->menu_id = 0;
        return;
    }
    const float cell = 32, gap = 2, pad = 4;
    const int n = 7;
    const float w = pad * 2 + n * cell + (n - 1) * gap + 2, h = pad * 2 + cell + 2;
    /* Above the buttons, or below them when the list has no room above. */
    float top = menu_min.y - 4 - h;
    if (top < app->msgs_top) top = menu_max.y + 4;
    ImVec2 pos(app->menu_left ? menu_max.x - w : menu_min.x, top);

    /* box-shadow: 0 6px 18px rgba(0, 0, 0, 0.25), in a window under the menu */
    ImGui::SetNextWindowPos(ImVec2(pos.x - 24, pos.y - 16));
    ImGui::SetNextWindowSize(ImVec2(w + 48, h + 48));
    ImGui::Begin("##quick-shadow", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    ui_shadow(ImGui::GetWindowDrawList(), ImVec2(pos.x + 4, pos.y + 2), ImVec2(pos.x + w - 4, pos.y + h), h / 2, 6, 18,
              0.25f);
    ImGui::End();

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p->panel);
    ImGui::PushStyleColor(ImGuiCol_Border, p->border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, h / 2);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
    ImGui::Begin("##quick-reactions", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    bool hovered_menu = ImGui::IsWindowHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    struct Font emoji = font_lh(fonts.regular, rem(1.2f), 1.0f), plus = font_lh(fonts.bold, rem(1), 1.0f);
    for (int i = 0; i < n; i++) {
        ImVec2 a(pos.x + 1 + pad + i * (cell + gap), pos.y + 1 + pad);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("##q", ImVec2(cell, cell));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImVec2 c(a.x + cell / 2, a.y + cell / 2);
        if (hovered) dl->AddCircleFilled(c, cell / 2, col(p->accent_soft, 1), 32);
        const bool more = i == n - 1;
        const struct Font f = more ? plus : emoji;
        const char* glyph = more ? "+" : QUICK_REACTIONS[i];
        float gw = ui_text_width(f, glyph, NULL);
        ui_text(dl, ImVec2(c.x - gw / 2, c.y - font_line(f) / 2), f, col(more ? p->muted : p->text, 1), glyph, NULL);
        if (clicked) {
            if (more) {
                app->menu_mode = 2;
            } else {
                chat_client_react(&app->client, app->menu_id, glyph, true);
                app->menu_id = 0;
            }
        }
    }
    ImGui::End();

    /* A press outside closes it; the ↩ 😊 buttons themselves toggle it. */
    bool on_buttons = ImGui::IsMouseHoveringRect(menu_min, menu_max, false);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered_menu && !on_buttons))
        app->menu_id = 0;
}

/* ------------------------------------------------------------------ */
/* The message box                                                     */
/* ------------------------------------------------------------------ */

static void submit_input(struct App* app) {
    /* Trim surrounding whitespace. */
    const char* b = app->input + strspn(app->input, " \t");
    size_t len = strlen(b);
    while (len > 0 && (b[len - 1] == ' ' || b[len - 1] == '\t')) len--;
    char text[TEXT_MAX_LEN + 1];
    snprintf(text, sizeof(text), "%.*s", (int)len, b);
    app->focus_input = true; /* Enter takes focus away from the field; give it back */

    if (!text[0]) return;
    const char* to = dm_target(app);
    if (!strcmp(text, "/quit") || !strcmp(text, "/exit")) {
        leave(app);
    } else if (!strcmp(text, "/users")) {
        chat_client_request_users(&app->client);
    } else if (to) {
        if (!chat_client_send_dm(&app->client, to, text)) return;
    } else if (!chat_client_send_text(&app->client, text, app->reply.id)) {
        return; /* keep the text so the user can fix it */
    } else {
        memset(&app->reply, 0, sizeof(app->reply)); /* sent: the reply is done */
    }
    app->input[0] = '\0';
    app->input_cursor = 0;
}

static float input_form_height(void) {
    return 1 + 10 + maxf(maxf(38.0f, ui_input_height()), rem(1) * 1.45f + 20) + 10;
}

/* Remembers the text cursor, so emoji are inserted where it was. */
static int track_cursor(ImGuiInputTextCallbackData* d) {
    *(int*)d->UserData = d->CursorPos;
    return 0;
}

static void draw_input_form(struct App* app, ImVec2 at, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;
    const float h = input_form_height();
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + h), col(p->panel, 1));
    dl->AddLine(ImVec2(at.x, at.y + 0.5f), ImVec2(at.x + width, at.y + 0.5f), col(p->border, 1));
    const bool online = app->client.state == CONN_CHATTING;
    const float mid = at.y + 1 + (h - 1) / 2;

    /* Emoji button, the pill input, and "Send" (gap 8px, padding 10px 14px). */
    float x = at.x + 14;
    ImGui::SetCursorScreenPos(ImVec2(x, mid - 19));
    if (ui_icon_button("emoji", "😊", p, !online, 0) || app->autorun.open_emoji) {
        app->emoji_open = !app->emoji_open;
        app->autorun.open_emoji = false;
    }
    x += 38 + 8;

    struct Font send_f = font(fonts.semibold, rem(1));
    float send_w = ui_text_width(send_f, "Send", NULL) + 36, send_h = font_line(send_f) + 20;
    float input_w = at.x + width - 14 - send_w - 8 - x;

    ImGui::SetCursorScreenPos(ImVec2(x, mid - ui_input_height() / 2));
    if (app->focus_input && online) {
        ImGui::SetKeyboardFocusHere();
        app->focus_input = false;
    }
    /* Escape cancels a reply (when no popup is there to close first). */
    if (app->reply.id && !app->emoji_open && !app->menu_id && !app->settings_ui.open &&
        ImGui::IsKeyPressed(ImGuiKey_Escape))
        memset(&app->reply, 0, sizeof(app->reply));
    const char* to = dm_target(app);
    char hint[NAME_MAX_LEN + 32];
    if (to) snprintf(hint, sizeof(hint), "Private message to %s…", to);
    else snprintf(hint, sizeof(hint), "Type a message…");
    ImGui::BeginDisabled(!online);
    bool enter = ui_input("##message", hint, app->input, sizeof(app->input), input_w, p, true,
                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways, track_cursor,
                          &app->input_cursor);
    if (ImGui::IsItemEdited()) {
        bool has_text = strspn(app->input, " \t") != strlen(app->input);
        if (!dm_target(app)) chat_client_notify_typing(&app->client, has_text); /* never announce typing a DM */
    }
    ImGui::EndDisabled();

    bool has_text = strspn(app->input, " \t") != strlen(app->input);
    ImGui::SetCursorScreenPos(ImVec2(at.x + width - 14 - send_w, mid - send_h / 2));
    struct ButtonOpts o = ui_button_opts();
    o.radius = send_h / 2;
    o.disabled = !online || !has_text;
    if (ui_button("Send", p, UI_BUTTON_PRIMARY, &o) || (enter && online)) submit_input(app);

    /* The message box's picker: left 10px, 6px above the form. */
    if (app->emoji_open) app->emoji_open = draw_emoji_picker(app, "input", at.x + 10, at.y - 6, -1e9f, 0, false, PICK_INPUT);
    if (app->menu_id) draw_reaction_menu(app);
}

/* ------------------------------------------------------------------ */
/* Users (UserList)                                                    */
/* ------------------------------------------------------------------ */

/* localeCompare-like order: letters with Turkish marks sort with their base. */
static void sort_key(const char* s, char* out, size_t cap) {
    static const char* const fold[][2] = {
        { "ç", "c~" }, { "Ç", "c~" }, { "ğ", "g~" }, { "Ğ", "g~" }, { "ı", "i~" }, { "İ", "i" },
        { "ö", "o~" }, { "Ö", "o~" }, { "ş", "s~" }, { "Ş", "s~" }, { "ü", "u~" }, { "Ü", "u~" },
    };
    size_t n = 0;
    while (*s && n + 3 < cap) {
        bool done = false;
        for (size_t i = 0; i < sizeof(fold) / sizeof(fold[0]) && !done; i++) {
            size_t len = strlen(fold[i][0]);
            if (!strncmp(s, fold[i][0], len)) {
                n += (size_t)snprintf(out + n, cap - n, "%s", fold[i][1]);
                s += len;
                done = true;
            }
        }
        if (done) continue;
        char c = *s++;
        out[n++] = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    out[n] = '\0';
}

static int compare_users(const void* a, const void* b) {
    char ka[2 * NAME_MAX_LEN + 4], kb[2 * NAME_MAX_LEN + 4];
    sort_key((const char*)a, ka, sizeof(ka));
    sort_key((const char*)b, kb, sizeof(kb));
    return strcmp(ka, kb);
}

static void draw_users(struct App* app, ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;
    dl->AddLine(ImVec2(a.x + 0.5f, a.y), ImVec2(a.x + 0.5f, b.y), col(p->border, 1)); /* border-left */

    static char users[USERS_MAX][NAME_MAX_LEN + 1];
    const int count = app->client.user_count;
    memcpy(users, app->client.users, (size_t)count * sizeof(users[0]));
    qsort(users, (size_t)count, sizeof(users[0]), compare_users);

    /* .user-list: padding 14px 10px; scrolls. */
    ImGui::SetCursorScreenPos(ImVec2(a.x + 1, a.y));
    ImGui::BeginChild("users", ImVec2(b.x - a.x - 1, b.y - a.y));
    dl = ImGui::GetWindowDrawList();
    ImVec2 w0 = ImGui::GetWindowPos();
    float scroll = ImGui::GetScrollY();
    const float x = w0.x + 10, width = b.x - a.x - 1 - 20;
    float y = w0.y + 14 - scroll;

    struct Font h3 = font(fonts.bold, rem(0.78f));
    char heading[32];
    snprintf(heading, sizeof(heading), "ONLINE · %d", count);
    ui_spaced(dl, ImVec2(x + 8, y), h3, col(p->muted, 1), heading, h3.px * 0.06f);
    y += font_line(h3) + 8;

    struct Font name_f = font(fonts.medium, rem(1));
    struct Font you_f = font(fonts.regular, rem(0.85f));
    struct Font lock_f = font(fonts.regular, rem(0.8f));
    bool any_dm = false;
    for (int i = 0; i < count; i++) {
        const char* u = users[i];
        bool self = !strcmp(u, app->client.name);
        bool dm = !self && chat_client_can_dm(&app->client, u);
        any_dm |= dm;
        const float row_h = 6 + 32 + 6;
        ImVec2 ra(x, y), rb(x + width, y + row_h);

        ImGui::SetCursorScreenPos(ra);
        ImGui::PushID(u);
        bool clicked = ImGui::InvisibleButton("##row", ImVec2(width, row_h)) && dm;
        bool hovered = ImGui::IsItemHovered() && dm;
        ImGui::PopID();
        if (hovered) ImGui::SetTooltip("Private message to %s", u);
        if (clicked) {
            if (!strcmp(app->dm_target, u)) app->dm_target[0] = '\0';
            else snprintf(app->dm_target, sizeof(app->dm_target), "%.*s", NAME_MAX_LEN, u);
            app->focus_input = true;
        }
        bool selected = dm_target(app) && !strcmp(app->dm_target, u);
        if (selected || hovered) dl->AddRectFilled(ra, rb, col(p->accent_soft, 1), 10);
        if (selected) { /* box-shadow: inset 3px 0 0 var(--dm) */
            dl->PushClipRect(ra, ImVec2(ra.x + 3, rb.y), true);
            dl->AddRectFilled(ra, rb, col(p->dm, 1), 10);
            dl->PopClipRect();
        }

        ImVec2 av(x + 8, y + 6);
        ui_avatar(dl, av, 32, u, 1);
        /* .online-dot: 10px with a 2px panel-colored ring, at right/bottom -1px */
        ImVec2 dc(av.x + 32 + 1 - 5, av.y + 32 + 1 - 5);
        dl->AddCircleFilled(dc, 5, col(p->panel, 1), 16);
        dl->AddCircleFilled(dc, 3, col(p->ok, 1), 16);

        float tx = av.x + 32 + 10, ty = y + (row_h - font_line(name_f)) / 2;
        ui_text(dl, ImVec2(tx, ty), name_f, col(p->text, 1), u, NULL);
        if (self) {
            float nw = ui_text_width(name_f, u, NULL) + ui_text_width(you_f, " ", NULL);
            struct Font you = you_f;
            you.lh = font_line(name_f) / you.px; /* same line box: baselines line up */
            ui_text(dl, ImVec2(tx + nw, ty), you, col(p->muted, 1), "(you)", NULL);
        } else if (dm) {
            float lw = ui_text_width(lock_f, "🔒", NULL);
            ui_text(dl, ImVec2(rb.x - 8 - lw, y + (row_h - font_line(lock_f)) / 2), lock_f, col(p->text, 0.8f), "🔒",
                    NULL);
        }
        y += row_h + 2;
    }

    if (any_dm) {
        struct Font hint = font(fonts.regular, rem(0.75f));
        y += 12 - 2;
        struct UiLine lines[8];
        int n = ui_wrap(hint, "Click a 🔒 name for an encrypted private message.", NULL, width - 16, lines, 8);
        for (int i = 0; i < n && i < 8; i++) {
            ui_text(dl, ImVec2(x + 8, y), hint, col(p->muted, 1), lines[i].text, lines[i].text + lines[i].len);
            y += font_line(hint);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(w0.x, y + 14));
    ImGui::Dummy(ImVec2(1, 0));
    ImGui::EndChild();
}

static void draw_chat(struct App* app) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const struct Palette* p = &app->palette;

    /* .chat-layout: max-width 1200px, centered, panel color, 1px side borders;
     * a 250px user list column unless the window is narrow. */
    const bool narrow = vp->WorkSize.x <= 720;
    float w = minf(1200.0f, vp->WorkSize.x);
    float x0 = roundf(vp->WorkPos.x + (vp->WorkSize.x - w) / 2), y0 = vp->WorkPos.y;
    float x1 = x0 + w, y1 = vp->WorkPos.y + vp->WorkSize.y;
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col(p->panel, 1));
    dl->AddLine(ImVec2(x0 + 0.5f, y0), ImVec2(x0 + 0.5f, y1), col(p->border, 1));
    dl->AddLine(ImVec2(x1 - 0.5f, y0), ImVec2(x1 - 0.5f, y1), col(p->border, 1));

    float left = x0 + 1, right = narrow ? x1 - 1 : x1 - 1 - 250;
    float cw = right - left;

    float header_h = draw_header(app, ImVec2(left, y0), cw);
    float form_h = input_form_height();
    float banner_h = dm_banner_height(app, cw);
    float reply_h = reply_bar_height(app);
    float form_y = y1 - form_h, reply_y = form_y - reply_h, banner_y = reply_y - banner_h;
    draw_chat_area(app, ImVec2(left, y0 + header_h), ImVec2(right, banner_y));
    if (banner_h > 0) draw_dm_banner(app, ImVec2(left, banner_y), cw);
    if (reply_h > 0) draw_reply_bar(app, ImVec2(left, reply_y), cw);
    draw_input_form(app, ImVec2(left, form_y), cw);
    if (!narrow) draw_users(app, ImVec2(right, y0), ImVec2(x1 - 1, y1));
}

/* ------------------------------------------------------------------ */
/* Server identity dialog (like .security-warning)                     */
/* ------------------------------------------------------------------ */

/* A dialog body laid out top to bottom at a fixed width. */
struct Dialog {
    ImDrawList* dl;
    ImVec2 at;
    float width;
    float y;
};

static void dialog_heading(struct Dialog* d, const char* t, ImVec4 color) {
    struct Font f = font(fonts.bold, rem(1.5f));
    ui_text(d->dl, ImVec2(d->at.x, d->at.y + d->y), f, col(color, 1), t, NULL);
    d->y += font_line(f) + 14;
}

static void dialog_para(struct Dialog* d, const char* t, ImVec4 color) {
    struct Font f = font(fonts.regular, rem(1));
    struct UiLine lines[64];
    int n = ui_wrap(f, t, NULL, d->width, lines, 64);
    for (int i = 0; i < n && i < 64; i++) {
        ui_text(d->dl, ImVec2(d->at.x, d->at.y + d->y), f, col(color, 1), lines[i].text, lines[i].text + lines[i].len);
        d->y += font_line(f);
    }
    d->y += 14;
}

/* A "dt / dd" pair: bold label and a monospace fingerprint. */
static void dialog_field(struct Dialog* d, const char* label, const char* value, const struct Palette* p) {
    struct Font dt = font(fonts.semibold, rem(1));
    struct Font code = font(fonts.mono, rem(0.8f));
    float lw = ui_text_width(dt, label, NULL) + 12;
    ui_text(d->dl, ImVec2(d->at.x, d->at.y + d->y), dt, col(p->text, 1), label, NULL);
    /* word-break: break-all */
    const char* rest = value;
    const char* end = value + strlen(value);
    float yy = d->y + (font_line(dt) - font_line(code)) / 2;
    while (rest < end) {
        const char* cut = end;
        while (cut - rest > 1 && ui_text_width(code, rest, cut) > d->width - lw) cut--;
        ui_text(d->dl, ImVec2(d->at.x + lw, d->at.y + yy), code, col(p->text, 1), rest, cut);
        rest = cut;
        yy += font_line(code);
    }
    d->y = maxf(d->y + font_line(dt), yy) + 6;
}

/* Opens a modal sized to its content (measured in the previous frame). */
static bool begin_dialog(const char* id, bool want_open, float width, float height, ImVec4 border,
                         const struct Palette* p) {
    if (want_open && !ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, p->panel);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2);
    bool open = ImGui::BeginPopupModal(id, NULL,
                                       ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return open;
}

static void draw_identity_warning(struct App* app) {
    static float height = 360;
    const struct Palette* p = &app->palette;
    struct ChatClient* client = &app->client;
    if (!begin_dialog("Server identity has changed", client->identity_changed, 560, height, p->danger, p)) return;
    struct Dialog d;
    d.dl = ImGui::GetWindowDrawList();
    d.at = ImVec2(ImGui::GetWindowPos().x + 28, ImGui::GetWindowPos().y + 28);
    d.width = 504;
    d.y = 0;
    dialog_heading(&d, "Server identity has changed", p->danger);
    dialog_para(&d,
                "The server presented a different key than the one remembered for this address. Someone may be "
                "intercepting the connection, or the server was reinstalled with a new key. The connection was "
                "refused.",
                p->text);
    dialog_field(&d, "Expected", client->pinned_fp, p);
    dialog_field(&d, "Received", client->server_fp, p);
    d.y += 8;
    char advice[KNOWN_PATH_MAX + 512];
    snprintf(advice, sizeof(advice),
             "If the server operator confirms the new fingerprint, remove the line for %s:%d from %s.", client->host,
             client->port, client->known_path);
    dialog_para(&d, advice, p->text);
    ImGui::SetCursorScreenPos(ImVec2(d.at.x, d.at.y + d.y));
    if (ui_button("Close", p, UI_BUTTON_PRIMARY, NULL)) {
        chat_client_reject_pending_key(client); /* clears the warning state */
        ImGui::CloseCurrentPopup();
    }
    height = d.y + rem(1) * 1.45f + 20 + 56;
    ImGui::EndPopup();
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */
/* ------------------------------------------------------------------ */

void app_draw(struct App* app) {
    /* One borderless window covering the whole viewport, in the page color. */
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##root", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    if (app->joined) draw_chat(app);
    else draw_login(app);
    draw_identity_warning(app);
    ImGui::End();

    const char* account = app->joined ? app->client.name : "";
    if (draw_settings_panel(&app->settings_ui, &app->settings, &app->palette, &app->wallpaper, account,
                            app->client.server_fp))
        app->look_dirty = true;
    if (app->settings_ui.sign_out) {
        app->settings_ui.sign_out = false;
        sign_out(app);
    }
    poll_image_picker(app);
}
