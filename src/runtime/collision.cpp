#include "runtime/collision.h"

#include <algorithm>
#include <cmath>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;

std::int32_t effective_mask_sprite(const InstanceObject& inst) noexcept {
    return (inst.mask_index >= 0) ? inst.mask_index : inst.sprite_index;
}

double cross2d(double ax, double ay, double bx, double by, double cx, double cy) noexcept {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

bool segments_intersect(double ax, double ay, double bx, double by, double cx, double cy, double dx, double dy) noexcept {
    const double d1 = cross2d(cx, cy, dx, dy, ax, ay);
    const double d2 = cross2d(cx, cy, dx, dy, bx, by);
    const double d3 = cross2d(ax, ay, bx, by, cx, cy);
    const double d4 = cross2d(ax, ay, bx, by, dx, dy);
    if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) &&
        ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0))) {
        return true;
    }
    auto on_seg = [](double px, double py, double qx, double qy, double rx, double ry) {
        return rx >= std::min(px, qx) - 1e-9 && rx <= std::max(px, qx) + 1e-9 &&
               ry >= std::min(py, qy) - 1e-9 && ry <= std::max(py, qy) + 1e-9;
    };
    if (std::fabs(d1) < 1e-9 && on_seg(cx, cy, dx, dy, ax, ay)) return true;
    if (std::fabs(d2) < 1e-9 && on_seg(cx, cy, dx, dy, bx, by)) return true;
    if (std::fabs(d3) < 1e-9 && on_seg(ax, ay, bx, by, cx, cy)) return true;
    if (std::fabs(d4) < 1e-9 && on_seg(ax, ay, bx, by, dx, dy)) return true;
    return false;
}

template<typename Predicate>
InstanceObject* find_collision(const Vm* vm, std::int32_t target, const InstanceObject* ignore, Predicate&& collides) {
    if (vm == nullptr) return nullptr;
    InstanceObject* hit = nullptr;
    vm->for_each_matching_instance(target, [&](InstanceObject* inst) {
        if (inst == ignore || !collides(*inst)) return true;
        hit = inst;
        return false;
    });
    return hit;
}

} // namespace

bool CollisionEngine::bboxes_overlap(const InstanceBBox& a, const InstanceBBox& b) noexcept {
    if (!a.valid || !b.valid) return false;
    return !(a.right <= b.left || a.left >= b.right || a.bottom <= b.top || a.top >= b.bottom);
}

bool CollisionEngine::matches_object_filter(const InstanceObject& inst, std::int32_t obj_or_inst) const {
    if (vm_ == nullptr || !inst.active || inst.destroyed) return false;
    if (obj_or_inst == -3 /* all */) return true;
    if (obj_or_inst >= 100000) return inst.instance_id == obj_or_inst;
    if (obj_or_inst < 0) return false;
    return vm_->is_object_or_ancestor(inst.object_index, obj_or_inst);
}

CollisionEngine::InvTransform CollisionEngine::build_inv_transform(
    const InstanceObject& inst, double at_x, double at_y, bool prec) const noexcept {
    InvTransform t{};
    if (assets_ == nullptr) return t;
    const std::int32_t sid = effective_mask_sprite(inst);
    const RuntimeSprite* rs = assets_->get_runtime_sprite(sid);
    if (rs == nullptr) return t;
    if (std::fabs(inst.image_xscale) < 1e-6 || std::fabs(inst.image_yscale) < 1e-6) return t;

    t.sprite_id = sid;
    t.subimg = static_cast<std::int32_t>(std::floor(inst.image_index));
    t.x = at_x;
    t.y = at_y;
    t.origin_x = static_cast<double>(rs->asset.origin_x);
    t.origin_y = static_cast<double>(rs->asset.origin_y);
    t.inv_xscale = 1.0 / inst.image_xscale;
    t.inv_yscale = 1.0 / inst.image_yscale;
    t.rotated = std::fabs(inst.image_angle) >= 1e-4;
    if (t.rotated) {
        const double rad = inst.image_angle * kDeg2Rad;
        t.cos_a = std::cos(rad);
        t.sin_a = std::sin(rad);
    }
    t.needs_mask = (t.rotated && rs->asset.sep_masks == 2u) ||
                   (prec && rs->mask_kind != CollisionMaskKind::Rectangle);
    t.valid = true;
    return t;
}

