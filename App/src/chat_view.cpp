#include "chat_view.h"

#include <ctype.h>
#include <langinfo.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "format.h"
#include "imgui_internal.h" /* IM_PI */
#include "ui.h"

#define GROUP_GAP_MS (5ull * 60 * 1000) /* groupMessages.js */

static float maxf(float a, float b) {
    return a > b ? a : b;
}

static float minf(float a, float b) {
    return a < b ? a : b;
}

static int utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
}

/* ------------------------------------------------------------------ */
/* Dates                                                               */
/* ------------------------------------------------------------------ */

static struct tm local(uint64_t ms) {
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm;
}

static int day_number(uint64_t ms) {
    struct tm tm = local(ms);
    return (tm.tm_year + 1900) * 1000 + tm.tm_yday;
}

void clock_text(uint64_t ms, char* out, size_t cap) {
    /* 12-hour clock where the locale uses one (en_US: "%r"), like the browser. */
    static int twelve = -1;
    if (twelve < 0) {
        const char* f = nl_langinfo(T_FMT);
        twelve = strstr(f, "%r") || strstr(f, "%I") || strstr(f, "%p");
    }
    struct tm tm = local(ms);
    strftime(out, cap, twelve ? "%I:%M %p" : "%H:%M", &tm);
}

void day_label(uint64_t ms, char* out, size_t cap) {
    uint64_t now = (uint64_t)time(NULL) * 1000;
    if (day_number(ms) == day_number(now)) {
        snprintf(out, cap, "Today");
        return;
    }
    if (day_number(ms) == day_number(now - 24ull * 3600 * 1000)) {
        snprintf(out, cap, "Yesterday");
        return;
    }
    /* { day: 'numeric', month: 'long', year only when not this year } */
    struct tm tm = local(ms), today = local(now);
    bool us = strstr(nl_langinfo(D_FMT), "%m/%d") != NULL; /* month-first locales */
    if (tm.tm_year == today.tm_year)
        strftime(out, cap, us ? "%B %-d" : "%-d %B", &tm);
    else
        strftime(out, cap, us ? "%B %-d, %Y" : "%-d %B %Y", &tm);
}

/* ------------------------------------------------------------------ */
/* Drawing state                                                       */
/* ------------------------------------------------------------------ */

struct Ctx {
    ImDrawList* dl;
    const struct Palette* p;
    float x, width;   /* content box of .messages-box */
    bool compact, narrow;
    const struct ChatViewInput* in;
    struct ChatViewEvents* ev;
    char hover_href[FORMAT_TEXT_MAX + 1];  /* the link under the pointer, or "" */
};

/* CSS custom properties (index.css) */
static float radius(const struct Ctx* c) {
    return c->compact ? 12 : 16;
}
static float pad_y(const struct Ctx* c) {
    return c->compact ? 4 : 8;
}
static float pad_x(const struct Ctx* c) {
    return c->compact ? 10 : 12;
}
static float group_gap(const struct Ctx* c) {
    return c->compact ? 6 : 12;
}

static void advance(float h) {
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + h);
}

/* .day-separator / .system-line: a centered pill. */
static void pill(struct Ctx* c, const char* text, ImVec4 fg, bool day) {
    const float margin_top = day ? 10 : 4, margin_bottom = day ? 6 : 4;
    struct Font f = font(day ? fonts.semibold : fonts.regular, rem(0.78f));
    float max_w = c->width - 24;
    static struct UiLine lines[256];
    int n = ui_wrap(f, text, NULL, max_w, lines, 256);
    if (n > 256) n = 256;
    float tw = 0;
    for (int i = 0; i < n; i++) tw = maxf(tw, lines[i].width);
    float w = tw + 24, h = n * font_line(f) + 6;

    float top = ImGui::GetCursorScreenPos().y + margin_top;
    ImVec2 a(roundf(c->x + (c->width - w) / 2), top), b(a.x + w, top + h);
    ui_shadow(c->dl, a, b, h / 2, 1, 2, 0.12f);
    c->dl->AddRectFilled(a, b, col(c->p->panel, 1), h / 2);
    float y = top + 3;
    for (int i = 0; i < n; i++) {
        ui_text(c->dl, ImVec2(a.x + 12 + (tw - lines[i].width) / 2, y), f, col(fg, 1), lines[i].text,
                lines[i].text + lines[i].len);
        y += font_line(f);
    }
    advance(margin_top + h + margin_bottom);
}

/* ---------------- formatted text (web: .bubble-text) ---------------- */

#define MAX_PIECES 4096
#define MAX_RICH_LINES 2048
#define CODE_PAD 5.0f /* code { padding: 1px 5px } */

