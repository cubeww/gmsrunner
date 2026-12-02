#pragma once

#include "wad/format_profile.h"
#include "wad/image_decoder.h"
#include "wad/options_ini.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

struct ByteSpanRef {
    std::size_t offset = 0;
    std::size_t size = 0;

    [[nodiscard]] bool empty() const noexcept { return size == 0; }
};

struct Gen8Info {
    std::string file_name;
    std::string config_name;
    std::int32_t last_object_id = 100000;
    std::int32_t last_tile_id = 10000000;
    std::uint32_t game_id = 0;
    std::string game_name;
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t release = 0;
    std::uint32_t build = 0;
    std::uint32_t default_window_width = 640;
    std::uint32_t default_window_height = 480;
    std::uint32_t info_flags = 0;
    [[nodiscard]] bool uses_roaming_save_dir() const noexcept { return (info_flags & 0x2000u) != 0; }
    std::int64_t timestamp = 0;
    std::string display_name;
    std::uint64_t active_targets = 0;
    std::uint64_t function_classifications = 0;
    std::int32_t steam_app_id = 0;
    std::uint32_t debugger_port = 0;
    std::vector<std::int32_t> room_order;
    float game_speed_fps = 60.0f;
    bool allow_statistics = false;
    std::array<std::uint8_t, 16> game_guid{};
};

struct OptionConstant {
    std::string name;
    std::string value;
};

struct OptionsData {
    bool is_new_format = false;
    std::uint32_t version = 1;
    std::uint64_t flags = 0;
    std::uint32_t window_color = 0;
    std::vector<OptionConstant> constants;
};

struct TexturePageItem {
    std::uint16_t src_x = 0;
    std::uint16_t src_y = 0;
    std::uint16_t src_w = 0;
    std::uint16_t src_h = 0;
    std::uint16_t target_x = 0;
    std::uint16_t target_y = 0;
    std::uint16_t target_w = 0;
    std::uint16_t target_h = 0;
    std::uint16_t bound_w = 0;
    std::uint16_t bound_h = 0;
    std::uint16_t sheet_id = 0;
};

struct TextureSheet {
    std::uint32_t scaled = 0;
    std::uint32_t generated_mips = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t index_in_group = 0;
    TextureFormat format = TextureFormat::Unknown;
    ByteSpanRef blob{};
};

enum class AudioFormat : std::uint8_t {
    Empty = 0,
    Unknown = 1,
    Wav = 2,
    Ogg = 3,
    Mp3 = 4,
};

struct AudioBlob {
    AudioFormat format = AudioFormat::Empty;
    ByteSpanRef data{};
};

struct AudioGroup {
    std::string name;
    std::string path;
    std::vector<std::uint8_t> external_file_bytes;
    std::vector<AudioBlob> external_blobs;
};

struct SoundAsset {
    std::string name;
    std::uint32_t flags = 0;
    std::string type_ext;
    std::string file_name;
    std::uint32_t effects = 0;
    float volume = 1.0f;
    float pitch = 1.0f;
    bool preload = false;
    std::int32_t group_id = 0;
    std::int32_t audio_id = -1;
    float audio_length = 0.0f;
};

struct ShaderAsset {
    std::string name;
    std::uint32_t shader_type = 0;
    bool extended = false;
    std::string glsl_es_vertex;
    std::string glsl_es_fragment;
    std::string glsl_vertex;
    std::string glsl_fragment;
    std::string hlsl9_vertex;
    std::string hlsl9_fragment;
    std::vector<std::string> vertex_attributes;
};

struct FontKerning {
    std::int16_t other = 0;
    std::int16_t amount = 0;
};

struct FontGlyph {
    std::uint16_t character = 0;
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t w = 0;
    std::uint16_t h = 0;
    std::int16_t shift = 0;
    std::int16_t offset = 0;
    std::vector<FontKerning> kerning;
};

