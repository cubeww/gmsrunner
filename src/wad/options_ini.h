#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

namespace gms {

struct OptionsIni {
    // Section -> (Key -> Value)
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> sections;

    static OptionsIni parse(std::string_view text);

    [[nodiscard]] std::string get_string(
        std::string_view section,
        std::string_view key,
        std::string_view default_value = {}) const;

    [[nodiscard]] int get_int(
        std::string_view section,
        std::string_view key,
        int default_value = 0) const;
};

} // namespace gms
