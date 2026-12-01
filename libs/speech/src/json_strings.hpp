#pragma once
#include <charconv>
#include <cstring>
#include <string>

namespace microduck::speech {
using std::string;

inline string json_escape(const string& s) {
    constexpr char hex[] = "0123456789abcdef";
    string out;
    for (unsigned char c : s) {
        if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else { if (c == '"' || c == '\\') out += '\\'; out += char(c); }
    }
    return out;
}

// Prefer the aggregate result text over text nested in individual utterances.
inline size_t json_value(const string& json, const string& key, bool boolean) {
    size_t best = string::npos, best_depth = string::npos, depth = 0;
    for (size_t i = 0; i < json.size(); ++i) {
        char c = json[i];
        if (c == '{' || c == '[') ++depth;
        if ((c == '}' || c == ']') && depth) --depth;
        if (c != '"') continue;
        size_t begin = ++i;
        while (i < json.size() && json[i] != '"') {
            if (json[i] == '\\') ++i;
            ++i;
        }
        if (i >= json.size()) break;
        if (json.compare(begin, i - begin, key) != 0) continue;
        size_t p = json.find_first_not_of(" \r\n\t", i + 1);
        if (p == string::npos || json[p] != ':') continue;
        p = json.find_first_not_of(" \r\n\t", p + 1);
        if (p == string::npos) continue;
        if (boolean && json.compare(p, 4, "true") == 0) return p;
        if (!boolean && json[p] == '"' && depth < best_depth) { best = p; best_depth = depth; }
    }
    return best;
}

inline bool json_bool(const string& json, const string& key) {
    return json_value(json, key, true) != string::npos;
}
// pos points to the opening quote and advances past the closing quote on success.
inline bool read_quoted(const string& s, size_t& pos, string& out) {
    auto hex4 = [&](unsigned& value) {
        if (s.size() - pos < 4) return false;
        const char* begin = s.data() + pos;
        auto result = std::from_chars(begin, begin + 4, value, 16);
        pos += 4;
        return result.ec == std::errc{} && result.ptr == begin + 4;
    };
    for (++pos; pos < s.size();) {
        unsigned char c = s[pos++];
        if (c == '"') return true;
        if (c < 32) return false;
        if (c != '\\') { out += char(c); continue; }
        if (pos == s.size()) break;
        c = s[pos++];
        if (c != 'u') {
            constexpr char escapes[] = "\"\\/bfnrt";
            const char* match = std::strchr(escapes, c);
            if (!match || !c) return false;
            out += "\"\\/\b\f\n\r\t"[match - escapes];
            continue;
        }
        unsigned cp;
        if (!hex4(cp)) return false;
        if (cp >= 0xd800 && cp <= 0xdbff) {
            if (s.compare(pos, 2, "\\u") != 0) return false;
            pos += 2;
            unsigned low;
            if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
            cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
        int bits = cp < 128 ? 0 : cp < 2048 ? 6 : cp < 65536 ? 12 : 18;
        out += char((bits == 0 ? 0 : bits == 6 ? 192 : bits == 12 ? 224 : 240) | (cp >> bits));
        while (bits) { bits -= 6; out += char(128 | ((cp >> bits) & 63)); }
    }
    return false;
}

inline string json_str(const string& json, const string& key) {
    size_t pos = json_value(json, key, false);
    string text;
    return pos != string::npos && read_quoted(json, pos, text) ? text : string{};
}
}