struct FontAsset {
    std::string name;
    std::string display_name;
    float em_size = 12.0f;
    bool bold = false;
    bool italic = false;
    std::uint16_t range_start = 32;
    std::uint8_t charset = 0;
    std::uint8_t anti_aliasing = 0;
    std::uint32_t range_end = 127;
    std::int32_t tpag_index = -1;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    std::int32_t ascender_offset = 0;
    std::int32_t ascender = 0;
    std::int32_t sdf_spread = 0;
    std::int32_t line_height = 0;
    std::vector<FontGlyph> glyphs;
};

struct SpriteNineSlice {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
    bool enabled = false;
    std::array<std::int32_t, 5> tile_mode{};
};

struct SwfGradientStop {
    std::int32_t ratio = 0;
    std::uint32_t color = 0xFFFFFFFFu; // RGBA packed (R in low byte)
};

struct SwfFillStyle {
    std::int32_t type = 0; // 1=Solid, 2=Gradient, 3=Bitmap
    std::uint32_t color = 0xFFFFFFFFu;
    std::int32_t gradient_type = 0; // 0=Linear, 1=Radial
    std::int32_t tpe_index = -1;
    std::int32_t bitmap_fill_type = 0;
    std::int32_t char_id = -1;
    std::array<float, 9> matrix{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<SwfGradientStop> records;
};

struct SwfSubShape {
    std::int32_t fill_style0 = -1;
    std::int32_t fill_style1 = -1;
    std::int32_t line_style = -1;
    std::vector<float> points;          // x, y pairs (twips)
    std::vector<std::uint32_t> point_colors;
    std::vector<std::uint32_t> triangles; // 3 vertex indices per triangle
    std::vector<float> line_points;     // x, y pairs (twips)
    std::vector<std::uint32_t> line_triangles;
};

struct SwfStyleGroup {
    std::vector<SwfFillStyle> fill_styles;
    std::vector<std::uint32_t> line_colors; // RGBA packed
    std::vector<SwfSubShape> sub_shapes;
};

struct SwfDictItem {
    std::int32_t type = 0; // 1=Shape, 2=Bitmap
    std::int32_t id = 0;
    float min_x = 0.0f;
    float max_x = 0.0f;
    float min_y = 0.0f;
    float max_y = 0.0f;
    std::vector<SwfStyleGroup> style_groups;
    std::int32_t bmp_type = 0;
    std::int32_t bmp_w = 0;
    std::int32_t bmp_h = 0;
};

struct SwfFrameObject {
    std::int32_t id = 0;
    std::int32_t index = -1;
    std::int32_t depth = 0;
    std::int32_t clip_depth = 0;
    std::array<std::int32_t, 4> col_mul{256, 256, 256, 256}; // RGBA fixed-point (256=1.0)
    std::array<std::int32_t, 4> col_add{0, 0, 0, 0};
    std::array<float, 9> matrix{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
};

struct SwfFrame {
    float min_x = 0.0f;
    float max_x = 0.0f;
    float min_y = 0.0f;
    float max_y = 0.0f;
    std::vector<SwfFrameObject> objects;
};

struct SwfSpriteData {
    std::uint32_t swf_version = 0;
    std::uint32_t ext_version = 0;
    std::vector<std::int32_t> tpag_indices;
    std::vector<SwfDictItem> dictionary;
    std::int32_t frame_rate = 30;
    float min_x = 0.0f;
    float max_x = 0.0f;
    float min_y = 0.0f;
    float max_y = 0.0f;
    std::vector<SwfFrame> frames;
};

struct SpriteAsset {
    std::string name;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::int32_t bbox_left = 0;
    std::int32_t bbox_right = 0;
    std::int32_t bbox_bottom = 0;
    std::int32_t bbox_top = 0;
    bool transparent = false;
    bool smooth = false;
    bool preload = false;
    std::uint32_t bbox_mode = 0;
    std::uint32_t sep_masks = 0;
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;

