#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class VirtualFileSystem;

// Primitive kinds matching GameMaker pr_* constants (1-based)
enum class D3DPrimKind : std::int32_t {
    PointList = 1,
    LineList = 2,
    LineStrip = 3,
    TriangleList = 4,
    TriangleStrip = 5,
    TriangleFan = 6,
};

struct D3DVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    std::uint32_t bgr = 0xFFFFFFu;
    float alpha = 1.0f;
    bool has_color = false;
    bool has_normal = false;
};

struct D3DPrimitiveBatch {
    D3DPrimKind kind = D3DPrimKind::TriangleList;
    std::vector<D3DVertex> vertices;
};

struct D3DModel {
    std::vector<D3DPrimitiveBatch> batches;
    bool building_prim = false;
    D3DPrimitiveBatch active_batch;
};

// Shared 3D geometry builders (used by both d3d_draw_* immediate shapes and d3d_model_*).
namespace d3d_shapes {

void append_block(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat);

void append_cylinder(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat,
    bool closed, int steps);

void append_cone(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat,
    bool closed, int steps);

void append_ellipsoid(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat,
    int steps);

void append_wall(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat);

void append_floor(
    std::vector<D3DVertex>& out_tris,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrepeat, float vrepeat);

} // namespace d3d_shapes

class D3DModelManager {
public:
    void clear_all();

    std::int32_t create();
    void destroy(std::int32_t id);
    [[nodiscard]] bool exists(std::int32_t id) const noexcept;
    void clear(std::int32_t id);

    [[nodiscard]] const D3DModel* get(std::int32_t id) const noexcept;
    [[nodiscard]] D3DModel* get_mut(std::int32_t id) noexcept;

    void primitive_begin(std::int32_t id, std::int32_t kind);
    void primitive_end(std::int32_t id);
    void add_vertex(std::int32_t id, const D3DVertex& v);

    void add_block(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep);
    void add_cylinder(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, bool closed, int steps);
    void add_cone(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, bool closed, int steps);
    void add_ellipsoid(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, int steps);
    void add_wall(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep);
    void add_floor(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep);

    bool save(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const;
    bool load(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename);

private:
    std::int32_t next_id_ = 0;
    std::unordered_map<std::int32_t, D3DModel> models_;
};

} // namespace gms
