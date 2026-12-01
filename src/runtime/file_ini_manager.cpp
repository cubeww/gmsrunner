#include "runtime/file_ini_manager.h"

#include "platform/vfs.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <miniz.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>

namespace gms {

namespace {

std::string_view trim_sv(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

// Self-contained RFC 1321 MD5 implementation (cross-platform, zero external dependencies)
struct Md5State {
    std::uint32_t a = 0x67452301u, b = 0xEFCDAB89u, c = 0x98BADCFEu, d = 0x10325476u;
    std::uint64_t total_bits = 0;
    std::uint8_t block[64]{};
    std::size_t block_len = 0;

    static std::uint32_t rotl(std::uint32_t x, std::uint32_t n) noexcept {
        return (x << n) | (x >> (32u - n));
    }

    void process_block(const std::uint8_t* p) noexcept {
        static constexpr std::uint32_t kShift[64] = {
            7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
            5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
            4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
            6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
        };
        static constexpr std::uint32_t kK[64] = {
            0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
            0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
            0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
            0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
            0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
            0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
            0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
            0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
        };
        std::uint32_t m[16];
        for (int i = 0; i < 16; ++i) {
            m[i] = static_cast<std::uint32_t>(p[i * 4]) |
                   (static_cast<std::uint32_t>(p[i * 4 + 1]) << 8u) |
                   (static_cast<std::uint32_t>(p[i * 4 + 2]) << 16u) |
                   (static_cast<std::uint32_t>(p[i * 4 + 3]) << 24u);
        }
        std::uint32_t A = a, B = b, C = c, D = d;
        for (std::uint32_t i = 0; i < 64u; ++i) {
            std::uint32_t F = 0, g = 0;
            if (i < 16u) { F = (B & C) | ((~B) & D); g = i; }
            else if (i < 32u) { F = (D & B) | ((~D) & C); g = (5u * i + 1u) % 16u; }
            else if (i < 48u) { F = B ^ C ^ D; g = (3u * i + 5u) % 16u; }
            else { F = C ^ (B | (~D)); g = (7u * i) % 16u; }
            const std::uint32_t tmp = D;
            D = C;
            C = B;
            B = B + rotl(A + F + kK[i] + m[g], kShift[i]);
            A = tmp;
        }
        a += A; b += B; c += C; d += D;
    }

    void update(const std::uint8_t* data, std::size_t len) noexcept {
        total_bits += static_cast<std::uint64_t>(len) * 8u;
        std::size_t i = 0;
        if (block_len > 0) {
            const std::size_t take = std::min(64u - block_len, len);
            std::memcpy(block + block_len, data, take);
            block_len += take;
            i += take;
            if (block_len == 64u) {
                process_block(block);
                block_len = 0;
            }
        }
        while (i + 64u <= len) {
            process_block(data + i);
            i += 64u;
        }
        if (i < len) {
            std::memcpy(block, data + i, len - i);
            block_len = len - i;
        }
    }

    std::string finalize() noexcept {
        block[block_len++] = 0x80u;
        if (block_len > 56u) {
            std::memset(block + block_len, 0, 64u - block_len);
            process_block(block);
            block_len = 0;
        }
        std::memset(block + block_len, 0, 56u - block_len);
        for (int i = 0; i < 8; ++i) {
            block[56 + i] = static_cast<std::uint8_t>((total_bits >> (i * 8)) & 0xFFu);
        }
        process_block(block);

        const std::uint32_t words[4] = {a, b, c, d};
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(32u);
        for (std::uint32_t w : words) {
            for (int i = 0; i < 4; ++i) {
                const std::uint8_t byte = static_cast<std::uint8_t>((w >> (i * 8)) & 0xFFu);
                out.push_back(kHex[(byte >> 4u) & 0xFu]);
                out.push_back(kHex[byte & 0xFu]);
            }
        }
        return out;
    }
};

std::string format_gm_real(double v) {
    if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15) {
        return std::to_string(static_cast<std::int64_t>(std::llround(v)));
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return buf;
}

} // namespace

void FileIniManager::clear_all() {
    if (ini_is_open_) {
        (void)ini_close();
    }
    for (auto& [h, tf] : text_files_) {
        if (tf.writable && tf.dirty && !tf.filename.empty() && vfs_ != nullptr) {
            std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(tf.content.data()), tf.content.size());
            (void)vfs_->write_save_file(tf.filename, bytes);
        }
    }
    text_files_.clear();
    for (auto& [h, bf] : bin_files_) {
        if (bf.writable && bf.dirty && !bf.filename.empty() && vfs_ != nullptr) {
            (void)vfs_->write_save_file(bf.filename, bf.data);
        }
    }
    bin_files_.clear();
    find_results_.clear();
    find_cursor_ = 0;
    buffers_.clear();
    next_text_handle_ = 1;
    next_bin_handle_ = 1;
    next_buffer_id_ = 0;
}

// ---------------------------------------------------------------------------
// INI Implementation
// ---------------------------------------------------------------------------

void FileIniManager::parse_ini_text(std::string_view text) {
    ini_sections_.clear();
    IniSection* cur_sec = nullptr;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = trim_sv(text.substr(pos, nl - pos));
        pos = (nl < text.size()) ? (nl + 1u) : text.size();

        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        if (line.front() == '[' && line.back() == ']' && line.size() >= 2u) {
            std::string sec_name(trim_sv(line.substr(1, line.size() - 2)));
            IniSection* existing = find_ini_section(sec_name);
            if (existing != nullptr) {
                cur_sec = existing;
            } else {
                ini_sections_.push_back(IniSection{std::move(sec_name), {}});
                cur_sec = &ini_sections_.back();
            }
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        if (cur_sec == nullptr) {
            ini_sections_.push_back(IniSection{"", {}});
            cur_sec = &ini_sections_.back();
        }
        std::string key(trim_sv(line.substr(0, eq)));
        std::string_view val_sv = trim_sv(line.substr(eq + 1u));
        if (val_sv.size() >= 2u &&
            ((val_sv.front() == '"' && val_sv.back() == '"') ||
             (val_sv.front() == '\'' && val_sv.back() == '\''))) {
            val_sv = val_sv.substr(1, val_sv.size() - 2);
        }
        std::string val(val_sv);
        bool updated = false;
        for (auto& e : cur_sec->entries) {
            if (iequals(e.key, key)) {
                e.value = val;
                updated = true;
                break;
            }
        }
        if (!updated) {
            cur_sec->entries.push_back(IniEntry{std::move(key), std::move(val)});
        }
    }
}

std::string FileIniManager::serialize_ini() const {
    std::string out;
    for (const IniSection& s : ini_sections_) {
        if (!s.name.empty()) {
            out += "[" + s.name + "]\r\n";
        }
        for (const IniEntry& e : s.entries) {
            out += e.key + "=\"" + e.value + "\"\r\n";
        }
    }
    return out;
}

FileIniManager::IniSection* FileIniManager::find_ini_section(std::string_view name) {
    for (auto& s : ini_sections_) {
        if (iequals(s.name, name)) return &s;
    }
    return nullptr;
}

const FileIniManager::IniSection* FileIniManager::find_ini_section(std::string_view name) const {
    for (const auto& s : ini_sections_) {
        if (iequals(s.name, name)) return &s;
    }
    return nullptr;
}

void FileIniManager::ini_open(std::string_view filename) {
    if (ini_is_open_) (void)ini_close();
    ini_sections_.clear();
    ini_filename_ = std::string(filename);
    ini_is_open_ = true;
    ini_dirty_ = false;
    if (vfs_ != nullptr && !filename.empty()) {
        if (auto bytes = vfs_->read_sandbox_file(filename); bytes) {
            parse_ini_text(std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
        }
    }
}

void FileIniManager::ini_open_from_string(std::string_view text) {
    if (ini_is_open_) (void)ini_close();
    ini_sections_.clear();
    ini_filename_.clear();
    ini_is_open_ = true;
    ini_dirty_ = false;
    parse_ini_text(text);
}

std::string FileIniManager::ini_close() {
    if (!ini_is_open_) return {};
    std::string serialized = serialize_ini();
    if (ini_dirty_ && !ini_filename_.empty() && vfs_ != nullptr) {
        std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(serialized.data()), serialized.size());
        (void)vfs_->write_save_file(ini_filename_, bytes);
    }
    ini_sections_.clear();
    ini_filename_.clear();
    ini_is_open_ = false;
    ini_dirty_ = false;
    return serialized;
}

std::string FileIniManager::ini_read_string(std::string_view section, std::string_view key, std::string_view def) const {
    const IniSection* sec = find_ini_section(section);
    if (sec == nullptr) return std::string(def);
    for (const auto& e : sec->entries) {
        if (iequals(e.key, key)) return e.value;
    }
    return std::string(def);
}

double FileIniManager::ini_read_real(std::string_view section, std::string_view key, double def) const {
    const IniSection* sec = find_ini_section(section);
    if (sec == nullptr) return def;
    for (const auto& e : sec->entries) {
        if (iequals(e.key, key)) {
            char* end = nullptr;
            const double v = std::strtod(e.value.c_str(), &end);
            return (end != e.value.c_str()) ? v : def;
        }
    }
    return def;
}

void FileIniManager::ini_write_string(std::string_view section, std::string_view key, std::string_view val) {
    if (!ini_is_open_) return;
    IniSection* sec = find_ini_section(section);
    if (sec == nullptr) {
        ini_sections_.push_back(IniSection{std::string(section), {}});
        sec = &ini_sections_.back();
    }
    for (auto& e : sec->entries) {
        if (iequals(e.key, key)) {
            e.value = std::string(val);
            ini_dirty_ = true;
            return;
        }
    }
    sec->entries.push_back(IniEntry{std::string(key), std::string(val)});
    ini_dirty_ = true;
}

void FileIniManager::ini_write_real(std::string_view section, std::string_view key, double val) {
    ini_write_string(section, key, format_gm_real(val));
}

bool FileIniManager::ini_key_exists(std::string_view section, std::string_view key) const {
    const IniSection* sec = find_ini_section(section);
    if (sec == nullptr) return false;
    for (const auto& e : sec->entries) {
        if (iequals(e.key, key)) return true;
    }
    return false;
}

bool FileIniManager::ini_section_exists(std::string_view section) const {
    return find_ini_section(section) != nullptr;
}

void FileIniManager::ini_key_delete(std::string_view section, std::string_view key) {
    IniSection* sec = find_ini_section(section);
    if (sec == nullptr) return;
    auto& vec = sec->entries;
    for (auto it = vec.begin(); it != vec.end(); ++it) {
        if (iequals(it->key, key)) {
            vec.erase(it);
            ini_dirty_ = true;
            return;
        }
    }
}

void FileIniManager::ini_section_delete(std::string_view section) {
    for (auto it = ini_sections_.begin(); it != ini_sections_.end(); ++it) {
        if (iequals(it->name, section)) {
            ini_sections_.erase(it);
            ini_dirty_ = true;
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Text File API
// ---------------------------------------------------------------------------

std::int32_t FileIniManager::file_text_open_read(std::string_view filename) {
    if (vfs_ == nullptr) return -1;
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return -1;
    TextFile tf{};
    tf.filename = std::string(filename);
    tf.content.assign(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    tf.pos = 0;
    tf.writable = false;
    const std::int32_t h = next_text_handle_++;
    text_files_[h] = std::move(tf);
    return h;
}

std::int32_t FileIniManager::file_text_open_write(std::string_view filename) {
    TextFile tf{};
    tf.filename = std::string(filename);
    tf.writable = true;
    tf.dirty = true;
    const std::int32_t h = next_text_handle_++;
    text_files_[h] = std::move(tf);
    return h;
}

std::int32_t FileIniManager::file_text_open_append(std::string_view filename) {
    TextFile tf{};
    tf.filename = std::string(filename);
    tf.writable = true;
    tf.dirty = true;
    if (vfs_ != nullptr) {
        if (auto bytes = vfs_->read_sandbox_file(filename); bytes) {
            tf.content.assign(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
        }
    }
    const std::int32_t h = next_text_handle_++;
    text_files_[h] = std::move(tf);
    return h;
}

std::int32_t FileIniManager::file_text_open_from_string(std::string_view text) {
    TextFile tf{};
    tf.content = std::string(text);
    tf.pos = 0;
    tf.writable = false;
    const std::int32_t h = next_text_handle_++;
    text_files_[h] = std::move(tf);
    return h;
}

void FileIniManager::file_text_close(std::int32_t handle) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end()) return;
    if (it->second.writable && it->second.dirty && !it->second.filename.empty() && vfs_ != nullptr) {
        std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(it->second.content.data()), it->second.content.size());
        (void)vfs_->write_save_file(it->second.filename, bytes);
    }
    text_files_.erase(it);
}

bool FileIniManager::file_text_eof(std::int32_t handle) const noexcept {
    const auto it = text_files_.find(handle);
    return it == text_files_.end() || it->second.pos >= it->second.content.size();
}

bool FileIniManager::file_text_eoln(std::int32_t handle) const noexcept {
    const auto it = text_files_.find(handle);
    if (it == text_files_.end() || it->second.pos >= it->second.content.size()) return true;
    const char c = it->second.content[it->second.pos];
    return c == '\r' || c == '\n';
}

double FileIniManager::file_text_read_real(std::int32_t handle) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end()) return 0.0;
    const std::string& s = it->second.content;
    std::size_t& p = it->second.pos;
    while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    if (p == s.size()) return 0.0;
    const char* start = s.c_str() + p;
    char* end = nullptr;
    const double val = std::strtod(start, &end);
    p += static_cast<std::size_t>(end - start);
    return val;
}

std::string FileIniManager::file_text_read_string(std::int32_t handle) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end()) return {};
    const std::string& s = it->second.content;
    std::size_t& p = it->second.pos;
    const std::size_t start = p;
    while (p < s.size() && s[p] != '\r' && s[p] != '\n') ++p;
    return s.substr(start, p - start);
}

