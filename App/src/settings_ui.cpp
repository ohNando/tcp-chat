#include "settings_ui.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

#define PANEL_W 380.0f
#define PAD_X 20.0f
#define PAD_TOP 16.0f
#define PAD_BOTTOM 32.0f

/* Layout state: a cursor in panel coordinates (CSS px from the panel's top
 * left, scrolling included). */
struct Ctx {
    const struct Palette* p;
    struct Settings* s;
    struct Wallpaper* wr;
    float y;
    float width;
    bool changed;
    bool popup_open;  /* a color picker is open: clicks outside close it, not the panel */
};

static float maxf(float a, float b) {
    return a > b ? a : b;
}

/* Screen position of a point in panel coordinates. */
static ImVec2 at(const struct Ctx* c, float x, float y) {
    (void)c;
    ImVec2 w = ImGui::GetWindowPos();
    return ImVec2(w.x + PAD_X + x, w.y + y - ImGui::GetScrollY());
}

static void cursor(const struct Ctx* c, float x, float y) {
    ImGui::SetCursorScreenPos(at(c, x, y));
}

static ImDrawList* draw_list(void) {
    return ImGui::GetWindowDrawList();
}

/* Wrapped lines of text in one color, advancing c->y. */
static void paragraph(struct Ctx* c, struct Font f, ImU32 color, const char* text) {
    struct UiLine lines[32];
    int n = ui_wrap(f, text, NULL, c->width, lines, 32);
    for (int i = 0; i < n && i < 32; i++) {
        ui_text(draw_list(), at(c, 0, c->y), f, color, lines[i].text, lines[i].text + lines[i].len);
        c->y += font_line(f);
    }
}

/* <section>: border-top, padding 14px 0, an uppercase h3. */
static void section(struct Ctx* c, const char* title) {
    ImVec2 a = at(c, 0, c->y);
    draw_list()->AddLine(ImVec2(a.x, a.y + 0.5f), ImVec2(a.x + c->width, a.y + 0.5f), col(c->p->border, 1));
    c->y += 1 + 14;
    struct Font h3 = font(fonts.bold, rem(0.78f));
    char upper[64];
    snprintf(upper, sizeof(upper), "%s", title);
    for (char* ch = upper; *ch; ch++) *ch = (char)toupper((unsigned char)*ch);
    ui_spaced(draw_list(), at(c, 0, c->y), h3, col(c->p->muted, 1), upper, h3.px * 0.06f);
    c->y += font_line(h3) + 10;
}

static void end_section(struct Ctx* c) {
    c->y += 14;
}

static void note(struct Ctx* c, const char* text) {
    c->y += 8;
    paragraph(c, font(fonts.regular, rem(0.78f)), col(c->p->muted, 1), text);
}

/* ---------------- Theme ---------------- */

static float card_height(void) {
    return 2 + 6 + 58 + 6 + font_line(font(fonts.medium, rem(0.8f))) + 6 + 2;
}

static bool theme_card(struct Ctx* c, float x, float y, float w, const char* id, const char* label, bool selected) {
    struct Palette t = theme_palette(id); /* "" previews whatever the system picks now */
    struct Font name = font(fonts.medium, rem(0.8f));
    float h = card_height();
    cursor(c, x, y);
    ImGui::PushID(id[0] ? id : "system");
    bool clicked = ImGui::InvisibleButton("##card", ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = draw_list();
    ImVec2 a = at(c, x, y), b(a.x + w, a.y + h);
    if (hovered) dl->AddRectFilled(a, b, col(c->p->accent_soft, 1), 12);
    if (selected) dl->AddRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), col(c->p->accent, 1), 11, 0, 2.0f);

    /* .theme-preview: 58 px, 1px border, radius 8, bubbles and an accent bar. */
    ImVec2 pa(a.x + 8, a.y + 8), pb(b.x - 8, pa.y + 58);
    dl->AddRectFilled(pa, pb, col(t.panel_alt, 1), 8);
    dl->AddRect(pa, pb, col(t.border, 1), 8);
    float iw = pb.x - pa.x - 2;
    ImVec2 in(pa.x + 1, pa.y + 1);
    dl->AddRectFilled(ImVec2(in.x + 8, in.y + 10), ImVec2(in.x + 8 + iw * 0.55f, in.y + 22), col(t.other_bubble, 1),
                      6);
    dl->AddRectFilled(ImVec2(in.x + iw - 8 - iw * 0.45f, in.y + 28), ImVec2(in.x + iw - 8, in.y + 40),
                      col(t.own_bubble, 1), 6);
    dl->AddRectFilled(ImVec2(in.x + 8, pb.y - 1 - 6 - 6), ImVec2(in.x + 22, pb.y - 1 - 6), col(t.accent, 1), 3);

    float tw = ui_text_width(name, label, NULL);
    ui_text(dl, ImVec2(a.x + (w - tw) / 2, pb.y + 6), name, col(c->p->text, 1), label, NULL);
    return clicked;
}

