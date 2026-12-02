#include "runtime/asset_manager.h"

#include "core/log.h"
#include "platform/vfs.h"
#include "wad/image_decoder.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#include <stb_image_write.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace gms {

namespace {

std::uint32_t next_utf8(std::string_view sv, std::size_t& pos) noexcept {
    const std::uint8_t c0 = static_cast<std::uint8_t>(sv[pos++]);
    if (c0 < 0x80u) return c0;
    if ((c0 & 0xE0u) == 0xC0u && pos < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x1Fu)) << 6u) | (c1 & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && pos + 1u < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c2 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x0Fu)) << 12u) |
               ((static_cast<std::uint32_t>(c1 & 0x3Fu)) << 6u) |
               (c2 & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u && pos + 2u < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c2 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c3 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x07u)) << 18u) |
               ((static_cast<std::uint32_t>(c1 & 0x3Fu)) << 12u) |
               ((static_cast<std::uint32_t>(c2 & 0x3Fu)) << 6u) |
               (c3 & 0x3Fu);
    }
    return '?';
}

bool try_load_system_font(std::string_view font_name, std::vector<std::uint8_t>& out_bytes) {
#if defined(_WIN32)
    // File paths are handled by the game VFS. This fallback looks up installed font names.
    if (font_name.empty() || font_name.find_first_of("/\\:") != std::string_view::npos ||
        font_name.find('\0') != std::string_view::npos) return false;
    std::string lower(font_name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::vector<std::string> candidates;
    if (lower.ends_with(".ttf") || lower.ends_with(".otf")) {
        candidates.emplace_back(font_name);
    } else {
        if (lower == "arial" || lower == "helvetica") candidates.push_back("arial.ttf");
        else if (lower == "courier" || lower == "courier new") candidates.push_back("cour.ttf");
        else if (lower == "times" || lower == "times new roman") candidates.push_back("times.ttf");
        else if (lower == "verdana") candidates.push_back("verdana.ttf");
        else if (lower == "tahoma") candidates.push_back("tahoma.ttf");
        else if (lower == "consolas") candidates.push_back("consola.ttf");
        else if (lower == "comic sans ms") candidates.push_back("comic.ttf");
        else if (lower == "impact") candidates.push_back("impact.ttf");
        else if (lower == "georgia") candidates.push_back("georgia.ttf");
        else candidates.push_back(lower + ".ttf");
    }
    for (const std::string& cand : candidates) {
        std::filesystem::path p = std::filesystem::path("C:/Windows/Fonts") / cand;
        std::ifstream ifs(p, std::ios::binary | std::ios::ate);
        if (ifs.good()) {
            const auto sz = ifs.tellg();
            if (sz > 0) {
                out_bytes.resize(static_cast<std::size_t>(sz));
                ifs.seekg(0);
                ifs.read(reinterpret_cast<char*>(out_bytes.data()), sz);
                return true;
            }
        }
    }
#else
    (void)font_name;
    (void)out_bytes;
#endif
    return false;
}

} // namespace

void AssetManager::init(const GameData& data, std::function<void(std::int32_t)> image_released,
                        std::function<void(std::int32_t)> sprite_changed) {
    clear();
    data_ = &data;
    image_released_ = std::move(image_released);
    sprite_changed_ = std::move(sprite_changed);

    sprites_.resize(data.sprites.size());
    for (std::size_t i = 0; i < data.sprites.size(); ++i) {
        RuntimeSprite& rs = sprites_[i];
        rs.alive = true;
        rs.asset = data.sprites[i];
        // WAD sep_masks holds colcheck: 0=AABB, 1=Precise (with 1-bit mask_bytes), 2=RotatedRect
        if (rs.asset.sep_masks == 1u && !rs.asset.mask_bytes.empty() &&
            rs.asset.mask_width > 0u && rs.asset.mask_height > 0u && rs.asset.mask_count > 0u) {
            rs.mask_kind = CollisionMaskKind::Precise;
        } else {
            rs.mask_kind = CollisionMaskKind::Rectangle;
        }
        rs.mask_separate_frames = (rs.asset.mask_count > 1u);
    }

    backgrounds_.resize(data.backgrounds.size());
    for (std::size_t i = 0; i < data.backgrounds.size(); ++i) {
        RuntimeBackground& rb = backgrounds_[i];
        rb.alive = true;
        rb.asset = data.backgrounds[i];
        if (rb.asset.tpag_index >= 0 &&
            static_cast<std::size_t>(rb.asset.tpag_index) < data.tpag_items.size()) {
            const TexturePageItem& tp = data.tpag_items[static_cast<std::size_t>(rb.asset.tpag_index)];
            rb.width = tp.bound_w > 0 ? tp.bound_w : tp.target_w;
            rb.height = tp.bound_h > 0 ? tp.bound_h : tp.target_h;
        }
    }

    fonts_.resize(data.fonts.size());
    for (std::size_t i = 0; i < data.fonts.size(); ++i) {
        RuntimeFont& rf = fonts_[i];
        rf.alive = true;
        rf.asset = data.fonts[i];
        rf.sdf_spread = rf.asset.sdf_spread;
        rf.sdf_enabled = (rf.asset.sdf_spread > 0u);
        rf.glyph_lookup.reserve(rf.asset.glyphs.size());
        for (std::size_t gi = 0; gi < rf.asset.glyphs.size(); ++gi) {
            rf.glyph_lookup[rf.asset.glyphs[gi].character] = gi;
        }
    }
}

void AssetManager::clear() {
    data_ = nullptr;
    if (image_released_) {
        for (const auto& entry : dynamic_images_) image_released_(entry.first);
    }
    dynamic_images_.clear();
    next_image_id_ = 0;
    image_released_ = {};
    sprite_changed_ = {};
    sprites_.clear();
    backgrounds_.clear();
    fonts_.clear();
}

std::int32_t AssetManager::add_dynamic_image(int width, int height, std::vector<std::uint8_t> rgba) {
    DynamicImage img{};
    img.width = std::max(1, width);
    img.height = std::max(1, height);
    img.rgba = std::move(rgba);
    const std::size_t expected = static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height) * 4u;
    if (img.rgba.size() < expected) {
        img.rgba.resize(expected, 0u);
    }
    const std::int32_t id = next_image_id_++;
    dynamic_images_.emplace(id, std::move(img));
    return id;
}

void AssetManager::retain_image_tpag(std::int32_t tpag) {
    if (is_dynamic_image_tpag(tpag)) {
        ++dynamic_images_.at(decode_dynamic_image_tpag(tpag)).owners;
    }
}

