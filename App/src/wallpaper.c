#define _POSIX_C_SOURCE 200809L /* popen */
#include "wallpaper.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#include <GLFW/glfw3.h> /* OpenGL 1.1 texture calls */

#include "stb_image.h"

static const struct WallpaperInfo LIST[] = {
    { "dots", "Dots" },       { "grid", "Grid" },     { "waves", "Waves" },
    { "bubbles", "Bubbles" }, { "aurora", "Aurora" }, { "dusk", "Dusk" },
};

const struct WallpaperInfo* wallpaper_list(int* count) {
    *count = (int)(sizeof(LIST) / sizeof(LIST[0]));
    return LIST;
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static int clampi(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void* xmalloc(size_t n) {
    void* p = malloc(n);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        abort();
    }
    return p;
}

/* ------------------------------------------------------------------ */
/* A small float image with premultiplied alpha                       */
/* ------------------------------------------------------------------ */

struct Img {
    int w, h;
    float* px; /* r g b a, premultiplied */
};

static struct Img img_new(int w, int h) {
    struct Img img = { w, h, calloc((size_t)w * h * 4, sizeof(float)) };
    if (!img.px) abort();
    return img;
}

static float* img_at(struct Img* img, int x, int y) {
    return &img->px[((size_t)y * img->w + x) * 4];
}

static void img_fill(struct Img* img, struct Color c) {
    for (int y = 0; y < img->h; y++)
        for (int x = 0; x < img->w; x++) {
            float* p = img_at(img, x, y);
            p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = 1;
        }
}

/* Source-over with alpha a. */
static void img_over(struct Img* img, int x, int y, struct Color c, float a) {
    float* p = img_at(img, x, y);
    p[0] = c.r * a + p[0] * (1 - a);
    p[1] = c.g * a + p[1] * (1 - a);
    p[2] = c.b * a + p[2] * (1 - a);
    p[3] = a + p[3] * (1 - a);
}

/* A shape: does the point (x, y) fall inside it? */
typedef bool (*InsideFn)(const void* shape, float x, float y);

/* Paints a shape, antialiased with 4x4 samples per pixel. */
static void img_shape(struct Img* img, InsideFn inside, const void* shape, struct Color c, float alpha) {
    for (int y = 0; y < img->h; y++)
        for (int x = 0; x < img->w; x++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) hits += inside(shape, x + (sx + 0.5f) / 4, y + (sy + 0.5f) / 4);
            if (hits) img_over(img, x, y, c, alpha * hits / 16.0f);
        }
}

/* 8-bit RGBA, not premultiplied (as OpenGL takes it). */
static unsigned char* img_rgba8(const struct Img* img) {
    size_t n = (size_t)img->w * img->h * 4;
    unsigned char* out = xmalloc(n);
    for (size_t i = 0; i < n; i += 4) {
        float a = img->px[i + 3];
        for (int c = 0; c < 3; c++)
            out[i + c] = (unsigned char)(clampf(a > 0 ? img->px[i + c] / a : 0.0f, 0.0f, 1.0f) * 255 + 0.5f);
        out[i + 3] = (unsigned char)(clampf(a, 0.0f, 1.0f) * 255 + 0.5f);
    }
    return out;
}

/* Index of sample i on a line, for one blur pass. */
static size_t blur_index(const struct Img* img, bool horizontal, bool wrap, int line, int i) {
    int len = horizontal ? img->w : img->h;
    if (wrap) i = ((i % len) + len) % len;
    else i = clampi(i, 0, len - 1);
    return horizontal ? ((size_t)line * img->w + i) * 4 : ((size_t)i * img->w + line) * 4;
}

