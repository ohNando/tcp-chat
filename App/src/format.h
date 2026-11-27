// Light message formatting: **bold**, *italic* or _italic_, `code` and
// http(s) links. A port of Web/src/chat/format.js; both are checked against
// Web/src/chat/format-cases.json, so keep them in step.
#pragma once

#include <string>
#include <vector>

struct FormatSpan {
    std::string text;
    bool bold = false;
    bool italic = false;
    bool code = false;
    std::string href;   // set for links (http/https only)
};

std::vector<FormatSpan> parse_formatting(const std::string& text);

// Opens an http(s) link in the default browser (xdg-open, no shell).
void open_link(const std::string& url);