void AssetManager::release_image_tpag(std::int32_t tpag) {
    if (!is_dynamic_image_tpag(tpag)) return;
    const auto it = dynamic_images_.find(decode_dynamic_image_tpag(tpag));
    if (it != dynamic_images_.end() && --it->second.owners == 0) {
        if (image_released_) image_released_(it->first);
        dynamic_images_.erase(it);
    }
}

const DynamicImage* AssetManager::get_dynamic_image(std::int32_t dyn_id) const noexcept {
    const auto it = dynamic_images_.find(dyn_id);
    return it != dynamic_images_.end() ? &it->second : nullptr;
}

const RuntimeSprite* AssetManager::get_runtime_sprite(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= sprites_.size()) {
        return nullptr;
    }
    const RuntimeSprite& s = sprites_[static_cast<std::size_t>(id)];
    return s.alive ? &s : nullptr;
}

RuntimeSprite* AssetManager::get_runtime_sprite_mut(std::int32_t id) noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= sprites_.size()) {
        return nullptr;
    }
    RuntimeSprite& s = sprites_[static_cast<std::size_t>(id)];
    return s.alive ? &s : nullptr;
}

const SpriteAsset* AssetManager::get_sprite_asset(std::int32_t id) const noexcept {
    const RuntimeSprite* rs = get_runtime_sprite(id);
    return (rs != nullptr) ? &rs->asset : nullptr;
}

bool AssetManager::sprite_exists(std::int32_t id) const noexcept {
    return get_runtime_sprite(id) != nullptr;
}

void AssetManager::apply_removeback(std::vector<std::uint8_t>& rgba, int w, int h) noexcept {
    if (w <= 0 || h <= 0 || rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) {
        return;
    }
    // GameMaker removeback uses the bottom-left pixel color as transparent key
    const std::size_t bl = static_cast<std::size_t>(h - 1) * static_cast<std::size_t>(w) * 4u;
    const std::uint8_t kr = rgba[bl + 0];
    const std::uint8_t kg = rgba[bl + 1];
    const std::uint8_t kb = rgba[bl + 2];
    for (std::size_t i = 0; i + 3u < rgba.size(); i += 4u) {
        if (rgba[i + 0] == kr && rgba[i + 1] == kg && rgba[i + 2] == kb) {
            rgba[i + 3] = 0u;
        }
    }
}

void AssetManager::build_mask_from_rgba(
    const std::uint8_t* rgba, int w, int h, int tolerance,
    int bbl, int bbt, int bbr, int bbb,
    std::vector<std::uint8_t>& out_bits,
    int& auto_l, int& auto_t, int& auto_r, int& auto_b) {
    const std::size_t row_bytes = static_cast<std::size_t>((w + 7) / 8);
    out_bits.assign(row_bytes * static_cast<std::size_t>(h), 0u);
    auto_l = w;
    auto_t = h;
    auto_r = -1;
    auto_b = -1;
    const int tol = std::clamp(tolerance, 0, 255);
    for (int y = 0; y < h; ++y) {
        if (y < bbt || y > bbb) continue;
        for (int x = 0; x < w; ++x) {
            if (x < bbl || x > bbr) continue;
            const std::uint8_t a = rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u + 3u];
            if (static_cast<int>(a) > tol) {
                out_bits[static_cast<std::size_t>(y) * row_bytes + static_cast<std::size_t>(x >> 3)] |=
                    static_cast<std::uint8_t>(0x80u >> (x & 7));
                if (x < auto_l) auto_l = x;
                if (x > auto_r) auto_r = x;
                if (y < auto_t) auto_t = y;
                if (y > auto_b) auto_b = y;
            }
        }
    }
    if (auto_r < auto_l) {
        auto_l = 0; auto_t = 0; auto_r = std::max(0, w - 1); auto_b = std::max(0, h - 1);
    }
}

std::int32_t AssetManager::sprite_add_from_rgba(
    int strip_w, int strip_h, const std::uint8_t* rgba,
    int imgnumb, bool removeback, int xorig, int yorig,
    std::string_view name) {
    const int frames = std::max(1, imgnumb);
    if (strip_w <= 0 || strip_h <= 0) return -1;
    const int fw = strip_w / frames;
    const int fh = strip_h;

    RuntimeSprite rs{};
    rs.alive = true;
    rs.asset.name = std::string(name);
    rs.asset.width = static_cast<std::uint32_t>(fw);
    rs.asset.height = static_cast<std::uint32_t>(fh);
    rs.asset.origin_x = xorig;
    rs.asset.origin_y = yorig;
    rs.asset.bbox_left = 0;
    rs.asset.bbox_top = 0;
    rs.asset.bbox_right = std::max(0, fw - 1);
    rs.asset.bbox_bottom = std::max(0, fh - 1);
    rs.asset.bbox_mode = 0u;
    rs.asset.sep_masks = 0u;
    rs.mask_kind = CollisionMaskKind::Rectangle;

    // LoadStrip retains the subimage count even when no column fits in a frame.
    rs.asset.frame_tpag_indices.resize(static_cast<std::size_t>(frames), -1);
    for (int f = 0; fw > 0 && f < frames; ++f) {
        std::vector<std::uint8_t> frame_rgba(static_cast<std::size_t>(fw) * static_cast<std::size_t>(fh) * 4u, 0u);
        if (rgba != nullptr) {
            const int src_x0 = f * fw;
            for (int y = 0; y < fh; ++y) {
                const std::size_t dst_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(fw) * 4u;
                const std::size_t src_off = (static_cast<std::size_t>(y) * static_cast<std::size_t>(strip_w) + static_cast<std::size_t>(src_x0)) * 4u;
                std::memcpy(frame_rgba.data() + dst_off, rgba + src_off, static_cast<std::size_t>(fw) * 4u);
            }
        }
        if (removeback) {
            apply_removeback(frame_rgba, fw, fh);
        }
        const std::int32_t dyn_id = add_dynamic_image(fw, fh, std::move(frame_rgba));
        rs.asset.frame_tpag_indices[static_cast<std::size_t>(f)] = encode_dynamic_image_tpag(dyn_id);
    }

    const std::int32_t id = static_cast<std::int32_t>(sprites_.size());
    sprites_.push_back(std::move(rs));
    return id;
}

std::int32_t AssetManager::sprite_add_from_file(
    const VirtualFileSystem* vfs, std::string_view filename,
    int imgnumb, bool removeback, int xorig, int yorig) {
    if (vfs == nullptr) return -1;
    auto bytes = vfs->read_sandbox_file(filename);
    if (!bytes) return -1;
    auto img = decode_texture_image(bytes.value());
    if (!img) return -1;
    return sprite_add_from_rgba(
        img.value().width, img.value().height, img.value().rgba.data(),
        imgnumb, removeback, xorig, yorig, filename);
}

