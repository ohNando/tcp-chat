/* Checks App/src/format.c against the cases shared with the web client
 * (Web/src/chat/format-cases.json).   format_test [cases.json]
 *
 * The file is an array of {"in": text, "out": [{"text", "bold", "italic",
 * "code", "href"}...]}; a small reader for just that shape is below. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "format.h"

#define STR_MAX 512
#define WANT_MAX 32

struct Want {
    char text[STR_MAX];
    bool bold, italic, code;
    char href[STR_MAX];
};

/* ---- reader -------------------------------------------------------- */

static const char* p; /* read position */

static void ws(void) {
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
}

/* Skips whitespace, then `c` if it is next. */
static int accept(char c) {
    ws();
    if (*p != c) return 0;
    p++;
    return 1;
}

static int expect(char c) {
    if (accept(c)) return 0;
    fprintf(stderr, "cases file: expected '%c' near: %.30s\n", c, p);
    exit(2);
}

/* A string with \n, \t, \" and \\ escapes. */
static void str(char* out, size_t cap) {
    expect('"');
    size_t n = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\') {
            c = *p++;
            c = c == 'n' ? '\n' : c == 't' ? '\t' : c;
        }
        if (n + 1 < cap) out[n++] = c;
    }
    out[n] = '\0';
    expect('"');
}

static bool boolean(void) {
    ws();
    if (!strncmp(p, "true", 4)) return p += 4, true;
    if (!strncmp(p, "false", 5)) return p += 5, false;
    fprintf(stderr, "cases file: expected true or false near: %.30s\n", p);
    exit(2);
}

static void want_span(struct Want* w) {
    memset(w, 0, sizeof(*w));
    char key[16];
    expect('{');
    while (!accept('}')) {
        str(key, sizeof(key));
        expect(':');
        if (!strcmp(key, "text")) str(w->text, sizeof(w->text));
        else if (!strcmp(key, "href")) str(w->href, sizeof(w->href));
        else if (!strcmp(key, "bold")) w->bold = boolean();
        else if (!strcmp(key, "italic")) w->italic = boolean();
        else if (!strcmp(key, "code")) w->code = boolean();
        accept(',');
    }
}

/* ---- checks -------------------------------------------------------- */

static void show_want(const struct Want* w, int n) {
    printf("[");
    for (int i = 0; i < n; i++)
        printf(" {\"%s\"%s%s%s%s%s}", w[i].text, w[i].bold ? " bold" : "", w[i].italic ? " italic" : "",
               w[i].code ? " code" : "", w[i].href[0] ? " href=" : "", w[i].href);
    printf(" ]\n");
}

static void show_got(const struct Formatted* f) {
    printf("[");
    for (int i = 0; i < f->count; i++) {
        const struct FormatSpan* s = &f->spans[i];
        printf(" {\"%.*s\"%s%s%s%s}", s->len, f->text + s->start, s->bold ? " bold" : "",
               s->italic ? " italic" : "", s->code ? " code" : "", s->link ? " link" : "");
    }
    printf(" ]\n");
}

static bool same(const struct Formatted* f, const struct Want* w, int n) {
    if (f->count != n) return false;
    for (int i = 0; i < n; i++) {
        const struct FormatSpan* s = &f->spans[i];
        const char* text = f->text + s->start;
        if ((size_t)s->len != strlen(w[i].text) || memcmp(text, w[i].text, (size_t)s->len) != 0) return false;
        if (s->bold != w[i].bold || s->italic != w[i].italic || s->code != w[i].code) return false;
        /* a link's address is its text */
        if (s->link != (w[i].href[0] != '\0') || (s->link && strcmp(w[i].href, w[i].text) != 0)) return false;
    }
    return true;
}

static char* read_file(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    if (buf) buf[n] = '\0';
    fclose(f);
    return buf;
}

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : FORMAT_CASES;
    char* text = read_file(path);
    if (!text) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    static char in[STR_MAX];
    static struct Want want[WANT_MAX];
    static struct Formatted got;
    char key[16];
    int cases = 0, failed = 0;

    p = text;
    expect('[');
    while (!accept(']')) {
        int n = 0;
        expect('{');
        while (!accept('}')) {
            str(key, sizeof(key));
            expect(':');
            if (!strcmp(key, "in")) {
                str(in, sizeof(in));
            } else if (!strcmp(key, "out")) {
                expect('[');
                while (!accept(']')) {
                    if (n == WANT_MAX) {
                        fprintf(stderr, "cases file: more than %d spans\n", WANT_MAX);
                        return 2;
                    }
                    want_span(&want[n++]);
                    accept(',');
                }
            }
            accept(',');
        }
        accept(',');

        cases++;
        format_parse(in, strlen(in), &got);
        if (!same(&got, want, n)) {
            failed++;
            printf("  FAIL %s\n    want ", in);
            show_want(want, n);
            printf("    got  ");
            show_got(&got);
        }
    }
    free(text);
    printf("  %d cases, %d failed\n", cases, failed);
    return failed ? 1 : 0;
}
