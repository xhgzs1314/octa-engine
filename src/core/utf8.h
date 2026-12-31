#pragma once

#include "core/types.h"

#include <cstddef>
#include <string>

namespace octa {

constexpr u32 kUtf8Replacement = 0xFFFDu;

inline u32 utf8_decode(const char *s, std::size_t len, std::size_t &consumed)
{
    consumed = 0;
    if (!s || len == 0) return 0;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
    const unsigned char c = p[0];
    if (c < 0x80) {
        consumed = 1;
        return c;
    }
    u32 cp = 0;
    u32 min_cp = 0;
    std::size_t extra = 0;
    if ((c & 0xE0) == 0xC0) {
        cp = c & 0x1Fu;
        extra = 1;
        min_cp = 0x80u;
    } else if ((c & 0xF0) == 0xE0) {
        cp = c & 0x0Fu;
        extra = 2;
        min_cp = 0x800u;
    } else if ((c & 0xF8) == 0xF0) {
        cp = c & 0x07u;
        extra = 3;
        min_cp = 0x10000u;
    } else {
        consumed = 1;
        return kUtf8Replacement;
    }
    if (len < extra + 1) {
        consumed = 1;
        return kUtf8Replacement;
    }
    for (std::size_t i = 1; i <= extra; ++i) {
        if ((p[i] & 0xC0) != 0x80) {
            consumed = 1;
            return kUtf8Replacement;
        }
        cp = (cp << 6) | (p[i] & 0x3Fu);
    }
    if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        consumed = 1;
        return kUtf8Replacement;
    }
    consumed = extra + 1;
    return cp;
}

inline u32 utf8_decode(const char *&s)
{
    if (!s || !*s) return 0;
    std::size_t consumed = 0;
    const std::size_t len = std::char_traits<char>::length(s);
    const u32 cp = utf8_decode(s, len, consumed);
    s += consumed;
    return cp;
}

inline bool utf8_valid(const char *s, std::size_t len)
{
    if (!s) return false;
    std::size_t i = 0;
    while (i < len) {
        std::size_t consumed = 0;
        const u32 cp = utf8_decode(s + i, len - i, consumed);
        if (cp == kUtf8Replacement && consumed == 1) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x80) return false;
        }
        i += consumed;
    }
    return true;
}

inline u32 utf8_codepoint_count(const char *s)
{
    if (!s) return 0;
    u32 count = 0;
    for (const char *p = s; *p; ++p) {
        if ((static_cast<unsigned char>(*p) & 0xC0) != 0x80) ++count;
    }
    return count;
}

inline void utf8_encode(u32 cp, std::string &out)
{
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = kUtf8Replacement;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

inline std::string utf8_from_codepoint(u32 cp)
{
    std::string s;
    utf8_encode(cp, s);
    return s;
}

}  // namespace octa