bool AssetManager::sprite_add_frame_from_rgba(
    std::int32_t id, int w, int h, const std::uint8_t* rgba, bool removeback) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr || w <= 0 || h <= 0) return false;
    std::vector<std::uint8_t> frame_rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
    if (rgba != nullptr) {
        std::memcpy(frame_rgba.data(), rgba, frame_rgba.size());
    }
    if (removeback) {
        apply_removeback(frame_rgba, w, h);
    }
    const std::int32_t dyn_id = add_dynamic_image(w, h, std::move(frame_rgba));
    rs->asset.frame_tpag_indices.push_back(encode_dynamic_image_tpag(dyn_id));
    return true;
}

std::int32_t AssetManager::sprite_duplicate(std::int32_t src_id) {
    const RuntimeSprite* src = get_runtime_sprite(src_id);
    if (src == nullptr) return -1;
    RuntimeSprite copy = *src;
    copy.asset.name = src->asset.name + "_dup";
    const std::int32_t new_id = static_cast<std::int32_t>(sprites_.size());
    sprites_.push_back(std::move(copy));
    for (const auto tpag : sprites_.back().asset.frame_tpag_indices) retain_image_tpag(tpag);
    return new_id;
}

void AssetManager::sprite_assign(std::int32_t dst_id, std::int32_t src_id) {
    RuntimeSprite* dst = get_runtime_sprite_mut(dst_id);
    const RuntimeSprite* src = get_runtime_sprite(src_id);
    if (dst == nullptr || src == nullptr || dst == src) return;
    RuntimeSprite replacement = *src;
    replacement.asset.name = dst->asset.name;
    for (const auto tpag : replacement.asset.frame_tpag_indices) retain_image_tpag(tpag);
    for (const auto tpag : dst->asset.frame_tpag_indices) release_image_tpag(tpag);
    *dst = std::move(replacement);
    if (sprite_changed_) sprite_changed_(dst_id);
}

void AssetManager::sprite_merge(std::int32_t dst_id, std::int32_t src_id) {
    RuntimeSprite* dst = get_runtime_sprite_mut(dst_id);
    const RuntimeSprite* src = get_runtime_sprite(src_id);
    if (dst == nullptr || src == nullptr || dst == src) return;
    dst->asset.frame_tpag_indices.insert(
        dst->asset.frame_tpag_indices.end(),
        src->asset.frame_tpag_indices.begin(),
        src->asset.frame_tpag_indices.end());
    for (const auto tpag : src->asset.frame_tpag_indices) retain_image_tpag(tpag);
}

void AssetManager::sprite_delete(std::int32_t id) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    for (const auto tpag : rs->asset.frame_tpag_indices) release_image_tpag(tpag);
    *rs = RuntimeSprite{};
    rs->alive = false;
    if (sprite_changed_) sprite_changed_(id);
}

void AssetManager::sprite_set_offset(std::int32_t id, std::int32_t xoff, std::int32_t yoff) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    rs->asset.origin_x = xoff;
    rs->asset.origin_y = yoff;
    if (sprite_changed_) sprite_changed_(id);
}

void AssetManager::sprite_set_bbox(std::int32_t id, std::int32_t left, std::int32_t top, std::int32_t right, std::int32_t bottom) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr || rs->asset.bbox_mode != 2u) return;
    rs->asset.bbox_left = left;
    rs->asset.bbox_top = top;
    rs->asset.bbox_right = right;
    rs->asset.bbox_bottom = bottom;
    if (sprite_changed_) sprite_changed_(id);
}

void AssetManager::sprite_set_bbox_mode(std::int32_t id, std::uint32_t mode) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    rs->asset.bbox_mode = std::min<std::uint32_t>(mode, 2u);
    if (rs->asset.bbox_mode == 1u) {
        rs->asset.bbox_left = 0;
        rs->asset.bbox_top = 0;
        rs->asset.bbox_right = std::max(0, static_cast<std::int32_t>(rs->asset.width) - 1);
        rs->asset.bbox_bottom = std::max(0, static_cast<std::int32_t>(rs->asset.height) - 1);
    }
    if (sprite_changed_) sprite_changed_(id);
}

void AssetManager::sprite_set_speed(std::int32_t id, float speed, std::uint32_t speed_type) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    rs->asset.playback_speed = speed;
    rs->asset.playback_speed_type = speed_type;
}

void AssetManager::sprite_set_nineslice(std::int32_t id, const SpriteNineSlice& ns) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    rs->asset.nine_slice = ns;
}

bool AssetManager::sprite_replace_from_file(
    std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename,
    int imgnumb, bool removeback, int xorig, int yorig) {
    RuntimeSprite* dst = get_runtime_sprite_mut(id);
    if (dst == nullptr || vfs == nullptr) return false;
    const std::int32_t tmp_id = sprite_add_from_file(vfs, filename, imgnumb, removeback, xorig, yorig);
    if (tmp_id < 0) return false;
    sprite_assign(id, tmp_id);
    sprite_delete(tmp_id);
    return true;
}

bool AssetManager::sprite_set_alpha_from_sprite(std::int32_t dst_id, std::int32_t src_id) {
    RuntimeSprite* dst = get_runtime_sprite_mut(dst_id);
    const RuntimeSprite* src = get_runtime_sprite(src_id);
    if (dst == nullptr || src == nullptr || dst->asset.frame_tpag_indices.empty() ||
        src->asset.frame_tpag_indices.empty()) {
        return false;
    }
    const std::size_t n = dst->asset.frame_tpag_indices.size();
    std::vector<std::int32_t> new_tpags;
    new_tpags.reserve(n);
    for (std::size_t f = 0; f < n; ++f) {
        int dw = 0, dh = 0, sw = 0, sh = 0;
        std::vector<std::uint8_t> drgba, srgba;
        if (!read_sprite_frame_rgba(dst_id, static_cast<std::int32_t>(f), dw, dh, drgba) ||
            !read_sprite_frame_rgba(src_id, static_cast<std::int32_t>(f % src->asset.frame_tpag_indices.size()), sw, sh, srgba)) {
            for (std::int32_t tp : new_tpags) release_image_tpag(tp);
            return false;
        }
        const int cw = std::min(dw, sw);
        const int ch = std::min(dh, sh);
        for (int y = 0; y < ch; ++y) {
            for (int x = 0; x < cw; ++x) {
                const std::size_t si = (static_cast<std::size_t>(y) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(x)) * 4u;
                const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(dw) + static_cast<std::size_t>(x)) * 4u;
                // GameMaker uses luminance (red channel / average RGB) of source sprite as destination alpha
                const std::uint8_t lum = static_cast<std::uint8_t>(
                    (static_cast<int>(srgba[si + 0]) + static_cast<int>(srgba[si + 1]) + static_cast<int>(srgba[si + 2])) / 3);
                drgba[di + 3] = lum;
            }
        }
        const std::int32_t dyn_id = add_dynamic_image(dw, dh, std::move(drgba));
        new_tpags.push_back(encode_dynamic_image_tpag(dyn_id));
    }
    for (std::int32_t old_tp : dst->asset.frame_tpag_indices) release_image_tpag(old_tp);
    dst->asset.frame_tpag_indices = std::move(new_tpags);
    if (sprite_changed_) sprite_changed_(dst_id);
    return true;
}

