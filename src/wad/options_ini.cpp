#include "wad/options_ini.h"

#include <cstdlib>

namespace gms {

namespace {

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

} // namespace

OptionsIni OptionsIni::parse(std::string_view text) {
    OptionsIni ini;
    std::string current_section;
    std::size_t pos = 0;

    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            nl = text.size();
        }
        std::string_view line = trim(text.substr(pos, nl - pos));
        pos = (nl < text.size()) ? (nl + 1) : text.size();

        if (line.empty() || line.front() == ';' || line.front() == '#') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            current_section = std::string(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        std::string key(trim(line.substr(0, eq)));
        std::string_view val = trim(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
            val = val.substr(1, val.size() - 2);
        }
        ini.sections[current_section][std::move(key)] = std::string(val);
    }

    return ini;
}

std::string OptionsIni::get_string(
    std::string_view section,
    std::string_view key,
    std::string_view default_value) const {
    const auto sec_it = sections.find(std::string(section));
    if (sec_it == sections.end()) {
        return std::string(default_value);
    }
    const auto key_it = sec_it->second.find(std::string(key));
    if (key_it == sec_it->second.end()) {
        return std::string(default_value);
    }
    return key_it->second;
}

int OptionsIni::get_int(std::string_view section, std::string_view key, int default_value) const {
    const std::string val = get_string(section, key);
    if (val.empty()) {
        return default_value;
    }
    char* end = nullptr;
    const long parsed = std::strtol(val.c_str(), &end, 10);
    if (end == val.c_str()) {
        return default_value;
    }
    return static_cast<int>(parsed);
}

} // namespace gms
