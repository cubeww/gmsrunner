#include "gfx/vertex_buffer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gms {

void VertexBufferManager::clear_all() {
    if (on_deleted_) {
        for (const auto& [id, vb] : buffers_) {
            if (vb.alive) on_deleted_(id);
        }
    }
    format_building_ = false;
    pending_format_ = VertexFormat{};
    formats_.clear();
    buffers_.clear();
    next_format_id_ = 0;
    next_buffer_id_ = 0;
}

std::uint32_t VertexBufferManager::type_byte_size(VertexElemType t) noexcept {
    switch (t) {
        case VertexElemType::Float1: return 4u;
        case VertexElemType::Float2: return 8u;
        case VertexElemType::Float3: return 12u;
        case VertexElemType::Float4: return 16u;
        case VertexElemType::Color:  return 4u;
        case VertexElemType::UByte4: return 4u;
    }
    return 0u;
}

void VertexBufferManager::format_begin() {
    format_building_ = true;
    pending_format_ = VertexFormat{};
    pending_format_.alive = true;
}

void VertexBufferManager::format_add_custom(std::int32_t type, std::int32_t usage) {
    if (!format_building_) return;
    if (type < static_cast<std::int32_t>(VertexElemType::Float1) ||
        type > static_cast<std::int32_t>(VertexElemType::UByte4)) {
        return;
    }
    if (usage < static_cast<std::int32_t>(VertexElemUsage::Position) ||
        usage > static_cast<std::int32_t>(VertexElemUsage::Sample)) {
        return;
    }
    if (pending_format_.elements.size() >= 32u) return;

    const auto etype = static_cast<VertexElemType>(type);
    const auto eusage = static_cast<VertexElemUsage>(usage);
    const std::uint32_t bit = 1u << static_cast<std::uint32_t>(pending_format_.elements.size());

    VertexFormatElement elem{};
    elem.offset = pending_format_.stride;
    elem.type = etype;
    elem.usage = eusage;
    elem.bit = bit;
    switch (etype) {
        case VertexElemType::Float1: elem.components = 1; elem.normalized = false; elem.is_ubyte = false; break;
        case VertexElemType::Float2: elem.components = 2; elem.normalized = false; elem.is_ubyte = false; break;
        case VertexElemType::Float3: elem.components = 3; elem.normalized = false; elem.is_ubyte = false; break;
        case VertexElemType::Float4: elem.components = 4; elem.normalized = false; elem.is_ubyte = false; break;
        case VertexElemType::Color:  elem.components = 4; elem.normalized = true;  elem.is_ubyte = true;  break;
        case VertexElemType::UByte4: elem.components = 4; elem.normalized = false; elem.is_ubyte = true;  break;
    }
    pending_format_.stride += type_byte_size(etype);
    pending_format_.full_mask |= bit;
    pending_format_.elements.push_back(elem);
}

void VertexBufferManager::format_add_position() {
    format_add_custom(static_cast<std::int32_t>(VertexElemType::Float2), static_cast<std::int32_t>(VertexElemUsage::Position));
}

void VertexBufferManager::format_add_position_3d() {
    format_add_custom(static_cast<std::int32_t>(VertexElemType::Float3), static_cast<std::int32_t>(VertexElemUsage::Position));
}

void VertexBufferManager::format_add_color() {
    format_add_custom(static_cast<std::int32_t>(VertexElemType::Color), static_cast<std::int32_t>(VertexElemUsage::Color));
}

void VertexBufferManager::format_add_normal() {
    format_add_custom(static_cast<std::int32_t>(VertexElemType::Float3), static_cast<std::int32_t>(VertexElemUsage::Normal));
}

void VertexBufferManager::format_add_texcoord() {
    format_add_custom(static_cast<std::int32_t>(VertexElemType::Float2), static_cast<std::int32_t>(VertexElemUsage::TexCoord));
}

std::int32_t VertexBufferManager::format_end() {
    if (!format_building_) return -1;
    format_building_ = false;
    const std::int32_t id = next_format_id_++;
    formats_.emplace(id, std::move(pending_format_));
    pending_format_ = VertexFormat{};
    return id;
}

void VertexBufferManager::format_delete(std::int32_t format_id) {
    formats_.erase(format_id);
}