    bool is_special = false;
    std::uint32_t special_version = 0;
    std::uint32_t sprite_type = 0; // 0=Bitmap, 1=SWF, 2=Spine, 3=Vector
    float playback_speed = 1.0f;
    std::uint32_t playback_speed_type = 0;

    std::vector<std::int32_t> frame_tpag_indices;
    std::uint32_t mask_count = 0;
    std::int32_t mask_left = 0; // Sprite coordinates of the first stored mask pixel.
    std::int32_t mask_top = 0;
    std::uint32_t mask_width = 0;
    std::uint32_t mask_height = 0;
    ByteSpanRef mask_bytes{};
    std::optional<SpriteNineSlice> nine_slice;
    std::optional<SwfSpriteData> swf;

    [[nodiscard]] std::size_t frame_count() const noexcept {
        return swf.has_value() ? swf->frames.size() : frame_tpag_indices.size();
    }
};

struct BackgroundAsset {
    std::string name;
    bool transparent = false;
    bool smooth = false;
    bool preload = false;
    std::int32_t tpag_index = -1;

    bool is_tileset = false;
    std::uint32_t tile_width = 0;
    std::uint32_t tile_height = 0;
    std::uint32_t tile_hsep = 0;
    std::uint32_t tile_vsep = 0;
    std::uint32_t border_x = 0;
    std::uint32_t border_y = 0;
    std::uint32_t tile_columns = 0;
    std::uint32_t frames_per_tile = 0;
    std::uint32_t tile_count = 0;
    std::int32_t sprite_index = -1;
    std::int64_t frame_length = 0;
    std::vector<std::uint32_t> tile_ids;
};

struct PathPoint {
    float x = 0.0f;
    float y = 0.0f;
    float speed = 100.0f;
};

struct PathAsset {
    std::string name;
    bool is_smooth = false;
    bool is_closed = false;
    std::uint32_t precision = 4;
    std::vector<PathPoint> points;
};

struct ScriptAsset {
    std::string name;
    std::int32_t code_id = -1;
    bool is_constructor = false;
};

struct EventAction {
    std::uint32_t lib_id = 0;
    std::uint32_t id = 0;
    std::uint32_t kind = 0;
    bool use_relative = false;
    bool is_question = false;
    bool use_apply_to = false;
    std::uint32_t exe_type = 0;
    std::string action_name;
    std::int32_t code_id = -1;
    std::uint32_t arg_count = 0;
    std::int32_t who = -1;
    bool relative = false;
    bool is_not = false;
};

struct EventEntry {
    std::uint32_t subtype = 0;
    std::vector<EventAction> actions;
};

struct TimelineMoment {
    std::uint32_t step = 0;
    std::vector<EventAction> actions;
};

struct TimelineAsset {
    std::string name;
    std::vector<TimelineMoment> moments;
};

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct ObjectAsset {
    std::string name;
    std::int32_t sprite_index = -1;
    bool visible = true;
    bool managed = false;
    bool solid = false;
    std::int32_t depth = 0;
    bool persistent = false;
    std::int32_t parent_id = -100;
    std::int32_t mask_index = -1;

    bool physics_enabled = false;
    bool physics_sensor = false;
    std::uint32_t physics_shape = 0;
    float physics_density = 0.5f;
    float physics_restitution = 0.1f;
    std::uint32_t physics_group = 0;
    float physics_linear_damping = 0.1f;
    float physics_angular_damping = 0.1f;
    float physics_friction = 0.2f;
    bool physics_awake = true;
    bool physics_kinematic = false;
    std::vector<Vec2f> physics_vertices;

    // Indexed by GM event type (0..14).
    std::vector<std::vector<EventEntry>> events;
};

struct RoomBackground {
    bool enabled = false;
    bool foreground = false;
    std::int32_t background_id = -1;
    std::int32_t x = 0;
    std::int32_t y = 0;
    bool tile_x = true;
    bool tile_y = true;
    std::int32_t speed_x = 0;
    std::int32_t speed_y = 0;
    bool stretch = false;
};

struct RoomView {
    bool enabled = false;
    std::int32_t view_x = 0;
    std::int32_t view_y = 0;
    std::int32_t view_w = 640;
    std::int32_t view_h = 480;
    std::int32_t port_x = 0;
    std::int32_t port_y = 0;
    std::int32_t port_w = 640;
    std::int32_t port_h = 480;
    std::uint32_t border_x = 32;
    std::uint32_t border_y = 32;
    std::int32_t speed_x = -1;
    std::int32_t speed_y = -1;
    std::int32_t object_id = -1;
};

struct RoomInstance {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t object_id = -1;
    std::int32_t instance_id = 0;
    std::int32_t creation_code_id = -1;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float image_speed = 1.0f;
    std::int32_t image_index = 0;
    std::uint32_t color = 0xFFFFFFFFu;
    float rotation = 0.0f;
    std::int32_t pre_create_code_id = -1;
};

struct RoomTile {
    double x = 0.0;
    double y = 0.0;
    std::int32_t asset_id = -1;
    std::int32_t src_x = 0;
    std::int32_t src_y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    double depth = 0.0;
    std::uint32_t instance_id = 0;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    std::uint32_t color = 0xFFFFFFFFu;
};

enum class RoomLayerType : std::uint32_t {
    Path = 0,
    Background = 1,
    Instance = 2,
    Asset = 3,
    Tile = 4,
    Particle = 5,
    Effect = 6,
};

struct LayerEffectProperty {
    std::int32_t type = 0;
    std::string name;
    std::string value;
};

struct LayerSpriteAsset {
    std::string name;
    std::int32_t sprite_index = -1;
    std::int32_t x = 0;
    std::int32_t y = 0;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    std::uint32_t color = 0xFFFFFFFFu;
    float anim_speed = 0.0f;
    std::uint32_t anim_speed_type = 0;
    float frame_index = 0.0f;
    float rotation = 0.0f;
};

struct LayerSequenceAsset {
    std::string name;
    std::int32_t sequence_id = -1;
    std::int32_t x = 0;
    std::int32_t y = 0;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    std::uint32_t color = 0xFFFFFFFFu;
    float anim_speed = 1.0f;
    std::uint32_t anim_speed_type = 0;
    float head_position = 0.0f;
    float rotation = 0.0f;
};

struct LayerParticleAsset {
    std::string name;
    std::int32_t id = 0;
    std::int32_t psys_id = -1;
    std::int32_t x = 0;
    std::int32_t y = 0;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    std::uint32_t color = 0xFFFFFFFFu;
    float rotation = 0.0f;
};

struct LayerTextAsset {
    std::string name;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t font_index = -1;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float rotation = 0.0f;
    std::uint32_t color = 0xFFFFFFFFu;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    std::string text;
    std::int32_t alignment = 0;
    float char_spacing = 0.0f;
    float line_spacing = 0.0f;
    float paragraph_spacing = 0.0f;
    float frame_w = 0.0f;
    float frame_h = 0.0f;
    bool wrap = false;
    std::int32_t wrap_mode = 0;
    std::int32_t origin = 0;
};

struct RoomLayer {
    std::string name;
    std::uint32_t id = 0;
    RoomLayerType type = RoomLayerType::Instance;
    std::int32_t depth = 0;
    float x_offset = 0.0f;
    float y_offset = 0.0f;
    float h_speed = 0.0f;
    float v_speed = 0.0f;
    bool visible = true;
    bool effect_enabled = false;
    std::string effect_type;
    std::vector<LayerEffectProperty> effect_props;