/* A word (with its trailing spaces) of one span, placed on a line. */
struct Piece {
    int span;
    int start, len;   /* in Formatted.text */
    float x, w;       /* w: visible width, code padding included */
    float pad_l;
};

struct RichLine {
    int first, count; /* its pieces */
    float width;
};

struct Layout {
    struct Piece pieces[MAX_PIECES];
    int piece_count;
    struct RichLine lines[MAX_RICH_LINES];
    int line_count;
    float x;          /* where the next piece goes on the last line */
};

static struct Font span_font(const struct FormatSpan* s) {
    if (s->code) return font(fonts.mono, rem(1) * 0.88f);
    return font(s->bold ? fonts.bold : s->italic ? fonts.italic : fonts.regular, rem(1));
}

static void new_line(struct Layout* L) {
    if (L->line_count == MAX_RICH_LINES) return; /* the rest joins the last line */
    struct RichLine* line = &L->lines[L->line_count++];
    line->first = L->piece_count;
    line->count = 0;
    line->width = 0;
    L->x = 0;
}

static void add_piece(struct Layout* L, int span, int start, int len, float x, float w, float pad_l) {
    if (L->piece_count == MAX_PIECES) return;
    struct Piece* pc = &L->pieces[L->piece_count++];
    pc->span = span;
    pc->start = start;
    pc->len = len;
    pc->x = x;
    pc->w = w;
    pc->pad_l = pad_l;
    struct RichLine* line = &L->lines[L->line_count - 1];
    line->count++;
    line->width = maxf(line->width, x + w);
}

/* Bytes of s[0, len) without trailing spaces and tabs. */
static int visible_len(const char* s, int len) {
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t')) len--;
    return len;
}

/* Puts one word of span k on the current line, or on a new one when it does
 * not fit; a word longer than a whole line is broken anywhere. */
static void place(struct Layout* L, const struct Formatted* fmt, int k, int start, int len, float pad_l, float pad_r,
                  float max_w) {
    struct Font f = span_font(&fmt->spans[k]);
    const char* t = fmt->text + start;
    int vis = visible_len(t, len);
    float vw = ui_text_width(f, t, t + vis) + pad_l + pad_r;
    float fw = ui_text_width(f, t, t + len) + pad_l + pad_r;
    if (max_w > 0 && L->x > 0 && L->x + vw > max_w) new_line(L);
    while (max_w > 0 && vw > max_w && vis > 0) {
        int n = 0;
        while (n < vis) {
            int ch = utf8_len((unsigned char)t[n]);
            int end = n + ch < vis ? n + ch : vis;
            if (n > 0 && ui_text_width(f, t, t + end) + pad_l > max_w) break;
            n = end;
        }
        float hw = ui_text_width(f, t, t + n) + pad_l;
        add_piece(L, k, (int)(t - fmt->text), n, L->x, hw, pad_l);
        new_line(L);
        pad_l = 0;
        t += n;
        len -= n;
        vis -= n;
        vw = ui_text_width(f, t, t + vis) + pad_r;
        fw = ui_text_width(f, t, t + len) + pad_r;
    }
    add_piece(L, k, (int)(t - fmt->text), len, L->x, vw, pad_l);
    L->x += fw;
}

/* Lays the spans out in lines no wider than max_w (0 = only at "\n"), like
 * white-space: pre-wrap with overflow-wrap: anywhere. */
static void layout(struct Layout* L, const struct Formatted* fmt, float max_w) {
    L->piece_count = 0;
    L->line_count = 0;
    new_line(L);
    for (int k = 0; k < fmt->count; k++) {
        const char* t = fmt->text + fmt->spans[k].start;
        const int size = fmt->spans[k].len;
        const float pad = fmt->spans[k].code ? CODE_PAD : 0;
        int i = 0;
        bool first_tok = true;
        while (i < size) {
            if (t[i] == '\n') {
                new_line(L);
                i++;
                continue;
            }
            /* A word ends at a space, or after "/" and "-" where the browser
             * may also break (UAX #14: not inside "//", not before a digit). */
            int j = i;
            while (j < size && t[j] != ' ' && t[j] != '\t' && t[j] != '\n') {
                char ch = t[j++];
                if (j < size && j - i > 1 &&
                    ((ch == '/' && t[j] != '/') || (ch == '-' && !isdigit((unsigned char)t[j]))) && t[j] != ' ' &&
                    t[j] != '\n')
                    break;
            }
            while (j < size && (t[j] == ' ' || t[j] == '\t')) j++;
            bool last_tok = j >= size;
            place(L, fmt, k, fmt->spans[k].start + i, j - i, first_tok ? pad : 0, last_tok ? pad : 0, max_w);
            first_tok = false;
            i = j;
        }
    }
}

