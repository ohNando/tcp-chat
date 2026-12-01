/* Message formatting, the same rules as the web client (Web/src/chat/format.js):
 * **bold**, *italic* / _italic_, `code` and http(s) links. HTML is never
 * interpreted; the result is styled runs of plain text. */
#ifndef FORMAT_H
#define FORMAT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FORMAT_TEXT_MAX 4096   /* longer input is cut (messages are at most 2000 bytes) */
#define FORMAT_MAX_SPANS 1024  /* past this, the rest joins the last span */

/* A run of text in Formatted.text with one style. A link's address is its
 * own text. */
struct FormatSpan {
    int start, len;
    bool bold, italic, code, link;
};

struct Formatted {
    char text[FORMAT_TEXT_MAX + 1];   /* the visible text, markers removed */
    int text_len;
    struct FormatSpan spans[FORMAT_MAX_SPANS];
    int count;
};

/* Splits `text` (len bytes) into styled spans. No spans for empty text. */
void format_parse(const char* text, size_t len, struct Formatted* out);

/* Opens an http(s) URL in the browser (xdg-open, no shell); other schemes
 * are ignored. */
void open_link(const char* url);

#ifdef __cplusplus
}
#endif

#endif
