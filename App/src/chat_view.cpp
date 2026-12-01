#include "chat_view.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <langinfo.h>

#include "format.h"
#include "imgui_internal.h" // IM_PI
#include "ui_compat.h"


static constexpr uint64_t GROUP_GAP_MS = 5 * 60 * 1000; // groupMessages.js

/* ------------------------------------------------------------------ */
/* Dates                                                               */
/* ------------------------------------------------------------------ */

static struct tm local(uint64_t ms) {
    time_t t = static_cast<time_t>(ms / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm;
}

static int day_number(uint64_t ms) {
    struct tm tm = local(ms);
    return (tm.tm_year + 1900) * 1000 + tm.tm_yday;
}

std::string clock_text(uint64_t ms) {
    // 12-hour clock where the locale uses one (en_US: "%r"), like the browser.
    static const bool twelve = [] {
        const char* f = nl_langinfo(T_FMT);
        return std::strstr(f, "%r") || std::strstr(f, "%I") || std::strstr(f, "%p");
    }();
    struct tm tm = local(ms);
    char buf[16];
    std::strftime(buf, sizeof(buf), twelve ? "%I:%M %p" : "%H:%M", &tm);
    return buf;
}

std::string day_label(uint64_t ms) {
    uint64_t now = static_cast<uint64_t>(std::time(nullptr)) * 1000;
    if (day_number(ms) == day_number(now)) return "Today";
    if (day_number(ms) == day_number(now - 24ull * 3600 * 1000)) return "Yesterday";
    // { day: 'numeric', month: 'long', year only when not this year }
    struct tm tm = local(ms), today = local(now);
    bool us = std::strstr(nl_langinfo(D_FMT), "%m/%d") != nullptr; // month-first locales
    char buf[48];
    if (tm.tm_year == today.tm_year)
        std::strftime(buf, sizeof(buf), us ? "%B %-d" : "%-d %B", &tm);
    else
        std::strftime(buf, sizeof(buf), us ? "%B %-d, %Y" : "%-d %B %Y", &tm);
    return buf;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

namespace {

struct Ctx {
    ImDrawList* dl;
    const Palette& p;
    float x, width;    // content box of .messages-box
    bool compact, narrow;
    const ChatViewInput& in;
    ChatViewEvents ev;
    struct Link {
        ImVec2 a, b;
        std::string href;
    };
    std::vector<Link> links;   // clickable areas drawn this frame
    // CSS custom properties (index.css)
    float radius() const { return compact ? 12 : 16; }
    float pad_y() const { return compact ? 4 : 8; }
    float pad_x() const { return compact ? 10 : 12; }
    float group_gap() const { return compact ? 6 : 12; }
};

void advance(float h) {
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + h);
}

// .day-separator / .system-line: a centered pill.
void pill(Ctx& c, const std::string& text, const ImVec4& fg, bool day) {
    const float margin_top = day ? 10 : 4, margin_bottom = day ? 6 : 4;
    Font f = font(day ? fonts.semibold : fonts.regular, rem(0.78f));
    float max_w = c.width - 24;
    std::vector<UiLineView> lines = ui_wrap(f, text, max_w);
    float tw = 0;
    for (auto& l : lines) tw = std::max(tw, l.width);
    float w = tw + 24, h = lines.size() * font_line(f) + 6;

    float top = ImGui::GetCursorScreenPos().y + margin_top;
    ImVec2 a(std::round(c.x + (c.width - w) / 2), top), b(a.x + w, top + h);
    ui_shadow(c.dl, a, b, h / 2, 1, 2, 0.12f);
    c.dl->AddRectFilled(a, b, col(c.p.panel), h / 2);
    float y = top + 3;
    for (auto& l : lines) {
        ui_text(c.dl, ImVec2(a.x + 12 + (tw - l.width) / 2, y), f, col(fg), l.text);
        y += font_line(f);
    }
    advance(margin_top + h + margin_bottom);
}

/* ---------------- formatted text (web: .bubble-text) ---------------- */

struct Piece {
    size_t span;
    std::string text;   // with trailing spaces
    float x, w;         // w: visible width, code padding included
    float pad_l;
};
struct RichLine {
    std::vector<Piece> pieces;
    float width = 0;
};

// The parser's spans as strings, for the layout below.
struct Span {
    std::string text;
    bool bold = false, italic = false, code = false;
    std::string href; // set for links
};

std::vector<Span> parse_spans(const std::string& text) {
    static Formatted f; // large; one message at a time
    format_parse(text.data(), text.size(), &f);
    std::vector<Span> out;
    for (int i = 0; i < f.count; i++) {
        const FormatSpan& fs = f.spans[i];
        Span s;
        s.text.assign(f.text + fs.start, fs.len);
        s.bold = fs.bold, s.italic = fs.italic, s.code = fs.code;
        if (fs.link) s.href = s.text;
        out.push_back(s);
    }
    return out;
}

const float CODE_PAD = 5; // code { padding: 1px 5px }

Font span_font(const Span& s) {
    if (s.code) return font(fonts.mono, rem(1) * 0.88f);
    return font(s.bold ? fonts.bold : s.italic ? fonts.italic : fonts.regular, rem(1));
}

size_t utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
}

// Lays the spans out in lines no wider than max_w (0 = only at "\n"), like
// white-space: pre-wrap with overflow-wrap: anywhere.
std::vector<RichLine> layout(const std::vector<Span>& spans, float max_w) {
    std::vector<RichLine> lines(1);
    float x = 0;
    auto place = [&](size_t k, std::string tok, float pad_l, float pad_r) {
        Font f = span_font(spans[k]);
        std::string vis = tok;
        while (!vis.empty() && (vis.back() == ' ' || vis.back() == '\t')) vis.pop_back();
        float vw = ui_text_width(f, vis) + pad_l + pad_r;
        float fw = ui_text_width(f, tok) + pad_l + pad_r;
        if (max_w > 0 && x > 0 && x + vw > max_w) {
            lines.emplace_back();
            x = 0;
        }
        // A word longer than a whole line is broken anywhere.
        while (max_w > 0 && vw > max_w && !vis.empty()) {
            size_t n = 0;
            while (n < vis.size()) {
                size_t len = utf8_len(static_cast<unsigned char>(vis[n]));
                if (n > 0 && ui_text_width(f, std::string_view(vis).substr(0, n + len)) + pad_l > max_w) break;
                n += len;
            }
            std::string head = vis.substr(0, n);
            float hw = ui_text_width(f, head) + pad_l;
            lines.back().pieces.push_back({ k, head, x, hw, pad_l });
            lines.back().width = std::max(lines.back().width, x + hw);
            lines.emplace_back();
            x = 0;
            pad_l = 0;
            tok = tok.substr(n);
            vis = vis.substr(n);
            vw = ui_text_width(f, vis) + pad_r;
            fw = ui_text_width(f, tok) + pad_r;
        }
        lines.back().pieces.push_back({ k, tok, x, vw, pad_l });
        lines.back().width = std::max(lines.back().width, x + vw);
        x += fw;
    };
    for (size_t k = 0; k < spans.size(); k++) {
        const std::string& t = spans[k].text;
        const float pad = spans[k].code ? CODE_PAD : 0;
        size_t i = 0;
        bool first_tok = true;
        while (i < t.size()) {
            if (t[i] == '\n') {
                lines.emplace_back();
                x = 0;
                i++;
                continue;
            }
            // A word ends at a space, or after "/" and "-" where the browser
            // may also break (UAX #14: not inside "//", not before a digit).
            size_t j = i;
            while (j < t.size() && t[j] != ' ' && t[j] != '\t' && t[j] != '\n') {
                char ch = t[j++];
                if (j < t.size() && j - i > 1 && ((ch == '/' && t[j] != '/') || (ch == '-' && !std::isdigit(
                                                      static_cast<unsigned char>(t[j])))) &&
                    t[j] != ' ' && t[j] != '\n')
                    break;
            }
            while (j < t.size() && (t[j] == ' ' || t[j] == '\t')) j++;
            bool last_tok = j >= t.size();
            place(k, t.substr(i, j - i), first_tok ? pad : 0, last_tok ? pad : 0);
            first_tok = false;
            i = j;
        }
    }
    return lines;
}

// Draws laid-out lines from `top_left`; remembers link areas for clicks.
void draw_rich(Ctx& c, const std::vector<Span>& spans, const std::vector<RichLine>& lines, ImVec2 top_left,
               ImU32 color, float line_h) {
    float y = top_left.y;
    for (const RichLine& ln : lines) {
        for (const Piece& pc : ln.pieces) {
            const Span& s = spans[pc.span];
            Font f = span_font(s);
            f.lh = line_h / f.px; // one line box for all fonts
            float x = top_left.x + pc.x;
            std::string vis = pc.text;
            while (!vis.empty() && (vis.back() == ' ' || vis.back() == '\t')) vis.pop_back();
            if (s.code) {
                float h = f.px * 1.25f + 2;
                float cy = y + (line_h - h) / 2;
                c.dl->AddRectFilled(ImVec2(x, cy), ImVec2(x + pc.w, cy + h), IM_COL32(127, 127, 127, 46), 5);
            }
            ui_text(c.dl, ImVec2(x + pc.pad_l, y), f, color, pc.text);
            if (!s.href.empty()) {
                // text-decoration: underline; text-underline-offset: 2px
                float tw = ui_text_width(f, vis);
                float size = f.px * UI_EM;
                float base = y + (line_h - size) / 2 + size * 0.785f;
                c.dl->AddLine(ImVec2(x, base + 2), ImVec2(x + tw, base + 2), color, 1.0f);
                c.links.push_back({ ImVec2(x, y), ImVec2(x + tw, y + line_h), s.href });
            }
        }
        y += line_h;
    }
}

// Text shortened with "…" to fit `width`.
std::string ellipsize(const Font& f, const std::string& text, float width) {
    if (ui_text_width(f, text) <= width) return text;
    std::string out = text;
    while (!out.empty()) {
        size_t n = out.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(out[n]) & 0xC0) == 0x80) n--; // whole characters
        out.resize(n);
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (ui_text_width(f, out + "…") <= width) break;
    }
    return out + "…";
}