/* Draws laid-out lines from `top_left`; notes the link under the pointer. */
static void draw_rich(struct Ctx* c, const struct Formatted* fmt, const struct Layout* L, ImVec2 top_left,
                      ImU32 color, float line_h) {
    float y = top_left.y;
    for (int li = 0; li < L->line_count; li++) {
        const struct RichLine* ln = &L->lines[li];
        /* Code backgrounds first: the words of one code span on a line share
         * one box, like an inline <code> element. */
        for (int pi = ln->first; pi < ln->first + ln->count; pi++) {
            const struct Piece* pc = &L->pieces[pi];
            if (!fmt->spans[pc->span].code) continue;
            int last = pi;
            while (last + 1 < ln->first + ln->count && L->pieces[last + 1].span == pc->span) last++;
            struct Font f = span_font(&fmt->spans[pc->span]);
            float h = f.px * 1.25f + 2;
            float cy = y + (line_h - h) / 2;
            float x0 = top_left.x + pc->x, x1 = top_left.x + L->pieces[last].x + L->pieces[last].w;
            c->dl->AddRectFilled(ImVec2(x0, cy), ImVec2(x1, cy + h), IM_COL32(127, 127, 127, 46), 5);
            pi = last;
        }
        for (int pi = ln->first; pi < ln->first + ln->count; pi++) {
            const struct Piece* pc = &L->pieces[pi];
            const struct FormatSpan* s = &fmt->spans[pc->span];
            struct Font f = span_font(s);
            f.lh = line_h / f.px; /* one line box for all fonts */
            float x = top_left.x + pc->x;
            const char* text = fmt->text + pc->start;
            const char* vis_end = text + visible_len(text, pc->len);
            ui_text(c->dl, ImVec2(x + pc->pad_l, y), f, color, text, text + pc->len);
            if (s->link) {
                /* text-decoration: underline; text-underline-offset: 2px */
                float tw = ui_text_width(f, text, vis_end);
                float size = f.px * UI_EM;
                float base = y + (line_h - size) / 2 + size * 0.785f;
                c->dl->AddLine(ImVec2(x, base + 2), ImVec2(x + tw, base + 2), color, 1.0f);
                if (ImGui::IsMouseHoveringRect(ImVec2(x, y), ImVec2(x + tw, y + line_h)))
                    snprintf(c->hover_href, sizeof(c->hover_href), "%.*s", s->len, fmt->text + s->start);
            }
        }
        y += line_h;
    }
}

/* ---------------- quotes ---------------- */

/* text[0, len) shortened with "…" to fit `width`, into out. */
static void ellipsize(struct Font f, const char* text, int len, float width, char* out, size_t cap) {
    if (ui_text_width(f, text, text + len) <= width) {
        snprintf(out, cap, "%.*s", len, text);
        return;
    }
    char tmp[512];
    while (len > 0) {
        int n = len - 1;
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--; /* whole characters */
        len = n;
        while (len > 0 && text[len - 1] == ' ') len--;
        snprintf(tmp, sizeof(tmp), "%.*s…", len, text);
        if (ui_text_width(f, tmp, NULL) <= width) break;
    }
    snprintf(out, cap, "%.*s…", len, text);
}

