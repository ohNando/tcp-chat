/* Bitmap color fonts (CBDT/CBLC tables with PNG glyphs, like Noto Color
 * Emoji): finding a glyph and turning it into RGBA pixels. emoji_font.cpp
 * hands these to ImGui. */
#ifndef EMOJI_CBDT_H
#define EMOJI_CBDT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct CbdtGroup {      /* cmap format 12: code points first..last -> glyph.. */
    uint32_t first, last, glyph;
};

struct CbdtGlyph {      /* image data (format 17) inside the font file */
    uint32_t offset, length;
};

struct CbdtFont {
    const uint8_t* data;          /* the whole file (not owned) */
    size_t size;
    float ppem;                   /* size the bitmaps were drawn for */
    struct CbdtGroup* groups;
    uint32_t group_count;
    struct CbdtGlyph* glyphs;     /* by glyph id; length 0 = no picture */
    uint32_t glyph_count;
};

/* smallGlyphMetrics, in pixels at ppem. */
struct CbdtMetrics {
    int width, height;
    float bearing_x, bearing_y;
    int advance;
};

/* Reads a whole file into memory (free() it); NULL on failure. */
uint8_t* cbdt_read_file(const char* path, size_t* size);

/* Reads the tables; false if this is not a CBDT font. */
bool cbdt_parse(struct CbdtFont* f, const uint8_t* data, size_t size);
void cbdt_free(struct CbdtFont* f);

/* The picture for a code point, or NULL. */
const struct CbdtGlyph* cbdt_glyph(const struct CbdtFont* f, uint32_t cp);
void cbdt_metrics(const struct CbdtFont* f, const struct CbdtGlyph* g, struct CbdtMetrics* m);

/* The glyph's PNG scaled to w x h RGBA by area averaging (in premultiplied
 * alpha, so transparent edges do not turn dark). free() it; NULL on failure. */
unsigned char* cbdt_render(const struct CbdtFont* f, const struct CbdtGlyph* g, int w, int h);

#ifdef __cplusplus
}
#endif

#endif