std::string FileIniManager::file_text_readln(std::int32_t handle) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end()) return {};
    const std::string& s = it->second.content;
    std::size_t& p = it->second.pos;
    const std::size_t start = p;
    while (p < s.size() && s[p] != '\r' && s[p] != '\n') ++p;
    std::string line = s.substr(start, p - start);
    if (p < s.size() && s[p] == '\r') ++p;
    if (p < s.size() && s[p] == '\n') ++p;
    return line;
}

void FileIniManager::file_text_write_real(std::int32_t handle, double val) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end() || !it->second.writable) return;
    it->second.content += format_gm_real(val);
    it->second.dirty = true;
}

void FileIniManager::file_text_write_string(std::int32_t handle, std::string_view str) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end() || !it->second.writable) return;
    it->second.content.append(str.data(), str.size());
    it->second.dirty = true;
}

void FileIniManager::file_text_writeln(std::int32_t handle) {
    auto it = text_files_.find(handle);
    if (it == text_files_.end() || !it->second.writable) return;
    it->second.content += "\r\n";
    it->second.dirty = true;
}

// ---------------------------------------------------------------------------
// Binary File API
// ---------------------------------------------------------------------------

std::int32_t FileIniManager::file_bin_open(std::string_view filename, int mod) {
    // mod: 0=read, 1=write, 2=read+write
    BinFile bf{};
    bf.filename = std::string(filename);
    bf.writable = (mod != 0);
    if (mod == 0 || mod == 2) {
        if (vfs_ != nullptr) {
            if (auto bytes = vfs_->read_sandbox_file(filename); bytes) {
                bf.data = std::move(bytes.value());
            } else if (mod == 0) {
                return -1;
            }
        } else if (mod == 0) {
            return -1;
        }
    } else {
        bf.dirty = true;
    }
    const std::int32_t h = next_bin_handle_++;
    bin_files_[h] = std::move(bf);
    return h;
}

