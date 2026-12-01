#pragma once

#include "wad/game_data.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class VirtualFileSystem;

// Encoded negative TPAG index convention for runtime-created RGBA images:
// tpag_index >= 0  -> WAD GameData::tpag_items[tpag_index]
// tpag_index <= -2 -> AssetManager::dynamic_image(-(tpag_index + 2))
// tpag_index == -1 -> invalid / none
inline constexpr std::int32_t encode_dynamic_image_tpag(std::int32_t dyn_id) noexcept {
    return -(dyn_id + 2);
}
inline constexpr bool is_dynamic_image_tpag(std::int32_t tpag) noexcept {
    return tpag <= -2;
}
inline constexpr std::int32_t decode_dynamic_image_tpag(std::int32_t tpag) noexcept {
    return -(tpag + 2);
}

struct DynamicImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    std::size_t owners = 1;
};

enum class CollisionMaskKind : std::uint8_t {
    Rectangle = 0, // AABB / rotated rectangle
    Precise = 1,   // 1-bit pixel mask
    Ellipse = 2,   // Elliptical mask inside bbox
    Diamond = 3,   // Diamond mask inside bbox
};

struct RuntimeSprite {
    bool alive = true;
    SpriteAsset asset{};
    CollisionMaskKind mask_kind = CollisionMaskKind::Rectangle;
    bool mask_separate_frames = false;
    std::vector<std::uint8_t> dynamic_mask_bytes;
};

struct RuntimeBackground {
    bool alive = true;
    BackgroundAsset asset{};
    int width = 0;
    int height = 0;
};

struct RuntimeFont {
    bool alive = true;
    FontAsset asset{};
    // Sprite-based font (font_add_sprite / font_add_sprite_ext)
    bool is_sprite_font = false;
    std::int32_t sprite_index = -1;
    bool proportional = false;
    std::int32_t sep = 0;
    // codepoint -> sprite subimage index + measured glyph width/xoffset
    struct SpriteGlyphInfo {
        std::int32_t frame = 0;
        std::int32_t xoff = 0;
        std::int32_t width = 0;
        std::int32_t shift = 0;
    };
    std::unordered_map<std::uint32_t, SpriteGlyphInfo> sprite_glyphs;
    std::unordered_map<std::uint32_t, std::size_t> glyph_lookup;
    bool uses_builtin_atlas = false;
    bool sdf_enabled = false;
    std::uint32_t sdf_spread = 0;
    bool effects_enabled = false;
};

// Runtime-mutable asset registry for sprites, backgrounds, fonts, and dynamic RGBA images.
// Works identically in both desktop/WASM graphical mode and CLI headless mode.
class AssetManager {
public:
    void init(const GameData& data,
              std::function<void(std::int32_t)> image_released = {},
              std::function<void(std::int32_t)> sprite_changed = {});
    void clear();

    [[nodiscard]] const GameData* game_data() const noexcept { return data_; }

    // Dynamic RGBA image pool (backing dynamic sprites, backgrounds, TTF fonts)
    std::int32_t add_dynamic_image(int width, int height, std::vector<std::uint8_t> rgba);
    [[nodiscard]] const DynamicImage* get_dynamic_image(std::int32_t dyn_id) const noexcept;
    [[nodiscard]] std::size_t dynamic_image_count() const noexcept { return dynamic_images_.size(); }

    // Sprites
    [[nodiscard]] const RuntimeSprite* get_runtime_sprite(std::int32_t id) const noexcept;
    [[nodiscard]] RuntimeSprite* get_runtime_sprite_mut(std::int32_t id) noexcept;
    [[nodiscard]] const SpriteAsset* get_sprite_asset(std::int32_t id) const noexcept;
    [[nodiscard]] bool sprite_exists(std::int32_t id) const noexcept;
    [[nodiscard]] std::size_t sprite_count() const noexcept { return sprites_.size(); }

