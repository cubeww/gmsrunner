#pragma once

#include "runtime/asset_manager.h"
#include "vm/vm.h"

#include <cstdint>
#include <span>

namespace gms {

// GML collision queries visit the supplied object or instance targets in array order.
template<typename Visit>
void visit_collision_targets(const RValue& target, Visit&& visit) {
    const std::span<const RValue> targets = target.is_array()
        ? std::span<const RValue>(target.as_array()->elements)
        : std::span<const RValue>(&target, 1);
    for (const RValue& item : targets) {
        if (item.is_array() || (item.is_ref() && item.ref_type() == AssetRefType::Tilemap)) continue;
        if (!visit(item.as_int32())) break;
    }
}

template<typename Query>
InstanceObject* first_collision_hit(const RValue& target, Query&& query) {
    InstanceObject* hit = nullptr;
    visit_collision_targets(target, [&](std::int32_t id) {
        hit = query(id);
        return hit == nullptr;
    });
    return hit;
}

// Precise 1-bit pixel-mask, ellipse/diamond, rotated-bbox, and geometric collision queries.
class CollisionEngine {
public:
    CollisionEngine() = default;

    void init(const Vm* vm, const AssetManager* assets) noexcept {
        vm_ = vm;
        assets_ = assets;
    }

    [[nodiscard]] bool matches_object_filter(const InstanceObject& inst, std::int32_t obj_or_inst) const;

    // Pairwise shape tests (prec=true activates 1-bit pixel / ellipse / diamond masks when present)
    [[nodiscard]] bool instances_collide(
        const InstanceObject& a, double ax, double ay,
        const InstanceObject& b, double bx, double by,
        bool prec = true) const;

    [[nodiscard]] bool point_collides_instance(double px, double py, const InstanceObject& inst, bool prec = true) const;
    [[nodiscard]] bool rect_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec = true) const;
    [[nodiscard]] bool circle_collides_instance(double cx, double cy, double r, const InstanceObject& inst, bool prec = true) const;
    [[nodiscard]] bool ellipse_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec = true) const;
    [[nodiscard]] bool line_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec = true) const;

    // High-level GameMaker instance collision queries
    [[nodiscard]] InstanceObject* instance_place_at(
        const InstanceObject& self, double x, double y, std::int32_t target,
        bool solid_only = false, bool prec = true) const;
    [[nodiscard]] InstanceObject* instance_at_point(
        double x, double y, std::int32_t target,
        const InstanceObject* ignore = nullptr, bool prec = true) const;
    [[nodiscard]] InstanceObject* collision_rect(
        double x1, double y1, double x2, double y2, std::int32_t target,
        bool prec = true, const InstanceObject* ignore = nullptr) const;
    [[nodiscard]] InstanceObject* collision_circle(
        double cx, double cy, double rad, std::int32_t target,
        bool prec = true, const InstanceObject* ignore = nullptr) const;
    [[nodiscard]] InstanceObject* collision_ellipse(
        double x1, double y1, double x2, double y2, std::int32_t target,
        bool prec = true, const InstanceObject* ignore = nullptr) const;
    [[nodiscard]] InstanceObject* collision_line(
        double x1, double y1, double x2, double y2, std::int32_t target,
        bool prec = true, const InstanceObject* ignore = nullptr) const;

    // Movement helpers
    void move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) const;
    void move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) const;
    void move_bounce(InstanceObject& inst, bool solid_only, bool advanced) const;
    static void move_snap(InstanceObject& inst, double hsnap, double vsnap) noexcept;
    static bool place_snapped(const InstanceObject& inst, double hsnap, double vsnap) noexcept;
    static void move_wrap(InstanceObject& inst, bool hor, bool vert, double margin, double room_w, double room_h) noexcept;

    // Pure geometric primitives
    static bool bboxes_overlap(const InstanceBBox& a, const InstanceBBox& b) noexcept;
    static bool point_in_rectangle(double px, double py, double x1, double y1, double x2, double y2) noexcept;
    static bool point_in_circle(double px, double py, double cx, double cy, double rad) noexcept;
    static bool point_in_triangle(double px, double py, double x1, double y1, double x2, double y2, double x3, double y3) noexcept;
    // Returns 0=none, 1=completely inside, 2=partial overlap
    static int rectangle_in_rectangle(double sx1, double sy1, double sx2, double sy2,
                                      double dx1, double dy1, double dx2, double dy2) noexcept;
    static int rectangle_in_circle(double sx1, double sy1, double sx2, double sy2,
                                   double cx, double cy, double rad) noexcept;
    static int rectangle_in_triangle(double sx1, double sy1, double sx2, double sy2,
                                     double x1, double y1, double x2, double y2, double x3, double y3) noexcept;

private:
    struct InvTransform {
        std::int32_t sprite_id = -1;
        std::int32_t subimg = 0;
        double x = 0.0, y = 0.0;
        double origin_x = 0.0, origin_y = 0.0;
        double inv_xscale = 1.0, inv_yscale = 1.0;
        double cos_a = 1.0, sin_a = 0.0;
        bool rotated = false;
        bool needs_mask = false;
        bool valid = false;

        [[nodiscard]] bool sample_world(const AssetManager* assets, double wx, double wy) const noexcept;
    };

    InvTransform build_inv_transform(const InstanceObject& inst, double at_x, double at_y, bool prec) const noexcept;
    static bool segment_clip_bbox(double x1, double y1, double x2, double y2, const InstanceBBox& b,
                                  double& out_t0, double& out_t1) noexcept;

    const Vm* vm_ = nullptr;
    const AssetManager* assets_ = nullptr;
};

} // namespace gms
