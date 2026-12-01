// Dear ImGui configuration for the desktop app (IMGUI_USER_CONFIG): lets
// ImVec4 and the C code's struct Color convert into each other, so palettes
// written in C can be passed straight to ImGui.
#pragma once

#include "color.h"

#define IM_VEC4_CLASS_EXTRA                                                         \
    constexpr ImVec4(const Color& c) : x(c.r), y(c.g), z(c.b), w(c.a) {}          \
    operator Color() const { return Color{ x, y, z, w }; }