    std::int32_t sprite_add_from_rgba(
        int strip_w, int strip_h, const std::uint8_t* rgba,
        int imgnumb, bool removeback, int xorig, int yorig,
        std::string_view name = "dyn_sprite");
    std::int32_t sprite_add_from_file(
        const VirtualFileSystem* vfs, std::string_view filename,
        int imgnumb, bool removeback, int xorig, int yorig);
    bool sprite_add_frame_from_rgba(
        std::int32_t id, int w, int h, const std::uint8_t* rgba, bool removeback);
    std::int32_t sprite_duplicate(std::int32_t src_id);
    void sprite_assign(std::int32_t dst_id, std::int32_t src_id);
    void sprite_merge(std::int32_t dst_id, std::int32_t src_id);
    void sprite_delete(std::int32_t id);
    void sprite_set_offset(std::int32_t id, std::int32_t xoff, std::int32_t yoff);
    void sprite_set_bbox(std::int32_t id, std::int32_t left, std::int32_t top, std::int32_t right, std::int32_t bottom);
    void sprite_set_bbox_mode(std::int32_t id, std::uint32_t mode);
    void sprite_set_speed(std::int32_t id, float speed, std::uint32_t speed_type);
    void sprite_set_nineslice(std::int32_t id, const SpriteNineSlice& ns);
    bool sprite_replace_from_file(
        std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename,
        int imgnumb, bool removeback, int xorig, int yorig);
    bool sprite_set_alpha_from_sprite(std::int32_t dst_id, std::int32_t src_id);
    bool sprite_save_png(std::int32_t id, std::int32_t subimg, const VirtualFileSystem* vfs, std::string_view filename) const;
    bool sprite_save_strip_png(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const;
    void sprite_collision_mask(
        std::int32_t id, bool sepmasks, int bboxmode,
        int bbleft, int bbtop, int bbright, int bbbottom,
        int kind, int tolerance);

    // Backgrounds
    [[nodiscard]] const RuntimeBackground* get_background(std::int32_t id) const noexcept;
    [[nodiscard]] bool background_exists(std::int32_t id) const noexcept;
    std::int32_t background_add_from_rgba(
        int w, int h, std::vector<std::uint8_t> rgba, bool removeback,
        std::string_view name = "dyn_background");
    std::int32_t background_add_from_file(
        const VirtualFileSystem* vfs, std::string_view filename, bool removeback);
    std::int32_t background_create_colour(int w, int h, std::uint32_t bgr);
    std::int32_t background_create_gradient(int w, int h, std::uint32_t col1, std::uint32_t col2, int kind);
    std::int32_t background_duplicate(std::int32_t src_id);
    void background_assign(std::int32_t dst_id, std::int32_t src_id);
    void background_delete(std::int32_t id);

    // Fonts
    [[nodiscard]] const RuntimeFont* get_font(std::int32_t id) const noexcept;
    [[nodiscard]] RuntimeFont* get_font_mut(std::int32_t id) noexcept;
    [[nodiscard]] bool font_exists(std::int32_t id) const noexcept;
    [[nodiscard]] std::size_t font_count() const noexcept { return fonts_.size(); }
    [[nodiscard]] std::size_t background_count() const noexcept { return backgrounds_.size(); }
    std::int32_t font_add_truetype(
        const VirtualFileSystem* vfs, std::string_view name, int size,
        bool bold, bool italic, std::uint32_t first, std::uint32_t last);
    std::int32_t font_add_sprite(std::int32_t spr_id, std::uint32_t first, bool prop, std::int32_t sep);
    std::int32_t font_add_sprite_ext(std::int32_t spr_id, std::string_view string_map, bool prop, std::int32_t sep);
    bool font_replace_sprite(std::int32_t font_id, std::int32_t spr_id, std::uint32_t first, bool prop, std::int32_t sep);
    bool font_replace_sprite_ext(std::int32_t font_id, std::int32_t spr_id, std::string_view string_map, bool prop, std::int32_t sep);
    void font_delete(std::int32_t id);

    // 1-bit collision mask query: (x, y) in sprite-local pixel coords [0, width) x [0, height).
    [[nodiscard]] bool sample_sprite_mask(std::int32_t spr_id, std::int32_t subimg, int px, int py) const noexcept;

    // Asset name lookup across dynamic + WAD sprites/backgrounds/fonts
    [[nodiscard]] std::int32_t find_sprite_by_name(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t find_background_by_name(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t find_font_by_name(std::string_view name) const noexcept;

    // Decodes a single WAD texture sheet on CPU if needed (for masks/proportional sprite fonts).
    bool read_sprite_frame_rgba(std::int32_t spr_id, std::int32_t frame, int& out_w, int& out_h, std::vector<std::uint8_t>& out_rgba) const;

private:
    void retain_image_tpag(std::int32_t tpag);
    void release_image_tpag(std::int32_t tpag);
    static void apply_removeback(std::vector<std::uint8_t>& rgba, int w, int h) noexcept;
    static void build_mask_from_rgba(
        const std::uint8_t* rgba, int w, int h, int tolerance,
        int bbl, int bbt, int bbr, int bbb,
        std::vector<std::uint8_t>& out_bits,
        int& auto_l, int& auto_t, int& auto_r, int& auto_b);

    const GameData* data_ = nullptr;
    std::int32_t next_image_id_ = 0;
    std::unordered_map<std::int32_t, DynamicImage> dynamic_images_;
    std::function<void(std::int32_t)> image_released_;
    std::function<void(std::int32_t)> sprite_changed_;
    std::vector<RuntimeSprite> sprites_;
    std::vector<RuntimeBackground> backgrounds_;
    std::vector<RuntimeFont> fonts_;
};

} // namespace gms