bool CollisionEngine::InvTransform::sample_world(const AssetManager* assets, double wx, double wy) const noexcept {
    if (!valid || assets == nullptr) return false;
    const double rx = wx - x;
    const double ry = wy - y;
    const double dx = rotated ? (rx * cos_a - ry * sin_a) : rx;
    const double dy = rotated ? (rx * sin_a + ry * cos_a) : ry;
    const double lx = dx * inv_xscale + origin_x;
    const double ly = dy * inv_yscale + origin_y;
    const int px = static_cast<int>(std::floor(lx));
    const int py = static_cast<int>(std::floor(ly));
    return assets->sample_sprite_mask(sprite_id, subimg, px, py);
}

bool CollisionEngine::segment_clip_bbox(
    double x1, double y1, double x2, double y2, const InstanceBBox& b,
    double& out_t0, double& out_t1) noexcept {
    if (!b.valid) return false;
    double t0 = 0.0, t1 = 1.0;
    const double dx = x2 - x1;
    const double dy = y2 - y1;
    auto clip = [&](double p, double q) -> bool {
        if (std::fabs(p) < 1e-12) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    if (!clip(-dx, x1 - b.left) || !clip(dx, b.right - x1) ||
        !clip(-dy, y1 - b.top)  || !clip(dy, b.bottom - y1)) {
        return false;
    }
    out_t0 = t0;
    out_t1 = t1;
    return true;
}

bool CollisionEngine::instances_collide(
    const InstanceObject& a, double ax, double ay,
    const InstanceObject& b, double bx, double by,
    bool prec) const {
    if (vm_ == nullptr) return false;
    const InstanceBBox ba = (ax == a.x && ay == a.y) ? vm_->get_instance_bbox(a) : vm_->compute_instance_bbox(a, ax, ay);
    const InstanceBBox bb = (bx == b.x && by == b.y) ? vm_->get_instance_bbox(b) : vm_->compute_instance_bbox(b, bx, by);
    if (!bboxes_overlap(ba, bb)) return false;

    const InvTransform ta = build_inv_transform(a, ax, ay, prec);
    const InvTransform tb = build_inv_transform(b, bx, by, prec);
    if (!ta.valid || !tb.valid) return false;
    if (!ta.needs_mask && !tb.needs_mask) return true;

    const double left = std::max(ba.left, bb.left);
    const double top = std::max(ba.top, bb.top);
    const double right = std::min(ba.right, bb.right);
    const double bottom = std::min(ba.bottom, bb.bottom);
    // Sample only pixel centres inside both half-open bounds, including thin masks.
    for (double py = std::ceil(top - 0.5) + 0.5; py < bottom; py += 1.0) {
        for (double px = std::ceil(left - 0.5) + 0.5; px < right; px += 1.0) {
            if ((!ta.needs_mask || ta.sample_world(assets_, px, py)) &&
                (!tb.needs_mask || tb.sample_world(assets_, px, py))) {
                return true;
            }
        }
    }
    return false;
}

bool CollisionEngine::point_collides_instance(double px, double py, const InstanceObject& inst, bool prec) const {
    if (vm_ == nullptr) return false;
    const InstanceBBox& b = vm_->get_instance_bbox(inst);
    if (!b.valid || px < b.left || px >= b.right || py < b.top || py >= b.bottom) return false;
    const InvTransform t = build_inv_transform(inst, inst.x, inst.y, prec);
    if (!t.valid) return false;
    if (!t.needs_mask) return true;
    return t.sample_world(assets_, px, py);
}

bool CollisionEngine::rect_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec) const {
    if (vm_ == nullptr) return false;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const InstanceBBox& b = vm_->get_instance_bbox(inst);
    if (!b.valid || x1 >= b.right || x2 < b.left || y1 >= b.bottom || y2 < b.top) return false;

    const InvTransform t = build_inv_transform(inst, inst.x, inst.y, prec);
    if (!t.valid) return false;
    if (!t.needs_mask) return true;

    const int ox0 = static_cast<int>(std::floor(std::max(x1, b.left)));
    const int oy0 = static_cast<int>(std::floor(std::max(y1, b.top)));
    const int ox1 = static_cast<int>(std::ceil(std::min(x2, b.right)));
    const int oy1 = static_cast<int>(std::ceil(std::min(y2, b.bottom)));
    for (int wy = oy0; wy <= oy1; ++wy) {
        const double py = static_cast<double>(wy) + 0.5;
        for (int wx = ox0; wx <= ox1; ++wx) {
            if (t.sample_world(assets_, static_cast<double>(wx) + 0.5, py)) return true;
        }
    }
    return false;
}

