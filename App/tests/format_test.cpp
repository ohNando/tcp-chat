// Checks App/src/format.cpp against the cases shared with the web client
// (Web/src/chat/format-cases.json).   format_test [cases.json]

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "format.h"

// A tiny JSON reader, enough for the cases file: arrays, objects, strings
// (with \n, \" and \\ escapes) and true/false.
struct Json {
    enum Kind { Null, Bool, String, Array, Object } kind = Null;
    bool b = false;
    std::string s;
    std::vector<Json> items;
    std::map<std::string, Json> fields;
};

struct Reader {
    const std::string& t;
    size_t i = 0;
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) i++; }
    std::string str() {
        std::string out;
        i++; // opening quote
        while (t[i] != '"') {
            if (t[i] == '\\') {
                char e = t[++i];
                out += e == 'n' ? '\n' : e == 't' ? '\t' : e;
            } else {
                out += t[i];
            }
            i++;
        }
        i++;
        return out;
    }
    Json value() {
        ws();
        Json v;
        if (t[i] == '"') {
            v.kind = Json::String;
            v.s = str();
        } else if (t[i] == '[') {
            v.kind = Json::Array;
            i++;
            for (ws(); t[i] != ']'; ws()) {
                v.items.push_back(value());
                ws();
                if (t[i] == ',') i++;
            }
            i++;
        } else if (t[i] == '{') {
            v.kind = Json::Object;
            i++;
            for (ws(); t[i] != '}'; ws()) {
                std::string key = str();
                ws();
                i++; // ':'
                v.fields[key] = value();
                ws();
                if (t[i] == ',') i++;
            }
            i++;
        } else if (t.compare(i, 4, "true") == 0) {
            v.kind = Json::Bool, v.b = true, i += 4;
        } else if (t.compare(i, 5, "false") == 0) {
            v.kind = Json::Bool, i += 5;
        }
        return v;
    }
};

static std::string show(const std::vector<FormatSpan>& spans) {
    std::string out = "[";
    for (auto& s : spans) {
        out += " {\"" + s.text + "\"";
        if (s.bold) out += " bold";
        if (s.italic) out += " italic";
        if (s.code) out += " code";
        if (!s.href.empty()) out += " href=" + s.href;
        out += "}";
    }
    return out + " ]";
}

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : FORMAT_CASES;
    std::ifstream f(path);
    if (!f) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    std::string text = ss.str();
    Reader r{ text };
    Json cases = r.value();

    int failed = 0;
    for (const Json& c : cases.items) {
        const std::string& in = c.fields.at("in").s;
        std::vector<FormatSpan> want;
        for (const Json& o : c.fields.at("out").items) {
            FormatSpan s;
            s.text = o.fields.at("text").s;
            auto flag = [&](const char* k) { return o.fields.count(k) && o.fields.at(k).b; };
            s.bold = flag("bold"), s.italic = flag("italic"), s.code = flag("code");
            if (o.fields.count("href")) s.href = o.fields.at("href").s;
            want.push_back(s);
        }
        std::vector<FormatSpan> got = parse_formatting(in);
        bool same = got.size() == want.size();
        for (size_t k = 0; same && k < got.size(); k++)
            same = got[k].text == want[k].text && got[k].bold == want[k].bold && got[k].italic == want[k].italic &&
                   got[k].code == want[k].code && got[k].href == want[k].href;
        if (!same) {
            failed++;
            std::printf("  FAIL %s\n    want %s\n    got  %s\n", in.c_str(), show(want).c_str(), show(got).c_str());
        }
    }
    std::printf("  %zu cases, %d failed\n", cases.items.size(), failed);
    return failed ? 1 : 0;
}
