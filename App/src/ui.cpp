#include "ui.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "emoji_font.h"
#include "imgui_internal.h" /* IM_PI, FindRenderedTextEnd */

struct UiFonts fonts;
float ui_root_px = 15.0f;

static float maxf(float a, float b) {
    return a > b ? a : b;
}

static float minf(float a, float b) {
    return a < b ? a : b;
}

/* Bytes in the UTF-8 character that starts with c. */
static int utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
}

/* ------------------------------------------------------------------ */
/* Fonts                                                               */
/* ------------------------------------------------------------------ */

static bool exists(const char* path) {
    return access(path, R_OK) == 0;
}

/* Fonts next to the binary (installed copy) or in the build directory;
 * "" when not found. */
static void font_file(const char* name, char* out, size_t cap) {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char* slash = strrchr(exe, '/');
        if (slash) *slash = '\0';
        int len = snprintf(out, cap, "%s/fonts/%s", exe, name);
        if (len > 0 && (size_t)len < cap && exists(out)) return; /* a cut path is not tried */
    }
#ifdef FONT_DIR
    int len = snprintf(out, cap, "%s/%s", FONT_DIR, name);
    if (len > 0 && (size_t)len < cap && exists(out)) return;
#endif
    out[0] = '\0';
}

static ImFont* add_font(const char* file, const char* const* fallbacks, float size) {
    ImGuiIO& io = ImGui::GetIO();
    char path[4096];
    font_file(file, path, sizeof(path));
    for (const char* const* f = fallbacks; !path[0] && *f; f++)
        if (exists(*f)) snprintf(path, sizeof(path), "%s", *f);
    ImFont* face = path[0] ? io.Fonts->AddFontFromFileTTF(path, size) : NULL;
    if (!face) {
        fprintf(stderr, "warning: font %s not found, using ImGui's default\n", file);
        face = io.Fonts->AddFontDefault();
    }

    /* Emoji: Noto Color Emoji (bitmap build) like the browser; otherwise a
     * monochrome emoji font if one is installed. */
    static char color[4096] = "";
    static bool looked = false;
    if (!looked) {
        font_file("NotoColorEmoji.ttf", color, sizeof(color));
        looked = true;
    }
    if (color[0] && merge_color_emoji(color, size, UI_EM)) return face;
    static const char* const mono[] = {
        "/usr/share/fonts/google-noto-emoji-fonts/NotoEmoji-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoEmoji-Regular.ttf",
        "/usr/share/fonts/gdouros-symbola/Symbola.ttf",
    };
    ImFontConfig merge;
    merge.MergeMode = true;
    for (size_t i = 0; i < sizeof(mono) / sizeof(mono[0]); i++)
        if (exists(mono[i]) && io.Fonts->AddFontFromFileTTF(mono[i], size, &merge)) break;
    return face;
}