bool CollisionEngine::circle_collides_instance(double cx, double cy, double r, const InstanceObject& inst, bool prec) const {
    if (vm_ == nullptr || r < 0.0) return false;
    const InstanceBBox& b = vm_->get_instance_bbox(inst);
    if (!b.valid) return false;
    const double nx = std::clamp(cx, b.left, b.right);
    const double ny = std::clamp(cy, b.top, b.bottom);
    const double d2 = (cx - nx) * (cx - nx) + (cy - ny) * (cy - ny);
    if (d2 > r * r) return false;

    const InvTransform t = build_inv_transform(inst, inst.x, inst.y, prec);
    if (!t.valid) return false;
    if (!t.needs_mask) return true;

    const int ox0 = static_cast<int>(std::floor(std::max(cx - r, b.left)));
    const int oy0 = static_cast<int>(std::floor(std::max(cy - r, b.top)));
    const int ox1 = static_cast<int>(std::ceil(std::min(cx + r, b.right)));
    const int oy1 = static_cast<int>(std::ceil(std::min(cy + r, b.bottom)));
    const double r2 = r * r;
    for (int wy = oy0; wy <= oy1; ++wy) {
        const double py = static_cast<double>(wy) + 0.5;
        const double dy = py - cy;
        for (int wx = ox0; wx <= ox1; ++wx) {
            const double px = static_cast<double>(wx) + 0.5;
            const double dx = px - cx;
            if (dx * dx + dy * dy <= r2 && t.sample_world(assets_, px, py)) return true;
        }
    }
    return false;
}

bool CollisionEngine::ellipse_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec) const {
    if (vm_ == nullptr) return false;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const InstanceBBox& b = vm_->get_instance_bbox(inst);
    if (!b.valid || x1 >= b.right || x2 < b.left || y1 >= b.bottom || y2 < b.top) return false;

    const double cx = 0.5 * (x1 + x2);
    const double cy = 0.5 * (y1 + y2);
    const double rx = std::max(0.5, 0.5 * (x2 - x1));
    const double ry = std::max(0.5, 0.5 * (y2 - y1));

    // Closest point in inst AABB to ellipse center (normalized ellipse metric)
    const double clx = std::clamp(cx, b.left, b.right);
    const double cly = std::clamp(cy, b.top, b.bottom);
    const double ex = (clx - cx) / rx;
    const double ey = (cly - cy) / ry;
    if (ex * ex + ey * ey > 1.0) return false;

    const InvTransform t = build_inv_transform(inst, inst.x, inst.y, prec);
    if (!t.valid) return false;
    if (!t.needs_mask) return true;

    const int ox0 = static_cast<int>(std::floor(std::max(x1, b.left)));
    const int oy0 = static_cast<int>(std::floor(std::max(y1, b.top)));
    const int ox1 = static_cast<int>(std::ceil(std::min(x2, b.right)));
    const int oy1 = static_cast<int>(std::ceil(std::min(y2, b.bottom)));
    for (int wy = oy0; wy <= oy1; ++wy) {
        const double py = static_cast<double>(wy) + 0.5;
        const double ny = (py - cy) / ry;
        for (int wx = ox0; wx <= ox1; ++wx) {
            const double px = static_cast<double>(wx) + 0.5;
            const double nx = (px - cx) / rx;
            if (nx * nx + ny * ny <= 1.0 && t.sample_world(assets_, px, py)) return true;
        }
    }
    return false;
}