/* One box blur of radius r along rows or columns, from img into tmp. */
static void blur_pass(const struct Img* img, float* tmp, int r, bool horizontal, bool wrap) {
    int len = horizontal ? img->w : img->h, lines = horizontal ? img->h : img->w;
    float inv = 1.0f / (2 * r + 1);
    for (int line = 0; line < lines; line++)
        for (int c = 0; c < 4; c++) {
            float acc = 0;
            for (int i = -r; i <= r; i++) acc += img->px[blur_index(img, horizontal, wrap, line, i) + c];
            for (int i = 0; i < len; i++) {
                tmp[blur_index(img, horizontal, wrap, line, i) + c] = acc * inv;
                acc += img->px[blur_index(img, horizontal, wrap, line, i + r + 1) + c] -
                       img->px[blur_index(img, horizontal, wrap, line, i - r) + c];
            }
        }
}

/* Gaussian blur (CSS blur(sigma)) as three box blurs, per axis. `wrap` for
 * repeating tiles; edges clamp otherwise. */
static void blur(struct Img* img, float sigma, bool wrap) {
    if (sigma <= 0.25f) return;
    /* Box sizes for three passes (Ivan Kutskir's boxesForGauss). */
    int wi = (int)floorf(sqrtf(12 * sigma * sigma / 3 + 1));
    if (wi % 2 == 0) wi--;
    int wu = wi + 2;
    int m = (int)roundf((12 * sigma * sigma - 3 * wi * wi - 12 * wi - 9) / (-4.0f * wi - 4));
    int boxes[3];
    for (int i = 0; i < 3; i++) boxes[i] = ((i < m ? wi : wu) - 1) / 2;

    float* tmp = xmalloc((size_t)img->w * img->h * 4 * sizeof(float));
    for (int i = 0; i < 3; i++)
        for (int horizontal = 1; horizontal >= 0; horizontal--) {
            blur_pass(img, tmp, boxes[i], horizontal, wrap);
            float* t = img->px; /* the result becomes the image */
            img->px = tmp;
            tmp = t;
        }
    free(tmp);
}

/* ------------------------------------------------------------------ */
/* Shapes                                                              */
/* ------------------------------------------------------------------ */

struct Circle {
    float cx, cy, r;
};

static bool inside_circle(const void* shape, float x, float y) {
    const struct Circle* c = shape;
    return (x - c->cx) * (x - c->cx) + (y - c->cy) * (y - c->cy) <= c->r * c->r;
}

/* path M32 0H0V32: a 1px stroke on the top and left edges of the tile. */
static bool inside_grid(const void* shape, float x, float y) {
    (void)shape;
    return y <= 0.5f || x <= 0.5f;
}