/* Whitespace collapsed to single spaces (the web's oneLine()). */
static void one_line(const char* s, char* out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap; s++) {
        bool space = *s == ' ' || *s == '\n' || *s == '\t' || *s == '\r';
        if (!space) out[n++] = *s;
        else if (n > 0 && out[n - 1] != ' ') out[n++] = ' ';
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

/* .bubble-quote: margin 2px 0 4px, padding 3px 8px, a 3px left border. */
#define QUOTE_EXTRA (3.0f + 8 + 8)
#define QUOTE_LINE_MAX (2 * REPLY_PREVIEW_MAX + 8)

static struct Font quote_name_font(void) {
    return font_lh(fonts.bold, rem(0.82f), 1.35f);
}

static struct Font quote_text_font(void) {
    return font_lh(fonts.regular, rem(0.82f), 1.35f);
}

/* The quote's text lines at a content width: at most two, the second one
 * ending in "…" when cut (-webkit-line-clamp: 2). Returns how many. */
static int quote_lines(const char* text, float width, char out[2][QUOTE_LINE_MAX]) {
    struct Font f = quote_text_font();
    char flat[REPLY_PREVIEW_MAX + 1];
    one_line(text, flat, sizeof(flat));
    struct UiLine wrapped[64];
    int n = ui_wrap(f, flat, NULL, width, wrapped, 64);
    if (n > 64) n = 64;
    for (int i = 0; i < n && i < 2; i++) snprintf(out[i], QUOTE_LINE_MAX, "%.*s", wrapped[i].len, wrapped[i].text);
    if (n > 2) {
        /* Everything after the first line, cut to one line. */
        char second[QUOTE_LINE_MAX];
        int len = snprintf(second, sizeof(second), "%.*s", wrapped[1].len, wrapped[1].text);
        for (int i = 2; i < n && len < (int)sizeof(second); i++)
            len += snprintf(second + len, sizeof(second) - (size_t)len, " %.*s", wrapped[i].len, wrapped[i].text);
        if (len >= (int)sizeof(second)) len = (int)sizeof(second) - 1;
        ellipsize(f, second, len, width, out[1], QUOTE_LINE_MAX);
    }
    if (n == 0) {
        out[0][0] = '\0';
        return 1;
    }
    return n < 2 ? n : 2;
}

/* ---------------- reactions ---------------- */

/* .reaction chips: 0.8rem, weight 500, padding 1px 8px, 1px border. */
static struct Font chip_font(void) {
    return font_lh(fonts.medium, rem(0.8f), 1.6f);
}

static float chip_height(void) {
    return font_line(chip_font()) + 2 + 2;
}

static void chip_label(const struct Reaction* r, char* out, size_t cap) {
    snprintf(out, cap, "%s %d", r->emoji, r->count);
}

static float chip_width(const struct Reaction* r) {
    char label[EMOJI_MAX_LEN + 16];
    chip_label(r, label, sizeof(label));
    return ui_text_width(chip_font(), label, NULL) + 16 + 2;
}

struct ChipRow {
    int first, count;
    float width;
};

/* Chips flow in rows no wider than max_w (flex-wrap, gap 4px). Returns the
 * number of rows. */
static int chip_rows(const struct Reaction* list, int count, float max_w, struct ChipRow* rows) {
    int n = 1;
    rows[0].first = 0, rows[0].count = 0, rows[0].width = 0;
    for (int i = 0; i < count; i++) {
        float w = chip_width(&list[i]);
        struct ChipRow* r = &rows[n - 1];
        if (r->count && r->width + 4 + w > max_w && n < REACTION_KINDS_MAX) {
            r = &rows[n++];
            r->first = i, r->count = 0, r->width = 0;
        }
        r->width += (r->count ? 4 : 0) + w;
        r->count++;
    }
    return n;
}

/* ---------------- the ↩ and 😊 buttons ---------------- */

/* "↩" drawn as lines: the browser takes it from a symbol font, where it is a
 * thin arrow; Noto Sans has no such glyph and the emoji font's one is a blue
 * box. Measured from the web client's rendering. */
static void reply_arrow(ImDrawList* dl, ImVec2 c, ImU32 color) {
    const float t = 1.5f;
    dl->PathArcTo(ImVec2(c.x + 4, c.y - 2), 3, -IM_PI / 2, IM_PI / 2, 12); /* the hook on the right */
    dl->PathLineTo(ImVec2(c.x - 6.5f, c.y + 1));                           /* the shaft */
    dl->PathStroke(color, 0, t);
    dl->AddLine(ImVec2(c.x - 6.5f, c.y + 1), ImVec2(c.x - 3, c.y - 2.5f), color, t); /* the head */
    dl->AddLine(ImVec2(c.x - 6.5f, c.y + 1), ImVec2(c.x - 3, c.y + 4.5f), color, t);
}

/* A 28px round button with a glyph (.msg-actions button.icon). */
static bool action_button(struct Ctx* c, const char* id, ImVec2 at, const char* glyph, float alpha) {
    const float d = 28;
    ImGui::SetCursorScreenPos(at);
    bool clicked = ImGui::InvisibleButton(id, ImVec2(d, d));
    bool hovered = ImGui::IsItemHovered();
    ImVec2 center(at.x + d / 2, at.y + d / 2);
    if (!hovered) {
        c->dl->AddCircleFilled(ImVec2(center.x, center.y + 1), d / 2 + 0.5f, IM_COL32(0, 0, 0, (int)(38 * alpha)),
                               32);
        c->dl->AddCircleFilled(center, d / 2, col(c->p->panel, alpha), 32);
    } else {
        c->dl->AddCircleFilled(center, d / 2, col(c->p->accent_soft, alpha), 32);
    }
    ImU32 fg = col(hovered ? c->p->text : c->p->muted, alpha);
    if (!strcmp(glyph, "↩")) {
        reply_arrow(c->dl, center, fg);
    } else {
        struct Font f = font_lh(fonts.regular, rem(0.95f), 1.0f);
        float w = ui_text_width(f, glyph, NULL);
        ui_text(c->dl, ImVec2(center.x - w / 2, center.y - font_line(f) / 2), f, fg, glyph, NULL);
    }
    return clicked;
}

/* ---------------- a message ---------------- */

/* The reaction chips under a bubble; ours are outlined in the accent color,
 * a click toggles ours. */
static void draw_chips(struct Ctx* c, const struct ChatLine* l, const struct Reaction* reacts,
                       const struct ChipRow* rows, int row_count, float chips_w, float col_x, float y, float alpha) {
    struct Font cf = chip_font();
    for (int ri = 0; ri < row_count; ri++) {
        /* The block is right-aligned for own messages; chips flow from its left. */
        float x = l->own ? c->x + c->width - chips_w : col_x;
        for (int i = rows[ri].first; i < rows[ri].first + rows[ri].count; i++) {
            const struct Reaction* rc = &reacts[i];
            bool mine = false;
            for (int k = 0; k < rc->shown; k++) mine |= !strcmp(rc->names[k], c->in->me);
            float w = chip_width(rc), h = chip_height();
            ImVec2 ca(x, y), cb(x + w, y + h);
            ImGui::SetCursorScreenPos(ca);
            ImGui::PushID(rc->emoji);
            bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, h)) && c->in->interactive;
            bool hovered = ImGui::IsItemHovered() && c->in->interactive;
            ImGui::PopID();
            if (hovered) {
                char who[REACTION_NAMES_MAX * (NAME_MAX_LEN + 2) + 32];
                int len = 0;
                for (int k = 0; k < rc->shown; k++)
                    len += snprintf(who + len, sizeof(who) - (size_t)len, "%s%s", k ? ", " : "", rc->names[k]);
                int more = rc->count - rc->shown;
                if (more > 0) snprintf(who + len, sizeof(who) - (size_t)len, " and %d more", more);
                ImGui::SetTooltip("%s", who);
            }
            if (clicked) {
                c->ev->toggle_id = l->id;
                snprintf(c->ev->toggle_emoji, sizeof(c->ev->toggle_emoji), "%s", rc->emoji);
                c->ev->toggle_on = !mine;
            }
            ImVec4 bg = (mine || hovered) ? c->p->accent_soft : c->p->panel;
            c->dl->AddRectFilled(ca, cb, col(bg, alpha), h / 2);
            c->dl->AddRect(ca, cb, col(mine ? c->p->accent : c->p->border, alpha), h / 2);
            char label[EMOJI_MAX_LEN + 16];
            chip_label(rc, label, sizeof(label));
            ui_text(c->dl, ImVec2(x + 9, y + 1), cf, col(c->p->text, alpha), label, NULL);
            x += w + 4;
        }
        y += chip_height() + 4;
    }
}