void ui_load_fonts(void) {
    const float size = 15.0f * UI_EM;
    static const char* const sans[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL,
    };
    static const char* const sans_bold[] = {
        "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        NULL,
    };
    static const char* const sans_italic[] = {
        "/usr/share/fonts/noto/NotoSans-Italic.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Italic.ttf",
        "/usr/share/fonts/google-noto-vf/NotoSans-Italic[wght].ttf",
        NULL,
    };
    static const char* const mono[] = {
        "/usr/share/fonts/google-noto-vf/NotoSansMono[wght].ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        NULL,
    };
    fonts.regular = add_font("NotoSans-Regular.ttf", sans, size); /* first = ImGui's default */
    fonts.medium = add_font("NotoSans-Medium.ttf", sans, size);
    fonts.semibold = add_font("NotoSans-SemiBold.ttf", sans_bold, size);
    fonts.bold = add_font("NotoSans-Bold.ttf", sans_bold, size);
    fonts.italic = add_font("NotoSans-Italic.ttf", sans_italic, size);
    fonts.mono = add_font("NotoSansMono-Regular.ttf", mono, size);
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

ImU32 col(ImVec4 c, float alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

float ui_text_width(struct Font f, const char* s, const char* end) {
    if (!end) end = s + strlen(s);
    return f.face->CalcTextSizeA(f.px * UI_EM, FLT_MAX, 0, s, end).x;
}

void ui_text(ImDrawList* dl, ImVec2 p, struct Font f, ImU32 color, const char* s, const char* end) {
    if (!end) end = s + strlen(s);
    /* The glyph box (ascent + descent) is centered in the CSS line box. */
    float size = f.px * UI_EM;
    dl->AddText(f.face, size, ImVec2(roundf(p.x), roundf(p.y + (font_line(f) - size) / 2)), color, s, end);
}

float ui_spaced(ImDrawList* dl, ImVec2 p, struct Font f, ImU32 color, const char* s, float spacing) {
    float x = p.x;
    const char* end = s + strlen(s);
    for (const char* c = s; c < end;) {
        const char* next = c + utf8_len((unsigned char)*c);
        if (next > end) next = end;
        if (dl) ui_text(dl, ImVec2(x, p.y), f, color, c, next);
        x += ui_text_width(f, c, next) + spacing;
        c = next;
    }
    return x - p.x - (end == s ? 0 : spacing);
}

static void add_line(struct UiLine* out, int max, int* n, const char* text, const char* end, float width) {
    if (*n < max) {
        out[*n].text = text;
        out[*n].len = (int)(end - text);
        out[*n].width = width;
    }
    (*n)++;
}

int ui_wrap(struct Font f, const char* s, const char* end, float width, struct UiLine* out, int max) {
    if (!end) end = s + strlen(s);
    const float size = f.px * UI_EM;
    int n = 0;
    const char* start = s;
    for (;;) {
        const char* nl = (const char*)memchr(start, '\n', (size_t)(end - start));
        const char* b = start;
        const char* e = nl ? nl : end;
        if (b == e) add_line(out, max, &n, b, b, 0);
        while (b < e) {
            const char* cut = width > 0 ? f.face->CalcWordWrapPosition(size, b, e, width) : e;
            if (cut == b) cut = b + 1; /* always make progress */
            const char* line_end = cut;
            while (line_end > b && line_end[-1] == ' ') line_end--; /* trailing spaces hang */
            add_line(out, max, &n, b, line_end, ui_text_width(f, b, line_end));
            b = cut;
            while (b < e && *b == ' ') b++; /* the next line starts at the next word */
        }
        if (!nl) break;
        start = nl + 1;
    }
    return n;
}

ImVec2 ui_flow(ImDrawList* dl, ImVec2 p, const struct UiRun* runs, int count, float width, float line_h) {
    float x = 0, y = 0, max_x = 0;
    for (int r = 0; r < count; r++) {
        const struct UiRun* run = &runs[r];
        const char* text_end = run->text + strlen(run->text);
        /* Words keep their trailing space, so a line can break after it. */
        for (const char* word = run->text; word < text_end;) {
            const char* sp = strchr(word, ' ');
            const char* end = sp ? sp + 1 : text_end;
            const char* visible_end = end;
            while (visible_end > word && visible_end[-1] == ' ') visible_end--;
            float w = ui_text_width(run->font, word, end), vw = ui_text_width(run->font, word, visible_end);
            if (x > 0 && x + vw > width) {
                x = 0;
                y += line_h;
            }
            if (dl) {
                /* Baselines line up across fonts: center each run's own line
                 * box on the shared one. */
                struct Font f = run->font;
                f.lh = line_h / f.px;
                ui_text(dl, ImVec2(p.x + x, p.y + y), f, run->color, word, visible_end);
            }
            max_x = maxf(max_x, x + vw);
            x += w;
            word = end;
        }
    }
    return ImVec2(max_x, y + line_h);
}

/* ------------------------------------------------------------------ */
/* Shapes                                                              */
/* ------------------------------------------------------------------ */

/* One corner of a rounded rectangle path: an arc, or the sharp point. */
static void corner(ImDrawList* dl, ImVec2 c, float r, float a0, float a1, ImVec2 sharp) {
    if (r <= 0.5f) dl->PathLineTo(sharp);
    else dl->PathArcTo(c, r, a0, a1);
}

void ui_rounded_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 color, float tl, float tr, float br, float bl) {
    corner(dl, ImVec2(a.x + tl, a.y + tl), tl, IM_PI, IM_PI * 1.5f, a);
    corner(dl, ImVec2(b.x - tr, a.y + tr), tr, IM_PI * 1.5f, IM_PI * 2.0f, ImVec2(b.x, a.y));
    corner(dl, ImVec2(b.x - br, b.y - br), br, 0, IM_PI * 0.5f, b);
    corner(dl, ImVec2(a.x + bl, b.y - bl), bl, IM_PI * 0.5f, IM_PI, ImVec2(a.x, b.y));
    dl->PathFillConvex(color);
}

void ui_shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float dy, float blur, float alpha) {
    /* A few expanding layers approximate the Gaussian edge. */
    int steps = (int)ceilf(blur);
    if (steps < 1) steps = 1;
    for (int i = steps; i >= 1; i--) {
        float grow = blur * i / steps * 0.5f;
        float a_i = alpha / steps;
        dl->AddRectFilled(ImVec2(a.x - grow, a.y + dy - grow), ImVec2(b.x + grow, b.y + dy + grow),
                          IM_COL32(0, 0, 0, (int)(255 * a_i)), radius + grow);
    }
}