bool AssetManager::sprite_save_png(std::int32_t id, std::int32_t subimg, const VirtualFileSystem* vfs, std::string_view filename) const {
    if (vfs == nullptr) return false;
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
    if (!read_sprite_frame_rgba(id, subimg, w, h, rgba) || w <= 0 || h <= 0) return false;
    std::vector<std::uint8_t> png;
    const auto append = [](void* context, void* bytes, int size) {
        auto& out = *static_cast<std::vector<std::uint8_t>*>(context);
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        out.insert(out.end(), p, p + size);
    };
    return stbi_write_png_to_func(append, &png, w, h, 4, rgba.data(), w * 4) != 0 &&
           vfs->write_save_file(filename, png);
}

bool AssetManager::sprite_save_strip_png(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const {
    const RuntimeSprite* rs = get_runtime_sprite(id);
    if (rs == nullptr || vfs == nullptr || rs->asset.frame_tpag_indices.empty()) return false;
    const int frames = static_cast<int>(rs->asset.frame_tpag_indices.size());
    const int fw = std::max<int>(1, static_cast<int>(rs->asset.width));
    const int fh = std::max<int>(1, static_cast<int>(rs->asset.height));
    const int strip_w = fw * frames;
    std::vector<std::uint8_t> strip(static_cast<std::size_t>(strip_w) * static_cast<std::size_t>(fh) * 4u, 0u);
    for (int f = 0; f < frames; ++f) {
        int rw = 0, rh = 0;
        std::vector<std::uint8_t> rgba;
        if (!read_sprite_frame_rgba(id, f, rw, rh, rgba)) continue;
        const int cw = std::min(fw, rw);
        const int ch = std::min(fh, rh);
        for (int y = 0; y < ch; ++y) {
            std::memcpy(
                strip.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(strip_w) +
                                static_cast<std::size_t>(f * fw)) * 4u,
                rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(rw) * 4u,
                static_cast<std::size_t>(cw) * 4u);
        }
    }
    std::vector<std::uint8_t> png;
    const auto append = [](void* context, void* bytes, int size) {
        auto& out = *static_cast<std::vector<std::uint8_t>*>(context);
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        out.insert(out.end(), p, p + size);
    };
    return stbi_write_png_to_func(append, &png, strip_w, fh, 4, strip.data(), strip_w * 4) != 0 &&
           vfs->write_save_file(filename, png);
}

bool AssetManager::read_sprite_frame_rgba(
    std::int32_t spr_id, std::int32_t frame, int& out_w, int& out_h, std::vector<std::uint8_t>& out_rgba) const {
    const RuntimeSprite* rs = get_runtime_sprite(spr_id);
    if (rs == nullptr || rs->asset.frame_tpag_indices.empty()) return false;
    const std::int32_t n = static_cast<std::int32_t>(rs->asset.frame_tpag_indices.size());
    std::int32_t f = frame % n;
    if (f < 0) f += n;
    const std::int32_t tpag = rs->asset.frame_tpag_indices[static_cast<std::size_t>(f)];
    if (is_dynamic_image_tpag(tpag)) {
        const DynamicImage* di = get_dynamic_image(decode_dynamic_image_tpag(tpag));
        if (di == nullptr) return false;
        out_w = di->width;
        out_h = di->height;
        out_rgba = di->rgba;
        return true;
    }
    if (data_ == nullptr || tpag < 0 || static_cast<std::size_t>(tpag) >= data_->tpag_items.size()) {
        return false;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag)];
    if (tp.sheet_id >= data_->textures.size()) return false;
    const TextureSheet& sh = data_->textures[tp.sheet_id];
    if (sh.blob.empty()) return false;
    auto decoded = decode_texture_image(data_->slice(sh.blob));
    if (!decoded) return false;

    const int sw = static_cast<int>(rs->asset.width);
    const int sh_h = static_cast<int>(rs->asset.height);
    out_w = std::max(1, sw);
    out_h = std::max(1, sh_h);
    out_rgba.assign(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h) * 4u, 0u);

    const auto& src = decoded.value();
    const int copy_w = std::min<int>(tp.src_w, std::min(src.width - tp.src_x, out_w - tp.target_x));
    const int copy_h = std::min<int>(tp.src_h, std::min(src.height - tp.src_y, out_h - tp.target_y));
    if (copy_w > 0 && copy_h > 0) {
        for (int y = 0; y < copy_h; ++y) {
            const std::size_t s_off = (static_cast<std::size_t>(tp.src_y + y) * static_cast<std::size_t>(src.width) +
                                       static_cast<std::size_t>(tp.src_x)) * 4u;
            const std::size_t d_off = (static_cast<std::size_t>(tp.target_y + y) * static_cast<std::size_t>(out_w) +
                                       static_cast<std::size_t>(tp.target_x)) * 4u;
            std::memcpy(out_rgba.data() + d_off, src.rgba.data() + s_off, static_cast<std::size_t>(copy_w) * 4u);
        }
    }
    return true;
}

