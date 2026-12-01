/* The six color themes, mirroring Web/src/theme/themes.js. */
#ifndef THEME_H
#define THEME_H

#include <stdbool.h>

#include "color.h"
#include "settings.h"

#ifdef __cplusplus
extern "C" {
#endif

struct Palette {
    bool dark;
    struct Color bg, panel, panel_alt, border, text, muted;
    struct Color accent, accent_hover, accent_text, accent_soft;
    struct Color own_bubble, own_text, other_bubble, other_text;
    struct Color dm, danger, ok, warn;
};

struct ThemeInfo {
    const char* id;
    const char* name;
};

const struct ThemeInfo* theme_list(int* count);
/* "midnight" or "daylight", from GNOME's settings (read once). */
const char* system_theme(void);
/* A theme's own colors; "" = the system's. */
struct Palette theme_palette(const char* id);
/* The theme with the user's accent and bubble colors. */
struct Palette resolve_theme(const struct Settings* s);

#ifdef __cplusplus
}
#endif

#endif