void FileIniManager::file_bin_close(std::int32_t handle) {
    auto it = bin_files_.find(handle);
    if (it == bin_files_.end()) return;
    if (it->second.writable && it->second.dirty && !it->second.filename.empty() && vfs_ != nullptr) {
        (void)vfs_->write_save_file(it->second.filename, it->second.data);
    }
    bin_files_.erase(it);
}

std::int64_t FileIniManager::file_bin_size(std::int32_t handle) const noexcept {
    const auto it = bin_files_.find(handle);
    return (it != bin_files_.end()) ? static_cast<std::int64_t>(it->second.data.size()) : 0;
}

std::int64_t FileIniManager::file_bin_position(std::int32_t handle) const noexcept {
    const auto it = bin_files_.find(handle);
    return (it != bin_files_.end()) ? static_cast<std::int64_t>(it->second.pos) : 0;
}

void FileIniManager::file_bin_seek(std::int32_t handle, std::int64_t pos) {
    auto it = bin_files_.find(handle);
    if (it == bin_files_.end()) return;
    it->second.pos = static_cast<std::size_t>(std::clamp<std::int64_t>(pos, 0, static_cast<std::int64_t>(it->second.data.size())));
}

void FileIniManager::file_bin_rewrite(std::int32_t handle) {
    auto it = bin_files_.find(handle);
    if (it == bin_files_.end() || !it->second.writable) return;
    it->second.data.clear();
    it->second.pos = 0;
    it->second.dirty = true;
}

void FileIniManager::file_bin_write_byte(std::int32_t handle, std::uint8_t byte) {
    auto it = bin_files_.find(handle);
    if (it == bin_files_.end() || !it->second.writable) return;
    if (it->second.pos >= it->second.data.size()) {
        it->second.data.resize(it->second.pos + 1u, 0u);
    }
    it->second.data[it->second.pos++] = byte;
    it->second.dirty = true;
}

std::uint8_t FileIniManager::file_bin_read_byte(std::int32_t handle) {
    auto it = bin_files_.find(handle);
    if (it == bin_files_.end() || it->second.pos >= it->second.data.size()) return 0u;
    return it->second.data[it->second.pos++];
}

// ---------------------------------------------------------------------------
// File / Directory / Filename Helpers
// ---------------------------------------------------------------------------

