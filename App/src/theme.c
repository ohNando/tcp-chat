#define _POSIX_C_SOURCE 200809L /* popen */
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

struct Def {
    const char* id;
    const char* name;
    bool dark;
    int32_t bg, panel, panel_alt, border, text, muted, accent, own_bubble, other_bubble, dm;
};

/* Keep in sync with Web/src/theme/themes.js. */
static const struct Def DEFS[] = {
    { "midnight", "Midnight", true,
      0x0b1220, 0x111a2b, 0x0e1626, 0x1f2a3d, 0xe6ebf5, 0x8a96ab, 0x4f8cff, 0x2b5fd9, 0x1a2436, 0xa78bfa },
    { "daylight", "Daylight", false,
      0xe9edf3, 0xffffff, 0xf4f6fa, 0xdde2ea, 0x1b2333, 0x6b7280, 0x2563eb, 0x3b82f6, 0xffffff, 0x7c3aed },
    { "ocean", "Ocean", true,
      0x061a1f, 0x0b252c, 0x082027, 0x12363f, 0xe2f4f6, 0x7fa7ad, 0x14b8a6, 0x0f766e, 0x10313a, 0xc084fc },
    { "forest", "Forest", true,
      0x0c140e, 0x121d15, 0x0f1912, 0x1e2e22, 0xe5efe6, 0x8aa18f, 0x4ade80, 0x166534, 0x1a291e, 0xc4b5fd },
    { "sunset", "Sunset", false,
      0xfde9dc, 0xfffaf5, 0xfff1e6, 0xf3d9c8, 0x3b2a22, 0x9a7b6c, 0xf97316, 0xe11d48, 0xffffff, 0x8b5cf6 },
    { "lavender", "Lavender", true,
      0x140f1f, 0x1c1530, 0x181228, 0x2c2346, 0xede9fe, 0xa59cc4, 0xa78bfa, 0x7c3aed, 0x251c3d, 0xf0abfc },
};

static const struct ThemeInfo INFOS[] = {
    { "midnight", "Midnight" }, { "daylight", "Daylight" }, { "ocean", "Ocean" },
    { "forest", "Forest" },     { "sunset", "Sunset" },     { "lavender", "Lavender" },
};

static const struct Color WHITE = { 1, 1, 1, 1 };

/* WCAG relative luminance. */
static float lin(float v) {
    return v <= 0.03928f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

static float luminance(struct Color c) {
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}

static struct Color readable_on(struct Color bg) {
    return luminance(bg) > 0.4f ? rgb_color(0x111827) : WHITE;
}

/* shade() in themes.js: toward black (amount > 0) or white (amount < 0),
 * rounded to whole 0..255 steps like its hex output. */
static float shade_channel(float v, float target, float t) {
    return roundf((v + (target - v) * t) * 255) / 255;
}

static struct Color shade(struct Color c, float amount) {
    float target = amount > 0 ? 0.0f : 1.0f, t = fabsf(amount);
    struct Color out = { shade_channel(c.r, target, t), shade_channel(c.g, target, t),
                         shade_channel(c.b, target, t), 1 };
    return out;
}

static const struct Def* find(const char* id) {
    for (size_t i = 0; i < sizeof(DEFS) / sizeof(DEFS[0]); i++)
        if (!strcmp(id, DEFS[i].id)) return &DEFS[i];
    return &DEFS[0];
}

static struct Palette build(const struct Def* d, int32_t accent, int32_t own, int32_t other) {
    struct Palette p;
    p.dark = d->dark;
    p.bg = rgb_color(d->bg);
    p.panel = rgb_color(d->panel);
    p.panel_alt = rgb_color(d->panel_alt);
    p.border = rgb_color(d->border);
    p.text = rgb_color(d->text);
    p.muted = rgb_color(d->muted);
    p.accent = rgb_color(accent >= 0 ? accent : d->accent);
    p.own_bubble = rgb_color(own >= 0 ? own : d->own_bubble);
    p.other_bubble = rgb_color(other >= 0 ? other : d->other_bubble);
    p.dm = rgb_color(d->dm);
    p.danger = rgb_color(0xef4444);
    p.ok = rgb_color(0x22c55e);
    p.warn = rgb_color(0xf59e0b);

    p.own_text = readable_on(p.own_bubble);
    /* Light bubble -> dark text; dark bubble -> the theme's own text color on
     * dark themes (softer than pure white), white otherwise. */
    p.other_text = luminance(p.other_bubble) > 0.4f ? rgb_color(0x111827) : d->dark ? p.text : WHITE;
    p.accent_text = readable_on(p.accent);
    p.accent_hover = shade(p.accent, d->dark ? -0.12f : 0.12f);
    p.accent_soft = with_alpha(p.accent, 0.15f);
    return p;
}

struct Color rgb_color(int32_t rgb) {
    struct Color c = { ((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1.0f };
    return c;
}

static int32_t byte_of(float v) {
    return (int32_t)lroundf(fminf(1.0f, fmaxf(0.0f, v)) * 255);
}

int32_t color_rgb(struct Color c) {
    return (byte_of(c.r) << 16) | (byte_of(c.g) << 8) | byte_of(c.b);
}

struct Color with_alpha(struct Color c, float a) {
    c.a = a;
    return c;
}

const struct ThemeInfo* theme_list(int* count) {
    *count = (int)(sizeof(INFOS) / sizeof(INFOS[0]));
    return INFOS;
}

/* GNOME's color-scheme ("prefer-dark"), else GTK's theme name. */
static const char* read_system_theme(void) {
    const char* cmds[] = {
        "gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null",
        "gsettings get org.gnome.desktop.interface gtk-theme 2>/dev/null",
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        FILE* f = popen(cmds[i], "r");
        if (!f) continue;
        char buf[128] = "";
        bool got = fgets(buf, sizeof(buf), f) != NULL;
        pclose(f);
        if (!got || !buf[0]) continue;
        if (strstr(buf, "dark") || strstr(buf, "Dark")) return "midnight";
        if (strstr(buf, "light") || strstr(buf, "default")) return "daylight";
    }
    return "midnight";
}

const char* system_theme(void) {
    static const char* cached = NULL; /* read once */
    if (!cached) cached = read_system_theme();
    return cached;
}

struct Palette theme_palette(const char* id) {
    return build(find(id[0] ? id : system_theme()), -1, -1, -1);
}

struct Palette resolve_theme(const struct Settings* s) {
    return build(find(s->theme[0] ? s->theme : system_theme()), s->accent, s->own_bubble, s->other_bubble);
}
