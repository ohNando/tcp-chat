#include "validate.h"
#include "message.h"

#include <ctype.h>
#include <stdint.h>
#include <string.h>

int utf8_valid(const char* str, size_t n) {
    const unsigned char* s = (const unsigned char*)str;
    size_t i = 0;

    while (i < n) {
        unsigned char c = s[i];
        uint32_t cp;
        size_t extra;

        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else return 0; /* stray continuation byte or invalid lead */

        if (i + extra >= n) return 0; /* sequence runs past the end */
        for (size_t k = 1; k <= extra; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }

        /* Reject overlong encodings, surrogates and out-of-range values. */
        if ((extra == 1 && cp < 0x80) ||
            (extra == 2 && cp < 0x800) ||
            (extra == 3 && cp < 0x10000)) return 0;
        if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
        if (cp > 0x10FFFF) return 0;

        i += extra + 1;
    }
    return 1;
}

static int has_control_chars(const char* s, size_t n, int allow_tab) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\t' && allow_tab) continue;
        if (c < 0x20 || c == 0x7F) return 1;
    }
    return 0;
}

int text_valid(const char* s) {
    size_t n = strlen(s);
    if (n == 0 || n > TEXT_MAX_LEN) return 0;
    if (!utf8_valid(s, n)) return 0;
    if (has_control_chars(s, n, 1)) return 0;
    return 1;
}

int emoji_valid(const char* s) {
    size_t n = strlen(s);
    if (n == 0 || n > EMOJI_MAX_LEN) return 0;
    if (!utf8_valid(s, n)) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= ' ' || c == 0x7f) return 0; /* spaces and control characters */
    }
    return 1;
}

int name_valid(const char* s) {
    size_t n = strlen(s);
    if (n < NAME_MIN_LEN || n > NAME_MAX_LEN) return 0;
    if (!utf8_valid(s, n)) return 0;

    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) continue; /* part of a multi-byte character */
        if (isalnum(c) || c == '_' || c == '-' || c == '.') continue;
        return 0;
    }
    return 1;
}

/* The lower-case form of a code point, for name_canonical(). */
static unsigned fold(unsigned cp) {
    if (cp == 'I' || cp == 0x130 || cp == 0x131) return 'i';              /* I, İ, ı */
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;           /* À..Þ */
    if (cp == 0x178) return 0xFF;                                         /* Ÿ */
    if ((cp >= 0x100 && cp <= 0x12F) || (cp >= 0x132 && cp <= 0x137) || (cp >= 0x14A && cp <= 0x177))
        return cp | 1;                                                    /* even = upper */
    if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17E))
        return cp & 1 ? cp + 1 : cp;                                      /* odd = upper */
    return cp;
}

void name_canonical(const char* name, char* out, size_t cap) {
    const unsigned char* s = (const unsigned char*)name;
    size_t n = 0;
    while (*s && cap) {
        unsigned cp;
        int len;
        if (s[0] < 0x80) cp = s[0], len = 1;
        else if ((s[0] >> 5) == 6 && s[1]) cp = (s[0] & 0x1Fu) << 6 | (s[1] & 0x3Fu), len = 2;
        else { /* 3- and 4-byte characters are kept as they are */
            len = (s[0] >> 4) == 14 ? 3 : 4;
            cp = 0x110000;
        }
        if (cp <= 0x7FF) {
            cp = fold(cp);
            unsigned char enc[2];
            int elen = cp < 0x80 ? 1 : 2;
            if (elen == 1) enc[0] = (unsigned char)cp;
            else enc[0] = (unsigned char)(0xC0 | cp >> 6), enc[1] = (unsigned char)(0x80 | (cp & 0x3F));
            if (n + (size_t)elen >= cap) break;
            memcpy(out + n, enc, (size_t)elen);
            n += (size_t)elen;
        } else {
            int k = 0;
            while (k < len && s[k]) k++;
            if (n + (size_t)k >= cap) break;
            memcpy(out + n, s, (size_t)k);
            n += (size_t)k;
            len = k;
        }
        s += len;
    }
    if (cap) out[n] = '\0';
}

int name_equal(const char* a, const char* b) {
    char ca[NAME_MAX_LEN * 2 + 1], cb[NAME_MAX_LEN * 2 + 1];
    name_canonical(a, ca, sizeof(ca));
    name_canonical(b, cb, sizeof(cb));
    return strcmp(ca, cb) == 0;
}
