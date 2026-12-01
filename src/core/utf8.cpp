#include "core/utf8.h"

namespace gms {

std::string ascii_to_lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string normalize_rel_path(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    bool prev_slash = false;
    for (char ch : path) {
        const char norm = (ch == '\\') ? '/' : ch;
        if (norm == '/') {
            if (out.empty() || prev_slash) {
                continue;
            }
            prev_slash = true;
            out.push_back('/');
        } else {
            prev_slash = false;
            out.push_back(norm);
        }
    }
    while (!out.empty() && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

std::size_t utf8_codepoint_count(std::string_view text) noexcept {
    std::size_t count = 0;
    for (unsigned char byte : text) {
        if ((byte & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

std::uint32_t utf8_decode_next(std::string_view text, std::size_t& cursor) noexcept {
    if (cursor >= text.size()) {
        return 0;
    }
    const unsigned char b0 = static_cast<unsigned char>(text[cursor++]);
    if (b0 < 0x80u) {
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && cursor < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[cursor++]);
        return ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6u) | static_cast<std::uint32_t>(b1 & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u && cursor + 1 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[cursor++]);
        const unsigned char b2 = static_cast<unsigned char>(text[cursor++]);
        return ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12u) |
               ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6u) |
               static_cast<std::uint32_t>(b2 & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u && cursor + 2 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[cursor++]);
        const unsigned char b2 = static_cast<unsigned char>(text[cursor++]);
        const unsigned char b3 = static_cast<unsigned char>(text[cursor++]);
        return ((static_cast<std::uint32_t>(b0 & 0x07u)) << 18u) |
               ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 12u) |
               ((static_cast<std::uint32_t>(b2 & 0x3Fu)) << 6u) |
               static_cast<std::uint32_t>(b3 & 0x3Fu);
    }
    return 0xFFFDu;
}

void utf8_append(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.append("\xEF\xBF\xBD");
    }
}

} // namespace gms
