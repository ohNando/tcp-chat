// TEMPORARY, removed at the end of the C conversion: the old ui:: call
// style (std::string, references, default arguments) on top of the
// C-style ui.h, for the files that are not rewritten yet.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "ui.h"

inline ImU32 col(ImVec4 c) {
    return col(c, 1.0f);
}

inline float ui_text_width(Font f, std::string_view s) {
    return ui_text_width(f, s.data(), s.data() + s.size());
}

inline void ui_text(ImDrawList* dl, ImVec2 p, Font f, ImU32 color, std::string_view s) {
    ui_text(dl, p, f, color, s.data(), s.data() + s.size());
}

inline float ui_spaced(ImDrawList* dl, ImVec2 p, Font f, ImU32 color, std::string_view s, float spacing) {
    std::string t(s);
    return ui_spaced(dl, p, f, color, t.c_str(), spacing);
}

struct UiLineView {
    std::string_view text;
    float width;
};

inline std::vector<UiLineView> ui_wrap(Font f, std::string_view s, float width) {
    int n = ui_wrap(f, s.data(), s.data() + s.size(), width, nullptr, 0);
    std::vector<UiLine> lines(static_cast<size_t>(n));
    ui_wrap(f, s.data(), s.data() + s.size(), width, lines.data(), n);
    std::vector<UiLineView> out;
    for (const UiLine& l : lines) out.push_back({ std::string_view(l.text, static_cast<size_t>(l.len)), l.width });
    return out;
}

struct UiRunS {
    Font font;
    ImU32 color;
    std::string text;
};

inline ImVec2 ui_flow(ImDrawList* dl, ImVec2 p, const std::vector<UiRunS>& runs, float width, float line_h) {
    std::vector<UiRun> c;
    for (const UiRunS& r : runs) c.push_back({ r.font, r.color, r.text.c_str() });
    return ui_flow(dl, p, c.data(), static_cast<int>(c.size()), width, line_h);
}

inline ImU32 ui_name_color(const std::string& name, float alpha = 1.0f) {
    return ui_name_color(name.c_str(), alpha);
}

inline void ui_avatar(ImDrawList* dl, ImVec2 p, float size, const std::string& name, float alpha = 1.0f) {
    ui_avatar(dl, p, size, name.c_str(), alpha);
}

inline float ui_status(ImDrawList* dl, ImVec2 p, const Palette& pal, const ImVec4& dot, const std::string& s) {
    return ui_status(dl, p, &pal, dot, s.c_str());
}

inline bool ui_button(const char* label, const Palette& p, ButtonKind kind,
                      const ButtonOpts& o = ui_button_opts()) {
    return ui_button(label, &p, kind, &o);
}

inline bool ui_icon_button(const char* id, const char* glyph, const Palette& p, bool disabled = false,
                           float glyph_px = 0) {
    return ui_icon_button(id, glyph, &p, disabled, glyph_px);
}

inline bool ui_toggle(const char* id, bool* value, const Palette& p) {
    return ui_toggle(id, value, &p);
}

inline bool ui_segmented(const char* id, char* value, size_t cap, const char* const (*options)[2], int count,
                         const Palette& p) {
    return ui_segmented(id, value, cap, options, count, &p);
}

inline bool ui_input(const char* id, const char* hint, char* buf, size_t size, float width, const Palette& p,
                     bool pill, ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback cb = nullptr,
                     void* user = nullptr) {
    return ui_input(id, hint, buf, size, width, &p, pill, flags, cb, user);
}

inline void apply_style(const Palette& p, const Settings& s) {
    ui_apply_style(&p, &s);
}

inline bool draw_wallpaper(ImDrawList* dl, Wallpaper* wp, ImVec2 p0, ImVec2 p1, const Settings& s, const Palette& p,
                           bool effects = true, float rounding = 0) {
    return ui_wallpaper(dl, wp, p0, p1, &s, &p, effects, rounding);
}