// Whitespace collapsed to single spaces (the web's oneLine()).
std::string one_line(const std::string& s) {
    std::string out;
    for (char ch : s) {
        bool space = ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r';
        if (space) {
            if (!out.empty() && out.back() != ' ') out += ' ';
        } else {
            out += ch;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// .bubble-quote: margin 2px 0 4px, padding 3px 8px, a 3px left border.
const float QUOTE_EXTRA = 3 + 8 + 8;
Font quote_name_font() { return font_lh(fonts.bold, rem(0.82f), 1.35f); }
Font quote_text_font() { return font_lh(fonts.regular, rem(0.82f), 1.35f); }

// The quote's text lines at a content width: at most two, the second one
// ending in "…" when cut (-webkit-line-clamp: 2).
std::vector<std::string> quote_lines(const std::string& text, float width) {
    Font f = quote_text_font();
    const std::string flat = one_line(text); // the lines below point into it
    std::vector<UiLineView> wrapped = ui_wrap(f, flat, width);
    std::vector<std::string> out;
    for (size_t i = 0; i < wrapped.size() && i < 2; i++) out.emplace_back(wrapped[i].text);
    if (wrapped.size() > 2) {
        // Everything after the first line, cut to one line.
        std::string second(wrapped[1].text);
        for (size_t i = 2; i < wrapped.size(); i++) second += " " + std::string(wrapped[i].text);
        out[1] = ellipsize(f, second, width);
    }
    if (out.empty()) out.emplace_back("");
    return out;
}

// .reaction chips: 0.8rem, weight 500, padding 1px 8px, 1px border.
Font chip_font() { return font_lh(fonts.medium, rem(0.8f), 1.6f); }
float chip_height() { return font_line(chip_font()) + 2 + 2; }
std::string chip_label(const Reaction& r) { return std::string(r.emoji) + " " + std::to_string(r.count); }
float chip_width(const Reaction& r) { return ui_text_width(chip_font(), chip_label(r)) + 16 + 2; }

struct ChipRow {
    std::vector<size_t> chips;
    float width = 0;
};
// Chips flow in rows no wider than max_w (flex-wrap, gap 4px).
std::vector<ChipRow> chip_rows(const Reaction* list, int count, float max_w) {
    std::vector<ChipRow> rows(1);
    for (int i = 0; i < count; i++) {
        float w = chip_width(list[i]);
        ChipRow& r = rows.back();
        if (!r.chips.empty() && r.width + 4 + w > max_w) rows.emplace_back();
        ChipRow& cur = rows.back();
        cur.width += (cur.chips.empty() ? 0 : 4) + w;
        cur.chips.push_back(i);
    }
    return rows;
}

// "↩" drawn as lines: the browser takes it from a symbol font, where it is a
// thin arrow; Noto Sans has no such glyph and the emoji font's one is a blue
// box. Measured from the web client's rendering.
void reply_arrow(ImDrawList* dl, ImVec2 c, ImU32 color) {
    const float t = 1.5f;
    dl->PathArcTo(ImVec2(c.x + 4, c.y - 2), 3, -IM_PI / 2, IM_PI / 2, 12); // the hook on the right
    dl->PathLineTo(ImVec2(c.x - 6.5f, c.y + 1));                           // the shaft
    dl->PathStroke(color, 0, t);
    dl->AddLine(ImVec2(c.x - 6.5f, c.y + 1), ImVec2(c.x - 3, c.y - 2.5f), color, t); // the head
    dl->AddLine(ImVec2(c.x - 6.5f, c.y + 1), ImVec2(c.x - 3, c.y + 4.5f), color, t);
}

// A 28px round button with a glyph (.msg-actions button.icon).
bool action_button(Ctx& c, const char* id, ImVec2 at, const char* glyph, float alpha) {
    const float d = 28;
    ImGui::SetCursorScreenPos(at);
    bool clicked = ImGui::InvisibleButton(id, ImVec2(d, d));
    bool hovered = ImGui::IsItemHovered();
    ImVec2 center(at.x + d / 2, at.y + d / 2);
    if (!hovered) {
        c.dl->AddCircleFilled(ImVec2(center.x, center.y + 1), d / 2 + 0.5f, IM_COL32(0, 0, 0, (int)(38 * alpha)), 32);
        c.dl->AddCircleFilled(center, d / 2, col(c.p.panel, alpha), 32);
    } else {
        c.dl->AddCircleFilled(center, d / 2, col(c.p.accent_soft, alpha), 32);
    }
    ImU32 fg = col(hovered ? c.p.text : c.p.muted, alpha);
    if (std::strcmp(glyph, "↩") == 0) {
        reply_arrow(c.dl, center, fg);
    } else {
        Font f = font_lh(fonts.regular, rem(0.95f), 1.0f);
        float w = ui_text_width(f, glyph);
        ui_text(c.dl, ImVec2(center.x - w / 2, center.y - font_line(f) / 2), f, fg, glyph);
    }
    return clicked;
}

void bubble(Ctx& c, const ChatLine& l, bool first) {
    const float alpha = l.history ? 0.6f : 1.0f; // .msg-row.history
    const bool dm = l.kind == LINE_DM;
    const bool own = l.own;
    // Replies and reactions need a stored room message.
    const bool actionable = !dm && l.id > 0;
    const float avatar = 34, gap = 8, actions_w = 28 + 2 + 28;
    const float px = c.pad_x(), py = c.pad_y();

    Font body = font(fonts.regular, rem(1));
    Font name_f = font(fonts.bold, rem(0.82f));
    Font dm_f = font(fonts.bold, rem(0.75f));
    Font time_f = font_lh(fonts.regular, rem(0.68f), 1.0f);

    std::string label;
    if (dm) label = std::string("🔒 Private ") + (own ? "to " : "from ") + (own ? l.to : l.name);
    bool show_name = first && !own && !dm;
    std::string time = clock_text(l.timestamp);
    float time_w = ui_text_width(time_f, time);
    const float time_gap = 10; // margin-left of the floated time

    // .msg-col: max-width min(70%, 560px) of the row; the avatar column and
    // the (invisible until hovered) action buttons take room too.
    float row_avail = c.width - (own ? 0 : avatar + gap) - (actionable ? gap + actions_w : 0);
    float max_outer = std::min({ c.width * (c.narrow ? 0.85f : 0.70f), 560.0f, row_avail });
    float max_inner = max_outer - 2 * px;

    // Shrink-to-fit: as wide as the content on one line, at most max_inner.
    std::vector<Span> spans = parse_spans(l.text);
    if (spans.empty()) {
        Span blank;
        blank.text = " ";
        spans.push_back(blank);
    }
    const bool quoted = l.reply_to != 0;
    const std::string quote_name = l.reply_name[0] ? l.reply_name : "Deleted message";
    std::vector<RichLine> one = layout(spans, 0);
    float content = 0;
    for (auto& ln : one) content = std::max(content, ln.width);
    content = std::max(content, one.back().width + time_gap + time_w);
    if (show_name) content = std::max(content, ui_text_width(name_f, l.name));
    if (dm) content = std::max(content, ui_text_width(dm_f, label));
    if (quoted) // the quote is width: 100%, so its one-line width counts
        content = std::max(content, QUOTE_EXTRA + std::max(ui_text_width(quote_name_font(), quote_name),
                                                            ui_text_width(quote_text_font(), one_line(l.reply_text))));
    float inner_w = std::min(content, max_inner);
    std::vector<RichLine> lines = content <= max_inner ? one : layout(spans, inner_w);

    std::vector<std::string> qlines;
    float quote_h = 0;
    if (quoted) {
        // +0.5: the box is exactly as wide as the text; rounding must not wrap it.
        qlines = quote_lines(l.reply_text, inner_w - QUOTE_EXTRA + 0.5f);
        quote_h = 2 + 3 + font_line(quote_name_font()) + qlines.size() * font_line(quote_text_font()) + 3 + 4;
    }

    // The time floats right on the last line when it fits, else below it.
    bool time_inline = lines.back().width + time_gap + time_w <= inner_w + 0.5f;
    float label_h = show_name ? font_line(name_f) + 1 : dm ? font_line(dm_f) + 2 : 0;
    float text_h = lines.size() * font_line(body);
    float float_bottom = (time_inline ? text_h - font_line(body) : text_h) + 6 + time_f.px - 4;
    float inner_h = label_h + quote_h + std::max(text_h, float_bottom);
    float bw = inner_w + 2 * px, bh = inner_h + 2 * py;

    // Reactions under the bubble, in the same column.
    const Reactions* found = actionable ? chat_client_reactions(c.in.client, l.id) : nullptr;
    const Reaction* reacts = found ? found->list : nullptr;
    const int react_count = found ? found->count : 0;
    std::vector<ChipRow> rows;
    float chips_w = 0, chips_h = 0;
    if (react_count) {
        rows = chip_rows(reacts, react_count, max_outer);
        for (auto& r : rows) chips_w = std::max(chips_w, r.width);
        chips_h = 3 + rows.size() * chip_height() + (rows.size() - 1) * 4;
    }
    float col_w = std::max(bw, chips_w), col_h = bh + chips_h;

    ImVec2 cur = ImGui::GetCursorScreenPos();
    float top = std::round(cur.y + (first ? c.group_gap() : 2));
    float col_x = own ? c.x + c.width - col_w : c.x + avatar + gap;
    float bx = own ? c.x + c.width - bw : col_x;
    ImVec2 a(std::round(bx), top), b(a.x + bw, a.y + bh);
    float row_h = std::max(first && !own ? avatar : 0.0f, col_h);

    ImVec4 fill = own ? c.p.own_bubble : c.p.other_bubble;
    ImVec4 fg = own ? c.p.own_text : c.p.other_text;
    if (dm && own) { // .msg-row.own .bubble.dm
        fill = c.p.dm;
        fg = ImVec4(1, 1, 1, 1);
    }

    // First bubble of a group: a 4px corner toward the sender plus a tail.
    const float r = c.radius();
    bool tail = first && !dm;
    float tl = r, tr = r;
    if (first && !own) tl = 4;
    if (first && own) tr = 4;

    // box-shadow: 0 1px 1.5px rgba(0, 0, 0, 0.15)
    ui_shadow(c.dl, a, b, r, 1, 1.5f, 0.15f * alpha);
    ui_rounded_rect(c.dl, a, b, col(fill, alpha), tl, tr, r, r);
    if (tail) {
        if (own)
            c.dl->AddTriangleFilled(ImVec2(b.x - 4, a.y), ImVec2(b.x + 6, a.y), ImVec2(b.x - 4, a.y + 12),
                                    col(fill, alpha));
        else
            c.dl->AddTriangleFilled(ImVec2(a.x + 4, a.y), ImVec2(a.x - 6, a.y), ImVec2(a.x + 4, a.y + 12),
                                    col(fill, alpha));
    }
    if (dm && !own) // outline: 2px solid var(--dm); outline-offset: -2px
        c.dl->AddRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), col(c.p.dm, alpha), r - 1, 0, 2.0f);

    // A quote that was clicked brings its message here, then flashes it.
    if (c.in.scroll_to && l.id == c.in.scroll_to) {
        float local = a.y - ImGui::GetWindowPos().y + ImGui::GetScrollY();
        ImGui::SetScrollY(std::max(0.0f, local - (ImGui::GetWindowHeight() - bh) / 2));
        c.ev.scrolled = true;
    }
    if (c.in.flash && l.id == c.in.flash) {
        float t = static_cast<float>(ImGui::GetTime() - c.in.flash_since) / 1.2f;
        if (t >= 0 && t < 1)
            c.dl->AddRect(ImVec2(a.x - 1.5f, a.y - 1.5f), ImVec2(b.x + 1.5f, b.y + 1.5f), col(c.p.accent, 1 - t),
                          r + 1.5f, 0, 3.0f);
    }

    ImGui::PushID(static_cast<int>(l.id ^ (l.id >> 32)));
    float tx = a.x + px, ty = a.y + py;
    if (show_name) {
        ui_text(c.dl, ImVec2(tx, ty), name_f, ui_name_color(l.name, alpha), l.name);
        ty += label_h;
    } else if (dm) {
        ui_text(c.dl, ImVec2(tx, ty), dm_f, col(fg, 0.9f * alpha), label);
        ty += label_h;
    }
    if (quoted) {
        ImVec2 qa(tx, ty + 2), qb(tx + inner_w, ty + quote_h - 4);
        ImGui::SetCursorScreenPos(qa);
        bool clicked = ImGui::InvisibleButton("##quote", ImVec2(qb.x - qa.x, qb.y - qa.y)) && c.in.interactive;
        bool hovered = ImGui::IsItemHovered() && c.in.interactive;
        if (clicked) c.ev.show_id = l.reply_to;
        ImU32 accent = own ? col(fg, alpha) : ui_name_color(quote_name, alpha);
        c.dl->AddRectFilled(qa, qb, IM_COL32(0, 0, 0, static_cast<int>(255 * (hovered ? 0.18f : 0.12f) * alpha)), 4);
        c.dl->AddRectFilled(qa, ImVec2(qa.x + 3, qb.y), accent, 4, ImDrawFlags_RoundCornersLeft);
        float qx = qa.x + 3 + 8, qy = qa.y + 3;
        ui_text(c.dl, ImVec2(qx, qy), quote_name_font(), accent, quote_name);
        qy += font_line(quote_name_font());
        for (const std::string& ql : qlines) {
            ui_text(c.dl, ImVec2(qx, qy), quote_text_font(), col(fg, 0.85f * alpha), ql);
            qy += font_line(quote_text_font());
        }
        ty += quote_h;
    }
    draw_rich(c, spans, lines, ImVec2(tx, ty), col(fg, alpha), font_line(body));
    ty += lines.size() * font_line(body);
    // .bubble-time: float right, margin-top 6px, line-height 1, opacity .7
    float time_top = (time_inline ? ty - font_line(body) : ty) + 6;
    ui_text(c.dl, ImVec2(a.x + px + inner_w - time_w, time_top), time_f, col(fg, 0.7f * alpha), time);

    // Reaction chips: ours are outlined in the accent color; a click toggles.
    if (!rows.empty()) {
        Font cf = chip_font();
        float y = b.y + 3;
        for (const ChipRow& row : rows) {
            // The block is right-aligned for own messages; chips flow from its left.
            float x = own ? c.x + c.width - chips_w : col_x;
            for (size_t i : row.chips) {
                const Reaction& rc = reacts[i];
                bool mine = false;
                for (int k = 0; k < rc.shown; k++) mine |= !std::strcmp(rc.names[k], c.in.me);
                float w = chip_width(rc), h = chip_height();
                ImVec2 ca(x, y), cb(x + w, y + h);
                ImGui::SetCursorScreenPos(ca);
                ImGui::PushID(rc.emoji);
                bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, h)) && c.in.interactive;
                bool hovered = ImGui::IsItemHovered() && c.in.interactive;
                ImGui::PopID();
                if (hovered) {
                    std::string who;
                    for (int k = 0; k < rc.shown; k++) who += std::string(who.empty() ? "" : ", ") + rc.names[k];
                    int more = rc.count - rc.shown;
                    if (more > 0) who += " and " + std::to_string(more) + " more";
                    ImGui::SetTooltip("%s", who.c_str());
                }
                if (clicked) {
                    c.ev.toggle_id = l.id;
                    c.ev.toggle_emoji = rc.emoji;
                    c.ev.toggle_on = !mine;
                }
                ImVec4 bg = (mine || hovered) ? c.p.accent_soft : c.p.panel;
                c.dl->AddRectFilled(ca, cb, col(bg, alpha), h / 2);
                c.dl->AddRect(ca, cb, col(mine ? c.p.accent : c.p.border, alpha), h / 2);
                ui_text(c.dl, ImVec2(x + 9, y + 1), cf, col(c.p.text, alpha), chip_label(rc));
                x += w + 4;
            }
            y += chip_height() + 4;
        }
    }

    if (first && !own) ui_avatar(c.dl, ImVec2(c.x, a.y), avatar, l.name, alpha);

    // ↩ and 😊 beside the column while the pointer is over the row (or its
    // reaction menu is open), vertically centered on the row.
    if (actionable) {
        ImVec2 ra(c.x, top), rb(c.x + c.width, top + row_h);
        bool over = c.in.interactive && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                    ImGui::IsMouseHoveringRect(ra, rb, false);
        bool open = c.in.menu_open == l.id;
        float ax = own ? col_x - gap - actions_w : col_x + col_w + gap;
        float ay = std::round(top + (row_h - 28) / 2);
        if (over || open) {
            if (action_button(c, "##reply", ImVec2(ax, ay), "↩", alpha)) c.ev.reply = &l;
            if (action_button(c, "##react", ImVec2(ax + 30, ay), "😊", alpha)) c.ev.react_menu = l.id;
        }
        if (open) {
            c.ev.menu_visible = true;
            c.ev.menu_min = ImVec2(ax, ay);
            c.ev.menu_max = ImVec2(ax + actions_w, ay + 28);
            c.ev.menu_left = own;
        }
    }
    ImGui::PopID();

    ImGui::SetCursorScreenPos(cur);
    advance(top + row_h - cur.y);
}

