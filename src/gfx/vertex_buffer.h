#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

namespace gms {

// Matches GameMaker vertex_type_* constants
enum class VertexElemType : std::int32_t {
    Float1 = 1,
    Float2 = 2,
    Float3 = 3,
    Float4 = 4,
    Color = 5,
    UByte4 = 6,
};

// Matches GameMaker vertex_usage_* constants
enum class VertexElemUsage : std::int32_t {
    Position = 1,
    Color = 2,
    Normal = 3,
    TexCoord = 4,
    BlendWeight = 5,
    BlendIndices = 6,
    PSize = 7,
    Tangent = 8,
    Binormal = 9,
    TessFactor = 10,
    PositionT = 11,
    Fog = 12,
    Depth = 13,
    Sample = 14,
};

struct VertexFormatElement {
    std::uint32_t offset = 0;
    VertexElemType type = VertexElemType::Float3;
    VertexElemUsage usage = VertexElemUsage::Position;
    std::uint32_t bit = 0;
    std::uint8_t components = 0;
    bool normalized = false;
    bool is_ubyte = false;
};

struct VertexFormat {
    bool alive = true;
    std::uint32_t stride = 0;
    std::uint32_t full_mask = 0;
    std::vector<VertexFormatElement> elements;
};

struct VertexBuffer {
    bool alive = true;
    bool building = false;
    bool frozen = false;
    std::int32_t format_id = -1;
    std::uint32_t stride = 0;
    std::uint32_t vertex_count = 0;
    std::uint32_t current_mask = 0;
    std::uint64_t revision = 1;
    std::vector<std::uint8_t> bytes;
};

// Headless-safe manager for GameMaker custom vertex formats and vertex buffers.
class VertexBufferManager {
public:
    void clear_all();
    void set_on_buffer_deleted(std::function<void(std::int32_t)> cb) { on_deleted_ = std::move(cb); }

    // Vertex Format builder & registry
    void format_begin();
    void format_add_position();
    void format_add_position_3d();
    void format_add_color();
    void format_add_normal();
    void format_add_texcoord();
    void format_add_custom(std::int32_t type, std::int32_t usage);
    std::int32_t format_end();
    void format_delete(std::int32_t format_id);
    [[nodiscard]] const VertexFormat* get_format(std::int32_t format_id) const noexcept;

    // Vertex Buffer lifecycle
    std::int32_t create_buffer(std::size_t initial_bytes = 0);
    std::int32_t create_buffer_from_bytes(
        std::span<const std::uint8_t> src,
        std::int32_t format_id,
        std::int64_t src_offset,
        std::int64_t vert_num);
    void update_buffer_from_bytes(
        std::int32_t vb_id,
        std::int64_t dest_offset,
        std::span<const std::uint8_t> src,
        std::int64_t src_offset,
        std::int64_t vert_num);
    void update_buffer_from_vertex(
        std::int32_t dst_vb_id,
        std::int64_t dest_offset,
        std::int32_t src_vb_id,
        std::int64_t src_offset,
        std::int64_t vert_num);
    void delete_buffer(std::int32_t vb_id);
    [[nodiscard]] bool buffer_exists(std::int32_t vb_id) const noexcept;
    [[nodiscard]] const VertexBuffer* get_buffer(std::int32_t vb_id) const noexcept;
    [[nodiscard]] VertexBuffer* get_buffer_mut(std::int32_t vb_id) noexcept;

    // Vertex writing
    void begin(std::int32_t vb_id, std::int32_t format_id);
    void end(std::int32_t vb_id);
    void freeze(std::int32_t vb_id);

    void write_position(std::int32_t vb_id, float x, float y);
    void write_position_3d(std::int32_t vb_id, float x, float y, float z);
    void write_color(std::int32_t vb_id, std::uint32_t bgr, float alpha);
    void write_rgba(std::int32_t vb_id, std::uint32_t rgba);
    void write_argb(std::int32_t vb_id, std::uint32_t argb);
    void write_normal(std::int32_t vb_id, float nx, float ny, float nz);
    void write_texcoord(std::int32_t vb_id, float u, float v);
    void write_float1(std::int32_t vb_id, float x);
    void write_float2(std::int32_t vb_id, float x, float y);
    void write_float3(std::int32_t vb_id, float x, float y, float z);
    void write_float4(std::int32_t vb_id, float x, float y, float z, float w);
    void write_ubyte4(std::int32_t vb_id, std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d);

    [[nodiscard]] std::int64_t get_number(std::int32_t vb_id) const noexcept;
    [[nodiscard]] std::int64_t get_buffer_size(std::int32_t vb_id) const noexcept;

private:
    static std::uint32_t type_byte_size(VertexElemType t) noexcept;
    std::int64_t find_next_slot(VertexBuffer& vb, int required_usage, VertexElemType required_type);

    bool format_building_ = false;
    VertexFormat pending_format_{};
    std::int32_t next_format_id_ = 0;
    std::unordered_map<std::int32_t, VertexFormat> formats_;

    std::int32_t next_buffer_id_ = 0;
    std::unordered_map<std::int32_t, VertexBuffer> buffers_;
    std::function<void(std::int32_t)> on_deleted_;
};

} // namespace gms