static float seg_dist2(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float t = clampf((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
    float dx = wx - t * vx, dy = wy - t * vy;
    return dx * dx + dy * dy;
}

/* A stroked path of quadratic Bezier curves (SVG "Q"), as line segments. */
#define CURVE_STEPS 24
#define WAVE_CURVES 2

struct Stroke {
    float x[WAVE_CURVES][CURVE_STEPS + 1], y[WAVE_CURVES][CURVE_STEPS + 1];
    int curves;
    float r2; /* (width / 2)^2 */
};

static void stroke_add_quad(struct Stroke* s, float ax, float ay, float cx, float cy, float bx, float by) {
    int k = s->curves++;
    for (int i = 0; i <= CURVE_STEPS; i++) {
        float t = i / (float)CURVE_STEPS, u = 1 - t;
        s->x[k][i] = u * u * ax + 2 * u * t * cx + t * t * bx;
        s->y[k][i] = u * u * ay + 2 * u * t * cy + t * t * by;
    }
}

static bool inside_stroke(const void* shape, float x, float y) {
    const struct Stroke* s = shape;
    for (int k = 0; k < s->curves; k++)
        for (int i = 1; i <= CURVE_STEPS; i++)
            if (seg_dist2(x, y, s->x[k][i - 1], s->y[k][i - 1], s->x[k][i], s->y[k][i]) <= s->r2) return true;
    return false;
}

static void circle(struct Img* img, float cx, float cy, float r, struct Color c, float alpha) {
    struct Circle shape = { cx, cy, r };
    img_shape(img, inside_circle, &shape, c, alpha);
}

/* ------------------------------------------------------------------ */
/* Backgrounds                                                         */
/* ------------------------------------------------------------------ */

/* The SVG tiles of wallpapers.js on the panel-alt color. */
static struct Img make_tile(const char* id, const struct Palette* t) {
    struct Img img;
    if (!strcmp(id, "dots")) {
        img = img_new(22, 22);
        img_fill(&img, t->panel_alt);
        circle(&img, 4, 4, 1.6f, t->accent, 0.35f);
    } else if (!strcmp(id, "grid")) {
        img = img_new(32, 32);
        img_fill(&img, t->panel_alt);
        img_shape(&img, inside_grid, NULL, t->muted, 0.18f);
    } else if (!strcmp(id, "waves")) { /* M0 20 Q15 8 30 20 T60 20 (and the same at 45) */
        img = img_new(60, 60);
        img_fill(&img, t->panel_alt);
        const float dys[2] = { 20, 45 };
        const struct Color colors[2] = { t->accent, t->dm };
        const float alphas[2] = { 0.22f, 0.18f };
        for (int i = 0; i < 2; i++) {
            float dy = dys[i];
            struct Stroke s;
            s.curves = 0;
            s.r2 = 2.0f * 2.0f / 4;
            stroke_add_quad(&s, 0, dy, 15, dy - 12, 30, dy);
            stroke_add_quad(&s, 30, dy, 45, dy + 12, 60, dy);
            img_shape(&img, inside_stroke, &s, colors[i], alphas[i]);
        }
    } else { /* bubbles */
        img = img_new(120, 120);
        img_fill(&img, t->panel_alt);
        circle(&img, 20, 22, 10, t->accent, 0.1f);
        circle(&img, 70, 60, 16, t->dm, 0.09f);
        circle(&img, 95, 15, 6, t->own_bubble, 0.14f);
        circle(&img, 35, 95, 7, t->accent, 0.12f);
    }
    return img;
}

static struct Color mix(struct Color u, struct Color v, float k) {
    struct Color c = { u.r + (v.r - u.r) * k, u.g + (v.g - u.g) * k, u.b + (v.b - u.b) * k, 1 };
    return c;
}

/* linear-gradient(160deg, #2b1055 0%, #7597de 55%, #f6b38e 100%) at (px, py). */
static struct Color dusk(float px, float py, float w, float h) {
    const float ang = 160.0f * 3.14159265f / 180.0f;
    float dx = sinf(ang), dy = -cosf(ang);
    float len = fabsf(w * dx) + fabsf(h * dy);
    float tt = clampf(((px - w / 2) * dx + (py - h / 2) * dy) / len + 0.5f, 0.0f, 1.0f);
    struct Color a = rgb_color(0x2b1055), m = rgb_color(0x7597de), b = rgb_color(0xf6b38e);
    return tt < 0.55f ? mix(a, m, tt / 0.55f) : mix(m, b, (tt - 0.55f) / 0.45f);
}

/* aurora: three radial-gradient(ellipse at X Y, color, transparent N%)
 * layers over panel-alt; the first listed is on top. */
static void aurora(struct Img* img, int x, int y, float px, float py, float w, float h, const struct Palette* t) {
    struct Layer {
        float cx, cy;
        struct Color c;
        float a, stop;
    };
    const struct Layer layers[] = {
        { 0.50f, 1.00f, t->own_bubble, 0.30f, 0.60f },
        { 0.85f, 0.30f, t->dm, 0.30f, 0.55f },
        { 0.15f, 0.10f, t->accent, 0.35f, 0.55f },
    };
    float* p = img_at(img, x, y);
    p[0] = t->panel_alt.r, p[1] = t->panel_alt.g, p[2] = t->panel_alt.b, p[3] = 1;
    for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); i++) {
        const struct Layer* l = &layers[i];
        /* ellipse, farthest-corner: the farthest-side ellipse times sqrt(2). */
        float cx = l->cx * w, cy = l->cy * h;
        float rx = fmaxf(cx, w - cx) * 1.41421356f, ry = fmaxf(cy, h - cy) * 1.41421356f;
        float d = sqrtf((px - cx) * (px - cx) / (rx * rx) + (py - cy) * (py - cy) / (ry * ry));
        float a = d >= l->stop ? 0 : l->a * (1 - d / l->stop);
        if (a > 0) img_over(img, x, y, l->c, a);
    }
}