uint32_t ui_name_hue(const char* name) {
    uint32_t h = 2166136261u; /* FNV-1a, same as nameHue() in the web client */
    for (const unsigned char* c = (const unsigned char*)name; *c; c++) h = (h ^ *c) * 16777619u;
    return h % 360;
}

/* One channel of CSS hsl(). */
static float hsl_channel(float n, float h, float s, float l) {
    float k = fmodf(n + h / 30.0f, 12.0f);
    float a = s * minf(l, 1 - l);
    return l - a * maxf(-1.0f, minf(minf(k - 3, 9 - k), 1.0f));
}

ImU32 ui_hsl(float h, float s, float l, float alpha) {
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(hsl_channel(0, h, s, l), hsl_channel(8, h, s, l), hsl_channel(4, h, s, l), alpha));
}

ImU32 ui_name_color(const char* name, float alpha) {
    return ui_hsl((float)ui_name_hue(name), 0.60f, 0.55f, alpha);
}

/* First character, upper-cased with Turkish rules (like toLocaleUpperCase('tr')). */
static void initial(const char* name, char out[8]) {
    while (*name == ' ') name++;
    if (!*name) {
        snprintf(out, 8, "?");
        return;
    }
    int len = utf8_len((unsigned char)*name);
    snprintf(out, 8, "%.*s", len, name);
    static const char* const map[][2] = {
        { "ç", "Ç" }, { "ğ", "Ğ" }, { "ı", "I" }, { "i", "İ" }, { "ö", "Ö" }, { "ş", "Ş" }, { "ü", "Ü" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcmp(out, map[i][0])) {
            snprintf(out, 8, "%s", map[i][1]);
            return;
        }
    if (len == 1 && out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
}

void ui_avatar(ImDrawList* dl, ImVec2 p, float size, const char* name, float alpha) {
    ImVec2 c(p.x + size / 2, p.y + size / 2);
    dl->AddCircleFilled(c, size / 2, ui_hsl((float)ui_name_hue(name), 0.55f, 0.45f, alpha), 48);
    /* font-size 0.45 * size, weight 700, line-height 1, centered. */
    struct Font f = font_lh(fonts.bold, size * 0.45f, 1.0f);
    char ch[8];
    initial(name, ch);
    float w = ui_text_width(f, ch, NULL);
    ui_text(dl, ImVec2(c.x - w / 2, c.y - font_line(f) / 2), f, IM_COL32(255, 255, 255, (int)(255 * alpha)), ch,
            NULL);
}

float ui_status(ImDrawList* dl, ImVec2 p, const struct Palette* pal, ImVec4 dot, const char* s) {
    struct Font f = font(fonts.regular, rem(0.85f));
    /* inline-block 8 x 8 with vertical-align: middle sits on the x-height. */
    float cy = p.y + font_line(f) / 2 + 0.5f;
    if (dl) {
        dl->AddCircleFilled(ImVec2(p.x + 4, cy), 4, col(dot, 1), 16);
        ui_text(dl, ImVec2(p.x + 14, p.y), f, col(pal->muted, 1), s, NULL);
    }
    return 14 + ui_text_width(f, s, NULL);
}

/* ------------------------------------------------------------------ */
/* Widgets                                                             */
/* ------------------------------------------------------------------ */

struct ButtonOpts ui_button_opts(void) {
    struct ButtonOpts o;
    o.width = 0;
    o.px = 0;
    o.pad = ImVec2(18, 10);
    o.radius = 10;
    o.disabled = false;
    return o;
}

bool ui_button(const char* label, const struct Palette* p, enum ButtonKind kind, const struct ButtonOpts* opts) {
    const struct ButtonOpts o = opts ? *opts : ui_button_opts();
    const char* end = ImGui::FindRenderedTextEnd(label); /* without a "##id" part */
    float px = o.px > 0 ? o.px : rem(1);
    struct Font f = font(kind == UI_BUTTON_PRIMARY ? fonts.semibold : fonts.medium, px);
    float w = o.width > 0 ? o.width : ui_text_width(f, label, end) + 2 * o.pad.x;
    float h = font_line(f) + 2 * o.pad.y;

    ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    bool pressed = ImGui::InvisibleButton("##b", ImVec2(w, h)) && !o.disabled;
    bool hovered = ImGui::IsItemHovered() && !o.disabled;
    bool held = ImGui::IsItemActive() && !o.disabled;
    ImGui::PopID();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + w, a.y + h);
    float dy = held ? 1.0f : 0.0f; /* :active moves the button down 1px */
    ImU32 fg;
    if (kind == UI_BUTTON_PRIMARY) {
        ImVec4 bg = o.disabled ? p->muted : hovered ? p->accent_hover : p->accent;
        dl->AddRectFilled(ImVec2(a.x, a.y + dy), ImVec2(b.x, b.y + dy), col(bg, o.disabled ? 0.5f : 1), o.radius);
        fg = col(p->accent_text, o.disabled ? 0.5f : 1);
    } else {
        if (hovered) dl->AddRectFilled(ImVec2(a.x, a.y + dy), ImVec2(b.x, b.y + dy), col(p->accent_soft, 1), o.radius);
        fg = col(o.disabled ? p->muted : p->accent, 1);
    }
    float tw = ui_text_width(f, label, end);
    ui_text(dl, ImVec2(a.x + (w - tw) / 2, a.y + o.pad.y + dy), f, fg, label, end);
    return pressed;
}

bool ui_icon_button(const char* id, const char* glyph, const struct Palette* p, bool disabled, float glyph_px) {
    const float size = 38;
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    bool pressed = ImGui::InvisibleButton("##i", ImVec2(size, size)) && !disabled;
    bool hovered = ImGui::IsItemHovered() && !disabled;
    bool held = ImGui::IsItemActive() && !disabled;
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float dy = held ? 1.0f : 0.0f;
    ImVec2 c(a.x + size / 2, a.y + size / 2 + dy);
    if (hovered) dl->AddCircleFilled(c, size / 2, col(p->accent_soft, 1), 32);
    struct Font f = font(fonts.regular, glyph_px > 0 ? glyph_px : rem(1.15f));
    float w = ui_text_width(f, glyph, NULL);
    /* Emoji glyphs are colored and ignore the tint; text glyphs use it. */
    ImVec4 fg = hovered ? p->text : p->muted;
    ui_text(dl, ImVec2(c.x - w / 2, c.y - font_line(f) / 2), f, col(fg, disabled ? 0.5f : 1), glyph, NULL);
    return pressed;
}

bool ui_toggle(const char* id, bool* value, const struct Palette* p) {
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    bool pressed = ImGui::InvisibleButton("##t", ImVec2(40, 22));
    ImGui::PopID();
    if (pressed) *value = !*value;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, ImVec2(a.x + 40, a.y + 22), col(*value ? p->accent : p->border, 1), 11);
    float knob_x = a.x + 3 + 8 + (*value ? 18 : 0);
    dl->AddCircleFilled(ImVec2(knob_x, a.y + 11), 8, IM_COL32_WHITE, 24);
    return pressed;
}

