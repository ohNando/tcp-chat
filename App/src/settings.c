#include "settings.h"

#include <stdlib.h>
#include <string.h>

#include "config.h"

void settings_defaults(struct Settings* s) {
    memset(s, 0, sizeof(*s));
    s->accent = s->own_bubble = s->other_bubble = -1;
    SETTINGS_SET(s->wallpaper, "none");
    s->dim = 0.25f;
    SETTINGS_SET(s->font_size, "medium");
    SETTINGS_SET(s->host, "127.0.0.1");
    s->port = 8080;
}

void settings_path(char* out, size_t cap) {
    if (config_path("desktop.ini", "TCPCHAT_DESKTOP_SETTINGS", out, cap) < 0) out[0] = '\0';
}

static int32_t parse_color(const char* v) {
    if (strlen(v) != 7 || v[0] != '#') return -1;
    char* end;
    long n = strtol(v + 1, &end, 16);
    return *end ? -1 : (int32_t)n;
}

/* "#rrggbb", or "" for -1. */
static const char* color_str(int32_t c, char buf[8]) {
    if (c < 0) return "";
    snprintf(buf, 8, "#%06x", (unsigned)c & 0xFFFFFFu);
    return buf;
}

void settings_load(struct Settings* s, const char* path) {
    FILE* f = path[0] ? fopen(path, "r") : NULL;
    if (!f) return;
    char line[SETTINGS_PATH_MAX + 64];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char* eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;

        if (!strcmp(k, "theme")) SETTINGS_SET(s->theme, v);
        else if (!strcmp(k, "accent")) s->accent = parse_color(v);
        else if (!strcmp(k, "own_bubble")) s->own_bubble = parse_color(v);
        else if (!strcmp(k, "other_bubble")) s->other_bubble = parse_color(v);
        else if (!strcmp(k, "wallpaper")) SETTINGS_SET(s->wallpaper, v);
        else if (!strcmp(k, "wallpaper_path")) SETTINGS_SET(s->wallpaper_path, v);
        else if (!strcmp(k, "dim")) s->dim = strtof(v, NULL);
        else if (!strcmp(k, "blur")) s->blur = strtof(v, NULL);
        else if (!strcmp(k, "notifications")) s->notifications = !strcmp(v, "1");
        else if (!strcmp(k, "font_size")) SETTINGS_SET(s->font_size, v);
        else if (!strcmp(k, "compact")) s->compact = !strcmp(v, "1");
        else if (!strcmp(k, "host")) SETTINGS_SET(s->host, v);
        else if (!strcmp(k, "port")) s->port = atoi(v);
        else if (!strcmp(k, "name")) SETTINGS_SET(s->name, v);
    }
    fclose(f);
    if (s->dim < 0 || s->dim > 0.8f) s->dim = 0.25f;
    if (s->blur < 0 || s->blur > 20) s->blur = 0;
    if (s->port <= 0 || s->port > 65535) s->port = 8080;
}

int settings_save(const struct Settings* s, const char* path) {
    if (!path[0] || config_make_parent_dirs(path) < 0) return -1;
    /* Write to a temporary file and rename: a crash never leaves half a file. */
    char tmp[SETTINGS_PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE* f = fopen(tmp, "w");
    if (!f) return -1;
    char c1[8], c2[8], c3[8];
    fprintf(f,
            "# TCP Chat desktop settings\n"
            "theme=%s\naccent=%s\nown_bubble=%s\nother_bubble=%s\n"
            "wallpaper=%s\nwallpaper_path=%s\ndim=%g\nblur=%g\n"
            "font_size=%s\ncompact=%d\nnotifications=%d\n"
            "host=%s\nport=%d\nname=%s\n",
            s->theme, color_str(s->accent, c1), color_str(s->own_bubble, c2), color_str(s->other_bubble, c3),
            s->wallpaper, s->wallpaper_path, s->dim, s->blur, s->font_size, s->compact ? 1 : 0,
            s->notifications ? 1 : 0, s->host, s->port, s->name);
    if (fclose(f) != 0) {
        remove(tmp);
        return -1;
    }
    return rename(tmp, path) == 0 ? 0 : -1;
}