/* The quote block inside a bubble: a click reports the quoted message. */
static void draw_quote(struct Ctx* c, const struct ChatLine* l, const char* quote_name, char qlines[2][QUOTE_LINE_MAX],
                       int qcount, ImVec2 qa, ImVec2 qb, ImVec4 fg, float alpha) {
    ImGui::SetCursorScreenPos(qa);
    bool clicked = ImGui::InvisibleButton("##quote", ImVec2(qb.x - qa.x, qb.y - qa.y)) && c->in->interactive;
    bool hovered = ImGui::IsItemHovered() && c->in->interactive;
    if (clicked) c->ev->show_id = l->reply_to;
    ImU32 accent = l->own ? col(fg, alpha) : ui_name_color(quote_name, alpha);
    c->dl->AddRectFilled(qa, qb, IM_COL32(0, 0, 0, (int)(255 * (hovered ? 0.18f : 0.12f) * alpha)), 4);
    c->dl->AddRectFilled(qa, ImVec2(qa.x + 3, qb.y), accent, 4, ImDrawFlags_RoundCornersLeft);
    float qx = qa.x + 3 + 8, qy = qa.y + 3;
    ui_text(c->dl, ImVec2(qx, qy), quote_name_font(), accent, quote_name, NULL);
    qy += font_line(quote_name_font());
    for (int i = 0; i < qcount; i++) {
        ui_text(c->dl, ImVec2(qx, qy), quote_text_font(), col(fg, 0.85f * alpha), qlines[i], NULL);
        qy += font_line(quote_text_font());
    }
}