bool CollisionEngine::line_collides_instance(double x1, double y1, double x2, double y2, const InstanceObject& inst, bool prec) const {
    if (vm_ == nullptr) return false;
    const InstanceBBox& b = vm_->get_instance_bbox(inst);
    double t0 = 0.0, t1 = 1.0;
    if (!segment_clip_bbox(x1, y1, x2, y2, b, t0, t1)) return false;

    const InvTransform t = build_inv_transform(inst, inst.x, inst.y, prec);
    if (!t.valid) return false;
    if (!t.needs_mask) return true;

    const double sx = x1 + (x2 - x1) * t0;
    const double sy = y1 + (y2 - y1) * t0;
    const double ex = x1 + (x2 - x1) * t1;
    const double ey = y1 + (y2 - y1) * t1;
    const double seg_len = std::hypot(ex - sx, ey - sy);
    const int steps = std::max(1, static_cast<int>(std::ceil(seg_len * 2.0)));
    for (int i = 0; i <= steps; ++i) {
        const double f = static_cast<double>(i) / static_cast<double>(steps);
        if (t.sample_world(assets_, sx + (ex - sx) * f, sy + (ey - sy) * f)) return true;
    }
    return false;
}

InstanceObject* CollisionEngine::instance_place_at(
    const InstanceObject& self, double x, double y, std::int32_t target,
    bool solid_only, bool prec) const {
    return find_collision(vm_, target, &self, [&](const InstanceObject& other) {
        return (!solid_only || other.solid) && instances_collide(self, x, y, other, other.x, other.y, prec);
    });
}

InstanceObject* CollisionEngine::instance_at_point(
    double x, double y, std::int32_t target, const InstanceObject* ignore, bool prec) const {
    return find_collision(vm_, target, ignore, [&](const InstanceObject& inst) {
        return point_collides_instance(x, y, inst, prec);
    });
}

InstanceObject* CollisionEngine::collision_rect(
    double x1, double y1, double x2, double y2, std::int32_t target, bool prec, const InstanceObject* ignore) const {
    return find_collision(vm_, target, ignore, [&](const InstanceObject& inst) {
        return rect_collides_instance(x1, y1, x2, y2, inst, prec);
    });
}

InstanceObject* CollisionEngine::collision_circle(
    double cx, double cy, double rad, std::int32_t target, bool prec, const InstanceObject* ignore) const {
    return find_collision(vm_, target, ignore, [&](const InstanceObject& inst) {
        return circle_collides_instance(cx, cy, rad, inst, prec);
    });
}

InstanceObject* CollisionEngine::collision_ellipse(
    double x1, double y1, double x2, double y2, std::int32_t target, bool prec, const InstanceObject* ignore) const {
    return find_collision(vm_, target, ignore, [&](const InstanceObject& inst) {
        return ellipse_collides_instance(x1, y1, x2, y2, inst, prec);
    });
}

InstanceObject* CollisionEngine::collision_line(
    double x1, double y1, double x2, double y2, std::int32_t target, bool prec, const InstanceObject* ignore) const {
    return find_collision(vm_, target, ignore, [&](const InstanceObject& inst) {
        return line_collides_instance(x1, y1, x2, y2, inst, prec);
    });
}

void CollisionEngine::move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) const {
    const double rad = dir_deg * kDeg2Rad;
    const double dx = std::cos(rad);
    const double dy = -std::sin(rad);
    const int steps = (max_dist <= 0.0) ? 1000 : static_cast<int>(std::floor(max_dist));
    if (instance_place_at(inst, inst.x, inst.y, -3, solid_only, true) != nullptr) {
        return;
    }
    for (int i = 1; i <= steps; ++i) {
        const double nx = inst.x + dx;
        const double ny = inst.y + dy;
        if (instance_place_at(inst, nx, ny, -3, solid_only, true) != nullptr) {
            break;
        }
        inst.x = nx;
        inst.y = ny;
        inst.mark_bbox_dirty();
    }
}

void CollisionEngine::move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) const {
    const double rad = dir_deg * kDeg2Rad;
    const double dx = std::cos(rad);
    const double dy = -std::sin(rad);
    const int steps = (max_dist <= 0.0) ? 1000 : static_cast<int>(std::floor(max_dist));
    for (int i = 0; i < steps; ++i) {
        if (instance_place_at(inst, inst.x, inst.y, -3, solid_only, true) == nullptr) {
            break;
        }
        inst.x += dx;
        inst.y += dy;
        inst.mark_bbox_dirty();
    }
}