bool ui_segmented(const char* id, char* value, size_t cap, const char* const (*options)[2], int count,
                  const struct Palette* p) {
    struct Font f = font(fonts.medium, rem(0.85f));
    struct Font label_font = font(fonts.semibold, f.px);
    /* padding 3px around buttons of min-width 38px, padding 5px 10px. */
    float widths[8];
    float total = 6 + 2;
    if (count > 8) count = 8;
    for (int i = 0; i < count; i++) {
        widths[i] = maxf(38.0f, ui_text_width(label_font, options[i][1], NULL) + 20);
        total += widths[i];
    }
    float bh = font_line(f) + 10, h = bh + 6 + 2;
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, ImVec2(a.x + total, a.y + h), col(p->panel_alt, 1), 10);
    dl->AddRect(a, ImVec2(a.x + total, a.y + h), col(p->border, 1), 10);
    bool changed = false;
    float x = a.x + 4;
    ImGui::PushID(id);
    for (int i = 0; i < count; i++) {
        ImGui::SetCursorScreenPos(ImVec2(x, a.y + 4));
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("##s", ImVec2(widths[i], bh));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        bool on = !strcmp(value, options[i][0]);
        if (clicked && !on) {
            snprintf(value, cap, "%s", options[i][0]);
            changed = true;
            on = true;
        }
        if (on) dl->AddRectFilled(ImVec2(x, a.y + 4), ImVec2(x + widths[i], a.y + 4 + bh), col(p->accent, 1), 7);
        float tw = ui_text_width(label_font, options[i][1], NULL);
        ImVec4 fg = on ? p->accent_text : hovered ? p->text : p->muted;
        ui_text(dl, ImVec2(x + (widths[i] - tw) / 2, a.y + 4 + 5), label_font, col(fg, 1), options[i][1], NULL);
        x += widths[i];
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(total, h));
    return changed;
}

