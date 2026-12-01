#pragma once

#include "vm/rvalue.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class VirtualFileSystem;

// Sandboxed INI, text file, binary file, file_find, buffer, base64, and MD5 manager.
class FileIniManager {
public:
    void init(const VirtualFileSystem* vfs) noexcept { vfs_ = vfs; }
    void clear_all();

    // INI API
    void ini_open(std::string_view filename);
    void ini_open_from_string(std::string_view text);
    std::string ini_close();
    [[nodiscard]] std::string ini_read_string(std::string_view section, std::string_view key, std::string_view def) const;
    [[nodiscard]] double ini_read_real(std::string_view section, std::string_view key, double def) const;
    void ini_write_string(std::string_view section, std::string_view key, std::string_view val);
    void ini_write_real(std::string_view section, std::string_view key, double val);
    [[nodiscard]] bool ini_key_exists(std::string_view section, std::string_view key) const;
    [[nodiscard]] bool ini_section_exists(std::string_view section) const;
    void ini_key_delete(std::string_view section, std::string_view key);
    void ini_section_delete(std::string_view section);

    // Text file API
    std::int32_t file_text_open_read(std::string_view filename);
    std::int32_t file_text_open_write(std::string_view filename);
    std::int32_t file_text_open_append(std::string_view filename);
    std::int32_t file_text_open_from_string(std::string_view text);
    void file_text_close(std::int32_t handle);
    [[nodiscard]] bool file_text_eof(std::int32_t handle) const noexcept;
    [[nodiscard]] bool file_text_eoln(std::int32_t handle) const noexcept;
    double file_text_read_real(std::int32_t handle);
    std::string file_text_read_string(std::int32_t handle);
    std::string file_text_readln(std::int32_t handle);
    void file_text_write_real(std::int32_t handle, double val);
    void file_text_write_string(std::int32_t handle, std::string_view str);
    void file_text_writeln(std::int32_t handle);

    // Binary file API
    std::int32_t file_bin_open(std::string_view filename, int mod);
    void file_bin_close(std::int32_t handle);
    [[nodiscard]] std::int64_t file_bin_size(std::int32_t handle) const noexcept;
    [[nodiscard]] std::int64_t file_bin_position(std::int32_t handle) const noexcept;
    void file_bin_seek(std::int32_t handle, std::int64_t pos);
    void file_bin_rewrite(std::int32_t handle);
    void file_bin_write_byte(std::int32_t handle, std::uint8_t byte);
    std::uint8_t file_bin_read_byte(std::int32_t handle);

    // File find & sandbox helpers
    [[nodiscard]] bool file_exists(std::string_view filename) const;
    bool file_delete(std::string_view filename) const;
    bool file_rename(std::string_view old_name, std::string_view new_name) const;
    bool file_copy(std::string_view src_name, std::string_view dst_name) const;
    [[nodiscard]] bool directory_exists(std::string_view dir) const;
    bool directory_create(std::string_view dir) const;
    bool directory_destroy(std::string_view dir) const;
    std::string file_find_first(std::string_view mask, int attr);
    std::string file_find_next();
    void file_find_close();

    // Pure filename manipulation helpers
    static std::string filename_name(std::string_view path);
    static std::string filename_path(std::string_view path);
    static std::string filename_dir(std::string_view path);
    static std::string filename_drive(std::string_view path);
    static std::string filename_ext(std::string_view path);
    static std::string filename_change_ext(std::string_view path, std::string_view new_ext);

    // Buffer API (buffer_create..buffer_decompress, sha1, crc32, async save/load)
    std::int32_t buffer_create(std::size_t size, int type, std::size_t alignment);
    std::int32_t buffer_create_from_bytes(const std::uint8_t* bytes, std::size_t size, int type = 0, std::size_t alignment = 1);
    std::int32_t buffer_load(std::string_view filename);
    bool buffer_load_ext(std::int32_t id, std::string_view filename, std::int64_t offset);
    bool buffer_load_partial(std::int32_t id, std::string_view filename, std::int64_t src_offset, std::int64_t src_len, std::int64_t dest_offset);
    bool buffer_save(std::int32_t id, std::string_view filename) const;
    bool buffer_save_ext(std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size) const;
    void buffer_delete(std::int32_t id);
    [[nodiscard]] bool buffer_exists(std::int32_t id) const noexcept;
    [[nodiscard]] std::int64_t buffer_get_size(std::int32_t id) const noexcept;
    [[nodiscard]] int buffer_get_type(std::int32_t id) const noexcept;
    [[nodiscard]] std::int64_t buffer_get_alignment(std::int32_t id) const noexcept;
    [[nodiscard]] std::int64_t buffer_get_used_size(std::int32_t id) const noexcept;
    void buffer_set_used_size(std::int32_t id, std::int64_t used);
    [[nodiscard]] void* buffer_get_address(std::int32_t id) noexcept;
    [[nodiscard]] static int buffer_sizeof(int data_type) noexcept;
    void buffer_resize(std::int32_t id, std::size_t new_size);
    std::int64_t buffer_seek(std::int32_t id, int base, std::int64_t offset);
    [[nodiscard]] std::int64_t buffer_tell(std::int32_t id) const noexcept;
    RValue buffer_read(std::int32_t id, int data_type);
    int buffer_write(std::int32_t id, int data_type, const RValue& val);
    RValue buffer_peek(std::int32_t id, std::int64_t offset, int data_type) const;
    void buffer_poke(std::int32_t id, std::int64_t offset, int data_type, const RValue& val);
    void buffer_copy(std::int32_t src_id, std::int64_t src_off, std::int64_t size, std::int32_t dst_id, std::int64_t dst_off);
    void buffer_fill(std::int32_t id, std::int64_t offset, int data_type, const RValue& val, std::int64_t size);
    std::string buffer_base64_encode(std::int32_t id, std::int64_t offset, std::int64_t size) const;
    std::int32_t buffer_base64_decode(std::string_view b64);
    bool buffer_base64_decode_ext(std::int32_t id, std::string_view b64, std::int64_t offset);
    std::string buffer_md5(std::int32_t id, std::int64_t offset, std::int64_t size) const;
    std::string buffer_sha1(std::int32_t id, std::int64_t offset, std::int64_t size) const;
    std::uint32_t buffer_crc32(std::int32_t id, std::int64_t offset, std::int64_t size) const;
    std::int32_t buffer_compress(std::int32_t id, std::int64_t offset, std::int64_t size);
    std::int32_t buffer_decompress(std::int32_t id);