void AssetManager::sprite_collision_mask(
    std::int32_t id, bool sepmasks, int bboxmode,
    int bbleft, int bbtop, int bbright, int bbbottom,
    int kind, int tolerance) {
    RuntimeSprite* rs = get_runtime_sprite_mut(id);
    if (rs == nullptr) return;
    const int w = static_cast<int>(rs->asset.width);
    const int h = static_cast<int>(rs->asset.height);
    if (w <= 0 || h <= 0) return;

    rs->asset.bbox_mode = static_cast<std::uint32_t>(std::clamp(bboxmode, 0, 2));
    rs->mask_separate_frames = sepmasks;

    // kind: 0=precise, 1=rectangle, 2=disk/ellipse, 3=diamond
    switch (kind) {
        case 0: rs->mask_kind = CollisionMaskKind::Precise; rs->asset.sep_masks = 1u; break;
        case 2: rs->mask_kind = CollisionMaskKind::Ellipse; rs->asset.sep_masks = 0u; break;
        case 3: rs->mask_kind = CollisionMaskKind::Diamond; rs->asset.sep_masks = 0u; break;
        default: rs->mask_kind = CollisionMaskKind::Rectangle; rs->asset.sep_masks = 0u; break;
    }

    int bl = 0, bt = 0, br = std::max(0, w - 1), bb = std::max(0, h - 1);
    if (bboxmode == 2) {
        bl = std::clamp(bbleft, 0, w - 1);
        bt = std::clamp(bbtop, 0, h - 1);
        br = std::clamp(bbright, bl, w - 1);
        bb = std::clamp(bbbottom, bt, h - 1);
    }

    const int frame_count = std::max(1, static_cast<int>(rs->asset.frame_tpag_indices.size()));
    const int mask_frames = sepmasks ? frame_count : 1;
    const std::size_t row_bytes = static_cast<std::size_t>((w + 7) / 8);
    const std::size_t frame_bytes = row_bytes * static_cast<std::size_t>(h);

    if (rs->mask_kind == CollisionMaskKind::Precise || bboxmode == 0) {
        std::vector<std::uint8_t> combined(frame_bytes * static_cast<std::size_t>(mask_frames), 0u);
        int union_l = w, union_t = h, union_r = -1, union_b = -1;
        for (int f = 0; f < frame_count; ++f) {
            int fw = 0, fh = 0;
            std::vector<std::uint8_t> rgba;
            if (!read_sprite_frame_rgba(id, f, fw, fh, rgba) || fw != w || fh != h) {
                continue;
            }
            std::vector<std::uint8_t> bits;
            int al = 0, at = 0, ar = w - 1, ab = h - 1;
            build_mask_from_rgba(rgba.data(), w, h, tolerance, bl, bt, br, bb, bits, al, at, ar, ab);
            if (al < union_l) union_l = al;
            if (at < union_t) union_t = at;
            if (ar > union_r) union_r = ar;
            if (ab > union_b) union_b = ab;
            const int dst_f = sepmasks ? f : 0;
            std::uint8_t* dst = combined.data() + static_cast<std::size_t>(dst_f) * frame_bytes;
            for (std::size_t bi = 0; bi < frame_bytes; ++bi) {
                dst[bi] |= bits[bi];
            }
        }
        if (bboxmode == 0 && union_r >= union_l) {
            bl = union_l; bt = union_t; br = union_r; bb = union_b;
        }
        if (rs->mask_kind == CollisionMaskKind::Precise) {
            rs->asset.mask_left = 0;
            rs->asset.mask_top = 0;
            rs->asset.mask_width = static_cast<std::uint32_t>(w);
            rs->asset.mask_height = static_cast<std::uint32_t>(h);
            rs->asset.mask_count = static_cast<std::uint32_t>(mask_frames);
            rs->dynamic_mask_bytes = std::move(combined);
        }
    }

    rs->asset.bbox_left = bl;
    rs->asset.bbox_top = bt;
    rs->asset.bbox_right = br;
    rs->asset.bbox_bottom = bb;
    if (sprite_changed_) sprite_changed_(id);
}

bool AssetManager::sample_sprite_mask(std::int32_t spr_id, std::int32_t subimg, int px, int py) const noexcept {
    const RuntimeSprite* rs = get_runtime_sprite(spr_id);
    if (rs == nullptr) return false;
    const SpriteAsset& a = rs->asset;
    if (px < a.bbox_left || px > a.bbox_right || py < a.bbox_top || py > a.bbox_bottom) {
        return false;
    }

    if (rs->mask_kind == CollisionMaskKind::Rectangle) {
        return true;
    }

    if (rs->mask_kind == CollisionMaskKind::Ellipse) {
        const double cx = 0.5 * (static_cast<double>(a.bbox_left) + static_cast<double>(a.bbox_right));
        const double cy = 0.5 * (static_cast<double>(a.bbox_top) + static_cast<double>(a.bbox_bottom));
        const double rx = std::max(0.5, 0.5 * static_cast<double>(a.bbox_right - a.bbox_left + 1));
        const double ry = std::max(0.5, 0.5 * static_cast<double>(a.bbox_bottom - a.bbox_top + 1));
        const double nx = (static_cast<double>(px) - cx) / rx;
        const double ny = (static_cast<double>(py) - cy) / ry;
        return (nx * nx + ny * ny) <= 1.0;
    }

    if (rs->mask_kind == CollisionMaskKind::Diamond) {
        const double cx = 0.5 * (static_cast<double>(a.bbox_left) + static_cast<double>(a.bbox_right));
        const double cy = 0.5 * (static_cast<double>(a.bbox_top) + static_cast<double>(a.bbox_bottom));
        const double rx = std::max(0.5, 0.5 * static_cast<double>(a.bbox_right - a.bbox_left + 1));
        const double ry = std::max(0.5, 0.5 * static_cast<double>(a.bbox_bottom - a.bbox_top + 1));
        return (std::fabs(static_cast<double>(px) - cx) / rx +
                std::fabs(static_cast<double>(py) - cy) / ry) <= 1.0;
    }

    // Precise 1-bit pixel mask (MSB-first packing matching GameMaker WAD SPRT)
    std::span<const std::uint8_t> mask_data;
    if (!rs->dynamic_mask_bytes.empty()) {
        mask_data = rs->dynamic_mask_bytes;
    } else if (data_ != nullptr && !a.mask_bytes.empty()) {
        mask_data = data_->slice(a.mask_bytes);
    }
    if (a.mask_count == 0u || a.mask_width == 0u || a.mask_height == 0u || mask_data.empty()) {
        return true;
    }
    const std::int64_t mx = static_cast<std::int64_t>(px) - a.mask_left;
    const std::int64_t my = static_cast<std::int64_t>(py) - a.mask_top;
    if (mx < 0 || my < 0 || mx >= a.mask_width || my >= a.mask_height) {
        return false;
    }
    const std::int32_t mc = static_cast<std::int32_t>(a.mask_count);
    std::int32_t mf = (mc > 1) ? (subimg % mc) : 0;
    if (mf < 0) mf += mc;
    const std::size_t row_bytes = (static_cast<std::size_t>(a.mask_width) + 7u) / 8u;
    const std::size_t frame_bytes = row_bytes * static_cast<std::size_t>(a.mask_height);
    const std::size_t byte_idx = static_cast<std::size_t>(mf) * frame_bytes +
                                 static_cast<std::size_t>(my) * row_bytes +
                                 static_cast<std::size_t>(mx >> 3);
    if (byte_idx >= mask_data.size()) {
        return false;
    }
    return (mask_data[byte_idx] & static_cast<std::uint8_t>(0x80u >> (mx & 7))) != 0u;
}

// ---------------------------------------------------------------------------
// Backgrounds
// ---------------------------------------------------------------------------

const RuntimeBackground* AssetManager::get_background(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size()) {
        return nullptr;
    }
    const RuntimeBackground& rb = backgrounds_[static_cast<std::size_t>(id)];
    return rb.alive ? &rb : nullptr;
}