static void themes(struct Ctx* c) {
    section(c, "Theme");
    int n;
    const struct ThemeInfo* list = theme_list(&n);
    const float gap = 10, w = (c->width - 2 * gap) / 3, h = card_height();
    for (int i = -1; i < n; i++) {
        int k = i + 1;
        float x = (k % 3) * (w + gap), y = c->y + (k / 3) * (h + gap);
        const char* id = i < 0 ? "" : list[i].id;
        const char* label = i < 0 ? "Match system" : list[i].name;
        bool on = !strcmp(c->s->theme, id);
        if (theme_card(c, x, y, w, id, label, on) && !on) {
            SETTINGS_SET(c->s->theme, id);
            c->changed = true;
        }
    }
    c->y += ((n + 1 + 2) / 3) * (h + gap) - gap;
    end_section(c);
}

/* ---------------- Colors ---------------- */

static void color_row(struct Ctx* c, const char* label, int32_t* value, struct Color theme_color) {
    struct Font body = font(fonts.regular, rem(1));
    struct Font link = font(fonts.medium, rem(0.8f));
    const float link_w = ui_text_width(link, "Reset", NULL) + 12, link_h = font_line(link) + 8;
    const float row_h = maxf(maxf(font_line(body), 30.0f), link_h) + 12;
    float mid = c->y + row_h / 2;
    ImDrawList* dl = draw_list();
    ui_text(dl, at(c, 0, mid - font_line(body) / 2), body, col(c->p->text, 1), label, NULL);

    /* input[type=color]: 44 x 30, 1px border, radius 8, the color inside. */
    float sx = c->width - link_w - 10 - 44;
    cursor(c, sx, mid - 15);
    ImGui::PushID(label);
    if (ImGui::InvisibleButton("##swatch", ImVec2(44, 30))) ImGui::OpenPopup("picker");
    ImVec2 a = at(c, sx, mid - 15), b(a.x + 44, a.y + 30);
    struct Color shown = *value >= 0 ? rgb_color(*value) : theme_color;
    dl->AddRectFilled(ImVec2(a.x + 2, a.y + 2), ImVec2(b.x - 2, b.y - 2), col(shown, 1), 6);
    dl->AddRect(a, b, col(c->p->border, 1), 8);

    ImGui::SetNextWindowPos(ImVec2(a.x, b.y + 4), ImGuiCond_Appearing, ImVec2(0.6f, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
    if (ImGui::BeginPopup("picker", ImGuiWindowFlags_NoMove)) {
        c->popup_open = true;
        float rgb[3] = { shown.r, shown.g, shown.b };
        ImGui::SetNextItemWidth(220);
        if (ImGui::ColorPicker3("##pick", rgb,
                                ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoInputs |
                                    ImGuiColorEditFlags_PickerHueBar)) {
            struct Color picked = { rgb[0], rgb[1], rgb[2], 1 };
            *value = color_rgb(picked);
            c->changed = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    /* button.link "Reset", disabled while the theme's color is used. */
    cursor(c, c->width - link_w, mid - link_h / 2);
    struct ButtonOpts o = ui_button_opts();
    o.px = link.px;
    o.pad = ImVec2(6, 4);
    o.disabled = *value < 0;
    if (ui_button("Reset", c->p, UI_BUTTON_LINK, &o)) {
        *value = -1;
        c->changed = true;
    }
    ImGui::PopID();
    c->y += row_h;
}

static void colors(struct Ctx* c) {
    section(c, "Colors");
    struct Settings base = *c->s;
    base.accent = base.own_bubble = base.other_bubble = -1;
    struct Palette tp = resolve_theme(&base);
    color_row(c, "Accent", &c->s->accent, tp.accent);
    color_row(c, "My messages", &c->s->own_bubble, tp.own_bubble);
    color_row(c, "Their messages", &c->s->other_bubble, tp.other_bubble);
    note(c, "Text colors adjust automatically so messages stay readable.");
    end_section(c);
}

/* ---------------- Background ---------------- */

static float swatch_height(void) {
    return 2 + 4 + 48 + 4 + font_line(font(fonts.medium, rem(0.72f))) + 4 + 2;
}

static bool swatch(struct Ctx* c, float x, float y, float w, const char* id, const char* label) {
    struct Font f = font(fonts.medium, rem(0.72f));
    float h = swatch_height();
    cursor(c, x, y);
    ImGui::PushID(id);
    bool clicked = ImGui::InvisibleButton("##wp", ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = draw_list();
    ImVec2 a = at(c, x, y), b(a.x + w, a.y + h);
    bool selected = !strcmp(c->s->wallpaper, id);
    if (hovered) dl->AddRectFilled(a, b, col(c->p->accent_soft, 1), 10);
    if (selected) dl->AddRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), col(c->p->accent, 1), 9, 0, 2.0f);

    ImVec2 sa(a.x + 6, a.y + 6), sb(b.x - 6, sa.y + 48);
    struct Settings preview = *c->s;
    SETTINGS_SET(preview.wallpaper, id);
    if (!ui_wallpaper(dl, c->wr, sa, sb, &preview, c->p, false, 6))
        dl->AddRectFilled(sa, sb, col(c->p->panel_alt, 1), 6);
    dl->AddRect(sa, sb, col(c->p->border, 1), 6);
    float tw = ui_text_width(f, label, NULL);
    ui_text(dl, ImVec2(a.x + (w - tw) / 2, sb.y + 4), f, col(c->p->text, 1), label, NULL);
    return clicked;
}

static void slider(struct Ctx* c, const char* label, float* value, float min, float max, float step, const char* fmt,
                   float shown) {
    struct Font body = font(fonts.regular, rem(1));
    struct Font out = font(fonts.regular, rem(0.8f));
    const float row_h = maxf(font_line(body), 20.0f) + 12, mid = c->y + row_h / 2;
    ImDrawList* dl = draw_list();
    ui_text(dl, at(c, 0, mid - font_line(body) / 2), body, col(c->p->text, 1), label, NULL);

    /* grid: 60px | 1fr | 48px, gap 10 */
    float x0 = 70, x1 = c->width - 58, tw = x1 - x0;
    cursor(c, x0, mid - 10);
    ImGui::PushID(label);
    ImGui::InvisibleButton("##range", ImVec2(tw, 20));
    if (ImGui::IsItemActive()) {
        float t = (ImGui::GetIO().MousePos.x - at(c, x0, 0).x - 9) / (tw - 18);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float v = roundf((min + t * (max - min)) / step) * step;
        if (v != *value) {
            *value = v;
            c->changed = true;
        }
    }
    ImGui::PopID();
    /* Firefox's range with accent-color: a 4px track (accent up to the
     * thumb, #e9e9ed after it) and an 18px gray thumb with a white ring. */
    float t = (*value - min) / (max - min);
    ImVec2 a = at(c, x0, mid);
    float knob = a.x + 9 + t * (tw - 18);
    dl->AddRectFilled(ImVec2(a.x, a.y - 2), ImVec2(a.x + tw, a.y + 2), IM_COL32(0xe9, 0xe9, 0xed, 255), 2);
    if (!c->p->dark)
        dl->AddRect(ImVec2(a.x, a.y - 2.5f), ImVec2(a.x + tw, a.y + 2.5f), IM_COL32(0x8f, 0x8f, 0x9d, 160), 2.5f);
    dl->AddRectFilled(ImVec2(a.x, a.y - 2), ImVec2(knob, a.y + 2), col(c->p->accent, 1), 2);
    dl->AddCircleFilled(ImVec2(knob, a.y + 0.5f), 10, IM_COL32(0, 0, 0, 40), 32); /* soft shadow */
    dl->AddCircleFilled(ImVec2(knob, a.y), 9.5f, IM_COL32_WHITE, 32);
    dl->AddCircleFilled(ImVec2(knob, a.y), 7.5f, IM_COL32(0x67, 0x67, 0x74, 255), 32);

    char buf[16];
    snprintf(buf, sizeof(buf), fmt, shown);
    float ow = ui_text_width(out, buf, NULL);
    ui_text(dl, at(c, c->width - ow, mid - font_line(out) / 2), out, col(c->p->muted, 1), buf, NULL);
    c->y += row_h;
}

static void background(struct Ctx* c, struct SettingsUi* ui) {
    section(c, "Chat background");
    /* "none", the built-in ones, and the user's picture when there is one */
    const char* ids[16];
    const char* names[16];
    int count = 0;
    ids[count] = "none", names[count++] = "None";
    int n;
    const struct WallpaperInfo* list = wallpaper_list(&n);
    for (int i = 0; i < n && count < 15; i++) ids[count] = list[i].id, names[count++] = list[i].name;
    wallpaper_sync_custom(c->wr, c->s);
    if (wallpaper_has_custom(c->wr)) ids[count] = "custom", names[count++] = "My image";

    const float gap = 8, w = (c->width - 3 * gap) / 4, h = swatch_height();
    for (int i = 0; i < count; i++) {
        float x = (i % 4) * (w + gap), y = c->y + (i / 4) * (h + gap);
        if (swatch(c, x, y, w, ids[i], names[i]) && strcmp(c->s->wallpaper, ids[i])) {
            SETTINGS_SET(c->s->wallpaper, ids[i]);
            c->changed = true;
        }
    }
    c->y += ((count + 3) / 4) * (h + gap) - gap;

    /* .wallpaper-actions: margin 12px 0 4px */
    c->y += 12;
    struct ButtonOpts up = ui_button_opts();
    up.px = rem(0.85f);
    up.pad = ImVec2(14, 8);
    up.disabled = ui->picking;
    struct Font up_f = font(fonts.semibold, up.px);
    const char* up_label = ui->picking ? "Choosing…" : "Upload image…";
    float up_h = font_line(up_f) + 16, up_w = ui_text_width(up_f, up_label, NULL) + 28;
    cursor(c, 0, c->y);
    if (ui_button(up_label, c->p, UI_BUTTON_PRIMARY, &up)) ui->pick_image = true;
    if (wallpaper_has_custom(c->wr)) {
        struct Font link = font(fonts.medium, rem(0.8f));
        struct ButtonOpts o = ui_button_opts();
        o.px = link.px;
        o.pad = ImVec2(6, 4);
        cursor(c, up_w + 10, c->y + (up_h - (font_line(link) + 8)) / 2);
        if (ui_button("Remove my image", c->p, UI_BUTTON_LINK, &o)) {
            c->s->wallpaper_path[0] = '\0';
            if (!strcmp(c->s->wallpaper, "custom")) SETTINGS_SET(c->s->wallpaper, "none");
            c->changed = true;
        }
    }
    c->y += up_h + 4;

    /* Without zenity or kdialog there is no file dialog: type the path. */
    if (ui->no_dialog) {
        c->y += 6;
        cursor(c, 0, c->y);
        bool enter = ui_input("##path", "Image file path", ui->path, sizeof(ui->path), c->width - 80, c->p, false,
                              ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
        cursor(c, c->width - 70, c->y + (ui_input_height() - (rem(1) * 1.45f + 20)) / 2);
        struct ButtonOpts o = ui_button_opts();
        o.width = 70;
        if ((ui_button("Use", c->p, UI_BUTTON_PRIMARY, &o) || enter) && ui->path[0]) {
            SETTINGS_SET(c->s->wallpaper_path, ui->path);
            SETTINGS_SET(c->s->wallpaper, "custom");
            ui->path[0] = '\0';
            c->changed = true;
        }
        c->y += ui_input_height() + 4;
    }

    const char* err = wallpaper_sync_custom(c->wr, c->s);
    if (err[0]) paragraph(c, font(fonts.regular, rem(0.9f)), col(c->p->danger, 1), err);

    if (strcmp(c->s->wallpaper, "none")) {
        slider(c, "Dim", &c->s->dim, 0, 0.8f, 0.05f, "%.0f%%", roundf(c->s->dim * 100));
        slider(c, "Blur", &c->s->blur, 0, 20, 1, "%.0fpx", c->s->blur);
    }
    end_section(c);
}

/* ---------------- Text & layout, notifications ---------------- */

/* A row with a wrapped label on the left: places the ImGui cursor for a
 * control_w x control_h control on the right, and returns the row height
 * (the caller draws the control, then adds the height to c->y). */
static float setting_row(struct Ctx* c, const char* label, float control_w, float control_h) {
    struct Font body = font(fonts.regular, rem(1));
    struct UiLine lines[8];
    int n = ui_wrap(body, label, NULL, c->width - control_w - 10, lines, 8);
    float text_h = n * font_line(body);
    float row_h = maxf(text_h, control_h) + 12, mid = c->y + row_h / 2;
    float ty = mid - text_h / 2;
    for (int i = 0; i < n && i < 8; i++) {
        ui_text(draw_list(), at(c, 0, ty), body, col(c->p->text, 1), lines[i].text, lines[i].text + lines[i].len);
        ty += font_line(body);
    }
    cursor(c, c->width - control_w, mid - control_h / 2);
    return row_h;
}

static void text_layout(struct Ctx* c) {
    section(c, "Text & layout");
    static const char* const sizes[][2] = { { "small", "S" }, { "medium", "M" }, { "large", "L" } };
    struct Font seg = font(fonts.semibold, rem(0.85f));
    float seg_h = font_line(seg) + 10 + 8;
    float seg_w = 8;
    for (int i = 0; i < 3; i++) seg_w += maxf(38.0f, ui_text_width(seg, sizes[i][1], NULL) + 20);
    float row_h = setting_row(c, "Text size", seg_w, seg_h);
    if (ui_segmented("size", c->s->font_size, sizeof(c->s->font_size), sizes, 3, c->p)) c->changed = true;
    c->y += row_h;
    row_h = setting_row(c, "Compact messages", 40, 22);
    if (ui_toggle("compact", &c->s->compact, c->p)) c->changed = true;
    c->y += row_h;
    end_section(c);

    section(c, "Notifications");
    row_h = setting_row(c, "Notify me about private messages and mentions", 40, 22);
    if (ui_toggle("notify", &c->s->notifications, c->p)) c->changed = true;
    c->y += row_h;
    note(c, "The window title always shows how many messages you missed.");
    end_section(c);
}

/* Connection: the server's fingerprint, for people who want to compare it
 * with the one the server printed (web: SettingsPanel.jsx Connection). */
static void connection(struct Ctx* c, struct SettingsUi* ui, const char* account, const char* fp) {
    if (!fp[0] && !account[0]) return;
    section(c, "Connection");
    struct Font label = font(fonts.regular, rem(1));
    if (account[0]) { /* "Signed in as X" and a "Sign out" link on the right */
        struct Font link = font(fonts.medium, rem(0.8f));
        struct ButtonOpts o = ui_button_opts();
        o.px = link.px;
        o.pad = ImVec2(6, 4);
        float link_w = ui_text_width(link, "Sign out", NULL) + 12, link_h = font_line(link) + 8;
        float row_h = maxf(font_line(label), link_h);
        char text[NAME_MAX_LEN + 16];
        snprintf(text, sizeof(text), "Signed in as %s", account);
        ui_text(draw_list(), at(c, 0, c->y + (row_h - font_line(label)) / 2), label, col(c->p->text, 1), text, NULL);
        cursor(c, c->width - link_w, c->y + (row_h - link_h) / 2);
        if (ui_button("Sign out", c->p, UI_BUTTON_LINK, &o)) ui->sign_out = true;
        c->y += row_h + 4;
        note(c, "Signing out forgets your sign-in on this device. Your account and messages stay.");
        if (!fp[0]) {
            end_section(c);
            return;
        }
        c->y += 12;
    }
    ui_text(draw_list(), at(c, 0, c->y), label, col(c->p->text, 1), "Server fingerprint", NULL);
    c->y += font_line(label) + 4;
    /* code.fingerprint: monospace .8rem, word-break: break-all */
    struct Font code = font(fonts.mono, rem(0.8f));
    const char* rest = fp;
    const char* end = fp + strlen(fp);
    while (rest < end) {
        const char* cut = end;
        while (cut - rest > 1 && ui_text_width(code, rest, cut) > c->width) cut--;
        ui_text(draw_list(), at(c, 0, c->y), code, col(c->p->muted, 1), rest, cut);
        rest = cut;
        c->y += font_line(code);
    }
    note(c, "Remembered the first time you connected. If it ever changes, TCP Chat warns you and does not "
            "connect.");
    end_section(c);
}

bool draw_settings_panel(struct SettingsUi* ui, struct Settings* s, const struct Palette* p, struct Wallpaper* wr,
                         const char* account, const char* server_fp) {
    if (!ui->open) return false;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float pw = PANEL_W < vp->WorkSize.x ? PANEL_W : vp->WorkSize.x;

    /* .settings-backdrop: rgba(0, 0, 0, 0.35); a click on it closes the panel. */
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0.35f));
    ImGui::Begin("##settings-backdrop", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    bool backdrop_click = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    /* box-shadow: -8px 0 24px rgba(0, 0, 0, 0.25) */
    float x = vp->WorkPos.x + vp->WorkSize.x - pw;
    ImGui::GetWindowDrawList()->AddRectFilledMultiColor(
        ImVec2(x - 32, vp->WorkPos.y), ImVec2(x, vp->WorkPos.y + vp->WorkSize.y), IM_COL32(0, 0, 0, 0),
        IM_COL32(0, 0, 0, 40), IM_COL32(0, 0, 0, 40), IM_COL32(0, 0, 0, 0));
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(x, vp->WorkPos.y));
    ImGui::SetNextWindowSize(ImVec2(pw, vp->WorkSize.y));
    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p->panel);
    ImGui::Begin("##settings", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleColor();

    struct Ctx c;
    c.p = p;
    c.s = s;
    c.wr = wr;
    c.y = PAD_TOP;
    c.width = PANEL_W - 2 * PAD_X;
    c.changed = false;
    c.popup_open = false;
    ImDrawList* dl = draw_list();
    ImVec2 wp = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(wp.x + 0.5f, wp.y), ImVec2(wp.x + 0.5f, wp.y + vp->WorkSize.y), col(p->border, 1)); /* border-left */

    /* header: h2 "Appearance" and a close button, margin-bottom 8px */
    struct Font h2 = font(fonts.bold, rem(1.15f));
    ui_text(dl, at(&c, 0, c.y + (38 - font_line(h2)) / 2), h2, col(p->text, 1), "Appearance", NULL);
    cursor(&c, c.width - 38, c.y);
    bool close = ui_icon_button("close", "×", p, false, rem(1.15f));
    c.y += 38 + 8;

    themes(&c);
    colors(&c);
    background(&c, ui);
    text_layout(&c);
    connection(&c, ui, account, server_fp);
    c.y += PAD_BOTTOM;

    /* Let the window know how tall the content is, for scrolling. */
    ImGui::SetCursorPos(ImVec2(0, c.y));
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::End();

    if (close || (backdrop_click && !c.popup_open) || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !c.popup_open))
        ui->open = false;
    return c.changed;
}
