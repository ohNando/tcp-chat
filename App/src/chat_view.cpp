#include "chat_view.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <langinfo.h>

#include "format.h"
#include "ui.h"

using ui::Font;
using ui::col;
using ui::fonts;
using ui::rem;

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
    Font f{ day ? fonts.semibold : fonts.regular, rem(0.78f) };
    float max_w = c.width - 24;
    std::vector<ui::Line> lines = ui::wrap(f, text, max_w);
    float tw = 0;
    for (auto& l : lines) tw = std::max(tw, l.width);
    float w = tw + 24, h = lines.size() * f.line() + 6;

    float top = ImGui::GetCursorScreenPos().y + margin_top;
    ImVec2 a(std::round(c.x + (c.width - w) / 2), top), b(a.x + w, top + h);
    ui::shadow(c.dl, a, b, h / 2, 1, 2, 0.12f);
    c.dl->AddRectFilled(a, b, col(c.p.panel), h / 2);
    float y = top + 3;
    for (auto& l : lines) {
        ui::text(c.dl, ImVec2(a.x + 12 + (tw - l.width) / 2, y), f, col(fg), l.text);
        y += f.line();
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

const float CODE_PAD = 5; // code { padding: 1px 5px }

Font span_font(const FormatSpan& s) {
    if (s.code) return Font{ fonts.mono, rem(1) * 0.88f };
    return Font{ s.bold ? fonts.bold : s.italic ? fonts.italic : fonts.regular, rem(1) };
}

size_t utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
}