static void bubble(struct Ctx* c, const struct ChatLine* l, bool first) {
    const float alpha = l->history ? 0.6f : 1.0f; /* .msg-row.history */
    const bool dm = l->kind == LINE_DM;
    const bool own = l->own;
    /* Replies and reactions need a stored room message. */
    const bool actionable = !dm && l->id > 0;
    const float avatar = 34, gap = 8, actions_w = 28 + 2 + 28;
    const float px = pad_x(c), py = pad_y(c);

    struct Font body = font(fonts.regular, rem(1));
    struct Font name_f = font(fonts.bold, rem(0.82f));
    struct Font dm_f = font(fonts.bold, rem(0.75f));
    struct Font time_f = font_lh(fonts.regular, rem(0.68f), 1.0f);

    char label[NAME_MAX_LEN + 32] = "";
    if (dm) snprintf(label, sizeof(label), "🔒 Private %s %s", own ? "to" : "from", own ? l->to : l->name);
    bool show_name = first && !own && !dm;
    char time[16];
    clock_text(l->timestamp, time, sizeof(time));
    float time_w = ui_text_width(time_f, time, NULL);
    const float time_gap = 10; /* margin-left of the floated time */

    /* .msg-col: max-width min(70%, 560px) of the row; the avatar column and
     * the (invisible until hovered) action buttons take room too. */
    float row_avail = c->width - (own ? 0 : avatar + gap) - (actionable ? gap + actions_w : 0);
    float max_outer = minf(minf(c->width * (c->narrow ? 0.85f : 0.70f), 560.0f), row_avail);
    float max_inner = max_outer - 2 * px;

    /* Shrink-to-fit: as wide as the content on one line, at most max_inner. */
    static struct Formatted fmt;            /* one message at a time */
    static struct Layout one, wrapped;
    format_parse(l->text, strlen(l->text), &fmt);
    if (fmt.count == 0) format_parse(" ", 1, &fmt); /* an empty message keeps a line */
    const bool quoted = l->reply_to != 0;
    const char* quote_name = l->reply_name[0] ? l->reply_name : "Deleted message";
    layout(&one, &fmt, 0);
    float content = 0;
    for (int i = 0; i < one.line_count; i++) content = maxf(content, one.lines[i].width);
    content = maxf(content, one.lines[one.line_count - 1].width + time_gap + time_w);
    if (show_name) content = maxf(content, ui_text_width(name_f, l->name, NULL));
    if (dm) content = maxf(content, ui_text_width(dm_f, label, NULL));
    char flat_quote[REPLY_PREVIEW_MAX + 1];
    if (quoted) { /* the quote is width: 100%, so its one-line width counts */
        one_line(l->reply_text, flat_quote, sizeof(flat_quote));
        content = maxf(content, QUOTE_EXTRA + maxf(ui_text_width(quote_name_font(), quote_name, NULL),
                                                   ui_text_width(quote_text_font(), flat_quote, NULL)));
    }
    float inner_w = minf(content, max_inner);
    const struct Layout* lines = &one;
    if (content > max_inner) {
        layout(&wrapped, &fmt, inner_w);
        lines = &wrapped;
    }

    char qlines[2][QUOTE_LINE_MAX];
    int qcount = 0;
    float quote_h = 0;
    if (quoted) {
        /* +0.5: the box is exactly as wide as the text; rounding must not wrap it. */
        qcount = quote_lines(l->reply_text, inner_w - QUOTE_EXTRA + 0.5f, qlines);
        quote_h = 2 + 3 + font_line(quote_name_font()) + qcount * font_line(quote_text_font()) + 3 + 4;
    }

    /* The time floats right on the last line when it fits, else below it. */
    bool time_inline = lines->lines[lines->line_count - 1].width + time_gap + time_w <= inner_w + 0.5f;
    float label_h = show_name ? font_line(name_f) + 1 : dm ? font_line(dm_f) + 2 : 0;
    float text_h = lines->line_count * font_line(body);
    float float_bottom = (time_inline ? text_h - font_line(body) : text_h) + 6 + time_f.px - 4;
    float inner_h = label_h + quote_h + maxf(text_h, float_bottom);
    float bw = inner_w + 2 * px, bh = inner_h + 2 * py;

    /* Reactions under the bubble, in the same column. */
    const struct Reactions* found = actionable ? chat_client_reactions(c->in->client, l->id) : NULL;
    const struct Reaction* reacts = found ? found->list : NULL;
    const int react_count = found ? found->count : 0;
    struct ChipRow rows[REACTION_KINDS_MAX];
    int row_count = 0;
    float chips_w = 0, chips_h = 0;
    if (react_count) {
        row_count = chip_rows(reacts, react_count, max_outer, rows);
        for (int i = 0; i < row_count; i++) chips_w = maxf(chips_w, rows[i].width);
        chips_h = 3 + row_count * chip_height() + (row_count - 1) * 4;
    }
    float col_w = maxf(bw, chips_w), col_h = bh + chips_h;

    ImVec2 cur = ImGui::GetCursorScreenPos();
    float top = roundf(cur.y + (first ? group_gap(c) : 2));
    float col_x = own ? c->x + c->width - col_w : c->x + avatar + gap;
    float bx = own ? c->x + c->width - bw : col_x;
    ImVec2 a(roundf(bx), top), b(a.x + bw, a.y + bh);
    float row_h = maxf(first && !own ? avatar : 0.0f, col_h);

    ImVec4 fill = own ? c->p->own_bubble : c->p->other_bubble;
    ImVec4 fg = own ? c->p->own_text : c->p->other_text;
    if (dm && own) { /* .msg-row.own .bubble.dm */
        fill = c->p->dm;
        fg = ImVec4(1, 1, 1, 1);
    }

    /* First bubble of a group: a 4px corner toward the sender plus a tail. */
    const float r = radius(c);
    bool tail = first && !dm;
    float tl = r, tr = r;
    if (first && !own) tl = 4;
    if (first && own) tr = 4;

    /* box-shadow: 0 1px 1.5px rgba(0, 0, 0, 0.15) */
    ui_shadow(c->dl, a, b, r, 1, 1.5f, 0.15f * alpha);
    ui_rounded_rect(c->dl, a, b, col(fill, alpha), tl, tr, r, r);
    if (tail) {
        if (own)
            c->dl->AddTriangleFilled(ImVec2(b.x - 4, a.y), ImVec2(b.x + 6, a.y), ImVec2(b.x - 4, a.y + 12),
                                     col(fill, alpha));
        else
            c->dl->AddTriangleFilled(ImVec2(a.x + 4, a.y), ImVec2(a.x - 6, a.y), ImVec2(a.x + 4, a.y + 12),
                                     col(fill, alpha));
    }
    if (dm && !own) /* outline: 2px solid var(--dm); outline-offset: -2px */
        c->dl->AddRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), col(c->p->dm, alpha), r - 1, 0, 2.0f);

    /* A quote that was clicked brings its message here, then flashes it. */
    if (c->in->scroll_to && l->id == c->in->scroll_to) {
        float local_y = a.y - ImGui::GetWindowPos().y + ImGui::GetScrollY();
        ImGui::SetScrollY(maxf(0.0f, local_y - (ImGui::GetWindowHeight() - bh) / 2));
        c->ev->scrolled = true;
    }
    if (c->in->flash && l->id == c->in->flash) {
        float t = (float)(ImGui::GetTime() - c->in->flash_since) / 1.2f;
        if (t >= 0 && t < 1)
            c->dl->AddRect(ImVec2(a.x - 1.5f, a.y - 1.5f), ImVec2(b.x + 1.5f, b.y + 1.5f), col(c->p->accent, 1 - t),
                           r + 1.5f, 0, 3.0f);
    }

    ImGui::PushID((int)(l->id ^ (l->id >> 32)));
    float tx = a.x + px, ty = a.y + py;
    if (show_name) {
        ui_text(c->dl, ImVec2(tx, ty), name_f, ui_name_color(l->name, alpha), l->name, NULL);
        ty += label_h;
    } else if (dm) {
        ui_text(c->dl, ImVec2(tx, ty), dm_f, col(fg, 0.9f * alpha), label, NULL);
        ty += label_h;
    }
    if (quoted) {
        draw_quote(c, l, quote_name, qlines, qcount, ImVec2(tx, ty + 2), ImVec2(tx + inner_w, ty + quote_h - 4), fg,
                   alpha);
        ty += quote_h;
    }
    draw_rich(c, &fmt, lines, ImVec2(tx, ty), col(fg, alpha), font_line(body));
    ty += lines->line_count * font_line(body);
    /* .bubble-time: float right, margin-top 6px, line-height 1, opacity .7 */
    float time_top = (time_inline ? ty - font_line(body) : ty) + 6;
    ui_text(c->dl, ImVec2(a.x + px + inner_w - time_w, time_top), time_f, col(fg, 0.7f * alpha), time, NULL);

    if (row_count) draw_chips(c, l, reacts, rows, row_count, chips_w, col_x, b.y + 3, alpha);

    if (first && !own) ui_avatar(c->dl, ImVec2(c->x, a.y), avatar, l->name, alpha);

    /* ↩ and 😊 beside the column while the pointer is over the row (or its
     * reaction menu is open), vertically centered on the row. */
    if (actionable) {
        ImVec2 ra(c->x, top), rb(c->x + c->width, top + row_h);
        bool over = c->in->interactive && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                    ImGui::IsMouseHoveringRect(ra, rb, false);
        bool open = c->in->menu_open == l->id;
        float ax = own ? col_x - gap - actions_w : col_x + col_w + gap;
        float ay = roundf(top + (row_h - 28) / 2);
        if (over || open) {
            if (action_button(c, "##reply", ImVec2(ax, ay), "↩", alpha)) c->ev->reply = l;
            if (action_button(c, "##react", ImVec2(ax + 30, ay), "😊", alpha)) c->ev->react_menu = l->id;
        }
        if (open) {
            c->ev->menu_visible = true;
            c->ev->menu_min = ImVec2(ax, ay);
            c->ev->menu_max = ImVec2(ax + actions_w, ay + 28);
            c->ev->menu_left = own;
        }
    }
    ImGui::PopID();

    ImGui::SetCursorScreenPos(cur);
    advance(top + row_h - cur.y);
}

