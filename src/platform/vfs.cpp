#include "platform/vfs.h"

#include "core/log.h"
#include "core/utf8.h"

#include <array>
#include <fstream>

namespace gms {

std::filesystem::path path_from_utf8(std::string_view utf8_path) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8_path.data()), utf8_path.size()));
}

std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

namespace {

Result<std::vector<std::uint8_t>> read_os_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed to open file for reading: %s", path_to_utf8(path).c_str()));
    }

    const std::ifstream::pos_type end_pos = file.tellg();
    if (end_pos < 0) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed to determine file size: %s", path_to_utf8(path).c_str()));
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end_pos));
    file.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
            return Error::make(
                ErrorCode::IoError,
                log_format("Failed to read file contents: %s", path_to_utf8(path).c_str()));
        }
    }
    return bytes;
}

bool is_safe_relative_path(std::string_view normalized) {
    if (normalized.empty()) {
        return false;
    }
    std::size_t start = 0;
    while (start < normalized.size()) {
        const std::size_t slash = normalized.find('/', start);
        const std::string_view seg = (slash == std::string_view::npos)
            ? normalized.substr(start)
            : normalized.substr(start, slash - start);
        if (seg == "..") {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

} // namespace

Status VirtualFileSystem::mount_bundle(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return Error::make(
            ErrorCode::NotFound,
            log_format("Bundle path does not exist: %s", path_to_utf8(path).c_str()));
    }

    bundle_index_.clear();
    explicit_data_file_.clear();

    if (std::filesystem::is_regular_file(path, ec)) {
        bundle_root_ = path.parent_path();
        if (bundle_root_.empty()) {
            bundle_root_ = ".";
        }
        explicit_data_file_ = path_to_utf8(path.filename());
    } else if (std::filesystem::is_directory(path, ec)) {
        bundle_root_ = path;
    } else {
        return Error::make(
            ErrorCode::InvalidArgument,
            log_format("Unsupported bundle path type: %s", path_to_utf8(path).c_str()));
    }

    index_bundle_directory();
    return Status::ok_result();
}

Status VirtualFileSystem::mount_save_dir(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed to create save directory '%s': %s", path_to_utf8(path).c_str(), ec.message().c_str()));
    }
    save_root_ = path;
    return Status::ok_result();
}

void VirtualFileSystem::mount_memory_file(std::string_view virtual_path, std::vector<std::uint8_t> bytes) {
    const std::string key = ascii_to_lower(normalize_rel_path(virtual_path));
    if (!key.empty()) {
        memory_files_[key] = std::move(bytes);
    }
}

void VirtualFileSystem::index_bundle_directory() {
    std::error_code ec;
    if (bundle_root_.empty() || !std::filesystem::is_directory(bundle_root_, ec)) {
        return;
    }

    auto it = std::filesystem::recursive_directory_iterator(
        bundle_root_,
        std::filesystem::directory_options::skip_permission_denied,
        ec);
    const std::filesystem::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const std::filesystem::path rel = std::filesystem::relative(it->path(), bundle_root_, ec);
        if (ec) {
            continue;
        }
        const std::string key = ascii_to_lower(normalize_rel_path(path_to_utf8(rel)));
        bundle_index_[key] = it->path();
    }
}

Result<std::string> VirtualFileSystem::locate_main_data_file() const {
    if (!explicit_data_file_.empty()) {
        return explicit_data_file_;
    }

    static constexpr std::array<std::string_view, 8> kCandidates = {
        "data.win",
        "game.unx",
        "game.ios",
        "game.droid",
        "assets/data.win",
        "assets/game.unx",
        "assets/game.ios",
        "assets/game.droid",
    };

    for (std::string_view candidate : kCandidates) {
        if (bundle_exists(candidate)) {
            return std::string(candidate);
        }
    }

    // Fallback: search bundle index for any *.win / *.unx / *.ios / *.droid file (e.g., macOS .app bundle).
    for (const auto& [lower_key, disk_path] : bundle_index_) {
        (void)disk_path;
        if (lower_key.ends_with(".win") || lower_key.ends_with(".unx") ||
            lower_key.ends_with(".ios") || lower_key.ends_with(".droid")) {
            return lower_key;
        }
    }
    for (const auto& [lower_key, bytes] : memory_files_) {
        (void)bytes;
        if (lower_key.ends_with(".win") || lower_key.ends_with(".unx") ||
            lower_key.ends_with(".ios") || lower_key.ends_with(".droid")) {
            return lower_key;
        }
    }

    return Error::make(ErrorCode::NotFound, "No GameMaker data file (data.win / game.unx / game.ios / game.droid) found in bundle");
}

bool VirtualFileSystem::bundle_exists(std::string_view rel_path) const {
    const std::string key = ascii_to_lower(normalize_rel_path(rel_path));
    return memory_files_.contains(key) || bundle_index_.contains(key);
}

Result<std::vector<std::uint8_t>> VirtualFileSystem::read_bundle_file(std::string_view rel_path) const {
    const std::string key = ascii_to_lower(normalize_rel_path(rel_path));
    if (const auto mem_it = memory_files_.find(key); mem_it != memory_files_.end()) {
        return mem_it->second;
    }
    if (const auto disk_it = bundle_index_.find(key); disk_it != bundle_index_.end()) {
        return read_os_file(disk_it->second);
    }
    return Error::make(
        ErrorCode::NotFound,
        log_format("Bundle file not found: %.*s", static_cast<int>(rel_path.size()), rel_path.data()));
}

Result<std::filesystem::path> VirtualFileSystem::resolve_save_path(std::string_view rel_path) const {
    if (save_root_.empty()) {
        return Error::make(ErrorCode::PlatformError, "Save directory is not mounted");
    }
    const std::string norm = normalize_rel_path(rel_path);
    if (!is_safe_relative_path(norm)) {
        return Error::make(
            ErrorCode::InvalidArgument,
            log_format("Unsafe save path rejected: %.*s", static_cast<int>(rel_path.size()), rel_path.data()));
    }
    return save_root_ / path_from_utf8(norm);
}

bool VirtualFileSystem::save_exists(std::string_view rel_path) const {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(resolved.value(), ec);
}

Result<std::vector<std::uint8_t>> VirtualFileSystem::read_save_file(std::string_view rel_path) const {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) {
        return resolved.error();
    }
    return read_os_file(resolved.value());
}

Status VirtualFileSystem::write_save_file(std::string_view rel_path, std::span<const std::uint8_t> bytes) {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) {
        return resolved.error();
    }

    std::error_code ec;
    const std::filesystem::path parent = resolved.value().parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Error::make(
                ErrorCode::IoError,
                log_format("Failed to create parent save directory: %s", ec.message().c_str()));
        }
    }

    std::ofstream file(resolved.value(), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed to open save file for writing: %s", path_to_utf8(resolved.value()).c_str()));
    }
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!file.good()) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed writing save file: %s", path_to_utf8(resolved.value()).c_str()));
    }
    return Status::ok_result();
}

} // namespace gms
