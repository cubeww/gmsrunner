#include "platform/vfs.h"

#include "core/log.h"
#include "core/utf8.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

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

bool is_relative_game_path(std::string_view path) {
    // Check before normalize_rel_path strips leading separators.
#ifdef _WIN32
    if (path.find(':') != std::string_view::npos) return false;
#endif
    return !path.empty() && path.front() != '/' && path.front() != '\\' &&
           path.find('\0') == std::string_view::npos;
}

#ifdef _WIN32
bool valid_windows_component(std::string_view name) {
    if (name.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0) == 0) {
        return false;
    }
    // Win32 strips final dots/spaces and recognizes DOS devices even with extensions.
    if (name.ends_with('.') || name.ends_with(' ') || name.find_first_of("<>\"|?*") != std::string_view::npos ||
        std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32u; })) return false;
    const std::string lower = ascii_to_lower(name.substr(0, name.find('.')));
    std::string_view stem(lower);
    while (stem.ends_with(' ')) stem.remove_suffix(1);
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
        stem == "conin$" || stem == "conout$") return false;
    if (stem.starts_with("com") || stem.starts_with("lpt")) {
        const auto suffix = stem.substr(3);
        if ((suffix.size() == 1 && suffix[0] >= '0' && suffix[0] <= '9') ||
            suffix == "¹" || suffix == "²" || suffix == "³") return false;
    }
    return true;
}
#endif

bool is_plain_path(const std::filesystem::path& path) {
    // A missing suffix is valid for save creation. Treat all other lookup failures as unsafe.
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
#else
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    return ec == std::errc::no_such_file_or_directory || (!ec && !std::filesystem::is_symlink(status));
#endif
}

