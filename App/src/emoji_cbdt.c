#include "emoji_cbdt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image.h"

static uint16_t u16(const uint8_t* p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t u32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

uint8_t* cbdt_read_file(const char* path, size_t* size) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t* data = n > 0 ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, fp) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(fp);
    *size = data ? (size_t)n : 0;
    return data;
}

void cbdt_free(struct CbdtFont* f) {
    free(f->groups);
    free(f->glyphs);
    memset(f, 0, sizeof(*f));
}

/* cmap: the (3, 10) subtable in format 12 covers code points above U+FFFF. */
static bool parse_cmap(struct CbdtFont* f, uint32_t cmap) {
    const uint8_t* d = f->data;
    for (uint16_t i = 0, nt = u16(d + cmap + 2); i < nt; i++) {
        const uint8_t* rec = d + cmap + 4 + 8 * i;
        if (u16(rec) != 3 || u16(rec + 2) != 10) continue;
        const uint8_t* sub = d + cmap + u32(rec + 4);
        if (u16(sub) != 12) continue;
        uint32_t groups = u32(sub + 12);
        struct CbdtGroup* more = realloc(f->groups, (f->group_count + groups) * sizeof(*more));
        if (!more) return false;
        f->groups = more;
        for (uint32_t g = 0; g < groups; g++) {
            const uint8_t* gr = sub + 16 + 12 * g;
            struct CbdtGroup* out = &f->groups[f->group_count++];
            out->first = u32(gr);
            out->last = u32(gr + 4);
            out->glyph = u32(gr + 8);
        }
    }
    return true;
}

/* CBLC: one strike; index subtables of format 1 point at format 17 images. */
static bool parse_cblc(struct CbdtFont* f, uint32_t cblc, uint32_t cbdt) {
    const uint8_t* d = f->data;
    if (u32(d + cblc + 4) < 1) return false;
    const uint8_t* size_rec = d + cblc + 8;
    uint32_t array = cblc + u32(size_rec);
    uint32_t subtables = u32(size_rec + 8);
    f->ppem = size_rec[44];

    uint32_t count = 0; /* the highest glyph id + 1 */
    for (uint32_t i = 0; i < subtables; i++) {
        uint32_t last = u16(d + array + 8 * i + 2);
        if (last + 1 > count) count = last + 1;
    }
    f->glyphs = calloc(count ? count : 1, sizeof(*f->glyphs));
    if (!f->glyphs) return false;
    f->glyph_count = count;

    for (uint32_t i = 0; i < subtables; i++) {
        const uint8_t* e = d + array + 8 * i;
        uint16_t first = u16(e), last = u16(e + 2);
        const uint8_t* sub = d + array + u32(e + 4);
        if (u16(sub) != 1 || u16(sub + 2) != 17) continue;
        uint32_t image_base = cbdt + u32(sub + 4);
        for (uint32_t g = first; g <= last; g++) {
            uint32_t a = u32(sub + 8 + 4 * (g - first)), b = u32(sub + 8 + 4 * (g - first + 1));
            if (b > a) {
                f->glyphs[g].offset = image_base + a;
                f->glyphs[g].length = b - a;
            }
        }
    }
    return true;
}

bool cbdt_parse(struct CbdtFont* f, const uint8_t* data, size_t size) {
    memset(f, 0, sizeof(*f));
    f->data = data;
    f->size = size;
    if (size < 12) return false;
    uint32_t cmap = 0, cblc = 0, cbdt = 0;
    uint16_t n = u16(data + 4);
    for (uint16_t i = 0; i < n && 12 + 16 * ((size_t)i + 1) <= size; i++) {
        const uint8_t* rec = data + 12 + 16 * i;
        uint32_t off = u32(rec + 8);
        if (!memcmp(rec, "cmap", 4)) cmap = off;
        else if (!memcmp(rec, "CBLC", 4)) cblc = off;
        else if (!memcmp(rec, "CBDT", 4)) cbdt = off;
    }
    bool ok = cmap && cblc && cbdt && parse_cmap(f, cmap) && parse_cblc(f, cblc, cbdt);
    bool any_glyph = false;
    for (uint32_t g = 0; ok && g < f->glyph_count && !any_glyph; g++) any_glyph = f->glyphs[g].length > 0;
    if (ok && f->group_count && any_glyph && f->ppem > 0) return true;
    cbdt_free(f);
    return false;
}

const struct CbdtGlyph* cbdt_glyph(const struct CbdtFont* f, uint32_t cp) {
    uint32_t lo = 0, hi = f->group_count, id = 0;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (cp < f->groups[mid].first) hi = mid;
        else if (cp > f->groups[mid].last) lo = mid + 1;
        else {
            id = f->groups[mid].glyph + (cp - f->groups[mid].first);
            break;
        }
    }
    if (!id || id >= f->glyph_count || !f->glyphs[id].length) return NULL;
    return &f->glyphs[id];
}

void cbdt_metrics(const struct CbdtFont* f, const struct CbdtGlyph* g, struct CbdtMetrics* m) {
    const uint8_t* p = f->data + g->offset;
    m->height = p[0];
    m->width = p[1];
    m->bearing_x = (int8_t)p[2];
    m->bearing_y = (int8_t)p[3];
    m->advance = p[4];
}

unsigned char* cbdt_render(const struct CbdtFont* f, const struct CbdtGlyph* g, int w, int h) {
    /* After the metrics: the PNG length and the PNG itself. */
    const uint8_t* p = f->data + g->offset;
    uint32_t png_len = u32(p + 5);
    int pw, ph, comp;
    unsigned char* png = stbi_load_from_memory(p + 9, (int)png_len, &pw, &ph, &comp, 4);
    if (!png) return NULL;
    unsigned char* px = malloc((size_t)w * h * 4);
    if (!px) {
        stbi_image_free(png);
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        float sy0 = (float)y * ph / h, sy1 = (float)(y + 1) * ph / h;
        int sy_end = (int)ceilf(sy1) < ph ? (int)ceilf(sy1) : ph;
        for (int x = 0; x < w; x++) {
            float sx0 = (float)x * pw / w, sx1 = (float)(x + 1) * pw / w;
            int sx_end = (int)ceilf(sx1) < pw ? (int)ceilf(sx1) : pw;
            float acc[4] = { 0, 0, 0, 0 }, area = 0;
            for (int sy = (int)sy0; sy < sy_end; sy++) {
                float wy = fminf(sy1, sy + 1.0f) - fmaxf(sy0, (float)sy);
                for (int sx = (int)sx0; sx < sx_end; sx++) {
                    float wx = fminf(sx1, sx + 1.0f) - fmaxf(sx0, (float)sx);
                    const unsigned char* s = png + ((size_t)sy * pw + sx) * 4;
                    float a = s[3] / 255.0f * wx * wy;
                    acc[0] += s[0] * a;
                    acc[1] += s[1] * a;
                    acc[2] += s[2] * a;
                    acc[3] += a;
                    area += wx * wy;
                }
            }
            unsigned char* o = &px[((size_t)y * w + x) * 4];
            float alpha = area > 0 ? acc[3] / area : 0;
            for (int c = 0; c < 3; c++) o[c] = acc[3] > 0 ? (unsigned char)fminf(255.0f, acc[c] / acc[3]) : 0;
            o[3] = (unsigned char)lroundf(alpha * 255);
        }
    }
    stbi_image_free(png);
    return px;
}