/* The CSS gradients of wallpapers.js for an area of w x h CSS px, sampled
 * at `scale` pixels per CSS px. */
static struct Img make_gradient(const char* id, const struct Palette* t, float w, float h, float scale) {
    int iw = (int)(w * scale), ih = (int)(h * scale);
    struct Img img = img_new(iw > 8 ? iw : 8, ih > 8 ? ih : 8);
    bool is_dusk = !strcmp(id, "dusk");
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            float px = (x + 0.5f) / scale, py = (y + 0.5f) / scale;
            if (is_dusk) {
                struct Color c = dusk(px, py, w, h);
                float* p = img_at(&img, x, y);
                p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = 1;
            } else {
                aurora(&img, x, y, px, py, w, h, t);
            }
        }
    return img;
}

/* ------------------------------------------------------------------ */
/* Textures                                                            */
/* ------------------------------------------------------------------ */

static void texture_reset(struct Texture* t) {
    if (t->id) {
        GLuint name = t->id;
        glDeleteTextures(1, &name);
    }
    t->id = 0;
    t->w = t->h = 0;
}

static void texture_load(struct Texture* t, const unsigned char* rgba, int w, int h) {
    texture_reset(t);
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    t->id = name;
    t->w = w;
    t->h = h;
}

static void texture_from_img(struct Texture* t, const struct Img* img) {
    unsigned char* px = img_rgba8(img);
    texture_load(t, px, img->w, img->h);
    free(px);
}

static void cache_clear(struct Wallpaper* wp) {
    for (int i = 0; i < wp->cache_count; i++) texture_reset(&wp->cache[i].tex);
    wp->cache_count = 0;
}

/* The texture for a key: an existing one, or an empty slot to fill. When
 * the cache is full of other keys (old sizes and colors), it starts over. */
static struct Texture* cached(struct Wallpaper* wp, const char* key) {
    for (int i = 0; i < wp->cache_count; i++)
        if (!strcmp(wp->cache[i].key, key)) return &wp->cache[i].tex;
    if (wp->cache_count == WALLPAPER_CACHE_MAX) cache_clear(wp);
    struct CachedTexture* slot = &wp->cache[wp->cache_count++];
    snprintf(slot->key, sizeof(slot->key), "%s", key);
    slot->tex.id = 0;
    slot->tex.w = slot->tex.h = 0;
    return &slot->tex;
}

/* ------------------------------------------------------------------ */
/* Renderer                                                            */
/* ------------------------------------------------------------------ */

void wallpaper_init(struct Wallpaper* wp) {
    memset(wp, 0, sizeof(*wp));
}

void wallpaper_free(struct Wallpaper* wp) {
    cache_clear(wp);
    free(wp->image);
    wallpaper_init(wp);
}

bool wallpaper_has_custom(const struct Wallpaper* wp) {
    return wp->image != NULL;
}

