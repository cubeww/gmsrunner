#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace gms {

std::string ascii_to_lower(std::string_view text);
std::string normalize_rel_path(std::string_view path);

std::size_t utf8_codepoint_count(std::string_view text) noexcept;
std::uint32_t utf8_decode_next(std::string_view text, std::size_t& cursor) noexcept;
void utf8_append(std::string& out, std::uint32_t codepoint);

} // namespace gms
