/* An RGBA color with 0..1 channels. The C side of the app uses it where the
 * ImGui side uses ImVec4; imconfig_app.h lets the two convert. */
#ifndef COLOR_H
#define COLOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct Color {
    float r, g, b, a;
};

/* 0xRRGGBB to an opaque color, and back (channels rounded and clamped). */
struct Color rgb_color(int32_t rgb);
int32_t color_rgb(struct Color c);
struct Color with_alpha(struct Color c, float a);

#ifdef __cplusplus
}
#endif

#endif
