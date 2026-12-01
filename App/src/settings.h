/* Desktop app settings, kept in ~/.config/tcp-chat/desktop.ini as key=value
 * lines (same choices as the web client's localStorage settings). */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "message.h" /* NAME_MAX_LEN */

#define SETTINGS_PATH_MAX 1024

struct Settings {
    char theme[32];            /* "" = follow the system (the web's "Match system") */
    int32_t accent;            /* 0xRRGGBB, -1 = the theme's own color */
    int32_t own_bubble;
    int32_t other_bubble;
    char wallpaper[16];        /* none | dots | grid | waves | bubbles | aurora | dusk | custom */
    char wallpaper_path[SETTINGS_PATH_MAX]; /* image file for "custom" */
    float dim;                 /* 0..0.8 darkening over the wallpaper */
    float blur;                /* 0..20 px, blurs the wallpaper */
    char font_size[8];         /* small | medium | large */
    bool compact;
    bool notifications;        /* desktop notifications for DMs and mentions */
    char host[256];
    int port;
    char name[NAME_MAX_LEN + 1];
};

/* Copies a string into a char array field, cut to fit. */
#define SETTINGS_SET(field, value) snprintf((field), sizeof(field), "%s", (value))

/* The defaults: system theme, no wallpaper, 127.0.0.1:8080. */
void settings_defaults(struct Settings* s);
/* Where the file lives (TCPCHAT_DESKTOP_SETTINGS overrides it); "" if unknown. */
void settings_path(char* out, size_t cap);
/* Reads the file over the current values; a missing file changes nothing. */
void settings_load(struct Settings* s, const char* path);
/* Writes atomically (temporary file + rename). Returns 0, or -1. */
int settings_save(const struct Settings* s, const char* path);

#ifdef __cplusplus
}
#endif

#endif