    // Background layer fields
    bool bg_visible = false;
    bool bg_foreground = false;
    std::int32_t bg_sprite_index = -1;
    bool bg_h_tiled = false;
    bool bg_v_tiled = false;
    bool bg_stretch = false;
    std::uint32_t bg_color = 0xFFFFFFFFu;
    float bg_first_frame = 0.0f;
    float bg_anim_speed = 0.0f;
    std::uint32_t bg_anim_speed_type = 0;

    // Instance layer fields
    std::vector<std::int32_t> instance_ids;

    // Asset layer fields
    std::vector<RoomTile> asset_tiles;
    std::vector<LayerSpriteAsset> asset_sprites;
    std::vector<LayerSequenceAsset> asset_sequences;
    std::vector<LayerParticleAsset> asset_particles;
    std::vector<LayerTextAsset> asset_texts;

    // Tilemap layer fields
    std::int32_t tile_background_id = -1;
    std::uint32_t tile_map_width = 0;
    std::uint32_t tile_map_height = 0;
    std::vector<std::uint32_t> tile_data;
};

struct RoomAsset {
    std::string name;
    std::string caption;
    std::uint32_t width = 640;
    std::uint32_t height = 480;
    std::uint32_t speed = 30;
    bool persistent = false;
    std::uint32_t bg_color = 0;
    bool draw_bg_color = true;
    std::int32_t creation_code_id = -1;
    std::uint32_t flags = 0;