bool FileIniManager::file_exists(std::string_view filename) const {
    return vfs_ != nullptr && vfs_->sandbox_exists(filename);
}
bool FileIniManager::file_delete(std::string_view filename) const {
    return vfs_ != nullptr && static_cast<bool>(vfs_->delete_save_file(filename));
}
bool FileIniManager::file_rename(std::string_view old_name, std::string_view new_name) const {
    return vfs_ != nullptr && static_cast<bool>(vfs_->rename_save_file(old_name, new_name));
}
bool FileIniManager::file_copy(std::string_view src_name, std::string_view dst_name) const {
    return vfs_ != nullptr && static_cast<bool>(vfs_->copy_file_to_save(src_name, dst_name));
}
bool FileIniManager::directory_exists(std::string_view dir) const {
    return vfs_ != nullptr && vfs_->directory_exists(dir);
}
bool FileIniManager::directory_create(std::string_view dir) const {
    return vfs_ != nullptr && static_cast<bool>(vfs_->create_directory(dir));
}
bool FileIniManager::directory_destroy(std::string_view dir) const {
    return vfs_ != nullptr && static_cast<bool>(vfs_->destroy_directory(dir));
}

std::string FileIniManager::file_find_first(std::string_view mask, int attr) {
    find_results_.clear();
    find_cursor_ = 0;
    if (vfs_ == nullptr) return {};
    find_results_ = vfs_->find_files(mask, static_cast<std::uint32_t>(attr));
    if (find_results_.empty()) return {};
    return find_results_[find_cursor_++];
}

std::string FileIniManager::file_find_next() {
    if (find_cursor_ >= find_results_.size()) return {};
    return find_results_[find_cursor_++];
}

void FileIniManager::file_find_close() {
    find_results_.clear();
    find_cursor_ = 0;
}

std::string FileIniManager::filename_name(std::string_view path) {
    const std::size_t sep = path.find_last_of("/\\");
    return (sep == std::string_view::npos) ? std::string(path) : std::string(path.substr(sep + 1u));
}

std::string FileIniManager::filename_path(std::string_view path) {
    const std::size_t sep = path.find_last_of("/\\");
    return (sep == std::string_view::npos) ? std::string{} : std::string(path.substr(0, sep + 1u));
}

std::string FileIniManager::filename_dir(std::string_view path) {
    const std::size_t sep = path.find_last_of("/\\");
    return (sep == std::string_view::npos) ? std::string{} : std::string(path.substr(0, sep));
}

std::string FileIniManager::filename_drive(std::string_view path) {
    if (path.size() >= 2u && path[1] == ':') return std::string(path.substr(0, 2));
    return {};
}

std::string FileIniManager::filename_ext(std::string_view path) {
    const std::size_t sep = path.find_last_of("/\\");
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (sep != std::string_view::npos && dot < sep)) return {};
    return std::string(path.substr(dot));
}

std::string FileIniManager::filename_change_ext(std::string_view path, std::string_view new_ext) {
    const std::size_t sep = path.find_last_of("/\\");
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (sep != std::string_view::npos && dot < sep)) {
        return std::string(path) + std::string(new_ext);
    }
    return std::string(path.substr(0, dot)) + std::string(new_ext);
}

// ---------------------------------------------------------------------------
// Minimal Buffer API (buffer_u8=1..buffer_text=13)
// ---------------------------------------------------------------------------

std::int32_t FileIniManager::buffer_create(std::size_t size, int type, std::size_t alignment) {
    if (size == 0 || size > std::numeric_limits<std::int32_t>::max() || alignment == 0 || alignment > 1024u) return -1;
    BufferObj b{};
    b.data.assign(size, 0u);
    b.pos = 0;
    b.type = type;
    b.alignment = std::bit_ceil(alignment & std::size_t{0x1ff});
    const std::int32_t id = next_buffer_id_++;
    buffers_[id] = std::move(b);
    return id;
}

std::int32_t FileIniManager::buffer_create_from_bytes(
    const std::uint8_t* bytes, std::size_t size, int type, std::size_t alignment) {
    if (size > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()) ||
        alignment == 0u || alignment > 1024u) {
        return -1;
    }
    BufferObj b{};
    if (size > 0u) {
        b.data.resize(size, 0u);
        if (bytes != nullptr) std::memcpy(b.data.data(), bytes, size);
    }
    b.pos = 0;
    b.used_size = size;
    b.type = type;
    b.alignment = std::bit_ceil(alignment & std::size_t{0x1ff});
    const std::int32_t id = next_buffer_id_++;
    buffers_[id] = std::move(b);
    return id;
}

std::int32_t FileIniManager::buffer_load(std::string_view filename) {
    if (vfs_ == nullptr) return -1;
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return -1;
    BufferObj b{};
    b.used_size = bytes.value().size();
    b.data = std::move(bytes.value());
    b.pos = 0;
    b.type = 0;
    b.alignment = 1;
    const std::int32_t id = next_buffer_id_++;
    buffers_[id] = std::move(b);
    return id;
}

bool FileIniManager::buffer_load_ext(std::int32_t id, std::string_view filename, std::int64_t offset) {
    if (vfs_ == nullptr || offset < 0) return false;
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return false;
    return buffer_write_raw_bytes(id, static_cast<std::size_t>(offset), bytes.value().data(), bytes.value().size());
}

bool FileIniManager::buffer_load_partial(
    std::int32_t id, std::string_view filename, std::int64_t src_offset, std::int64_t src_len, std::int64_t dest_offset) {
    if (vfs_ == nullptr || src_offset < 0 || src_len < 0 || dest_offset < 0) return false;
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return false;
    const std::size_t s0 = static_cast<std::size_t>(src_offset);
    if (s0 >= bytes.value().size()) return false;
    const std::size_t avail = bytes.value().size() - s0;
    const std::size_t cnt = (src_len == 0) ? avail : std::min<std::size_t>(static_cast<std::size_t>(src_len), avail);
    return buffer_write_raw_bytes(id, static_cast<std::size_t>(dest_offset), bytes.value().data() + s0, cnt);
}

bool FileIniManager::buffer_save(std::int32_t id, std::string_view filename) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || vfs_ == nullptr) return false;
    return static_cast<bool>(vfs_->write_save_file(filename, it->second.data));
}