bool AssetManager::background_exists(std::int32_t id) const noexcept {
    return get_background(id) != nullptr;
}

std::int32_t AssetManager::background_add_from_rgba(
    int w, int h, std::vector<std::uint8_t> rgba, bool removeback, std::string_view name) {
    const int bw = std::max(1, w);
    const int bh = std::max(1, h);
    if (removeback) {
        apply_removeback(rgba, bw, bh);
    }
    const std::int32_t dyn_id = add_dynamic_image(bw, bh, std::move(rgba));
    RuntimeBackground rb{};
    rb.alive = true;
    rb.asset.name = std::string(name);
    rb.asset.tpag_index = encode_dynamic_image_tpag(dyn_id);
    rb.width = bw;
    rb.height = bh;
    const std::int32_t id = static_cast<std::int32_t>(backgrounds_.size());
    backgrounds_.push_back(std::move(rb));
    return id;
}

std::int32_t AssetManager::background_add_from_file(
    const VirtualFileSystem* vfs, std::string_view filename, bool removeback) {
    if (vfs == nullptr) return -1;
    auto bytes = vfs->read_sandbox_file(filename);
    if (!bytes) return -1;
    auto img = decode_texture_image(bytes.value());
    if (!img) return -1;
    return background_add_from_rgba(
        img.value().width, img.value().height, std::move(img.value().rgba), removeback, filename);
}

std::int32_t AssetManager::background_create_colour(int w, int h, std::uint32_t bgr) {
    const int bw = std::max(1, w);
    const int bh = std::max(1, h);
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 4u);
    const std::uint8_t r = static_cast<std::uint8_t>(bgr & 0xFFu);
    const std::uint8_t g = static_cast<std::uint8_t>((bgr >> 8u) & 0xFFu);
    const std::uint8_t b = static_cast<std::uint8_t>((bgr >> 16u) & 0xFFu);
    for (std::size_t i = 0; i + 3u < rgba.size(); i += 4u) {
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = 255u;
    }
    return background_add_from_rgba(bw, bh, std::move(rgba), false, "dyn_bg_colour");
}

std::int32_t AssetManager::background_create_gradient(int w, int h, std::uint32_t col1, std::uint32_t col2, int kind) {
    const int bw = std::max(1, w);
    const int bh = std::max(1, h);
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 4u);
    const float r1 = static_cast<float>(col1 & 0xFFu), g1 = static_cast<float>((col1 >> 8u) & 0xFFu), b1 = static_cast<float>((col1 >> 16u) & 0xFFu);
    const float r2 = static_cast<float>(col2 & 0xFFu), g2 = static_cast<float>((col2 >> 8u) & 0xFFu), b2 = static_cast<float>((col2 >> 16u) & 0xFFu);

    for (int y = 0; y < bh; ++y) {
        const float ty = (bh > 1) ? static_cast<float>(y) / static_cast<float>(bh - 1) : 0.0f;
        for (int x = 0; x < bw; ++x) {
            const float tx = (bw > 1) ? static_cast<float>(x) / static_cast<float>(bw - 1) : 0.0f;
            float t = tx;
            switch (kind) {
                case 0: t = tx; break; // horizontal
                case 1: t = ty; break; // vertical
                case 2: t = std::max(std::fabs(tx * 2.0f - 1.0f), std::fabs(ty * 2.0f - 1.0f)); break; // rectangle
                case 3: t = std::min(1.0f, std::hypot(tx * 2.0f - 1.0f, ty * 2.0f - 1.0f)); break; // ellipse
                case 4: t = std::fabs(tx * 2.0f - 1.0f); break; // double horizontal
                case 5: t = std::fabs(ty * 2.0f - 1.0f); break; // double vertical
                default: t = tx; break;
            }
            t = std::clamp(t, 0.0f, 1.0f);
            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(bw) + static_cast<std::size_t>(x)) * 4u;
            rgba[idx + 0] = static_cast<std::uint8_t>(std::lround(r1 + (r2 - r1) * t));
            rgba[idx + 1] = static_cast<std::uint8_t>(std::lround(g1 + (g2 - g1) * t));
            rgba[idx + 2] = static_cast<std::uint8_t>(std::lround(b1 + (b2 - b1) * t));
            rgba[idx + 3] = 255u;
        }
    }
    return background_add_from_rgba(bw, bh, std::move(rgba), false, "dyn_bg_gradient");
}

std::int32_t AssetManager::background_duplicate(std::int32_t src_id) {
    const RuntimeBackground* src = get_background(src_id);
    if (src == nullptr) return -1;
    RuntimeBackground copy = *src;
    copy.asset.name = src->asset.name + "_dup";
    const std::int32_t id = static_cast<std::int32_t>(backgrounds_.size());
    backgrounds_.push_back(std::move(copy));
    retain_image_tpag(backgrounds_.back().asset.tpag_index);
    return id;
}

void AssetManager::background_assign(std::int32_t dst_id, std::int32_t src_id) {
    if (dst_id < 0 || static_cast<std::size_t>(dst_id) >= backgrounds_.size()) return;
    const RuntimeBackground* src = get_background(src_id);
    RuntimeBackground& dst = backgrounds_[static_cast<std::size_t>(dst_id)];
    if (src == nullptr || !dst.alive || src == &dst) return;
    RuntimeBackground replacement = *src;
    replacement.asset.name = dst.asset.name;
    retain_image_tpag(replacement.asset.tpag_index);
    release_image_tpag(dst.asset.tpag_index);
    dst = std::move(replacement);
}

void AssetManager::background_delete(std::int32_t id) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size()) return;
    RuntimeBackground& bg = backgrounds_[static_cast<std::size_t>(id)];
    if (!bg.alive) return;
    release_image_tpag(bg.asset.tpag_index);
    bg = RuntimeBackground{};
    bg.alive = false;
}

// ---------------------------------------------------------------------------
// Fonts (TrueType via stb_truetype + Sprite Fonts)
// ---------------------------------------------------------------------------

const RuntimeFont* AssetManager::get_font(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= fonts_.size()) {
        return nullptr;
    }
    const RuntimeFont& rf = fonts_[static_cast<std::size_t>(id)];
    return rf.alive ? &rf : nullptr;
}

bool AssetManager::font_exists(std::int32_t id) const noexcept {
    return get_font(id) != nullptr;
}