    bool physics_world = false;
    std::int32_t physics_top = 0;
    std::int32_t physics_left = 0;
    std::int32_t physics_right = 0;
    std::int32_t physics_bottom = 0;
    float physics_gravity_x = 0.0f;
    float physics_gravity_y = 10.0f;
    float physics_pix_to_meters = 0.1f;

    std::vector<RoomBackground> backgrounds;
    std::vector<RoomView> views;
    std::vector<RoomInstance> instances;
    std::vector<std::int32_t> instance_creation_order;
    std::vector<RoomTile> tiles;
    std::vector<RoomLayer> layers;
    std::vector<std::int32_t> sequence_ids;
};

struct ExtensionFunction {
    std::string name;
    std::uint32_t id = 0;
    std::uint32_t kind = 0;
    std::uint32_t return_type = 0;
    std::string ext_name;
    std::vector<std::uint32_t> arg_types;
};

struct ExtensionFile {
    std::string filename;
    std::string cleanup_script;
    std::string init_script;
    std::uint32_t kind = 0;
    std::vector<ExtensionFunction> functions;
};

struct ExtensionAsset {
    std::string folder_name;
    std::string name;
    std::string version;
    std::string class_name;
    std::vector<ExtensionFile> files;
};

struct EmbeddedImage {
    std::string name;
    std::int32_t tpag_index = -1;
};

struct TextureGroupInfo {
    std::string name;
    std::string directory;
    std::string extension;
    std::uint32_t load_type = 0;
    std::vector<std::int32_t> texture_page_ids;
    std::vector<std::int32_t> sprite_ids;
    std::vector<std::int32_t> font_ids;
    std::vector<std::int32_t> tileset_ids;
};

struct NamedBlobEntry {
    std::string name;
    ByteSpanRef raw{};
};

struct FilterEffectDef {
    std::string name;
    std::string value;
};

struct AnimCurvePointAsset {
    float x = 0.0f;
    float value = 0.0f;
    float tx0 = 0.0f;
    float ty0 = 0.0f;
    float tx1 = 0.0f;
    float ty1 = 0.0f;
};

struct AnimCurveChannelAsset {
    std::string name;
    std::int32_t curve_type = 0; // 0=Linear, 1=Smooth(CatmullRom), 2=Bezier
    std::uint32_t iterations = 16;
    std::vector<AnimCurvePointAsset> points;
};

struct AnimCurveAsset {
    std::string name;
    std::int32_t graph_type = 0;
    std::vector<AnimCurveChannelAsset> channels;
    ByteSpanRef raw{};
};

struct SequenceKeyframeChannelAsset {
    std::int32_t channel = 0;
    float real_value = 0.0f;
    std::uint32_t color_value = 0xFFFFFFFFu;
    std::int32_t int_value = -1;
    bool bool_value = false;
    std::string str_value;
    std::vector<std::string> events;
    std::int32_t anim_curve_id = -1;
    std::optional<AnimCurveAsset> embedded_curve;
    // Extra fields (e.g. text wrap/alignment/font/wrap_mode/origin, audio mode)
    std::int32_t extra_int0 = 0;
    std::int32_t extra_int1 = 0;
    std::int32_t extra_int2 = 0;
    std::int32_t extra_int3 = 0;
};

struct SequenceKeyframeAsset {
    float key = 0.0f;
    float length = 1.0f;
    bool stretch = false;
    bool disabled = false;
    std::vector<SequenceKeyframeChannelAsset> channels;
};

struct SequenceTrackAsset {
    std::string model_name;
    std::string name;
    std::int32_t builtin_name = -1;
    std::uint32_t traits = 0;
    bool is_creation_track = false;
    bool visible = true;
    std::int32_t interpolation = 0;
    std::vector<AnimCurveAsset> owned_curves;
    std::vector<SequenceKeyframeAsset> keyframes;
    std::vector<SequenceTrackAsset> sub_tracks;
};

struct SequenceAsset {
    std::string name;
    std::int32_t playback = 0; // 0=NoLoop, 1=Loop, 2=PingPong
    float playback_speed = 30.0f;
    std::int32_t playback_speed_type = 0; // 0=FPS, 1=FramesPerGameFrame
    float length = 0.0f;
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    float volume = 1.0f;
    float width = 0.0f;
    float height = 0.0f;
    std::vector<SequenceKeyframeAsset> broadcast_messages;
    std::vector<SequenceTrackAsset> tracks;
    std::vector<std::pair<std::int32_t, std::string>> event_functions;
    std::vector<SequenceKeyframeAsset> moments;
    ByteSpanRef raw{};
};

struct PsEmitterAsset {
    std::string name;
    bool enabled = true;
    std::uint32_t mode = 0; // 0=Stream, 1=Burst
    float emit_count = 1.0f;
    bool emit_relative = false;
    float delay_min = 0.0f;
    float delay_max = 0.0f;
    std::int32_t delay_unit = 0;
    float interval_min = 0.0f;
    float interval_max = 0.0f;
    std::int32_t interval_unit = 0;
    std::uint32_t distribution = 0;
    std::uint32_t shape = 0;
    float region_x = 0.0f;
    float region_y = 0.0f;
    float region_w = 0.0f;
    float region_h = 0.0f;
    float rotation = 0.0f;
    std::int32_t sprite_id = -1;
    std::int32_t texture = -1;
    float head_position = 0.0f;
    bool sprite_animate = false;
    bool sprite_stretch = false;
    bool sprite_random = false;
    std::uint32_t start_color = 0xFFFFFFFFu;
    std::uint32_t mid_color = 0xFFFFFFFFu;
    std::uint32_t end_color = 0xFFFFFFFFu;
    bool additive_blend = false;
    float lifetime_min = 60.0f;
    float lifetime_max = 60.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float size_min_x = 1.0f;
    float size_max_x = 1.0f;
    float size_min_y = 1.0f;
    float size_max_y = 1.0f;
    float size_incr_x = 0.0f;
    float size_incr_y = 0.0f;
    float size_wiggle_x = 0.0f;
    float size_wiggle_y = 0.0f;
    float speed_min = 0.0f;
    float speed_max = 0.0f;
    float speed_incr = 0.0f;
    float speed_wiggle = 0.0f;
    float gravity_force = 0.0f;
    float gravity_direction = 270.0f;
    float dir_min = 0.0f;
    float dir_max = 360.0f;
    float dir_incr = 0.0f;
    float dir_wiggle = 0.0f;
    float orient_min = 0.0f;
    float orient_max = 0.0f;
    float orient_incr = 0.0f;
    float orient_wiggle = 0.0f;
    bool orient_relative = false;
    std::int32_t spawn_on_death = -1;
    std::int32_t spawn_on_death_count = 0;
    std::int32_t spawn_on_update = -1;
    std::int32_t spawn_on_update_count = 0;
    ByteSpanRef raw{};
};

struct PsSystemAsset {
    std::string name;
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    std::int32_t draw_order = 0;
    bool global_space_particles = false;
    std::vector<std::int32_t> emitter_ids;
    ByteSpanRef raw{};
};

struct UiFlexValue {
    float value = 0.0f;
    std::int32_t unit = 0; // 0=Undefined, 1=Point, 2=Percent, 3=Auto
};

struct UiFlexContainerProps {
    std::int32_t align_items = 0;
    std::int32_t flex_direction = 0;
    std::int32_t flex_wrap = 0;
    std::int32_t align_content = 0;
    float gap_row = 0.0f;
    float gap_column = 0.0f;
    UiFlexValue padding_left{};
    UiFlexValue padding_right{};
    UiFlexValue padding_top{};
    UiFlexValue padding_bottom{};
    std::int32_t justify_content = 0;
    std::int32_t layout_direction = 0;
};

struct UiInstanceFlexProps {
    bool visible = true;
    std::int32_t anchor = 0;
    bool stretch_width = false;
    bool stretch_height = false;
    bool tile_h = false;
    bool tile_v = false;
    bool keep_aspect = false;
};

struct UiLayerNodeAsset {
    std::int32_t node_type = 0; // 0=UILayer, 1=FlexPanel, 3=Instance, 4=Sequence, 5=Sprite, 6=Text, 7=Effect
    std::string name;
    std::int32_t draw_space = 1; // 1=GUI_SPACE, 2=VIEW_SPACE
    bool visible = true;