bool FileIniManager::buffer_save_ext(std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || vfs_ == nullptr || offset < 0 || size < 0) return false;
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 > it->second.data.size()) return false;
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    return static_cast<bool>(vfs_->write_save_file(
        filename, std::span<const std::uint8_t>(it->second.data.data() + s0, cnt)));
}

void FileIniManager::buffer_delete(std::int32_t id) { buffers_.erase(id); }
bool FileIniManager::buffer_exists(std::int32_t id) const noexcept { return buffers_.find(id) != buffers_.end(); }

std::int64_t FileIniManager::buffer_get_size(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? static_cast<std::int64_t>(it->second.data.size()) : 0;
}

int FileIniManager::buffer_get_type(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? it->second.type : -1;
}

std::int64_t FileIniManager::buffer_get_alignment(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? static_cast<std::int64_t>(it->second.alignment) : 1;
}

std::int64_t FileIniManager::buffer_get_used_size(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? static_cast<std::int64_t>(it->second.used_size) : 0;
}

void FileIniManager::buffer_set_used_size(std::int32_t id, std::int64_t used) {
    auto it = buffers_.find(id);
    if (it == buffers_.end()) return;
    it->second.used_size = static_cast<std::size_t>(
        std::clamp<std::int64_t>(used, 0, static_cast<std::int64_t>(it->second.data.size())));
}

void* FileIniManager::buffer_get_address(std::int32_t id) noexcept {
    auto it = buffers_.find(id);
    return (it != buffers_.end() && !it->second.data.empty()) ? it->second.data.data() : nullptr;
}

int FileIniManager::buffer_sizeof(int data_type) noexcept {
    switch (data_type) {
        case 1: case 2: case 10: return 1; // u8, s8, bool
        case 3: case 4: case 7:  return 2; // u16, s16, f16
        case 5: case 6: case 8:  return 4; // u32, s32, f32
        case 9: case 12:         return 8; // f64, u64
        default: return 0;
    }
}

const std::vector<std::uint8_t>* FileIniManager::buffer_raw_bytes(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? &it->second.data : nullptr;
}

std::vector<std::uint8_t>* FileIniManager::buffer_raw_bytes_mut(std::int32_t id) noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? &it->second.data : nullptr;
}

bool FileIniManager::buffer_write_raw_bytes(
    std::int32_t id, std::size_t offset, const std::uint8_t* src, std::size_t len) {
    auto it = buffers_.find(id);
    if (it == buffers_.end()) return false;
    BufferObj& b = it->second;
    if (len == 0u) return true;
    const std::size_t end = offset + len;
    if (end > b.data.size()) {
        if (b.type == 1) { // buffer_grow
            b.data.resize(end, 0u);
        } else {
            if (offset >= b.data.size()) return false;
            len = b.data.size() - offset;
        }
    }
    if (src != nullptr && len > 0u) {
        std::memcpy(b.data.data() + offset, src, len);
    }
    b.used_size = std::max(b.used_size, offset + len);
    return true;
}

namespace {

constexpr int kBufferGrow = 1;
constexpr int kBufferWrap = 2;
constexpr std::size_t kMaxBufferSize = std::numeric_limits<std::int32_t>::max();

// Offsets in wrap buffers can span either end, including on a relative seek.
std::size_t wrapped_offset(std::int64_t offset, std::size_t size) noexcept {
    const auto period = static_cast<std::int64_t>(size);
    const auto rem = offset % period;
    return static_cast<std::size_t>(rem < 0 ? rem + period : rem);
}

std::string encode_buffer_value(int type, const RValue& val) {
    auto bytes = [](const auto& v) { return std::string(reinterpret_cast<const char*>(&v), sizeof(v)); };
    switch (type) {
        case 1: case 2: return bytes(static_cast<std::uint8_t>(val.as_int64()));
        case 3: case 4: return bytes(static_cast<std::uint16_t>(val.as_int64()));
        case 5: case 6: return bytes(static_cast<std::uint32_t>(val.as_int64()));
        case 8: return bytes(static_cast<float>(val.as_real()));
        case 9: return bytes(val.as_real());
        case 10: return bytes(static_cast<std::uint8_t>(val.as_bool()));
        case 11: {
            std::string str = val.to_gml_string();
            str.push_back('\0');
            return str;
        }
        case 12: return bytes(val.as_int64());
        case 13: return val.to_gml_string();
        default: return {};
    }
}

// The caller checks the available size for non-wrapping buffers.
void write_buffer_bytes(std::vector<std::uint8_t>& data, std::size_t pos, std::string_view bytes) {
    while (!bytes.empty()) {
        const std::size_t count = std::min(data.size() - pos, bytes.size());
        std::memcpy(data.data() + pos, bytes.data(), count);
        bytes.remove_prefix(count);
        pos = 0;
    }
}

} // namespace

void FileIniManager::BufferObj::align_cursor() noexcept {
    const auto padding = (0u - pos - alignment_offset) & (alignment - 1u);
    pos += padding;
    wrap_cursor();
}

void FileIniManager::BufferObj::wrap_cursor() noexcept {
    if (type == kBufferWrap && !data.empty() && pos >= data.size()) {
        const std::size_t physical = pos % data.size();
        alignment_offset = (alignment_offset + pos - physical) & (alignment - 1u);
        pos = physical;
    }
}

void FileIniManager::buffer_resize(std::int32_t id, std::size_t new_size) {
    auto it = buffers_.find(id);
    if (it == buffers_.end() || new_size > kMaxBufferSize) return;
    it->second.data.resize(new_size, 0u);
    if (it->second.used_size > new_size) it->second.used_size = new_size;
    if (it->second.pos >= new_size) {
        it->second.pos = 0;
        it->second.alignment_offset = 0;
    }
}

