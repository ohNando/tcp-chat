#include "format.h"

#include <cstring>
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;

namespace {

// Same rules as format.js: ASCII letters, digits, '_' and any non-ASCII
// byte are "word" characters (so the rules match UTF-16 and UTF-8 alike).
bool is_word(const std::string& s, long i) {
    if (i < 0 || i >= static_cast<long>(s.size())) return false;
    unsigned char c = static_cast<unsigned char>(s[i]);
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_space(const std::string& s, long i) {
    if (i < 0 || i >= static_cast<long>(s.size())) return false;
    char c = s[i];
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool starts_with(const std::string& s, size_t i, const char* p) {
    return s.compare(i, std::strlen(p), p) == 0;
}

char at(const std::string& s, long i) {
    return i >= 0 && i < static_cast<long>(s.size()) ? s[i] : '\0';
}

// Length of the http(s) link starting at i, or 0.
size_t link_at(const std::string& s, size_t i) {
    if (is_word(s, static_cast<long>(i) - 1)) return 0;
    size_t scheme = starts_with(s, i, "https://") ? 8 : starts_with(s, i, "http://") ? 7 : 0;
    if (!scheme) return 0;
    size_t end = i + scheme;
    while (end < s.size() && !is_space(s, static_cast<long>(end))) end++;
    for (;;) {
        char last = s[end - 1];
        if (std::strchr(".,;:!?'\"]", last) && end > i) {
            end--;
            continue;
        }
        if (last == ')') {
            long open = 0, close = 0;
            for (size_t k = i; k < end; k++) open += s[k] == '(', close += s[k] == ')';
            if (close > open) {
                end--;
                continue;
            }
        }
        break;
    }
    return end - i > scheme ? end - i : 0;
}

long closing(const std::string& s, size_t from, const std::string& marker) {
    for (size_t k = from + 1; k < s.size(); k++) {
        if (s.compare(k, marker.size(), marker) != 0) continue;
        long kk = static_cast<long>(k);
        if (is_space(s, kk - 1)) continue;
        if (is_word(s, kk + static_cast<long>(marker.size()))) continue;
        // A single * or _ next to another one is part of a double marker.
        if (marker.size() == 1 && (at(s, kk - 1) == marker[0] || at(s, kk + 1) == marker[0])) continue;
        return kk;
    }
    return -1;
}

bool can_open(const std::string& s, size_t i, size_t n) {
    long ii = static_cast<long>(i);
    return !is_word(s, ii - 1) && i + n < s.size() && !is_space(s, ii + static_cast<long>(n));
}

struct Builder {
    std::vector<FormatSpan> out;

    void push(FormatSpan span) {
        if (span.text.empty()) return;
        if (!out.empty()) {
            FormatSpan& p = out.back();
            if (p.bold == span.bold && p.italic == span.italic && p.code == span.code && p.href.empty() &&
                span.href.empty()) {
                p.text += span.text;
                return;
            }
        }
        out.push_back(std::move(span));
    }

    // Text with links inside, all with the same style.
    void push_links(const std::string& s, const FormatSpan& style) {
        size_t start = 0;
        for (size_t i = 0; i < s.size(); i++) {
            size_t n = link_at(s, i);
            if (!n) continue;
            FormatSpan before = style, link = style;
            before.text = s.substr(start, i - start);
            link.text = link.href = s.substr(i, n);
            push(before);
            push(link);
            i += n - 1;
            start = i + 1;
        }
        FormatSpan rest = style;
        rest.text = s.substr(start);
        push(rest);
    }
};

} // namespace

std::vector<FormatSpan> parse_formatting(const std::string& text) {
    Builder b;
    const FormatSpan plain;
    size_t start = 0, i = 0;
    while (i < text.size()) {
        char c = text[i];
        bool found = false;
        size_t end = 0;
        std::string inner;
        FormatSpan style;
        if (c == '`') {
            size_t j = text.find('`', i + 1);
            if (j != std::string::npos && j > i + 1) {
                found = true, end = j + 1, inner = text.substr(i + 1, j - i - 1), style.code = true;
            }
        } else if (starts_with(text, i, "**") && can_open(text, i, 2)) {
            long j = closing(text, i + 2, "**");
            if (j > 0) found = true, end = j + 2, inner = text.substr(i + 2, j - i - 2), style.bold = true;
        } else if ((c == '*' || c == '_') && at(text, static_cast<long>(i) + 1) != c && can_open(text, i, 1)) {
            long j = closing(text, i + 1, std::string(1, c));
            if (j > 0) found = true, end = j + 1, inner = text.substr(i + 1, j - i - 1), style.italic = true;
        }
        if (found) {
            b.push_links(text.substr(start, i - start), plain);
            if (style.code) {
                style.text = inner;
                b.push(style);
            } else {
                b.push_links(inner, style);
            }
            i = end;
            start = i;
        } else {
            i++;
        }
    }
    b.push_links(text.substr(start), plain);
    return b.out;
}

void open_link(const std::string& url) {
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return;
    const char* argv[] = { "xdg-open", url.c_str(), nullptr };
    pid_t pid;
    if (posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0) {
        int status;
        waitpid(pid, &status, WNOHANG); // xdg-open returns quickly; reaped by the next call or exit
    }
}