    // Raw buffer byte access (for surface/vertex-buffer/audio/save interop)
    [[nodiscard]] const std::vector<std::uint8_t>* buffer_raw_bytes(std::int32_t id) const noexcept;
    [[nodiscard]] std::vector<std::uint8_t>* buffer_raw_bytes_mut(std::int32_t id) noexcept;
    bool buffer_write_raw_bytes(std::int32_t id, std::size_t offset, const std::uint8_t* src, std::size_t len);

    // Async save/load buffer groups
    void buffer_async_group_begin(std::string_view groupname);
    void buffer_async_group_option(std::string_view option, const RValue& val);
    std::int32_t buffer_async_group_end(bool& out_status);
    std::int32_t buffer_save_async(std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size, bool& out_ok);
    std::int32_t buffer_load_async(std::int32_t id, std::string_view filename, std::int64_t offset, std::int64_t size, bool& out_ok);

    // Base64, MD5, SHA-1 utilities
    static std::string base64_encode_bytes(const std::uint8_t* data, std::size_t len);
    static std::vector<std::uint8_t> base64_decode_bytes(std::string_view b64);
    static std::string md5_bytes(const std::uint8_t* data, std::size_t len);
    static std::string md5_string_utf8(std::string_view str);
    static std::string md5_string_unicode(std::string_view str);
    [[nodiscard]] std::string md5_file(std::string_view filename) const;
    static std::string sha1_bytes(const std::uint8_t* data, std::size_t len);
    static std::string sha1_string_utf8(std::string_view str);
    static std::string sha1_string_unicode(std::string_view str);
    [[nodiscard]] std::string sha1_file(std::string_view filename) const;

private:
    struct IniEntry {
        std::string key;
        std::string value;
    };
    struct IniSection {
        std::string name;
        std::vector<IniEntry> entries;
    };
    struct TextFile {
        std::string filename;
        std::string content;
        std::size_t pos = 0;
        bool writable = false;
        bool dirty = false;
    };
    struct BinFile {
        std::string filename;
        std::vector<std::uint8_t> data;
        std::size_t pos = 0;
        bool writable = false;
        bool dirty = false;
    };
    struct BufferObj {
        std::vector<std::uint8_t> data;
        std::size_t pos = 0;
        std::size_t used_size = 0;
        int type = 0; // 0=fixed, 1=grow, 2=wrap, 3=fast
        std::size_t alignment = 1;
        std::size_t alignment_offset = 0;

        void align_cursor() noexcept;
        void wrap_cursor() noexcept;
    };

    void parse_ini_text(std::string_view text);
    [[nodiscard]] std::string serialize_ini() const;
    IniSection* find_ini_section(std::string_view name);
    const IniSection* find_ini_section(std::string_view name) const;
    static RValue read_typed_at(const BufferObj& b, std::size_t& pos, int data_type);

    const VirtualFileSystem* vfs_ = nullptr;

    bool ini_is_open_ = false;
    std::string ini_filename_;
    bool ini_dirty_ = false;
    std::vector<IniSection> ini_sections_;

    std::int32_t next_text_handle_ = 1;
    std::unordered_map<std::int32_t, TextFile> text_files_;

    std::int32_t next_bin_handle_ = 1;
    std::unordered_map<std::int32_t, BinFile> bin_files_;

    std::vector<std::string> find_results_;
    std::size_t find_cursor_ = 0;

    std::int32_t next_buffer_id_ = 0;
    std::unordered_map<std::int32_t, BufferObj> buffers_;
    std::int32_t next_async_id_ = 1;
    bool in_async_group_ = false;
    std::string async_group_name_;
    bool async_group_ok_ = true;
};

} // namespace gms