std::int64_t FileIniManager::buffer_seek(std::int32_t id, int base, std::int64_t offset) {
    auto it = buffers_.find(id);
    if (it == buffers_.end()) return 0;
    BufferObj& b = it->second;
    offset = std::clamp<std::int64_t>(offset, INT32_MIN, INT32_MAX);
    const auto size = static_cast<std::int64_t>(b.data.size());
    switch (base) {
        case 0:
            b.pos = static_cast<std::size_t>(std::max<std::int64_t>(0, offset));
            b.alignment_offset = 0;
            break;
        case 1: {
            const auto next = static_cast<std::int64_t>(b.pos) + offset;
            if (b.type == kBufferWrap && size > 0) {
                b.pos = wrapped_offset(next, b.data.size());
                b.alignment_offset = (b.alignment_offset + static_cast<std::size_t>(next) - b.pos) & (b.alignment - 1u);
            } else {
                b.pos = static_cast<std::size_t>(std::clamp<std::int64_t>(next, 0, INT32_MAX));
            }
            break;
        }
        case 2:
            b.pos = static_cast<std::size_t>(size - std::clamp<std::int64_t>(offset, 0, size));
            b.alignment_offset = 0;
            break;
    }
    return static_cast<std::int64_t>(b.pos);
}

std::int64_t FileIniManager::buffer_tell(std::int32_t id) const noexcept {
    const auto it = buffers_.find(id);
    return (it != buffers_.end()) ? static_cast<std::int64_t>(it->second.pos) : 0;
}

RValue FileIniManager::read_typed_at(const BufferObj& b, std::size_t& pos, int data_type) {
    const auto& data = b.data;
    if (data.empty()) return RValue::make_real(0.0);
    if (b.type == kBufferWrap) pos %= data.size();
    if (pos >= data.size()) return RValue::make_real(0.0);

    auto read = [&]<typename T>(T value) {
        const auto available = data.size() - pos;
        if (b.type != kBufferWrap && sizeof(T) > available) return value;
        auto* bytes = reinterpret_cast<std::uint8_t*>(&value);
        std::size_t remaining = sizeof(T);
        std::size_t source = pos;
        while (remaining > 0) {
            const auto n = std::min(remaining, data.size() - source);
            std::memcpy(bytes, data.data() + source, n);
            bytes += n;
            remaining -= n;
            source = 0;
        }
        pos += sizeof(T);
        return value;
    };
    switch (data_type) {
        case 1: return RValue::make_real(read(std::uint8_t{}));
        case 2: return RValue::make_real(read(std::int8_t{}));
        case 3: return RValue::make_real(read(std::uint16_t{}));
        case 4: return RValue::make_real(read(std::int16_t{}));
        case 5: return RValue::make_real(read(std::uint32_t{}));
        case 6: return RValue::make_real(read(std::int32_t{}));
        case 8: return RValue::make_real(read(float{}));
        case 9: return RValue::make_real(read(double{}));
        case 10: return RValue::make_bool(read(std::uint8_t{}) != 0);
        case 12: return RValue::make_int64(read(std::int64_t{}));
        case 11: case 13: {
            // Native reads stop at the first zero or physical end, even for wrap buffers.
            const auto* start = reinterpret_cast<const char*>(data.data() + pos);
            const auto available = data.size() - pos;
            const auto* end = static_cast<const char*>(std::memchr(start, 0, available));
            const auto length = end ? static_cast<std::size_t>(end - start) : available;
            pos += length + 1u;
            return RValue::make_string(std::string(start, length));
        }
        default: return RValue::make_real(0.0);
    }
}

RValue FileIniManager::buffer_read(std::int32_t id, int data_type) {
    auto it = buffers_.find(id);
    if (it == buffers_.end()) return RValue::make_real(0.0);
    BufferObj& b = it->second;
    b.align_cursor();
    RValue value = read_typed_at(b, b.pos, data_type);
    if (data_type != 11 && data_type != 13) b.wrap_cursor();
    return value;
}

int FileIniManager::buffer_write(std::int32_t id, int data_type, const RValue& val) {
    auto it = buffers_.find(id);
    if (it == buffers_.end()) return -1;
    BufferObj& b = it->second;
    b.align_cursor();
    if (b.pos >= b.data.size() && b.type != kBufferGrow) return -2;
    const auto bytes = encode_buffer_value(data_type, val);
    if (bytes.empty() && data_type != 13) return -1;
    if (b.pos > kMaxBufferSize || bytes.size() > kMaxBufferSize - b.pos) return -2;
    const std::size_t end = b.pos + bytes.size();
    if (end > b.data.size() && b.type != kBufferWrap) {
        if (b.type != kBufferGrow) return -2;
        std::size_t capacity = std::max<std::size_t>(1, b.data.size());
        while (capacity < end) capacity = std::min(kMaxBufferSize, capacity * 2u);
        b.data.resize(capacity, 0u);
    }
    write_buffer_bytes(b.data, b.pos, bytes);
    b.pos = end;
    b.used_size = std::max(b.used_size, std::min(end, b.data.size()));
    // The native u8/s8 fast path wraps at the beginning of the next operation.
    if (data_type != 1 && data_type != 2) b.wrap_cursor();
    return 0;
}

RValue FileIniManager::buffer_peek(std::int32_t id, std::int64_t offset, int data_type) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || offset > INT32_MAX) return RValue::make_real(0.0);
    auto pos = static_cast<std::size_t>(offset);
    return read_typed_at(it->second, pos, data_type);
}

void FileIniManager::buffer_poke(std::int32_t id, std::int64_t offset, int data_type, const RValue& val) {
    auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || offset > INT32_MAX) return;
    BufferObj& b = it->second;
    if (b.data.empty()) return;
    auto pos = static_cast<std::size_t>(offset);
    const auto bytes = encode_buffer_value(data_type, val);
    if (b.type == kBufferWrap) pos %= b.data.size();
    else if (pos >= b.data.size() || bytes.size() > b.data.size() - pos) return;
    write_buffer_bytes(b.data, pos, bytes);
    b.used_size = std::max(b.used_size, std::min(pos + bytes.size(), b.data.size()));
}