// Lays the spans out in lines no wider than max_w (0 = only at "\n"), like
// white-space: pre-wrap with overflow-wrap: anywhere.
std::vector<RichLine> layout(const std::vector<FormatSpan>& spans, float max_w) {
    std::vector<RichLine> lines(1);
    float x = 0;
    auto place = [&](size_t k, std::string tok, float pad_l, float pad_r) {
        Font f = span_font(spans[k]);
        std::string vis = tok;
        while (!vis.empty() && (vis.back() == ' ' || vis.back() == '\t')) vis.pop_back();
        float vw = ui::text_width(f, vis) + pad_l + pad_r;
        float fw = ui::text_width(f, tok) + pad_l + pad_r;
        if (max_w > 0 && x > 0 && x + vw > max_w) {
            lines.emplace_back();
            x = 0;
        }
        // A word longer than a whole line is broken anywhere.
        while (max_w > 0 && vw > max_w && !vis.empty()) {
            size_t n = 0;
            while (n < vis.size()) {
                size_t len = utf8_len(static_cast<unsigned char>(vis[n]));
                if (n > 0 && ui::text_width(f, std::string_view(vis).substr(0, n + len)) + pad_l > max_w) break;
                n += len;
            }
            std::string head = vis.substr(0, n);
            float hw = ui::text_width(f, head) + pad_l;
            lines.back().pieces.push_back({ k, head, x, hw, pad_l });
            lines.back().width = std::max(lines.back().width, x + hw);
            lines.emplace_back();
            x = 0;
            pad_l = 0;
            tok = tok.substr(n);
            vis = vis.substr(n);
            vw = ui::text_width(f, vis) + pad_r;
            fw = ui::text_width(f, tok) + pad_r;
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
void draw_rich(Ctx& c, const std::vector<FormatSpan>& spans, const std::vector<RichLine>& lines, ImVec2 top_left,
               ImU32 color, float line_h) {
    float y = top_left.y;
    for (const RichLine& ln : lines) {
        for (const Piece& pc : ln.pieces) {
            const FormatSpan& s = spans[pc.span];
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
            ui::text(c.dl, ImVec2(x + pc.pad_l, y), f, color, pc.text);
            if (!s.href.empty()) {
                // text-decoration: underline; text-underline-offset: 2px
                float tw = ui::text_width(f, vis);
                float size = f.px * ui::EM;
                float base = y + (line_h - size) / 2 + size * 0.785f;
                c.dl->AddLine(ImVec2(x, base + 2), ImVec2(x + tw, base + 2), color, 1.0f);
                c.links.push_back({ ImVec2(x, y), ImVec2(x + tw, y + line_h), s.href });
            }
        }
        y += line_h;
    }
}

void bubble(Ctx& c, const ChatLine& l, bool first) {
    const float alpha = l.history ? 0.6f : 1.0f; // .msg-row.history
    const bool dm = l.kind == ChatLine::Dm;
    const bool own = l.own;
    const float avatar = 34, gap = 8;
    const float px = c.pad_x(), py = c.pad_y();

    Font body{ fonts.regular, rem(1) };
    Font name_f{ fonts.bold, rem(0.82f) };
    Font dm_f{ fonts.bold, rem(0.75f) };
    Font time_f{ fonts.regular, rem(0.68f), 1.0f };

    std::string label;
    if (dm) label = std::string("🔒 Private ") + (own ? "to " + l.to : "from " + l.name);
    bool show_name = first && !own && !dm;
    std::string time = clock_text(l.timestamp);
    float time_w = ui::text_width(time_f, time);
    const float time_gap = 10; // margin-left of the floated time

    // max-width: min(70%, 560px) of the row; the avatar column takes room too.
    float row_avail = c.width - (own ? 0 : avatar + gap);
    float max_outer = std::min({ c.width * (c.narrow ? 0.85f : 0.70f), 560.0f, row_avail });
    float max_inner = max_outer - 2 * px;

    // Shrink-to-fit: as wide as the content on one line, at most max_inner.
    std::vector<FormatSpan> spans = parse_formatting(l.text);
    if (spans.empty()) {
        FormatSpan blank;
        blank.text = " ";
        spans.push_back(blank);
    }
    std::vector<RichLine> one = layout(spans, 0);
    float content = 0;
    for (auto& ln : one) content = std::max(content, ln.width);
    content = std::max(content, one.back().width + time_gap + time_w);
    if (show_name) content = std::max(content, ui::text_width(name_f, l.name));
    if (dm) content = std::max(content, ui::text_width(dm_f, label));
    float inner_w = std::min(content, max_inner);
    std::vector<RichLine> lines = content <= max_inner ? one : layout(spans, inner_w);

    // The time floats right on the last line when it fits, else below it.
    bool time_inline = lines.back().width + time_gap + time_w <= inner_w + 0.5f;
    float label_h = show_name ? name_f.line() + 1 : dm ? dm_f.line() + 2 : 0;
    float text_h = lines.size() * body.line();
    float float_bottom = (time_inline ? text_h - body.line() : text_h) + 6 + time_f.px - 4;
    float inner_h = label_h + std::max(text_h, float_bottom);
    float bw = inner_w + 2 * px, bh = inner_h + 2 * py;

    ImVec2 cur = ImGui::GetCursorScreenPos();
    float top = cur.y + (first ? c.group_gap() : 2);
    float bx = own ? c.x + c.width - bw : c.x + avatar + gap;
    ImVec2 a(std::round(bx), std::round(top)), b(a.x + bw, a.y + bh);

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
    ui::shadow(c.dl, a, b, r, 1, 1.5f, 0.15f * alpha);
    ui::rounded_rect(c.dl, a, b, col(fill, alpha), tl, tr, r, r);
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

    float tx = a.x + px, ty = a.y + py;
    if (show_name) {
        ui::text(c.dl, ImVec2(tx, ty), name_f, ui::name_color(l.name, alpha), l.name);
        ty += label_h;
    } else if (dm) {
        ui::text(c.dl, ImVec2(tx, ty), dm_f, col(fg, 0.9f * alpha), label);
        ty += label_h;
    }
    draw_rich(c, spans, lines, ImVec2(tx, ty), col(fg, alpha), body.line());
    ty += lines.size() * body.line();
    // .bubble-time: float right, margin-top 6px, line-height 1, opacity .7
    float time_top = (time_inline ? ty - body.line() : ty) + 6;
    ui::text(c.dl, ImVec2(a.x + px + inner_w - time_w, time_top), time_f, col(fg, 0.7f * alpha), time);

    if (first && !own) ui::avatar(c.dl, ImVec2(c.x, a.y), avatar, l.name, alpha);

    advance(b.y - cur.y);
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
        Font f{ fonts.regular, rem(0.78f) };
        const char* t = "This is the beginning of the chat";
        float w = ui::text_width(f, t);
        h = f.line() + 6;
        ui::text(c.dl, ImVec2(std::round(c.x + (c.width - w) / 2), cur.y + 3), f, col(c.p.muted), t);
    } else {
        Font f{ fonts.medium, rem(0.8f) };
        const char* t = top == HistoryTop::Loading ? "Loading…" : "Load earlier messages";
        float w = ui::text_width(f, t) + 20;
        h = f.line() + 8;
        ImVec2 a(std::round(c.x + (c.width - w) / 2), cur.y), b(a.x + w, a.y + h);
        ImGui::SetCursorScreenPos(a);
        clicked = ImGui::InvisibleButton("##older", ImVec2(w, h)) && top == HistoryTop::Load;
        ui::shadow(c.dl, a, b, h / 2, 1, 2, 0.12f);
        c.dl->AddRectFilled(a, b, col(c.p.panel), h / 2);
        ui::text(c.dl, ImVec2(a.x + 10, a.y + 4), f, col(top == HistoryTop::Load ? c.p.accent : c.p.muted), t);
        ImGui::SetCursorScreenPos(cur);
    }
    advance(h + 6);
    return clicked;
}

bool same_lane(const ChatLine& a, const ChatLine& b) {
    return a.kind == b.kind && a.name == b.name && (a.kind != ChatLine::Dm || a.to == b.to) &&
           a.history == b.history && b.timestamp - a.timestamp <= GROUP_GAP_MS;
}

} // namespace

bool draw_chat_view(const std::vector<ChatLine>& lines, const Palette& p, bool compact, bool narrow,
                    HistoryTop top) {
    ImVec2 start = ImGui::GetCursorScreenPos();
    Ctx c{ ImGui::GetWindowDrawList(), p, start.x, ImGui::GetContentRegionAvail().x, compact, narrow, {} };

    advance(12); // .messages-box padding-top
    bool load = history_top(c, top);
    int last_day = -1;
    const ChatLine* prev = nullptr; // previous bubble, if the previous item was one
    for (const ChatLine& l : lines) {
        int day = day_number(l.timestamp);
        if (day != last_day) {
            pill(c, day_label(l.timestamp), p.muted, true);
            last_day = day;
            prev = nullptr;
        }
        switch (l.kind) {
            case ChatLine::System:
                pill(c, l.text, p.muted, false);
                prev = nullptr;
                break;
            case ChatLine::Error:
                pill(c, l.text, p.danger, false);
                prev = nullptr;
                break;
            case ChatLine::Chat:
            case ChatLine::Dm: {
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
    if (ImGui::IsWindowHovered())
        for (const Ctx::Link& lk : c.links)
            if (ImGui::IsMouseHoveringRect(lk.a, lk.b)) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%s", lk.href.c_str());
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) open_link(lk.href);
            }
    return load;
}
