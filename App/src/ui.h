/* Drawing helpers that let the desktop app reproduce the web client's CSS:
 * sizes are CSS pixels, text uses the web's fonts and line heights, and the
 * widgets look like the web's buttons, inputs and switches.
 *
 * C++ only because ImGui is; written like C (see App/README.md). */
#ifndef UI_H
#define UI_H

#include <stddef.h>
#include <stdint.h>

#include "imgui.h"
#include "settings.h"
#include "theme.h"
#include "wallpaper.h"

/* Noto Sans in the weights the web CSS uses (system-ui is Noto Sans on
 * Linux), plus Noto Sans Mono for fingerprints and safety numbers. */
struct UiFonts {
    ImFont* regular;   /* 400 */
    ImFont* medium;    /* 500 */
    ImFont* semibold;  /* 600 */
    ImFont* bold;      /* 700 */
    ImFont* italic;
    ImFont* mono;
};
extern struct UiFonts fonts;
void ui_load_fonts(void);

/* ImGui sizes a font by ascent + descent, CSS by its em: for Noto Sans an
 * ImGui size of 1.362 equals 1 CSS px of font-size. */
#define UI_EM 1.362f

/* Root font size in CSS px: 15 (13.5 / 17 for small / large text). */
extern float ui_root_px;
static inline float rem(float r) {
    return r * ui_root_px;
}

/* A CSS font: family/weight, size in px, line-height factor. */
struct Font {
    ImFont* face;
    float px;
    float lh;
};

/* line-height: 1.45, the body's. */
static inline struct Font font(ImFont* face, float px) {
    struct Font f = { face, px, 1.45f };
    return f;
}

static inline struct Font font_lh(ImFont* face, float px, float lh) {
    struct Font f = { face, px, lh };
    return f;
}

static inline float font_line(struct Font f) {
    return f.px * f.lh;
}

ImU32 col(ImVec4 c, float alpha);

/* Text runs from s to end (end NULL = to the terminating NUL). */
float ui_text_width(struct Font f, const char* s, const char* end);
/* Draws one line; `top_left` is the top of the CSS line box. */
void ui_text(ImDrawList* dl, ImVec2 top_left, struct Font f, ImU32 color, const char* s, const char* end);
/* Uppercase headings with letter-spacing; returns the width. dl may be NULL. */
float ui_spaced(ImDrawList* dl, ImVec2 top_left, struct Font f, ImU32 color, const char* s, float spacing);

/* Breaks text into lines like the browser: at spaces, long words anywhere,
 * and at "\n" (white-space: pre-wrap). Lines point into the text. */
struct UiLine {
    const char* text;
    int len;
    float width;
};
/* Fills at most max lines; returns how many there are (may be more). */
int ui_wrap(struct Font f, const char* s, const char* end, float width, struct UiLine* out, int max);

/* Inline text with mixed fonts and colors, wrapped at spaces. Draws when dl
 * is not NULL; returns the size. */
struct UiRun {
    struct Font font;
    ImU32 color;
    const char* text;
};
ImVec2 ui_flow(ImDrawList* dl, ImVec2 top_left, const struct UiRun* runs, int count, float width, float line_height);

/* Filled rounded rectangle with a radius per corner. */
void ui_rounded_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 color, float tl, float tr, float br, float bl);
/* box-shadow: 0 dy blur rgba(0, 0, 0, alpha), roughly. */
void ui_shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float dy, float blur, float alpha);

/* Avatars: initial on a circle colored by a hash of the name (web: Avatar.jsx). */
uint32_t ui_name_hue(const char* name);
ImU32 ui_hsl(float h, float s, float l, float alpha);
ImU32 ui_name_color(const char* name, float alpha);  /* hsl(h 60% 55%) */
void ui_avatar(ImDrawList* dl, ImVec2 top_left, float size, const char* name, float alpha);
/* ".status": 8 px dot, 6 px gap, text in .85rem muted. Returns the width. */
float ui_status(ImDrawList* dl, ImVec2 top_left, const struct Palette* p, ImVec4 dot, const char* text);

/* ---------------- widgets (positioned at the ImGui cursor) ---------------- */

enum ButtonKind { UI_BUTTON_PRIMARY, UI_BUTTON_LINK };

struct ButtonOpts {
    float width;    /* 0 = fit the label */
    float px;       /* font size, 0 = 1rem */
    ImVec2 pad;
    float radius;
    bool disabled;
};
/* width and px 0, padding 10px 18px, radius 10. */
struct ButtonOpts ui_button_opts(void);

/* o NULL = ui_button_opts(). */
bool ui_button(const char* label, const struct Palette* p, enum ButtonKind kind, const struct ButtonOpts* o);
/* button.icon: a 38 px circle with a glyph, muted until hovered (glyph_px 0 = 1.15rem). */
bool ui_icon_button(const char* id, const char* glyph, const struct Palette* p, bool disabled, float glyph_px);
/* input.toggle: 40 x 22 switch. */
bool ui_toggle(const char* id, bool* value, const struct Palette* p);
/* .segmented: options as {value, label}; returns true when changed. */
bool ui_segmented(const char* id, char* value, size_t cap, const char* const (*options)[2], int count,
                  const struct Palette* p);
/* input[type=text], with the accent focus ring. `pill` for the message box. */
bool ui_input(const char* id, const char* hint, char* buf, size_t size, float width, const struct Palette* p,
              bool pill, ImGuiInputTextFlags flags, ImGuiInputTextCallback cb, void* user);
/* The height ui_input() takes. */
float ui_input_height(void);

/* ImGui's style and colors for a palette, and the root font size. */
void ui_apply_style(const struct Palette* p, const struct Settings* s);

/* The chat background in p0..p1 (see wallpaper.h); false if there is none.
 * A swatch preview passes effects = false and a corner radius. */
bool ui_wallpaper(ImDrawList* dl, struct Wallpaper* wp, ImVec2 p0, ImVec2 p1, const struct Settings* s,
                  const struct Palette* p, bool effects, float rounding);

#endif