/* .history-top: a "Load earlier messages" link or "This is the beginning
 * of the chat", centered, margin 2px 0 6px. Returns true when clicked. */
static bool history_top(struct Ctx* c, enum HistoryTop top) {
    if (top == HISTORY_NONE) return false;
    advance(2);
    ImVec2 cur = ImGui::GetCursorScreenPos();
    bool clicked = false;
    float h;
    if (top == HISTORY_BEGINNING) {
        struct Font f = font(fonts.regular, rem(0.78f));
        const char* t = "This is the beginning of the chat";
        float w = ui_text_width(f, t, NULL);
        h = font_line(f) + 6;
        ui_text(c->dl, ImVec2(roundf(c->x + (c->width - w) / 2), cur.y + 3), f, col(c->p->muted, 1), t, NULL);
    } else {
        struct Font f = font(fonts.medium, rem(0.8f));
        const char* t = top == HISTORY_LOADING ? "Loading…" : "Load earlier messages";
        float w = ui_text_width(f, t, NULL) + 20;
        h = font_line(f) + 8;
        ImVec2 a(roundf(c->x + (c->width - w) / 2), cur.y), b(a.x + w, a.y + h);
        ImGui::SetCursorScreenPos(a);
        clicked = ImGui::InvisibleButton("##older", ImVec2(w, h)) && top == HISTORY_LOAD;
        ui_shadow(c->dl, a, b, h / 2, 1, 2, 0.12f);
        c->dl->AddRectFilled(a, b, col(c->p->panel, 1), h / 2);
        ui_text(c->dl, ImVec2(a.x + 10, a.y + 4), f, col(top == HISTORY_LOAD ? c->p->accent : c->p->muted, 1), t,
                NULL);
        ImGui::SetCursorScreenPos(cur);
    }
    advance(h + 6);
    return clicked;
}