const VertexFormat* VertexBufferManager::get_format(std::int32_t format_id) const noexcept {
    const auto it = formats_.find(format_id);
    if (it == formats_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

std::int32_t VertexBufferManager::create_buffer(std::size_t initial_bytes) {
    const std::int32_t id = next_buffer_id_++;
    VertexBuffer vb{};
    vb.alive = true;
    if (initial_bytes > 0u) {
        vb.bytes.reserve(initial_bytes);
    }
    buffers_.emplace(id, std::move(vb));
    return id;
}

std::int32_t VertexBufferManager::create_buffer_from_bytes(
    std::span<const std::uint8_t> src,
    std::int32_t format_id,
    std::int64_t src_offset,
    std::int64_t vert_num) {
    const VertexFormat* fmt = get_format(format_id);
    if (fmt == nullptr || fmt->stride == 0u) return -1;

    std::size_t off = (src_offset > 0) ? static_cast<std::size_t>(src_offset) : 0u;
    if (vert_num < 0) {
        off = 0u;
    }
    if (off >= src.size()) {
        const std::int32_t id = create_buffer(0);
        if (VertexBuffer* vb = get_buffer_mut(id)) {
            vb->format_id = format_id;
            vb->stride = fmt->stride;
        }
        return id;
    }

    const std::size_t avail = src.size() - off;
    std::size_t vcount = avail / fmt->stride;
    if (vert_num >= 0) {
        vcount = std::min<std::size_t>(vcount, static_cast<std::size_t>(vert_num));
    }
    const std::size_t byte_len = vcount * fmt->stride;

    const std::int32_t id = create_buffer(byte_len);
    VertexBuffer* vb = get_buffer_mut(id);
    if (vb == nullptr) return -1;
    vb->format_id = format_id;
    vb->stride = fmt->stride;
    vb->vertex_count = static_cast<std::uint32_t>(vcount);
    vb->bytes.assign(src.data() + off, src.data() + off + byte_len);
    ++vb->revision;
    return id;
}

void VertexBufferManager::update_buffer_from_bytes(
    std::int32_t vb_id,
    std::int64_t dest_offset,
    std::span<const std::uint8_t> src,
    std::int64_t src_offset,
    std::int64_t vert_num) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr || vb->frozen) return;
    const VertexFormat* fmt = get_format(vb->format_id);
    if (fmt == nullptr || fmt->stride == 0u) return;

    const std::size_t dst_off = (dest_offset > 0) ? static_cast<std::size_t>(dest_offset) : 0u;
    const std::size_t s_off = (src_offset > 0) ? static_cast<std::size_t>(src_offset) : 0u;
    if (s_off >= src.size()) return;
    const std::size_t avail = src.size() - s_off;
    std::size_t copy_bytes = (vert_num < 0)
        ? avail
        : std::min<std::size_t>(avail, static_cast<std::size_t>(vert_num) * fmt->stride);
    if (copy_bytes == 0u) return;

    if (dst_off + copy_bytes > vb->bytes.size()) {
        vb->bytes.resize(dst_off + copy_bytes, 0u);
    }
    std::memcpy(vb->bytes.data() + dst_off, src.data() + s_off, copy_bytes);
    vb->vertex_count = std::max(vb->vertex_count, static_cast<std::uint32_t>(vb->bytes.size() / fmt->stride));
    ++vb->revision;
}

void VertexBufferManager::update_buffer_from_vertex(
    std::int32_t dst_vb_id,
    std::int64_t dest_offset,
    std::int32_t src_vb_id,
    std::int64_t src_offset,
    std::int64_t vert_num) {
    const VertexBuffer* src_vb = get_buffer(src_vb_id);
    if (src_vb == nullptr) return;
    const std::size_t used = static_cast<std::size_t>(src_vb->vertex_count) * src_vb->stride;
    const std::span<const std::uint8_t> span(src_vb->bytes.data(), std::min(used, src_vb->bytes.size()));
    const std::int64_t s_bytes = (src_offset > 0) ? (src_offset * static_cast<std::int64_t>(src_vb->stride)) : 0;
    const std::int64_t d_bytes = (dest_offset > 0) ? (dest_offset * static_cast<std::int64_t>(src_vb->stride)) : 0;
    update_buffer_from_bytes(dst_vb_id, d_bytes, span, s_bytes, vert_num);
}