float ui_input_height(void) {
    return rem(1) * 1.45f + 2 * 10 + 2;
}

bool ui_input(const char* id, const char* hint, char* buf, size_t size, float width, const struct Palette* p,
              bool pill, ImGuiInputTextFlags flags, ImGuiInputTextCallback cb, void* user) {
    const float h = ui_input_height();
    const float pad_x = pill ? 16 : 14;
    const float radius = pill ? h / 2 : 10;
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    /* ImGui draws the text; the frame (border, focus ring) is drawn here. */
    float glyph = ImGui::GetStyle().FontSizeBase;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad_x, (h - glyph) / 2));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, radius);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, p->muted);
    dl->AddRectFilled(a, ImVec2(a.x + width, a.y + h), col(p->panel, 1), radius);
    ImGui::SetNextItemWidth(width);
    bool r = ImGui::InputTextWithHint(id, hint, buf, size, flags, cb, user);
    bool active = ImGui::IsItemActive();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    if (active) {
        /* border-color: accent; box-shadow: 0 0 0 3px accent-soft */
        dl->AddRect(ImVec2(a.x - 1.5f, a.y - 1.5f), ImVec2(a.x + width + 1.5f, a.y + h + 1.5f),
                    col(p->accent_soft, 1), radius + 1.5f, 0, 3.0f);
        dl->AddRect(ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(a.x + width - 0.5f, a.y + h - 0.5f), col(p->accent, 1),
                    radius, 0, 1.0f);
    } else {
        dl->AddRect(ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(a.x + width - 0.5f, a.y + h - 0.5f), col(p->border, 1),
                    radius, 0, 1.0f);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Style and background                                                */
/* ------------------------------------------------------------------ */

void ui_apply_style(const struct Palette* p, const struct Settings* s) {
    ui_root_px = !strcmp(s->font_size, "small") ? 13.5f : !strcmp(s->font_size, "large") ? 17.0f : 15.0f;

    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle(); /* start from defaults so switching themes leaves no traces */
    if (p->dark) ImGui::StyleColorsDark();
    else ImGui::StyleColorsLight();
    st.FontSizeBase = ui_root_px * UI_EM;
    st.FontScaleMain = 1.0f;

    /* Layout is placed by hand in CSS pixels; ImGui only lays out popups. */
    st.WindowPadding = ImVec2(0, 0);
    st.FramePadding = ImVec2(14, 10);
    st.ItemSpacing = ImVec2(10, 10);
    st.WindowRounding = 0;
    st.ChildRounding = 0;
    st.FrameRounding = 10;
    st.PopupRounding = 14;
    st.GrabRounding = 8;
    st.ScrollbarRounding = 6;
    st.ScrollbarSize = 8;
    st.WindowBorderSize = 0;
    st.ChildBorderSize = 0;
    st.PopupBorderSize = 1;
    st.FrameBorderSize = 0;

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = p->text;
    c[ImGuiCol_TextDisabled] = p->muted;
    c[ImGuiCol_WindowBg] = p->bg;
    c[ImGuiCol_ChildBg] = with_alpha(p->panel, 0);
    c[ImGuiCol_PopupBg] = p->panel;
    c[ImGuiCol_Border] = p->border;
    c[ImGuiCol_FrameBg] = p->panel;
    c[ImGuiCol_FrameBgHovered] = p->panel;
    c[ImGuiCol_FrameBgActive] = p->panel;
    c[ImGuiCol_Button] = p->accent;
    c[ImGuiCol_ButtonHovered] = p->accent_hover;
    c[ImGuiCol_ButtonActive] = p->accent_hover;
    c[ImGuiCol_Header] = p->accent_soft;
    c[ImGuiCol_HeaderHovered] = p->accent_soft;
    c[ImGuiCol_HeaderActive] = p->accent_soft;
    c[ImGuiCol_CheckMark] = p->accent;
    c[ImGuiCol_SliderGrab] = p->accent;
    c[ImGuiCol_SliderGrabActive] = p->accent_hover;
    c[ImGuiCol_Separator] = p->border;
    c[ImGuiCol_ScrollbarBg] = with_alpha(p->panel, 0);
    c[ImGuiCol_ScrollbarGrab] = p->border;
    c[ImGuiCol_ScrollbarGrabHovered] = p->muted;
    c[ImGuiCol_ScrollbarGrabActive] = p->muted;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.35f);
    c[ImGuiCol_NavCursor] = with_alpha(p->accent, 0);
    c[ImGuiCol_TextSelectedBg] = with_alpha(p->accent, 0.35f);
}

