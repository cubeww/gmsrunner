#pragma once

#include "core/result.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

[[nodiscard]] std::filesystem::path path_from_utf8(std::string_view utf8_path);
[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& path);

class VirtualFileSystem {
public:
    VirtualFileSystem() = default;

    // Mounts a game bundle from either a directory or a direct data file path
    // (e.g., data.win, game.unx, game.ios, game.droid).
    Status mount_bundle(const std::filesystem::path& path);

    // Sets the writable save area root (native directory or Emscripten IDBFS mount).
    Status mount_save_dir(const std::filesystem::path& path);
    Status mount_desktop_save_dir(std::string_view project_name, std::string_view source_name, bool roaming);

    // Mounts an in-memory file into the read-only bundle overlay (case-insensitive).
    void mount_memory_file(std::string_view virtual_path, std::vector<std::uint8_t> bytes);

    // Resolves the main GameMaker data file inside the mounted bundle.
    [[nodiscard]] Result<std::string> locate_main_data_file() const;

    // Read-only bundle operations (case-insensitive lookup across all platforms).
    [[nodiscard]] bool bundle_exists(std::string_view rel_path) const;
    [[nodiscard]] Result<std::vector<std::uint8_t>> read_bundle_file(std::string_view rel_path) const;

    // Read-write save area operations (sandboxed under save_root_).
    [[nodiscard]] bool save_exists(std::string_view rel_path) const;
    [[nodiscard]] Result<std::vector<std::uint8_t>> read_save_file(std::string_view rel_path) const;
    Status write_save_file(std::string_view rel_path, std::span<const std::uint8_t> bytes) const;
    Status delete_save_file(std::string_view rel_path) const;
    Status rename_save_file(std::string_view old_rel_path, std::string_view new_rel_path) const;
    Status copy_file_to_save(std::string_view src_rel_path, std::string_view dst_rel_path) const;

    // Combined GameMaker sandbox lookup (checks save area first, then bundle area).
    [[nodiscard]] bool sandbox_exists(std::string_view rel_path) const;
    [[nodiscard]] Result<std::vector<std::uint8_t>> read_sandbox_file(std::string_view rel_path) const;

    // Directory & file enumeration helpers (for directory_* and file_find_*).
    [[nodiscard]] bool directory_exists(std::string_view rel_path) const;
    Status create_directory(std::string_view rel_path) const;
    Status destroy_directory(std::string_view rel_path) const;
    [[nodiscard]] std::vector<std::string> find_files(std::string_view mask, std::uint32_t attr_mask) const;

    [[nodiscard]] const std::filesystem::path& bundle_root() const noexcept { return bundle_root_; }
    [[nodiscard]] const std::filesystem::path& save_root() const noexcept { return save_root_; }

private:
    void index_bundle_directory();
    [[nodiscard]] Result<std::filesystem::path> resolve_save_path(std::string_view rel_path) const;

    std::filesystem::path bundle_root_;
    std::filesystem::path save_root_;
    std::string explicit_data_file_;

    // Lowercased normalized relative path -> real relative path on disk.
    std::unordered_map<std::string, std::filesystem::path> bundle_index_;
    // Lowercased normalized relative path -> in-memory bytes.
    std::unordered_map<std::string, std::vector<std::uint8_t>> memory_files_;
};

} // namespace gms