void VertexBufferManager::delete_buffer(std::int32_t vb_id) {
    const auto it = buffers_.find(vb_id);
    if (it == buffers_.end()) return;
    if (on_deleted_) on_deleted_(vb_id);
    buffers_.erase(it);
}

bool VertexBufferManager::buffer_exists(std::int32_t vb_id) const noexcept {
    return get_buffer(vb_id) != nullptr;
}

const VertexBuffer* VertexBufferManager::get_buffer(std::int32_t vb_id) const noexcept {
    const auto it = buffers_.find(vb_id);
    if (it == buffers_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

VertexBuffer* VertexBufferManager::get_buffer_mut(std::int32_t vb_id) noexcept {
    const auto it = buffers_.find(vb_id);
    if (it == buffers_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

void VertexBufferManager::begin(std::int32_t vb_id, std::int32_t format_id) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    const VertexFormat* fmt = get_format(format_id);
    if (vb == nullptr || fmt == nullptr || vb->frozen) return;

    vb->format_id = format_id;
    vb->stride = fmt->stride;
    vb->building = true;
    vb->vertex_count = 0;
    vb->current_mask = 0;
    vb->bytes.clear();
    ++vb->revision;
}

void VertexBufferManager::end(std::int32_t vb_id) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    vb->building = false;
    vb->current_mask = 0;
    ++vb->revision;
}

void VertexBufferManager::freeze(std::int32_t vb_id) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    vb->building = false;
    vb->frozen = true;
    const std::size_t exact = static_cast<std::size_t>(vb->vertex_count) * vb->stride;
    if (vb->bytes.size() > exact) {
        vb->bytes.resize(exact);
    }
    ++vb->revision;
}

std::int64_t VertexBufferManager::find_next_slot(
    VertexBuffer& vb,
    int required_usage,
    VertexElemType required_type) {
    if (!vb.building || vb.frozen) return -1;
    const VertexFormat* fmt = get_format(vb.format_id);
    if (fmt == nullptr || fmt->stride == 0u || fmt->full_mask == 0u) return -1;

    const VertexFormatElement* match = nullptr;
    for (const VertexFormatElement& el : fmt->elements) {
        if ((vb.current_mask & el.bit) != 0u) continue;
        if (required_usage >= 0 && static_cast<int>(el.usage) != required_usage) continue;
        if (el.type == required_type) {
            match = &el;
            break;
        }
    }
    if (match == nullptr && required_usage >= 0) {
        // Fallback: match by type alone if usage differs (common in custom shaders)
        for (const VertexFormatElement& el : fmt->elements) {
            if ((vb.current_mask & el.bit) != 0u) continue;
            if (el.type == required_type) {
                match = &el;
                break;
            }
        }
    }
    if (match == nullptr) return -1;

    const std::size_t base = static_cast<std::size_t>(vb.vertex_count) * fmt->stride;
    if (base + fmt->stride > vb.bytes.size()) {
        vb.bytes.resize(base + fmt->stride, 0u);
    }
    const std::size_t write_off = base + match->offset;
    vb.current_mask |= match->bit;
    if (vb.current_mask == fmt->full_mask) {
        ++vb.vertex_count;
        vb.current_mask = 0u;
    }
    return static_cast<std::int64_t>(write_off);
}

void VertexBufferManager::write_position(std::int32_t vb_id, float x, float y) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Position), VertexElemType::Float2);
    if (off >= 0) {
        const float vals[2] = {x, y};
        std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
        return;
    }
    // Fallback if format declared 3D position
    off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Position), VertexElemType::Float3);
    if (off >= 0) {
        const float vals[3] = {x, y, 0.0f};
        std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
    }
}

void VertexBufferManager::write_position_3d(std::int32_t vb_id, float x, float y, float z) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Position), VertexElemType::Float3);
    if (off >= 0) {
        const float vals[3] = {x, y, z};
        std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
        return;
    }
    off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Position), VertexElemType::Float2);
    if (off >= 0) {
        const float vals[2] = {x, y};
        std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
    }
}