// .history-top: a "Load earlier messages" link or "This is the beginning
// of the chat", centered, margin 2px 0 6px.
bool history_top(Ctx& c, HistoryTop top) {
    if (top == HistoryTop::None) return false;
    advance(2);
    ImVec2 cur = ImGui::GetCursorScreenPos();
    bool clicked = false;
    float h;
    if (top == HistoryTop::Beginning) {
        Font f = font(fonts.regular, rem(0.78f));
        const char* t = "This is the beginning of the chat";
        float w = ui_text_width(f, t);
        h = font_line(f) + 6;
        ui_text(c.dl, ImVec2(std::round(c.x + (c.width - w) / 2), cur.y + 3), f, col(c.p.muted), t);
    } else {
        Font f = font(fonts.medium, rem(0.8f));
        const char* t = top == HistoryTop::Loading ? "Loading…" : "Load earlier messages";
        float w = ui_text_width(f, t) + 20;
        h = font_line(f) + 8;
        ImVec2 a(std::round(c.x + (c.width - w) / 2), cur.y), b(a.x + w, a.y + h);
        ImGui::SetCursorScreenPos(a);
        clicked = ImGui::InvisibleButton("##older", ImVec2(w, h)) && top == HistoryTop::Load;
        ui_shadow(c.dl, a, b, h / 2, 1, 2, 0.12f);
        c.dl->AddRectFilled(a, b, col(c.p.panel), h / 2);
        ui_text(c.dl, ImVec2(a.x + 10, a.y + 4), f, col(top == HistoryTop::Load ? c.p.accent : c.p.muted), t);
        ImGui::SetCursorScreenPos(cur);
    }
    advance(h + 6);
    return clicked;
}