const char* wallpaper_sync_custom(struct Wallpaper* wp, const struct Settings* s) {
    if (!strcmp(wp->custom_path, s->wallpaper_path)) return wp->custom_error;
    snprintf(wp->custom_path, sizeof(wp->custom_path), "%s", s->wallpaper_path);
    wp->custom_error[0] = '\0';
    free(wp->image);
    wp->image = NULL;
    cache_clear(wp);
    if (!wp->custom_path[0]) return wp->custom_error;

    int w, h, n;
    unsigned char* px = stbi_load(wp->custom_path, &w, &h, &n, 4);
    if (!px) {
        snprintf(wp->custom_error, sizeof(wp->custom_error), "Cannot open this image: %s", stbi_failure_reason());
        return wp->custom_error;
    }
    /* Like the web's shrinkImage(): at most 1920 px on the long side. */
    float k = fminf(1.0f, 1920.0f / (float)(w > h ? w : h));
    wp->image_w = (int)(w * k) > 1 ? (int)(w * k) : 1;
    wp->image_h = (int)(h * k) > 1 ? (int)(h * k) : 1;
    wp->image = xmalloc((size_t)wp->image_w * wp->image_h * 4);
    for (int y = 0; y < wp->image_h; y++)
        for (int x = 0; x < wp->image_w; x++)
            memcpy(&wp->image[((size_t)y * wp->image_w + x) * 4],
                   px + ((size_t)(y * h / wp->image_h) * w + x * w / wp->image_w) * 4, 4);
    stbi_image_free(px);
    return wp->custom_error;
}

static void hex(char out[8], struct Color c) {
    snprintf(out, 8, "%06x", (unsigned)color_rgb(c));
}

/* The user's picture, as background-size: cover. */
static bool prepare_custom(struct Wallpaper* wp, float w, float h, float blur_px, const char* blur_key,
                           struct WallpaperQuad* out) {
    float k = fmaxf(w / wp->image_w, h / wp->image_h);
    float iw = wp->image_w * k, ih = wp->image_h * k;
    char key[64];
    if (blur_px > 0) snprintf(key, sizeof(key), "custom %s %d", blur_key, (int)(iw / 32));
    else snprintf(key, sizeof(key), "custom %s", blur_key);
    struct Texture* t = cached(wp, key);
    if (!t->id) {
        if (blur_px <= 0) {
            texture_load(t, wp->image, wp->image_w, wp->image_h);
        } else {
            /* Blur at half the displayed size: cheaper, same result. */
            int bw = (int)(iw / 2) > 8 ? (int)(iw / 2) : 8, bh = (int)(ih / 2) > 8 ? (int)(ih / 2) : 8;
            struct Img img = img_new(bw, bh);
            for (int y = 0; y < bh; y++)
                for (int x = 0; x < bw; x++) {
                    const unsigned char* q =
                        &wp->image[((size_t)(y * wp->image_h / bh) * wp->image_w + x * wp->image_w / bw) * 4];
                    float* o = img_at(&img, x, y);
                    o[0] = q[0] / 255.0f, o[1] = q[1] / 255.0f, o[2] = q[2] / 255.0f, o[3] = 1;
                }
            blur(&img, blur_px / 2, false);
            texture_from_img(t, &img);
            free(img.px);
        }
    }
    out->texture = t->id;
    out->x0 = (w - iw) / 2, out->y0 = (h - ih) / 2;
    out->x1 = out->x0 + iw, out->y1 = out->y0 + ih;
    out->u0 = out->v0 = 0;
    out->u1 = out->v1 = 1;
    return true;
}

