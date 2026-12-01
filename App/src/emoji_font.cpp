/* Color emoji for Dear ImGui without FreeType: an ImFontLoader on top of
 * emoji_cbdt.c. C++ only because ImGui is; written like C. */
#include "emoji_font.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "emoji_cbdt.h"
#include "imgui_internal.h"

/* Main font's ImGui size per CSS em; one value for the whole app. */
static float g_em_ratio = 1.0f;

/* What each merged copy of the font keeps (ImFontConfig::FontLoaderData). */
struct EmojiSource {
    struct CbdtFont font;
    float em_ratio;
};

/* Joiners and variation selectors have no picture: draw them as nothing
 * (an unknown glyph would show "?"). */
static bool invisible(ImWchar cp) {
    return cp == 0x200D || cp == 0xFE0E || cp == 0xFE0F;
}

/* ------------------------------------------------------------------ */
/* ImFontLoader callbacks                                              */
/* ------------------------------------------------------------------ */

static bool src_init(ImFontAtlas* atlas, ImFontConfig* src) {
    (void)atlas;
    struct EmojiSource* s = (struct EmojiSource*)calloc(1, sizeof(*s));
    if (!s) return false;
    s->em_ratio = g_em_ratio;
    if (!cbdt_parse(&s->font, (const uint8_t*)src->FontData, (size_t)src->FontDataSize)) {
        free(s);
        return false;
    }
    src->FontLoaderData = s;
    return true;
}

static void src_destroy(ImFontAtlas* atlas, ImFontConfig* src) {
    (void)atlas;
    struct EmojiSource* s = (struct EmojiSource*)src->FontLoaderData;
    if (s) cbdt_free(&s->font);
    free(s);
    src->FontLoaderData = NULL;
}

static bool contains(ImFontAtlas* atlas, ImFontConfig* src, ImWchar cp) {
    (void)atlas;
    const struct EmojiSource* s = (const struct EmojiSource*)src->FontLoaderData;
    return invisible(cp) || cbdt_glyph(&s->font, cp) != NULL;
}

static bool baked_init(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* data) {
    (void)atlas, (void)src, (void)baked, (void)data;
    return true;
}

static bool load_glyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* data, ImWchar cp,
                       ImFontGlyph* out, float* out_advance_x) {
    (void)data;
    const struct EmojiSource* s = (const struct EmojiSource*)src->FontLoaderData;
    if (invisible(cp)) {
        if (out_advance_x) {
            *out_advance_x = 0;
        } else {
            out->Codepoint = cp;
            out->AdvanceX = 0;
            out->Visible = false;
        }
        return true;
    }
    const struct CbdtGlyph* g = cbdt_glyph(&s->font, cp);
    if (!g) return false;

    struct CbdtMetrics m;
    cbdt_metrics(&s->font, g, &m);
    const float em = baked->Size / s->em_ratio; /* CSS em in pixels */
    const float k = em / s->font.ppem;
    const float advance = m.advance * k;
    if (out_advance_x) {
        *out_advance_x = advance;
        return true;
    }

    out->Codepoint = cp;
    out->AdvanceX = advance;
    const float density = src->RasterizerDensity * baked->RasterizerDensity;
    int w = (int)lroundf(m.width * k * density), h = (int)lroundf(m.height * k * density);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    unsigned char* px = cbdt_render(&s->font, g, w, h);
    if (!px) return false;

    ImFontAtlasRectId id = ImFontAtlasPackAddRect(atlas, w, h);
    if (id == ImFontAtlasRectId_Invalid) {
        free(px);
        return false;
    }
    ImTextureRect* r = ImFontAtlasPackGetRect(atlas, id);
    const float x0 = m.bearing_x * k, y0 = IM_ROUND(baked->Ascent) - m.bearing_y * k;
    out->X0 = x0;
    out->Y0 = y0;
    out->X1 = x0 + w / density;
    out->Y1 = y0 + h / density;
    out->Visible = true;
    out->Colored = true;
    out->PackId = id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, r, px, ImTextureFormat_RGBA32, w * 4);
    free(px);
    return true;
}

static const ImFontLoader* loader(void) {
    static ImFontLoader l;
    l.Name = "cbdt-color-emoji";
    l.FontSrcInit = src_init;
    l.FontSrcDestroy = src_destroy;
    l.FontSrcContainsGlyph = contains;
    l.FontBakedInit = baked_init;
    l.FontBakedLoadGlyph = load_glyph;
    return &l;
}

bool merge_color_emoji(const char* path, float size, float em_ratio) {
    g_em_ratio = em_ratio;
    /* The file stays in memory for the whole run; all merged copies share it. */
    static uint8_t* file = NULL;
    static size_t file_size = 0;
    if (!file) {
        file = cbdt_read_file(path, &file_size);
        struct CbdtFont probe;
        if (!file || !cbdt_parse(&probe, file, file_size)) {
            free(file);
            file = NULL;
            return false;
        }
        cbdt_free(&probe);
    }
    ImFontConfig cfg;
    cfg.FontData = file;
    cfg.FontDataSize = (int)file_size;
    cfg.FontDataOwnedByAtlas = false;
    cfg.MergeMode = true;
    cfg.SizePixels = size;
    cfg.FontLoader = loader();
    snprintf(cfg.Name, sizeof(cfg.Name), "Noto Color Emoji");
    return ImGui::GetIO().Fonts->AddFont(&cfg) != NULL;
}
