#define _POSIX_C_SOURCE 200809L
#include "format.h"

#include <spawn.h>
#include <string.h>
#include <sys/wait.h>

extern char** environ;

/* The input being parsed. */
struct Src {
    const char* s;
    long n;
};

/* Same rules as format.js: ASCII letters, digits, '_' and any non-ASCII
 * byte are "word" characters (so the rules match UTF-16 and UTF-8 alike). */
static bool is_word(struct Src t, long i) {
    if (i < 0 || i >= t.n) return false;
    unsigned char c = (unsigned char)t.s[i];
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_space(struct Src t, long i) {
    if (i < 0 || i >= t.n) return false;
    char c = t.s[i];
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool starts_with(struct Src t, long i, const char* p) {
    long n = (long)strlen(p);
    return i >= 0 && i + n <= t.n && memcmp(t.s + i, p, (size_t)n) == 0;
}

static char at(struct Src t, long i) {
    return i >= 0 && i < t.n ? t.s[i] : '\0';
}

/* Length of the http(s) link starting at i, or 0. */
static long link_at(struct Src t, long i) {
    if (is_word(t, i - 1)) return 0;
    long scheme = starts_with(t, i, "https://") ? 8 : starts_with(t, i, "http://") ? 7 : 0;
    if (!scheme) return 0;
    long end = i + scheme;
    while (end < t.n && !is_space(t, end)) end++;
    for (;;) {
        char last = t.s[end - 1];
        if (strchr(".,;:!?'\"]", last) && end > i) {
            end--;
            continue;
        }
        if (last == ')') {
            long open = 0, close = 0;
            for (long k = i; k < end; k++) open += t.s[k] == '(', close += t.s[k] == ')';
            if (close > open) {
                end--;
                continue;
            }
        }
        break;
    }
    return end - i > scheme ? end - i : 0;
}

/* Where the closing marker after `from` is, or -1. */
static long closing(struct Src t, long from, const char* marker) {
    long m = (long)strlen(marker);
    for (long k = from + 1; k < t.n; k++) {
        if (!starts_with(t, k, marker)) continue;
        if (is_space(t, k - 1)) continue;
        if (is_word(t, k + m)) continue;
        /* A single * or _ next to another one is part of a double marker. */
        if (m == 1 && (at(t, k - 1) == marker[0] || at(t, k + 1) == marker[0])) continue;
        return k;
    }
    return -1;
}

static bool can_open(struct Src t, long i, long n) {
    return !is_word(t, i - 1) && i + n < t.n && !is_space(t, i + n);
}

/* Appends text with a style; joins it to the last span when both are the
 * same style and not links. */
static void push(struct Formatted* out, struct FormatSpan style, const char* s, long n) {
    if (n <= 0) return;
    struct FormatSpan* last = out->count ? &out->spans[out->count - 1] : NULL;
    bool join = last && last->bold == style.bold && last->italic == style.italic && last->code == style.code &&
                !last->link && !style.link;
    if (!join && out->count == FORMAT_MAX_SPANS) join = true; /* full: never drop text */
    memcpy(out->text + out->text_len, s, (size_t)n);
    if (join) {
        last->len += (int)n;
    } else {
        style.start = out->text_len;
        style.len = (int)n;
        out->spans[out->count++] = style;
    }
    out->text_len += (int)n;
    out->text[out->text_len] = '\0';
}

/* Text with links inside, all with the same style. */
static void push_links(struct Formatted* out, struct Src t, long from, long to, struct FormatSpan style) {
    struct Src part = { t.s + from, to - from }; /* links are found inside the part only */
    long start = 0;
    for (long i = 0; i < part.n; i++) {
        long n = link_at(part, i);
        if (!n) continue;
        struct FormatSpan link = style;
        link.link = true;
        push(out, style, part.s + start, i - start);
        push(out, link, part.s + i, n);
        i += n - 1;
        start = i + 1;
    }
    push(out, style, part.s + start, part.n - start);
}

void format_parse(const char* text, size_t len, struct Formatted* out) {
    out->text_len = 0;
    out->text[0] = '\0';
    out->count = 0;
    struct Src t = { text, (long)(len > FORMAT_TEXT_MAX ? FORMAT_TEXT_MAX : len) };
    const struct FormatSpan plain = { 0, 0, false, false, false, false };
    long start = 0, i = 0;
    while (i < t.n) {
        char c = t.s[i];
        long end = 0, from = 0, to = 0; /* the marked text is [from, to) */
        struct FormatSpan style = plain;
        bool found = false;
        if (c == '`') {
            const char* j = memchr(t.s + i + 1, '`', (size_t)(t.n - i - 1));
            if (j && j - t.s > i + 1) {
                found = true, from = i + 1, to = j - t.s, end = to + 1, style.code = true;
            }
        } else if (starts_with(t, i, "**") && can_open(t, i, 2)) {
            long j = closing(t, i + 2, "**");
            if (j > 0) found = true, from = i + 2, to = j, end = j + 2, style.bold = true;
        } else if ((c == '*' || c == '_') && at(t, i + 1) != c && can_open(t, i, 1)) {
            char marker[2] = { c, '\0' };
            long j = closing(t, i + 1, marker);
            if (j > 0) found = true, from = i + 1, to = j, end = j + 1, style.italic = true;
        }
        if (found) {
            push_links(out, t, start, i, plain);
            if (style.code)
                push(out, style, t.s + from, to - from);
            else
                push_links(out, t, from, to, style);
            i = end;
            start = i;
        } else {
            i++;
        }
    }
    push_links(out, t, start, t.n, plain);
}

void open_link(const char* url) {
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return;
    char* argv[] = { (char*)"xdg-open", (char*)url, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "xdg-open", NULL, NULL, argv, environ) == 0) {
        int status;
        waitpid(pid, &status, WNOHANG); /* xdg-open returns quickly; reaped by the next call or exit */
    }
}