void VertexBufferManager::write_color(std::int32_t vb_id, std::uint32_t bgr, float alpha) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Color), VertexElemType::Color);
    if (off < 0) return;
    const std::uint32_t a = static_cast<std::uint32_t>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    const std::uint32_t abgr = (a << 24u) | (bgr & 0x00FFFFFFu);
    std::memcpy(vb->bytes.data() + off, &abgr, sizeof(abgr));
}

void VertexBufferManager::write_rgba(std::int32_t vb_id, std::uint32_t rgba) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Color), VertexElemType::Color);
    if (off < 0) return;
    // Input 0xRRGGBBAA -> little-endian bytes [R, G, B, A] = 0xAABBGGRR
    const std::uint32_t abgr =
        ((rgba & 0x000000FFu) << 24u) |
        ((rgba & 0x0000FF00u) << 8u) |
        ((rgba & 0x00FF0000u) >> 8u) |
        ((rgba & 0xFF000000u) >> 24u);
    std::memcpy(vb->bytes.data() + off, &abgr, sizeof(abgr));
}

void VertexBufferManager::write_argb(std::int32_t vb_id, std::uint32_t argb) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Color), VertexElemType::Color);
    if (off < 0) return;
    // Input 0xAARRGGBB -> little-endian bytes [R, G, B, A] = 0xAABBGGRR
    const std::uint32_t abgr =
        (argb & 0xFF000000u) |
        ((argb & 0x000000FFu) << 16u) |
        (argb & 0x0000FF00u) |
        ((argb & 0x00FF0000u) >> 16u);
    std::memcpy(vb->bytes.data() + off, &abgr, sizeof(abgr));
}

void VertexBufferManager::write_normal(std::int32_t vb_id, float nx, float ny, float nz) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::Normal), VertexElemType::Float3);
    if (off < 0) return;
    const float vals[3] = {nx, ny, nz};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

void VertexBufferManager::write_texcoord(std::int32_t vb_id, float u, float v) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, static_cast<int>(VertexElemUsage::TexCoord), VertexElemType::Float2);
    if (off < 0) return;
    const float vals[2] = {u, v};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

void VertexBufferManager::write_float1(std::int32_t vb_id, float x) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, -1, VertexElemType::Float1);
    if (off < 0) return;
    std::memcpy(vb->bytes.data() + off, &x, sizeof(x));
}

void VertexBufferManager::write_float2(std::int32_t vb_id, float x, float y) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, -1, VertexElemType::Float2);
    if (off < 0) return;
    const float vals[2] = {x, y};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

void VertexBufferManager::write_float3(std::int32_t vb_id, float x, float y, float z) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, -1, VertexElemType::Float3);
    if (off < 0) return;
    const float vals[3] = {x, y, z};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

void VertexBufferManager::write_float4(std::int32_t vb_id, float x, float y, float z, float w) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    const std::int64_t off = find_next_slot(*vb, -1, VertexElemType::Float4);
    if (off < 0) return;
    const float vals[4] = {x, y, z, w};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

void VertexBufferManager::write_ubyte4(std::int32_t vb_id, std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    VertexBuffer* vb = get_buffer_mut(vb_id);
    if (vb == nullptr) return;
    std::int64_t off = find_next_slot(*vb, -1, VertexElemType::UByte4);
    if (off < 0) {
        off = find_next_slot(*vb, -1, VertexElemType::Color);
    }
    if (off < 0) return;
    const std::uint8_t vals[4] = {a, b, c, d};
    std::memcpy(vb->bytes.data() + off, vals, sizeof(vals));
}

std::int64_t VertexBufferManager::get_number(std::int32_t vb_id) const noexcept {
    const VertexBuffer* vb = get_buffer(vb_id);
    return (vb != nullptr) ? static_cast<std::int64_t>(vb->vertex_count) : 0;
}

std::int64_t VertexBufferManager::get_buffer_size(std::int32_t vb_id) const noexcept {
    const VertexBuffer* vb = get_buffer(vb_id);
    return (vb != nullptr) ? static_cast<std::int64_t>(static_cast<std::size_t>(vb->vertex_count) * vb->stride) : 0;
}

} // namespace gms