    // FlexPanel properties
    UiFlexValue width{};
    UiFlexValue height{};
    UiFlexValue min_width{};
    UiFlexValue min_height{};
    UiFlexValue max_width{};
    UiFlexValue max_height{};
    UiFlexValue pos_left{};
    UiFlexValue pos_right{};
    UiFlexValue pos_top{};
    UiFlexValue pos_bottom{};
    bool clip_content = false;
    std::int32_t position_type = 0;
    std::int32_t align_self = 0;
    UiFlexValue margin_left{};
    UiFlexValue margin_right{};
    UiFlexValue margin_top{};
    UiFlexValue margin_bottom{};
    float flex_grow = 0.0f;
    float flex_shrink = 1.0f;
    UiFlexContainerProps flex_props{};

    // Leaf payloads
    RoomInstance instance{};
    LayerSequenceAsset sequence{};
    LayerSpriteAsset sprite{};
    LayerTextAsset text{};
    UiInstanceFlexProps inst_flex{};
    bool effect_enabled = false;
    std::string effect_type;
    std::vector<LayerEffectProperty> effect_props;

    std::vector<UiLayerNodeAsset> children;
    ByteSpanRef raw{};
};

struct LanguageEntry {
    std::string language;
    std::string region;
    std::vector<std::string> texts;
};

struct LanguageTable {
    std::vector<std::string> entry_ids;
    std::vector<LanguageEntry> languages;
};

// Raw VM chunk tables (consumed by Phase 2 Bytecode Linker).
struct RawCodeEntry {
    std::string name;
    ByteSpanRef bytecode{};
    std::uint16_t locals_count = 0;
    std::uint16_t args_count = 0;
    std::uint8_t flags = 0;
    std::uint32_t sub_offset = 0;
    std::size_t blob_base_offset = 0; // absolute file offset of the parent bytecode blob
};

struct RawVariableEntry {
    std::string name;
    std::int32_t instance_type = 0; // WAD 15+: -1 self, -5 global, -7 local, -16 static
    std::int32_t var_id = 0;
    std::uint32_t occurrences = 0;
    std::uint32_t first_address = 0;
};

struct RawFunctionEntry {
    std::string name;
    std::uint32_t occurrences = 0;
    std::uint32_t first_address = 0;
};

struct RawLocalVarDef {
    std::uint32_t index = 0;
    std::string name;
};

struct RawCodeLocals {
    std::string code_name;
    std::vector<RawLocalVarDef> locals;
};

struct GameData {
    // Owns the loaded main data file bytes so TextureSheet/AudioBlob/RawCodeEntry can hold zero-copy slices.
    std::vector<std::uint8_t> file_bytes;
    std::string source_name;