std::int32_t AssetManager::font_add_truetype(
    const VirtualFileSystem* vfs, std::string_view name, int size,
    bool bold, bool italic, std::uint32_t first, std::uint32_t last) {
    constexpr int max_glyph_coord = std::numeric_limits<std::uint16_t>::max();
    const float px_h = std::max(8.0f, static_cast<float>(size) * 1.3333f);
    if (px_h > max_glyph_coord) return -1;
    RuntimeFont rf{};
    rf.alive = true;
    rf.asset.name = std::string(name);
    rf.asset.display_name = std::string(name);
    rf.asset.em_size = static_cast<float>(std::max(6, size));
    rf.asset.bold = bold;
    rf.asset.italic = italic;
    rf.asset.range_start = static_cast<std::uint16_t>(std::min<std::uint32_t>(first, 0xFFFFu));
    rf.asset.range_end = (last >= first) ? last : (first + 95u);

    std::vector<std::uint8_t> ttf_bytes;
    if (vfs != nullptr) {
        if (auto r = vfs->read_sandbox_file(name); r) {
            ttf_bytes = std::move(r.value());
        } else if (auto r2 = vfs->read_sandbox_file(std::string(name) + ".ttf"); r2) {
            ttf_bytes = std::move(r2.value());
        }
    }
    if (ttf_bytes.empty()) {
        (void)try_load_system_font(name, ttf_bytes);
    }

    stbtt_fontinfo finfo{};
    if (!ttf_bytes.empty() && stbtt_InitFont(&finfo, ttf_bytes.data(), 0) != 0) {
        const float scale = stbtt_ScaleForPixelHeight(&finfo, px_h);
        int ascent = 0, descent = 0, line_gap = 0;
        stbtt_GetFontVMetrics(&finfo, &ascent, &descent, &line_gap);
        const int baseline = static_cast<int>(std::ceil(static_cast<float>(ascent) * scale));
        const int line_h = std::max(8, static_cast<int>(std::ceil(static_cast<float>(ascent - descent + line_gap) * scale)));
        rf.asset.line_height = static_cast<std::int32_t>(line_h);
        rf.asset.ascender = static_cast<std::int32_t>(std::max(0, baseline));

        const std::uint32_t c_start = std::min<std::uint32_t>(rf.asset.range_start, 0xFFFEu);
        const std::uint32_t c_end = std::min<std::uint32_t>(rf.asset.range_end, c_start + 512u);

        int atlas_w = 512;
        int pen_x = 1, pen_y = 1, row_h = 0;
        struct TempGlyph {
            std::uint32_t cp = 0;
            int x = 0, y = 0, w = 0, h = 0, xoff = 0, yoff = 0, adv = 0;
            std::vector<std::uint8_t> bmp;
        };
        std::vector<TempGlyph> glyphs;
        for (std::uint32_t cp = c_start; cp <= c_end; ++cp) {
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&finfo, static_cast<int>(cp), &adv, &lsb);
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            stbtt_GetCodepointBitmapBox(&finfo, static_cast<int>(cp), scale, scale, &x0, &y0, &x1, &y1);
            const int gw = std::max(0, x1 - x0);
            const int gh = std::max(0, y1 - y0);
            TempGlyph tg{};
            tg.cp = cp;
            tg.w = gw;
            tg.h = gh;
            tg.xoff = x0;
            tg.yoff = baseline + y0;
            tg.adv = std::max(1, static_cast<int>(std::lround(static_cast<float>(adv) * scale)));
            if (gw > 0 && gh > 0) {
                if (gw + 2 > max_glyph_coord || gh + 2 > max_glyph_coord) return -1;
                atlas_w = std::max(atlas_w, gw + 2);
                if (pen_x + gw + 1 > atlas_w) {
                    pen_x = 1;
                    pen_y += row_h + 1;
                    row_h = 0;
                }
                if (pen_y + gh + 2 > max_glyph_coord) return -1;
                tg.x = pen_x;
                tg.y = pen_y;
                pen_x += gw + 1;
                row_h = std::max(row_h, gh);
                tg.bmp.resize(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh), 0u);
                stbtt_MakeCodepointBitmap(&finfo, tg.bmp.data(), gw, gh, gw, scale, scale, static_cast<int>(cp));
            }
            glyphs.push_back(std::move(tg));
        }

        const int atlas_h = std::max(32, pen_y + row_h + 2);
        if (static_cast<std::size_t>(atlas_h) >
            std::vector<std::uint8_t>().max_size() / 4u / static_cast<std::size_t>(atlas_w)) return -1;
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(atlas_w) * static_cast<std::size_t>(atlas_h) * 4u, 0u);
        for (const auto& tg : glyphs) {
            for (int y = 0; y < tg.h; ++y) {
                for (int x = 0; x < tg.w; ++x) {
                    const std::uint8_t a = tg.bmp[static_cast<std::size_t>(y) * static_cast<std::size_t>(tg.w) + static_cast<std::size_t>(x)];
                    const std::size_t di = (static_cast<std::size_t>(tg.y + y) * static_cast<std::size_t>(atlas_w) +
                                            static_cast<std::size_t>(tg.x + x)) * 4u;
                    rgba[di + 0] = 255u;
                    rgba[di + 1] = 255u;
                    rgba[di + 2] = 255u;
                    rgba[di + 3] = a;
                }
            }
            FontGlyph fg{};
            fg.character = static_cast<std::uint16_t>(tg.cp);
            fg.x = static_cast<std::uint16_t>(tg.x);
            fg.y = static_cast<std::uint16_t>(tg.y);
            fg.w = static_cast<std::uint16_t>(tg.w);
            fg.h = static_cast<std::uint16_t>(tg.h);
            fg.shift = static_cast<std::int16_t>(tg.adv);
            fg.offset = static_cast<std::int16_t>(tg.xoff);
            const std::size_t idx = rf.asset.glyphs.size();
            rf.asset.glyphs.push_back(fg);
            rf.glyph_lookup[tg.cp] = idx;
        }
        const std::int32_t dyn_id = add_dynamic_image(atlas_w, atlas_h, std::move(rgba));
        rf.asset.tpag_index = encode_dynamic_image_tpag(dyn_id);
    } else {
        // Fallback: use scaled built-in font atlas cleanly (works everywhere including WASM)
        rf.uses_builtin_atlas = true;
        const float factor = std::max(0.5f, static_cast<float>(size) / 12.0f);
        rf.asset.scale_x = factor;
        rf.asset.scale_y = factor;
        rf.asset.line_height = static_cast<std::int32_t>(std::max(10, static_cast<int>(std::lround(15.0f * factor))));
    }

    const std::int32_t id = static_cast<std::int32_t>(fonts_.size());
    fonts_.push_back(std::move(rf));
    return id;
}