Result<std::filesystem::path> resolve_under_root(
    const std::filesystem::path& root, std::string_view name, bool allow_root = false) {
    if (root.empty()) return Error::make(ErrorCode::PlatformError, "Directory is not mounted");
    if (!is_relative_game_path(name) || !is_plain_path(root)) {
        return Error::make(ErrorCode::InvalidArgument, "Invalid sandbox path");
    }
    std::filesystem::path result = root;
    const std::string normalized = normalize_rel_path(name);
    std::size_t pos = 0;
    while (pos < normalized.size()) {
        const auto slash = normalized.find('/', pos);
        const auto component = std::string_view(normalized).substr(pos, slash - pos);
        if (component != ".") {
            if (component == "..") return Error::make(ErrorCode::InvalidArgument, "Invalid sandbox path");
#ifdef _WIN32
            if (!valid_windows_component(component)) {
                return Error::make(ErrorCode::InvalidArgument, "Invalid Windows filename");
            }
#endif
            result /= path_from_utf8(component);
            if (!is_plain_path(result)) return Error::make(ErrorCode::InvalidArgument, "Inaccessible sandbox path");
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    if (!allow_root && result == root) return Error::make(ErrorCode::InvalidArgument, "Expected a path inside the sandbox");
    return result;
}

} // namespace

Status VirtualFileSystem::mount_bundle(const std::filesystem::path& path) {
    std::error_code ec;
    const auto mounted = std::filesystem::canonical(path, ec);
    if (ec) {
        return Error::make(
            ErrorCode::NotFound,
            log_format("Bundle path does not exist: %s", path_to_utf8(path).c_str()));
    }

    bundle_index_.clear();
    explicit_data_file_.clear();

    if (std::filesystem::is_regular_file(mounted, ec)) {
        if (!is_plain_path(path)) return Error::make(ErrorCode::InvalidArgument, "Invalid bundle data path");
        bundle_root_ = mounted.parent_path();
        explicit_data_file_ = path_to_utf8(mounted.filename());
    } else if (std::filesystem::is_directory(mounted, ec)) {
        bundle_root_ = mounted;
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
    auto mounted = std::filesystem::canonical(path, ec);
    if (ec || !is_plain_path(path)) return Error::make(ErrorCode::IoError, "Invalid save directory");
    save_root_ = std::move(mounted);
    return Status::ok_result();
}

Status VirtualFileSystem::mount_desktop_save_dir(std::string_view project_name, std::string_view source_name, bool roaming) {
    // Older builds stored saves under a sanitized game name in the temporary directory.
    std::string old_name;
    for (const char c : project_name.empty() ? source_name : project_name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            old_name += c;
        } else if (!old_name.empty() && old_name.back() != '_') {
            old_name += '_';
        }
    }
    std::error_code tmp_error;
    const auto previous = std::filesystem::temp_directory_path(tmp_error) / "gmsrunner_save" /
                          (old_name.empty() ? "default_game" : old_name);
#ifdef _WIN32
    // The Windows runner appends GEN8's unmodified project name to Local or Roaming AppData.
    if (is_relative_game_path(project_name) && project_name.find_first_of("/\\") == std::string_view::npos &&
        valid_windows_component(project_name)) {
        const wchar_t* env = _wgetenv(roaming ? L"APPDATA" : L"LOCALAPPDATA");
        std::filesystem::path base = env ? env : L"";
        if (!base.is_absolute()) {
            wchar_t path[MAX_PATH]{};
            if (FAILED(SHGetFolderPathW(nullptr, roaming ? CSIDL_APPDATA : CSIDL_LOCAL_APPDATA, nullptr,
                                        SHGFP_TYPE_CURRENT, path))) {
                return Error::make(ErrorCode::PlatformError, "Cannot locate the user's AppData directory");
            }
            base = path;
        }
        auto native = resolve_under_root(base, project_name);
        if (!native) return native.error();
        std::error_code ec;
        const bool native_exists = std::filesystem::exists(native.value(), ec);
        if (ec) return Error::make(ErrorCode::IoError, ec.message());
        if (!native_exists && !tmp_error && is_plain_path(previous) &&
            std::filesystem::is_directory(previous, ec) && !std::filesystem::is_empty(previous, ec) && !ec) {
            return mount_save_dir(previous);
        }
        return mount_save_dir(native.value());
    }
#endif
    if (tmp_error) return Error::make(ErrorCode::IoError, tmp_error.message());
    return mount_save_dir(previous);
}

void VirtualFileSystem::mount_memory_file(std::string_view virtual_path, std::vector<std::uint8_t> bytes) {
    const std::string key = ascii_to_lower(normalize_rel_path(virtual_path));
    if (is_relative_game_path(virtual_path)) {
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
        if (!is_plain_path(it->path())) {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const std::filesystem::path rel = it->path().lexically_relative(bundle_root_);
        const std::string key = ascii_to_lower(normalize_rel_path(path_to_utf8(rel)));
        bundle_index_[key] = rel;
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
    if (!is_relative_game_path(rel_path)) return false;
    const std::string key = ascii_to_lower(normalize_rel_path(rel_path));
    if (memory_files_.contains(key)) return true;
    const auto found = bundle_index_.find(key);
    if (found == bundle_index_.end()) return false;
    const auto resolved = resolve_under_root(bundle_root_, path_to_utf8(found->second));
    std::error_code ec;
    return resolved && std::filesystem::is_regular_file(resolved.value(), ec);
}

Result<std::vector<std::uint8_t>> VirtualFileSystem::read_bundle_file(std::string_view rel_path) const {
    if (!is_relative_game_path(rel_path)) return Error::make(ErrorCode::InvalidArgument, "Invalid bundle path");
    const std::string key = ascii_to_lower(normalize_rel_path(rel_path));
    if (const auto mem_it = memory_files_.find(key); mem_it != memory_files_.end()) {
        return mem_it->second;
    }
    if (const auto disk_it = bundle_index_.find(key); disk_it != bundle_index_.end()) {
        const auto resolved = resolve_under_root(bundle_root_, path_to_utf8(disk_it->second));
        if (!resolved) return resolved.error();
        return read_os_file(resolved.value());
    }
    return Error::make(
        ErrorCode::NotFound,
        log_format("Bundle file not found: %.*s", static_cast<int>(rel_path.size()), rel_path.data()));
}

Result<std::filesystem::path> VirtualFileSystem::resolve_save_path(std::string_view rel_path) const {
    return resolve_under_root(save_root_, rel_path);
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

Status VirtualFileSystem::write_save_file(std::string_view rel_path, std::span<const std::uint8_t> bytes) const {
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

    // A pre-existing hard link can share its contents with a file outside this save area.
    const auto links = std::filesystem::hard_link_count(resolved.value(), ec);
    if ((ec && ec != std::errc::no_such_file_or_directory) || (!ec && links > 1)) {
        return Error::make(ErrorCode::IoError, "Cannot overwrite linked or inaccessible save file");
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

namespace {

bool wildcard_match_ci(std::string_view pattern, std::string_view text) noexcept {
    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;
    auto lo = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || lo(pattern[pi]) == lo(text[ti]))) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star_p = pi++;
            star_t = ti;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1u;
            ti = ++star_t;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

} // namespace

Status VirtualFileSystem::delete_save_file(std::string_view rel_path) const {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) return resolved.error();
    std::error_code ec;
    std::filesystem::remove(resolved.value(), ec);
    if (ec) {
        return Error::make(ErrorCode::IoError, log_format("Failed to delete save file: %s", ec.message().c_str()));
    }
    return Status::ok_result();
}

Status VirtualFileSystem::rename_save_file(std::string_view old_rel_path, std::string_view new_rel_path) const {
    const auto src = resolve_save_path(old_rel_path);
    if (!src) return src.error();
    const auto dst = resolve_save_path(new_rel_path);
    if (!dst) return dst.error();
    std::error_code ec;
    if (const auto parent = dst.value().parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::filesystem::rename(src.value(), dst.value(), ec);
    if (ec) {
        return Error::make(ErrorCode::IoError, log_format("Failed to rename save file: %s", ec.message().c_str()));
    }
    return Status::ok_result();
}

Status VirtualFileSystem::copy_file_to_save(std::string_view src_rel_path, std::string_view dst_rel_path) const {
    auto bytes = read_sandbox_file(src_rel_path);
    if (!bytes) return bytes.error();
    return write_save_file(dst_rel_path, bytes.value());
}

bool VirtualFileSystem::sandbox_exists(std::string_view rel_path) const {
    return save_exists(rel_path) || bundle_exists(rel_path);
}

Result<std::vector<std::uint8_t>> VirtualFileSystem::read_sandbox_file(std::string_view rel_path) const {
    if (save_exists(rel_path)) {
        return read_save_file(rel_path);
    }
    return read_bundle_file(rel_path);
}

bool VirtualFileSystem::directory_exists(std::string_view rel_path) const {
    std::error_code ec;
    const auto saved = resolve_under_root(save_root_, rel_path, true);
    if (saved && std::filesystem::is_directory(saved.value(), ec)) return true;
    const auto bundled = resolve_under_root(bundle_root_, rel_path, true);
    return bundled && std::filesystem::is_directory(bundled.value(), ec);
}

Status VirtualFileSystem::create_directory(std::string_view rel_path) const {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) return resolved.error();
    std::error_code ec;
    std::filesystem::create_directories(resolved.value(), ec);
    if (ec) {
        return Error::make(ErrorCode::IoError, log_format("Failed to create directory: %s", ec.message().c_str()));
    }
    return Status::ok_result();
}

Status VirtualFileSystem::destroy_directory(std::string_view rel_path) const {
    const auto resolved = resolve_save_path(rel_path);
    if (!resolved) return resolved.error();
    std::error_code ec;
    std::filesystem::remove_all(resolved.value(), ec);
    if (ec) {
        return Error::make(ErrorCode::IoError, log_format("Failed to destroy directory: %s", ec.message().c_str()));
    }
    return Status::ok_result();
}

std::vector<std::string> VirtualFileSystem::find_files(std::string_view mask, std::uint32_t attr_mask) const {
    if (!is_relative_game_path(mask)) return {};
    // Split mask into relative directory prefix and filename pattern.
    const std::string norm = normalize_rel_path(mask);
    std::string dir_rel = ".";
    std::string pattern = norm;
    if (const std::size_t slash = norm.rfind('/'); slash != std::string::npos) {
        dir_rel = norm.substr(0u, slash);
        pattern = norm.substr(slash + 1u);
    }
    if (pattern.empty()) pattern = "*";

    const bool include_dirs = (attr_mask & 16u) != 0u; // fa_directory = 16
    std::vector<std::string> results;
    std::unordered_set<std::string> seen_lower;

    auto scan_dir = [&](const std::filesystem::path& base) {
        std::error_code ec;
        const auto target = resolve_under_root(base, dir_rel, true);
        if (!target || !std::filesystem::is_directory(target.value(), ec)) return;
        const std::filesystem::directory_iterator end;
        for (auto it = std::filesystem::directory_iterator(target.value(), ec); it != end && !ec; it.increment(ec)) {
            const auto& entry = *it;
            if (!is_plain_path(entry.path())) continue;
            const bool is_dir = entry.is_directory(ec);
            const bool is_file = entry.is_regular_file(ec);
            if (is_dir && !include_dirs) continue;
            if (!is_dir && !is_file) continue;
            const std::string fname = path_to_utf8(entry.path().filename());
            if (!wildcard_match_ci(pattern, fname)) continue;
            const std::string low = ascii_to_lower(fname);
            if (seen_lower.insert(low).second) {
                results.push_back(fname);
            }
        }
    };

    scan_dir(save_root_);
    scan_dir(bundle_root_);
    std::sort(results.begin(), results.end());
    return results;
}

} // namespace gms