void FileIniManager::buffer_copy(std::int32_t src_id, std::int64_t src_off, std::int64_t size, std::int32_t dst_id, std::int64_t dst_off) {
    auto sit = buffers_.find(src_id);
    auto dit = buffers_.find(dst_id);
    if (sit == buffers_.end() || dit == buffers_.end() || size == 0 || size > INT32_MAX) return;
    const BufferObj& src = sit->second;
    BufferObj& dst = dit->second;
    const auto src_size = src.data.size();
    if (src_size == 0) return;
    auto count = size < 0 ? src_size : static_cast<std::size_t>(size);
    std::size_t read;
    if (src.type == kBufferWrap) {
        read = wrapped_offset(src_off, src_size);
    } else {
        read = static_cast<std::size_t>(std::clamp<std::int64_t>(src_off, 0, src_size - 1));
        count = std::min(count, src_size - read);
    }
    std::size_t write;
    if (dst.type == kBufferGrow || dst.data.empty()) {
        if (dst_off > INT32_MAX) return;
        write = static_cast<std::size_t>(std::max<std::int64_t>(dst_off, 0));
        if (count > kMaxBufferSize - write) return;
        if (write + count > dst.data.size()) dst.data.resize(write + count);
    } else if (dst.type == kBufferWrap) {
        write = wrapped_offset(dst_off, dst.data.size());
    } else {
        if (dst_off >= static_cast<std::int64_t>(dst.data.size())) return;
        write = static_cast<std::size_t>(std::max<std::int64_t>(dst_off, 0));
        count = std::min(count, dst.data.size() - write);
    }
    while (count > 0) {
        const auto chunk = std::min({count, src_size - read, dst.data.size() - write});
        std::memmove(dst.data.data() + write, src.data.data() + read, chunk);
        count -= chunk;
        read = (read + chunk) % src_size;
        write = (write + chunk) % dst.data.size();
    }
}

void FileIniManager::buffer_fill(std::int32_t id, std::int64_t offset, int data_type, const RValue& val, std::int64_t size) {
    auto it = buffers_.find(id);
    if (it == buffers_.end() || it->second.data.empty() || size == 0 || size > INT32_MAX) return;
    BufferObj& b = it->second;
    std::size_t pos;
    auto count = size < 0 ? b.data.size() : static_cast<std::size_t>(size);
    if (b.type == kBufferWrap) {
        pos = wrapped_offset(offset, b.data.size());
    } else {
        if (offset < 0 || offset >= static_cast<std::int64_t>(b.data.size())) return;
        pos = static_cast<std::size_t>(offset);
        count = std::min(count, b.data.size() - pos);
    }
    const auto bytes = encode_buffer_value(data_type, val);
    if (bytes.empty()) return;
    while (count > 0) {
        if (pos % b.alignment == 0 && bytes.size() <= count) {
            write_buffer_bytes(b.data, pos % b.data.size(), bytes);
            pos += bytes.size();
            count -= bytes.size();
        } else {
            b.data[pos % b.data.size()] = 0;
            ++pos;
            --count;
        }
    }
}

std::string FileIniManager::buffer_base64_encode(std::int32_t id, std::int64_t offset, std::int64_t size) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || size <= 0) return {};
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 >= it->second.data.size()) return {};
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    return base64_encode_bytes(it->second.data.data() + s0, cnt);
}

std::int32_t FileIniManager::buffer_base64_decode(std::string_view b64) {
    std::vector<std::uint8_t> raw = base64_decode_bytes(b64);
    BufferObj b{};
    b.used_size = raw.size();
    b.data = std::move(raw);
    b.type = 0;
    b.alignment = 1;
    const std::int32_t id = next_buffer_id_++;
    buffers_[id] = std::move(b);
    return id;
}

bool FileIniManager::buffer_base64_decode_ext(std::int32_t id, std::string_view b64, std::int64_t offset) {
    if (offset < 0) return false;
    std::vector<std::uint8_t> raw = base64_decode_bytes(b64);
    return buffer_write_raw_bytes(id, static_cast<std::size_t>(offset), raw.data(), raw.size());
}

std::string FileIniManager::buffer_md5(std::int32_t id, std::int64_t offset, std::int64_t size) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || size <= 0) return {};
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 >= it->second.data.size()) return {};
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    return md5_bytes(it->second.data.data() + s0, cnt);
}

std::string FileIniManager::buffer_sha1(std::int32_t id, std::int64_t offset, std::int64_t size) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || size <= 0) return {};
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 >= it->second.data.size()) return {};
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    return sha1_bytes(it->second.data.data() + s0, cnt);
}

std::uint32_t FileIniManager::buffer_crc32(std::int32_t id, std::int64_t offset, std::int64_t size) const {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || size <= 0) return 0u;
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 >= it->second.data.size()) return 0u;
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    return static_cast<std::uint32_t>(mz_crc32(MZ_CRC32_INIT, it->second.data.data() + s0, cnt));
}

std::int32_t FileIniManager::buffer_compress(std::int32_t id, std::int64_t offset, std::int64_t size) {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || offset < 0 || size < 0) return -1;
    const std::size_t s0 = static_cast<std::size_t>(offset);
    if (s0 > it->second.data.size()) return -1;
    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(size), it->second.data.size() - s0);
    mz_ulong dst_len = mz_compressBound(static_cast<mz_ulong>(cnt));
    std::vector<std::uint8_t> out(static_cast<std::size_t>(dst_len));
    const int rc = mz_compress2(
        out.data(), &dst_len,
        it->second.data.data() + s0, static_cast<mz_ulong>(cnt),
        MZ_DEFAULT_COMPRESSION);
    if (rc != MZ_OK) return -1;
    out.resize(static_cast<std::size_t>(dst_len));
    return buffer_create_from_bytes(out.data(), out.size(), 0, 1);
}

std::int32_t FileIniManager::buffer_decompress(std::int32_t id) {
    const auto it = buffers_.find(id);
    if (it == buffers_.end() || it->second.data.empty()) return -1;
    const std::uint8_t* src = it->second.data.data();
    const mz_ulong src_len = static_cast<mz_ulong>(it->second.data.size());
    std::size_t cap = std::max<std::size_t>(256u, it->second.data.size() * 4u);
    std::vector<std::uint8_t> out;
    for (int attempt = 0; attempt < 16; ++attempt) {
        out.resize(cap);
        mz_ulong dst_len = static_cast<mz_ulong>(cap);
        const int rc = mz_uncompress(out.data(), &dst_len, src, src_len);
        if (rc == MZ_OK) {
            out.resize(static_cast<std::size_t>(dst_len));
            return buffer_create_from_bytes(out.data(), out.size(), 0, 1);
        }
        if (rc != MZ_BUF_ERROR || cap >= (256u * 1024u * 1024u)) {
            return -1;
        }
        cap *= 2u;
    }
    return -1;
}