bool wallpaper_prepare(struct Wallpaper* wp, const struct Settings* s, const struct Palette* p, float w, float h,
                       float blur_px, struct WallpaperQuad* out) {
    const char* id = s->wallpaper;
    if (!id[0] || !strcmp(id, "none")) return false;
    char blur_key[16];
    snprintf(blur_key, sizeof(blur_key), "%.0f", blur_px);

    if (!strcmp(id, "custom")) {
        wallpaper_sync_custom(wp, s);
        return wp->image && prepare_custom(wp, w, h, blur_px, blur_key, out);
    }

    char panel_alt[8], accent[8], muted[8], dm[8], own[8];
    hex(panel_alt, p->panel_alt), hex(accent, p->accent), hex(muted, p->muted), hex(dm, p->dm);
    hex(own, p->own_bubble);
    char key[128];
    out->x0 = out->y0 = 0;
    out->x1 = w, out->y1 = h;
    out->u0 = out->v0 = 0;

    if (!strcmp(id, "aurora") || !strcmp(id, "dusk")) {
        snprintf(key, sizeof(key), "%s %s%s%s%s %.0fx%.0f %s", id, panel_alt, accent, dm, own, w, h, blur_key);
        struct Texture* t = cached(wp, key);
        if (!t->id) {
            const float scale = 0.5f;
            struct Img img = make_gradient(id, p, w, h, scale);
            blur(&img, blur_px * scale, false);
            texture_from_img(t, &img);
            free(img.px);
        }
        out->texture = t->id;
        out->u1 = out->v1 = 1;
        return true;
    }

    /* The tile repeated over the whole area (background-position 0 0), as
     * one texture: the GL backend's sampler would clamp a repeating UV. */
    snprintf(key, sizeof(key), "%s %s%s%s%s%s %.0fx%.0f %s", id, panel_alt, accent, muted, dm, own, w, h, blur_key);
    struct Texture* t = cached(wp, key);
    if (!t->id) {
        struct Img tile = make_tile(id, p);
        blur(&tile, blur_px, true);
        unsigned char* px = img_rgba8(&tile);
        int aw = (int)ceilf(w) > 1 ? (int)ceilf(w) : 1, ah = (int)ceilf(h) > 1 ? (int)ceilf(h) : 1;
        unsigned char* area = xmalloc((size_t)aw * ah * 4);
        for (int y = 0; y < ah; y++)
            for (int x = 0; x < aw; x++)
                memcpy(&area[((size_t)y * aw + x) * 4], &px[((size_t)(y % tile.h) * tile.w + x % tile.w) * 4], 4);
        texture_load(t, area, aw, ah);
        free(area);
        free(px);
        free(tile.px);
    }
    out->texture = t->id;
    out->u1 = w / t->w;
    out->v1 = h / t->h;
    return true;
}

/* ------------------------------------------------------------------ */
/* File dialog                                                         */
/* ------------------------------------------------------------------ */

static void* pick_thread(void* arg) {
    struct ImagePick* pick = arg;
    static const char* commands[] = {
        "zenity --file-selection --title='Choose a background image' "
        "--file-filter='Images | *.png *.jpg *.jpeg *.bmp *.gif' 2>/dev/null",
        "kdialog --getopenfilename ~ 'image/png image/jpeg image/bmp image/gif' 2>/dev/null",
    };
    pick->path[0] = '\0';
    pick->no_dialog = true;
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        FILE* f = popen(commands[i], "r");
        if (!f) continue;
        char path[SETTINGS_PATH_MAX] = "";
        if (!fgets(path, sizeof(path), f)) path[0] = '\0';
        path[strcspn(path, "\r\n")] = '\0';
        char rest[256];
        while (fgets(rest, sizeof(rest), f)) {} /* let the tool finish writing */
        int rc = pclose(f);
        if (rc == 0 || (WIFEXITED(rc) && WEXITSTATUS(rc) == 1)) { /* chosen, or cancelled */
            pick->no_dialog = false;
            if (rc == 0) snprintf(pick->path, sizeof(pick->path), "%s", path);
            break;
        }
        /* 127 or similar: the tool is not installed, try the next one */
    }
    __atomic_store_n(&pick->state, 2, __ATOMIC_RELEASE);
    return NULL;
}

bool image_pick_start(struct ImagePick* pick) {
    if (__atomic_load_n(&pick->state, __ATOMIC_ACQUIRE) != 0) return false;
    pick->state = 1;
    if (pthread_create(&pick->thread, NULL, pick_thread, pick) != 0) {
        pick->state = 0;
        return false;
    }
    return true;
}

bool image_pick_poll(struct ImagePick* pick) {
    if (__atomic_load_n(&pick->state, __ATOMIC_ACQUIRE) != 2) return false;
    pthread_join(pick->thread, NULL);
    pick->state = 0;
    return true;
}