std::int32_t AssetManager::font_add_sprite(std::int32_t spr_id, std::uint32_t first, bool prop, std::int32_t sep) {
    const RuntimeSprite* spr = get_runtime_sprite(spr_id);
    if (spr == nullptr) return -1;
    std::string map_str;
    const std::size_t n = spr->asset.frame_tpag_indices.size();
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t cp = first + static_cast<std::uint32_t>(i);
        if (cp < 0x80u) {
            map_str.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            map_str.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
            map_str.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            map_str.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
            map_str.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            map_str.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return font_add_sprite_ext(spr_id, map_str, prop, sep);
}

std::int32_t AssetManager::font_add_sprite_ext(std::int32_t spr_id, std::string_view string_map, bool prop, std::int32_t sep) {
    const RuntimeSprite* spr = get_runtime_sprite(spr_id);
    if (spr == nullptr) return -1;

    RuntimeFont rf{};
    rf.alive = true;
    rf.is_sprite_font = true;
    rf.sprite_index = spr_id;
    rf.proportional = prop;
    rf.sep = sep;
    rf.asset.name = "sprfont_" + spr->asset.name;
    rf.asset.line_height = static_cast<std::int32_t>(std::max<std::uint32_t>(1u, spr->asset.height));
    rf.asset.em_size = static_cast<float>(rf.asset.line_height);

    const std::size_t frame_count = spr->asset.frame_tpag_indices.size();
    std::size_t pos = 0;
    std::size_t fi = 0;
    std::uint32_t min_cp = 0xFFFFFFFFu;
    std::uint32_t max_cp = 0u;
    while (pos < string_map.size() && fi < frame_count) {
        const std::uint32_t cp = next_utf8(string_map, pos);
        min_cp = std::min(min_cp, cp);
        max_cp = std::max(max_cp, cp);

        RuntimeFont::SpriteGlyphInfo info{};
        info.frame = static_cast<std::int32_t>(fi);
        info.xoff = 0;
        info.width = static_cast<std::int32_t>(spr->asset.width);
        if (prop) {
            // Fast proportional measure: check TPAG trimmed target bounds first; fall back to RGBA alpha scan
            const std::int32_t tpag = spr->asset.frame_tpag_indices[fi];
            if (cp == ' ') {
                info.xoff = 0;
                info.width = std::max(1, static_cast<std::int32_t>(spr->asset.width) / 2);
            } else if (tpag >= 0 && data_ != nullptr && static_cast<std::size_t>(tpag) < data_->tpag_items.size()) {
                const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag)];
                if (tp.target_w > 0) {
                    info.xoff = static_cast<std::int32_t>(tp.target_x);
                    info.width = static_cast<std::int32_t>(tp.target_w);
                }
            } else if (is_dynamic_image_tpag(tpag)) {
                const DynamicImage* di = get_dynamic_image(decode_dynamic_image_tpag(tpag));
                if (di != nullptr) {
                    int min_x = di->width, max_x = -1;
                    for (int y = 0; y < di->height; ++y) {
                        for (int x = 0; x < di->width; ++x) {
                            if (di->rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(di->width) + static_cast<std::size_t>(x)) * 4u + 3u] > 0u) {
                                min_x = std::min(min_x, x);
                                max_x = std::max(max_x, x);
                            }
                        }
                    }
                    if (max_x >= min_x) {
                        info.xoff = min_x;
                        info.width = max_x - min_x + 1;
                    }
                }
            }
        }
        info.shift = info.width + sep;
        rf.sprite_glyphs[cp] = info;

        FontGlyph fg{};
        fg.character = static_cast<std::uint16_t>(cp & 0xFFFFu);
        fg.w = static_cast<std::uint16_t>(std::max(0, info.width));
        fg.h = static_cast<std::uint16_t>(spr->asset.height);
        fg.shift = static_cast<std::int16_t>(info.shift);
        fg.offset = static_cast<std::int16_t>(0);
        const std::size_t gidx = rf.asset.glyphs.size();
        rf.asset.glyphs.push_back(fg);
        rf.glyph_lookup[cp] = gidx;
        ++fi;
    }
    if (min_cp <= max_cp) {
        rf.asset.range_start = static_cast<std::uint16_t>(std::min<std::uint32_t>(min_cp, 0xFFFFu));
        rf.asset.range_end = max_cp;
    }

    const std::int32_t id = static_cast<std::int32_t>(fonts_.size());
    fonts_.push_back(std::move(rf));
    return id;
}

void AssetManager::font_delete(std::int32_t id) {
    if (id < 0 || static_cast<std::size_t>(id) >= fonts_.size()) return;
    RuntimeFont& font = fonts_[static_cast<std::size_t>(id)];
    if (!font.alive) return;
    release_image_tpag(font.asset.tpag_index);
    font = RuntimeFont{};
    font.alive = false;
}

RuntimeFont* AssetManager::get_font_mut(std::int32_t id) noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= fonts_.size()) {
        return nullptr;
    }
    RuntimeFont& rf = fonts_[static_cast<std::size_t>(id)];
    return rf.alive ? &rf : nullptr;
}

bool AssetManager::font_replace_sprite(std::int32_t font_id, std::int32_t spr_id, std::uint32_t first, bool prop, std::int32_t sep) {
    RuntimeFont* dst = get_font_mut(font_id);
    if (dst == nullptr) return false;
    const std::int32_t tmp = font_add_sprite(spr_id, first, prop, sep);
    if (tmp < 0) return false;
    const std::string orig_name = dst->asset.name;
    release_image_tpag(dst->asset.tpag_index);
    *dst = std::move(fonts_[static_cast<std::size_t>(tmp)]);
    dst->asset.name = orig_name;
    fonts_[static_cast<std::size_t>(tmp)].alive = false;
    return true;
}

bool AssetManager::font_replace_sprite_ext(std::int32_t font_id, std::int32_t spr_id, std::string_view string_map, bool prop, std::int32_t sep) {
    RuntimeFont* dst = get_font_mut(font_id);
    if (dst == nullptr) return false;
    const std::int32_t tmp = font_add_sprite_ext(spr_id, string_map, prop, sep);
    if (tmp < 0) return false;
    const std::string orig_name = dst->asset.name;
    release_image_tpag(dst->asset.tpag_index);
    *dst = std::move(fonts_[static_cast<std::size_t>(tmp)]);
    dst->asset.name = orig_name;
    fonts_[static_cast<std::size_t>(tmp)].alive = false;
    return true;
}

std::int32_t AssetManager::find_sprite_by_name(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < sprites_.size(); ++i) {
        if (sprites_[i].alive && sprites_[i].asset.name == name) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::int32_t AssetManager::find_background_by_name(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < backgrounds_.size(); ++i) {
        if (backgrounds_[i].alive && backgrounds_[i].asset.name == name) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::int32_t AssetManager::find_font_by_name(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < fonts_.size(); ++i) {
        if (fonts_[i].alive && fonts_[i].asset.name == name) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

} // namespace gms