    FormatProfile profile{};
    OptionsIni options_ini{};
    std::vector<FourCC> chunk_order;

    // Interned string table (STRG)
    std::vector<std::string> strings;
    std::unordered_map<std::uint32_t, std::uint32_t> str_offset_to_index;

    // Core metadata
    Gen8Info gen8{};
    OptionsData options{};
    LanguageTable languages{};
    std::vector<ExtensionAsset> extensions;
    std::vector<std::string> feature_flags;
    std::vector<std::int32_t> global_init_scripts;
    std::vector<std::int32_t> game_end_scripts;
    std::vector<std::string> tags;
    // Keyed by ((asset_type & 0xFF) << 24) | (asset_id & 0xFFFFFF) matching GMAssetCompiler eAssetType.
    std::unordered_map<std::uint32_t, std::vector<std::string>> asset_tags;

    // Media assets
    std::vector<TexturePageItem> tpag_items;
    std::unordered_map<std::uint32_t, std::int32_t> tpag_offset_to_index;
    std::vector<TextureSheet> textures;
    std::vector<EmbeddedImage> embedded_images;
    std::vector<TextureGroupInfo> texture_groups;
    std::vector<AudioGroup> audio_groups;
    std::vector<AudioBlob> audio_blobs;
    std::vector<SoundAsset> sounds;
    std::vector<ShaderAsset> shaders;
    std::vector<FontAsset> fonts;