static bool same_lane(const struct ChatLine* a, const struct ChatLine* b) {
    return a->kind == b->kind && !strcmp(a->name, b->name) && (a->kind != LINE_DM || !strcmp(a->to, b->to)) &&
           a->history == b->history && b->timestamp - a->timestamp <= GROUP_GAP_MS;
}

void draw_chat_view(const struct ChatViewInput* in, const struct Palette* p, bool compact, bool narrow,
                    struct ChatViewEvents* ev) {
    struct ChatViewEvents none = {};
    *ev = none;
    ImVec2 start = ImGui::GetCursorScreenPos();
    struct Ctx c;
    c.dl = ImGui::GetWindowDrawList();
    c.p = p;
    c.x = start.x;
    c.width = ImGui::GetContentRegionAvail().x;
    c.compact = compact;
    c.narrow = narrow;
    c.in = in;
    c.ev = ev;
    c.hover_href[0] = '\0';

    advance(12); /* .messages-box padding-top */
    ev->load_older = history_top(&c, in->top);
    int last_day = -1;
    const struct ChatLine* prev = NULL; /* previous bubble, if the previous item was one */
    for (int i = 0; i < in->client->line_count; i++) {
        const struct ChatLine* l = &in->client->lines[i];
        int day = day_number(l->timestamp);
        if (day != last_day) {
            char label[64];
            day_label(l->timestamp, label, sizeof(label));
            pill(&c, label, p->muted, true);
            last_day = day;
            prev = NULL;
        }
        switch (l->kind) {
            case LINE_SYSTEM:
                pill(&c, l->text, p->muted, false);
                prev = NULL;
                break;
            case LINE_ERROR:
                pill(&c, l->text, p->danger, false);
                prev = NULL;
                break;
            case LINE_CHAT:
            case LINE_DM: {
                bool first = !(prev && same_lane(prev, l));
                bubble(&c, l, first);
                prev = l;
                break;
            }
        }
    }
    advance(8); /* padding-bottom */
    ImGui::Dummy(ImVec2(c.width, 0));

    /* Links: hand cursor on hover, open in the browser on click. */
    if (in->interactive && ImGui::IsWindowHovered() && c.hover_href[0]) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("%s", c.hover_href);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) open_link(c.hover_href);
    }
}
