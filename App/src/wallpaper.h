/* Chat backgrounds, like Web/src/theme/wallpapers.js: SVG-like tiles,
 * gradients, or the user's own picture, with blur. The pixels are made here
 * and kept as OpenGL textures; ui.cpp draws them with ImGui. */
#ifndef WALLPAPER_H
#define WALLPAPER_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

#include "settings.h"
#include "theme.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WALLPAPER_CACHE_MAX 48
#define WALLPAPER_ERROR_MAX 512

struct WallpaperInfo {
    const char* id;
    const char* name;
};

/* The built-in backgrounds (not "none" or "custom"). */
const struct WallpaperInfo* wallpaper_list(int* count);

struct Texture {
    unsigned id;   /* OpenGL texture name, 0 = none */
    int w, h;
};

struct CachedTexture {
    char key[128];  /* what it shows: kind, colors, size, blur */
    struct Texture tex;
};

struct Wallpaper {
    char custom_path[SETTINGS_PATH_MAX];
    char custom_error[WALLPAPER_ERROR_MAX];
    unsigned char* image;   /* decoded custom image, RGBA, or NULL */
    int image_w, image_h;
    struct CachedTexture cache[WALLPAPER_CACHE_MAX];  /* tiles, gradients, blurred images */
    int cache_count;
};

/* Where a background texture goes: the rectangle (relative to the area's
 * top left, in CSS px) and the texture coordinates at its corners. */
struct WallpaperQuad {
    unsigned texture;
    float x0, y0, x1, y1;
    float u0, v0, u1, v1;
};

void wallpaper_init(struct Wallpaper* wp);
void wallpaper_free(struct Wallpaper* wp);   /* needs the GL context */

/* Loads the user's picture when its path changed. Returns "" or why it
 * cannot be shown. */
const char* wallpaper_sync_custom(struct Wallpaper* wp, const struct Settings* s);
bool wallpaper_has_custom(const struct Wallpaper* wp);

/* The background for an area of w x h CSS px, blurred by blur_px. Returns
 * false when there is none (or the custom picture cannot be loaded). */
bool wallpaper_prepare(struct Wallpaper* wp, const struct Settings* s, const struct Palette* p, float w, float h,
                       float blur_px, struct WallpaperQuad* out);

/* The "Upload image…" file dialog (zenity or kdialog), on its own thread so
 * the UI keeps drawing. */
struct ImagePick {
    int state;                 /* 0 idle, 1 running, 2 done; read and written atomically */
    char path[SETTINGS_PATH_MAX];
    bool no_dialog;            /* neither zenity nor kdialog is installed */
    pthread_t thread;
};

bool image_pick_start(struct ImagePick* pick);
/* True once when the dialog closed: path is "" when cancelled. */
bool image_pick_poll(struct ImagePick* pick);

#ifdef __cplusplus
}
#endif

#endif
