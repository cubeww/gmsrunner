#include "wad/game_data.h"

#include "core/binary_reader.h"

namespace gms {

std::span<const std::uint8_t> GameData::slice(ByteSpanRef ref) const noexcept {
    if (ref.size == 0 || ref.offset > file_bytes.size() || ref.size > file_bytes.size() - ref.offset) {
        return {};
    }
    return std::span<const std::uint8_t>(file_bytes.data() + ref.offset, ref.size);
}

std::string GameData::resolve_string(std::uint32_t offset) const {
    if (offset == 0u) {
        return {};
    }
    if (const auto it = str_offset_to_index.find(offset); it != str_offset_to_index.end()) {
        return strings[it->second];
    }
    if (offset < file_bytes.size()) {
        BinaryReader reader(file_bytes);
        if (const auto sv = reader.read_cstr_at(offset); sv) {
            return std::string(sv.value());
        }
    }
    return {};
}

std::array<float, 8> GameData::tpag_uvs(std::int32_t index) const noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= tpag_items.size()) return {0, 0, 1, 1, 0, 0, 1, 1};
    const auto& tp = tpag_items[index];
    if (tp.sheet_id >= textures.size()) return {0, 0, 1, 1, 0, 0, 1, 1};
    const auto& sheet = textures[tp.sheet_id];
    if (!sheet.width || !sheet.height) return {0, 0, 1, 1, 0, 0, 1, 1};
    const float w = static_cast<float>(sheet.width);
    const float h = static_cast<float>(sheet.height);
    return {tp.src_x / w, tp.src_y / h, (tp.src_x + tp.src_w) / w, (tp.src_y + tp.src_h) / h,
            static_cast<float>(tp.target_x), static_cast<float>(tp.target_y),
            tp.bound_w ? static_cast<float>(tp.target_w) / tp.bound_w : 1.0f,
            tp.bound_h ? static_cast<float>(tp.target_h) / tp.bound_h : 1.0f};
}

std::int32_t GameData::resolve_tpag(std::uint32_t offset) const noexcept {
    if (offset == 0u) {
        return -1;
    }
    if (const auto it = tpag_offset_to_index.find(offset); it != tpag_offset_to_index.end()) {
        return it->second;
    }
    return -1;
}

AudioFormat detect_audio_format(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.empty()) {
        return AudioFormat::Empty;
    }
    // Legacy packages reserve zero-filled slots for sounds supplied as external files.
    if (bytes.size() <= 4u || bytes.size() == 128u) {
        bool all_zero = true;
        for (std::uint8_t b : bytes) {
            if (b != 0u) {
                all_zero = false;
                break;
            }
        }
        if (all_zero) {
            return AudioFormat::Empty;
        }
    }
    if (bytes.size() >= 4u &&
        bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F') {
        return AudioFormat::Wav;
    }
    if (bytes.size() >= 4u &&
        bytes[0] == 'O' && bytes[1] == 'g' && bytes[2] == 'g' && bytes[3] == 'S') {
        return AudioFormat::Ogg;
    }
    if ((bytes.size() >= 3u && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3') ||
        (bytes.size() >= 2u && bytes[0] == 0xFFu && (bytes[1] & 0xE0u) == 0xE0u)) {
        return AudioFormat::Mp3;
    }
    return AudioFormat::Unknown;
}

const char* audio_format_name(AudioFormat fmt) noexcept {
    switch (fmt) {
        case AudioFormat::Empty:   return "Empty";
        case AudioFormat::Unknown: return "Unknown";
        case AudioFormat::Wav:     return "WAV";
        case AudioFormat::Ogg:     return "OGG";
        case AudioFormat::Mp3:     return "MP3";
    }
    return "Unknown";
}

} // namespace gms