    // World & gameplay assets
    std::vector<SpriteAsset> sprites;
    std::vector<BackgroundAsset> backgrounds;
    std::vector<PathAsset> paths;
    std::vector<ScriptAsset> scripts;
    std::vector<TimelineAsset> timelines;
    std::vector<ObjectAsset> objects;
    std::vector<RoomAsset> rooms;

    // Modern WAD 17 optional chunks (structured capture)
    std::vector<FilterEffectDef> filter_effect_defs;
    std::vector<AnimCurveAsset> anim_curves;
    std::vector<SequenceAsset> sequences;
    std::vector<PsEmitterAsset> ps_emitters;
    std::vector<PsSystemAsset> ps_systems;
    std::vector<UiLayerNodeAsset> ui_layers;

    // Raw VM tables (empty on YYC packages)
    std::uint32_t vari_count1 = 0;
    std::uint32_t vari_count2 = 0;
    std::uint32_t vari_max_local_count = 0;
    std::vector<RawCodeEntry> code_entries;
    std::vector<RawVariableEntry> variables;
    std::vector<RawFunctionEntry> functions;
    std::vector<RawCodeLocals> code_locals;

    [[nodiscard]] std::span<const std::uint8_t> slice(ByteSpanRef ref) const noexcept;
    [[nodiscard]] std::array<float, 8> tpag_uvs(std::int32_t index) const noexcept;
    [[nodiscard]] std::string resolve_string(std::uint32_t offset) const;
    [[nodiscard]] std::int32_t resolve_tpag(std::uint32_t offset) const noexcept;
};

[[nodiscard]] AudioFormat detect_audio_format(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] const char* audio_format_name(AudioFormat fmt) noexcept;

} // namespace gms