/* The background prepared by wallpaper.c, drawn into p0..p1. effects: the
 * blur (with transform: scale(1.08) to hide its edges) and the dim layer. */
bool ui_wallpaper(ImDrawList* dl, struct Wallpaper* wp, ImVec2 p0, ImVec2 p1, const struct Settings* s,
                  const struct Palette* p, bool effects, float rounding) {
    const float w = p1.x - p0.x, h = p1.y - p0.y;
    const float blur_px = effects ? s->blur : 0;
    struct WallpaperQuad q;
    if (!wallpaper_prepare(wp, s, p, w, h, blur_px, &q)) return false;
    const ImTextureID tex = (ImTextureID)q.texture;

    dl->PushClipRect(p0, p1, true);
    if (rounding > 0) { /* a swatch: the part of the quad inside the box, rounded */
        float iw = q.x1 - q.x0, ih = q.y1 - q.y0;
        ImVec2 uv0(q.u0 + (0 - q.x0) / iw * (q.u1 - q.u0), q.v0 + (0 - q.y0) / ih * (q.v1 - q.v0));
        ImVec2 uv1(q.u0 + (w - q.x0) / iw * (q.u1 - q.u0), q.v0 + (h - q.y0) / ih * (q.v1 - q.v0));
        dl->AddImageRounded(tex, p0, p1, uv0, uv1, IM_COL32_WHITE, rounding);
    } else {
        const float zoom = blur_px > 0 ? 1.08f : 1.0f;
        ImVec2 c((p0.x + p1.x) / 2, (p0.y + p1.y) / 2);
        ImVec2 a(c.x + (p0.x + q.x0 - c.x) * zoom, c.y + (p0.y + q.y0 - c.y) * zoom);
        ImVec2 b(c.x + (p0.x + q.x1 - c.x) * zoom, c.y + (p0.y + q.y1 - c.y) * zoom);
        dl->AddImage(tex, a, b, ImVec2(q.u0, q.v0), ImVec2(q.u1, q.v1));
    }
    if (effects) dl->AddRectFilled(p0, p1, col(p->bg, s->dim), rounding); /* .wallpaper-dim */
    dl->PopClipRect();
    return true;
}