void CollisionEngine::move_bounce(InstanceObject& inst, bool solid_only, bool advanced) const {
    // Check if next step collides; if not, only bounce if currently colliding
    const double hx = inst.hspeed;
    const double vy = inst.vspeed;
    if (std::fabs(hx) < 1e-9 && std::fabs(vy) < 1e-9) return;

    const bool hit_now = instance_place_at(inst, inst.x, inst.y, -3, solid_only, true) != nullptr;
    const bool hit_next = instance_place_at(inst, inst.x + hx, inst.y + vy, -3, solid_only, true) != nullptr;
    if (!hit_now && !hit_next) return;

    if (hit_now) {
        inst.x = inst.xprevious;
        inst.y = inst.yprevious;
        inst.mark_bbox_dirty();
    }

    const bool hit_x = instance_place_at(inst, inst.x + hx, inst.y, -3, solid_only, true) != nullptr;
    const bool hit_y = instance_place_at(inst, inst.x, inst.y + vy, -3, solid_only, true) != nullptr;

    if (advanced) {
        // Approximate surface normal by probing angles around current direction
        const double speed = std::hypot(hx, vy);
        const double cur_dir = std::atan2(-vy, hx) / kDeg2Rad;
        int best_ang = 0;
        bool found = false;
        for (int deg = 10; deg <= 180; deg += 10) {
            for (int sign : {1, -1}) {
                const double a = (cur_dir + static_cast<double>(sign * deg)) * kDeg2Rad;
                const double tx = inst.x + std::cos(a) * speed;
                const double ty = inst.y - std::sin(a) * speed;
                if (instance_place_at(inst, tx, ty, -3, solid_only, true) == nullptr) {
                    best_ang = sign * deg;
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        if (found) {
            const double new_dir = (cur_dir + static_cast<double>(best_ang)) * kDeg2Rad;
            inst.hspeed = std::cos(new_dir) * speed;
            inst.vspeed = -std::sin(new_dir) * speed;
            inst.speed = std::hypot(inst.hspeed, inst.vspeed);
            if (inst.speed > 0.0) {
                double d = std::atan2(-inst.vspeed, inst.hspeed) / kDeg2Rad;
                if (d < 0.0) d += 360.0;
                inst.direction = d;
            }
            return;
        }
    }

    if (hit_x && !hit_y) {
        inst.hspeed = -inst.hspeed;
    } else if (hit_y && !hit_x) {
        inst.vspeed = -inst.vspeed;
    } else {
        inst.hspeed = -inst.hspeed;
        inst.vspeed = -inst.vspeed;
    }
    inst.speed = std::hypot(inst.hspeed, inst.vspeed);
    if (inst.speed > 0.0) {
        double d = std::atan2(-inst.vspeed, inst.hspeed) / kDeg2Rad;
        if (d < 0.0) d += 360.0;
        inst.direction = d;
    }
}

void CollisionEngine::move_snap(InstanceObject& inst, double hsnap, double vsnap) noexcept {
    if (hsnap > 0.0) inst.x = std::round(inst.x / hsnap) * hsnap;
    if (vsnap > 0.0) inst.y = std::round(inst.y / vsnap) * vsnap;
    inst.mark_bbox_dirty();
}

bool CollisionEngine::place_snapped(const InstanceObject& inst, double hsnap, double vsnap) noexcept {
    const bool ox = (hsnap <= 0.0) || (std::fabs(std::fmod(inst.x, hsnap)) < 1e-6);
    const bool oy = (vsnap <= 0.0) || (std::fabs(std::fmod(inst.y, vsnap)) < 1e-6);
    return ox && oy;
}

void CollisionEngine::move_wrap(InstanceObject& inst, bool hor, bool vert, double margin, double room_w, double room_h) noexcept {
    const double old_x = inst.x, old_y = inst.y;
    if (hor && room_w > 0.0) {
        if (inst.hspeed < 0.0 && inst.x < -margin) inst.x += room_w + 2.0 * margin;
        else if (inst.hspeed > 0.0 && inst.x >= room_w + margin) inst.x -= room_w + 2.0 * margin;
    }
    if (vert && room_h > 0.0) {
        if (inst.vspeed < 0.0 && inst.y < -margin) inst.y += room_h + 2.0 * margin;
        else if (inst.vspeed > 0.0 && inst.y >= room_h + margin) inst.y -= room_h + 2.0 * margin;
    }
    if (inst.x != old_x || inst.y != old_y) inst.mark_bbox_dirty();
}

// ---------------------------------------------------------------------------
// Pure Geometric Builtin Helpers
// ---------------------------------------------------------------------------

bool CollisionEngine::point_in_rectangle(double px, double py, double x1, double y1, double x2, double y2) noexcept {
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    return px >= x1 && px <= x2 && py >= y1 && py <= y2;
}

bool CollisionEngine::point_in_circle(double px, double py, double cx, double cy, double rad) noexcept {
    const double dx = px - cx;
    const double dy = py - cy;
    return (dx * dx + dy * dy) <= (rad * rad);
}

bool CollisionEngine::point_in_triangle(
    double px, double py, double x1, double y1, double x2, double y2, double x3, double y3) noexcept {
    const double c1 = cross2d(x1, y1, x2, y2, px, py);
    const double c2 = cross2d(x2, y2, x3, y3, px, py);
    const double c3 = cross2d(x3, y3, x1, y1, px, py);
    const bool has_neg = (c1 < 0.0) || (c2 < 0.0) || (c3 < 0.0);
    const bool has_pos = (c1 > 0.0) || (c2 > 0.0) || (c3 > 0.0);
    return !(has_neg && has_pos);
}

int CollisionEngine::rectangle_in_rectangle(
    double sx1, double sy1, double sx2, double sy2,
    double dx1, double dy1, double dx2, double dy2) noexcept {
    if (sx1 > sx2) std::swap(sx1, sx2);
    if (sy1 > sy2) std::swap(sy1, sy2);
    if (dx1 > dx2) std::swap(dx1, dx2);
    if (dy1 > dy2) std::swap(dy1, dy2);
    if (sx2 < dx1 || sx1 > dx2 || sy2 < dy1 || sy1 > dy2) return 0;
    if (sx1 >= dx1 && sx2 <= dx2 && sy1 >= dy1 && sy2 <= dy2) return 1;
    return 2;
}

int CollisionEngine::rectangle_in_circle(
    double sx1, double sy1, double sx2, double sy2, double cx, double cy, double rad) noexcept {
    if (sx1 > sx2) std::swap(sx1, sx2);
    if (sy1 > sy2) std::swap(sy1, sy2);
    const double r2 = rad * rad;
    const double nx = std::clamp(cx, sx1, sx2);
    const double ny = std::clamp(cy, sy1, sy2);
    if ((cx - nx) * (cx - nx) + (cy - ny) * (cy - ny) > r2) return 0;
    // Check if all 4 corners are inside circle
    auto in_c = [&](double x, double y) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2; };
    if (in_c(sx1, sy1) && in_c(sx2, sy1) && in_c(sx2, sy2) && in_c(sx1, sy2)) return 1;
    return 2;
}

int CollisionEngine::rectangle_in_triangle(
    double sx1, double sy1, double sx2, double sy2,
    double x1, double y1, double x2, double y2, double x3, double y3) noexcept {
    if (sx1 > sx2) std::swap(sx1, sx2);
    if (sy1 > sy2) std::swap(sy1, sy2);
    const bool c0 = point_in_triangle(sx1, sy1, x1, y1, x2, y2, x3, y3);
    const bool c1 = point_in_triangle(sx2, sy1, x1, y1, x2, y2, x3, y3);
    const bool c2 = point_in_triangle(sx2, sy2, x1, y1, x2, y2, x3, y3);
    const bool c3 = point_in_triangle(sx1, sy2, x1, y1, x2, y2, x3, y3);
    if (c0 && c1 && c2 && c3) return 1;
    if (c0 || c1 || c2 || c3) return 2;
    if (point_in_rectangle(x1, y1, sx1, sy1, sx2, sy2) ||
        point_in_rectangle(x2, y2, sx1, sy1, sx2, sy2) ||
        point_in_rectangle(x3, y3, sx1, sy1, sx2, sy2)) {
        return 2;
    }
    const double rx[4] = {sx1, sx2, sx2, sx1};
    const double ry[4] = {sy1, sy1, sy2, sy2};
    const double tx[3] = {x1, x2, x3};
    const double ty[3] = {y1, y2, y3};
    for (int i = 0; i < 4; ++i) {
        const int ni = (i + 1) & 3;
        for (int j = 0; j < 3; ++j) {
            const int nj = (j + 1) % 3;
            if (segments_intersect(rx[i], ry[i], rx[ni], ry[ni], tx[j], ty[j], tx[nj], ty[nj])) {
                return 2;
            }
        }
    }
    return 0;
}

} // namespace gms