void FileIniManager::buffer_async_group_begin(std::string_view groupname) {
    in_async_group_ = true;
    async_group_name_ = std::string(groupname);
    async_group_ok_ = true;
}

void FileIniManager::buffer_async_group_option(std::string_view, const RValue&) {}

std::int32_t FileIniManager::buffer_async_group_end(bool& out_status) {
    in_async_group_ = false;
    out_status = async_group_ok_;
    return next_async_id_++;
}

std::int32_t FileIniManager::buffer_save_async(
    std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size, bool& out_ok) {
    const bool ok = (size <= 0 && offset == 0)
        ? buffer_save(id, filename)
        : buffer_save_ext(id, filename, offset, size);
    if (in_async_group_) async_group_ok_ = async_group_ok_ && ok;
    out_ok = ok;
    return in_async_group_ ? 0 : next_async_id_++;
}

std::int32_t FileIniManager::buffer_load_async(
    std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size, bool& out_ok) {
    const bool ok = (size > 0)
        ? buffer_load_partial(id, filename, 0, size, offset)
        : buffer_load_ext(id, filename, offset);
    if (in_async_group_) async_group_ok_ = async_group_ok_ && ok;
    out_ok = ok;
    return in_async_group_ ? 0 : next_async_id_++;
}

// ---------------------------------------------------------------------------
// Base64 & MD5 Utilities
// ---------------------------------------------------------------------------

std::string FileIniManager::base64_encode_bytes(const std::uint8_t* data, std::size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < len; i += 3u) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
        const std::uint32_t b2 = (i + 2u < len) ? data[i + 2u] : 0u;
        const std::uint32_t triple = (b0 << 16u) | (b1 << 8u) | b2;
        out.push_back(kTab[(triple >> 18u) & 0x3Fu]);
        out.push_back(kTab[(triple >> 12u) & 0x3Fu]);
        out.push_back((i + 1u < len) ? kTab[(triple >> 6u) & 0x3Fu] : '=');
        out.push_back((i + 2u < len) ? kTab[triple & 0x3Fu] : '=');
    }
    return out;
}

std::vector<std::uint8_t> FileIniManager::base64_decode_bytes(std::string_view b64) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<std::uint8_t> out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (char c : b64) {
        if (c == '=') break;
        const int v = val(c);
        if (v < 0) continue;
        acc = (acc << 6u) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string FileIniManager::md5_bytes(const std::uint8_t* data, std::size_t len) {
    Md5State st{};
    st.update(data, len);
    return st.finalize();
}

std::string FileIniManager::md5_string_utf8(std::string_view str) {
    return md5_bytes(reinterpret_cast<const std::uint8_t*>(str.data()), str.size());
}

std::string FileIniManager::md5_string_unicode(std::string_view str) {
    // GM md5_string_unicode hashes UTF-16LE bytes (matching Windows runner)
    std::vector<std::uint8_t> utf16;
    utf16.reserve(str.size() * 2u);
    for (char c : str) {
        utf16.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(c)));
        utf16.push_back(0u);
    }
    return md5_bytes(utf16.data(), utf16.size());
}

std::string FileIniManager::md5_file(std::string_view filename) const {
    if (vfs_ == nullptr) return {};
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return {};
    return md5_bytes(bytes.value().data(), bytes.value().size());
}

namespace {

inline std::uint32_t sha1_rotl(std::uint32_t x, std::uint32_t n) noexcept {
    return (x << n) | (x >> (32u - n));
}

} // namespace

std::string FileIniManager::sha1_bytes(const std::uint8_t* data, std::size_t len) {
    std::uint32_t h0 = 0x67452301u;
    std::uint32_t h1 = 0xEFCDAB89u;
    std::uint32_t h2 = 0x98BADCFEu;
    std::uint32_t h3 = 0x10325476u;
    std::uint32_t h4 = 0xC3D2E1F0u;

    const std::uint64_t bit_len = static_cast<std::uint64_t>(len) * 8u;
    std::vector<std::uint8_t> msg;
    msg.reserve(((len + 9u + 63u) / 64u) * 64u);
    if (data != nullptr && len > 0u) {
        msg.insert(msg.end(), data, data + len);
    }
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) {
        msg.push_back(0u);
    }
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }

    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64u) {
        std::uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            const std::size_t o = chunk + static_cast<std::size_t>(i) * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[o]) << 24u) |
                   (static_cast<std::uint32_t>(msg[o + 1u]) << 16u) |
                   (static_cast<std::uint32_t>(msg[o + 2u]) << 8u) |
                   static_cast<std::uint32_t>(msg[o + 3u]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = sha1_rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
        }
        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const std::uint32_t temp = sha1_rotl(a, 5u) + f + e + k + w[i];
            e = d; d = c; c = sha1_rotl(b, 30u); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    char hex[41]{};
    std::snprintf(hex, sizeof(hex), "%08x%08x%08x%08x%08x", h0, h1, h2, h3, h4);
    return std::string(hex, 40u);
}

std::string FileIniManager::sha1_string_utf8(std::string_view str) {
    return sha1_bytes(reinterpret_cast<const std::uint8_t*>(str.data()), str.size());
}

std::string FileIniManager::sha1_string_unicode(std::string_view str) {
    std::vector<std::uint8_t> utf16;
    utf16.reserve(str.size() * 2u);
    for (char c : str) {
        utf16.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(c)));
        utf16.push_back(0u);
    }
    return sha1_bytes(utf16.data(), utf16.size());
}

std::string FileIniManager::sha1_file(std::string_view filename) const {
    if (vfs_ == nullptr) return {};
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return {};
    return sha1_bytes(bytes.value().data(), bytes.value().size());
}

} // namespace gms