bool same_lane(const ChatLine& a, const ChatLine& b) {
    return a.kind == b.kind && !std::strcmp(a.name, b.name) && (a.kind != LINE_DM || !std::strcmp(a.to, b.to)) &&
           a.history == b.history && b.timestamp - a.timestamp <= GROUP_GAP_MS;
}

} // namespace

ChatViewEvents draw_chat_view(const ChatViewInput& in, const Palette& p, bool compact, bool narrow) {
    ImVec2 start = ImGui::GetCursorScreenPos();
    Ctx c{ ImGui::GetWindowDrawList(), p, start.x, ImGui::GetContentRegionAvail().x, compact, narrow, in, {}, {} };

    advance(12); // .messages-box padding-top
    c.ev.load_older = history_top(c, in.top);
    int last_day = -1;
    const ChatLine* prev = nullptr; // previous bubble, if the previous item was one
    for (int i = 0; i < in.client->line_count; i++) {
        const ChatLine& l = in.client->lines[i];
        int day = day_number(l.timestamp);
        if (day != last_day) {
            pill(c, day_label(l.timestamp), p.muted, true);
            last_day = day;
            prev = nullptr;
        }
        switch (l.kind) {
            case LINE_SYSTEM:
                pill(c, l.text, p.muted, false);
                prev = nullptr;
                break;
            case LINE_ERROR:
                pill(c, l.text, p.danger, false);
                prev = nullptr;
                break;
            case LINE_CHAT:
            case LINE_DM: {
                bool first = !(prev && same_lane(*prev, l));
                bubble(c, l, first);
                prev = &l;
                break;
            }
        }
    }
    advance(8); // padding-bottom
    ImGui::Dummy(ImVec2(c.width, 0));

    // Links: hand cursor on hover, open in the browser on click.
    if (in.interactive && ImGui::IsWindowHovered())
        for (const Ctx::Link& lk : c.links)
            if (ImGui::IsMouseHoveringRect(lk.a, lk.b)) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%s", lk.href.c_str());
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) open_link(lk.href.c_str());
            }
    return c.ev;
}
