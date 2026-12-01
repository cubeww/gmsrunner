#include "runtime/path_manager.h"

#include "vm/yy_object.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

} // namespace

void RuntimePath::compute_length() {
    length = 0.0;
    if (intpoints.empty()) return;
    intpoints[0].length = 0.0;
    for (std::size_t i = 1; i < intpoints.size(); ++i) {
        const double dx = intpoints[i].x - intpoints[i - 1u].x;
        const double dy = intpoints[i].y - intpoints[i - 1u].y;
        length += std::sqrt(dx * dx + dy * dy);
        intpoints[i].length = length;
    }
}

void RuntimePath::compute_linear() {
    intpoints.clear();
    if (points.empty()) return;
    intpoints.reserve(points.size() + (closed ? 1u : 0u));
    for (const RuntimePathPoint& pt : points) {
        intpoints.push_back(RuntimePathPoint{pt.x, pt.y, pt.speed, 0.0});
    }
    if (closed) {
        intpoints.push_back(RuntimePathPoint{points[0].x, points[0].y, points[0].speed, 0.0});
    }
}

void RuntimePath::handle_piece(
    int depth,
    double x1, double y1, double s1,
    double x2, double y2, double s2,
    double x3, double y3, double s3) {
    if (depth <= 0) return;

    const double mx = (x1 + x2 + x2 + x3) * 0.25;
    const double my = (y1 + y2 + y2 + y3) * 0.25;
    const double ms = (s1 + s2 + s2 + s3) * 0.25;

    const double d1x = x2 - x1;
    const double d1y = y2 - y1;
    if (d1x * d1x + d1y * d1y > 16.0) {
        handle_piece(
            depth - 1,
            x1, y1, s1,
            (x2 + x1) * 0.5, (y2 + y1) * 0.5, (s2 + s1) * 0.5,
            mx, my, ms);
    }

    intpoints.push_back(RuntimePathPoint{mx, my, ms, 0.0});

    const double d2x = x2 - x3;
    const double d2y = y2 - y3;
    if (d2x * d2x + d2y * d2y > 16.0) {
        handle_piece(
            depth - 1,
            mx, my, ms,
            (x3 + x2) * 0.5, (y3 + y2) * 0.5, (s3 + s2) * 0.5,
            x3, y3, s3);
    }
}

void RuntimePath::compute_curved() {
    intpoints.clear();
    const std::size_t count = points.size();
    if (count == 0u) return;

    if (!closed) {
        intpoints.push_back(RuntimePathPoint{points[0].x, points[0].y, points[0].speed, 0.0});
    }

    const std::int64_t n = closed ? static_cast<std::int64_t>(count) - 1 : static_cast<std::int64_t>(count) - 3;
    for (std::int64_t i = 0; i <= n; ++i) {
        const RuntimePathPoint& p1 = points[static_cast<std::size_t>(i) % count];
        const RuntimePathPoint& p2 = points[static_cast<std::size_t>(i + 1) % count];
        const RuntimePathPoint& p3 = points[static_cast<std::size_t>(i + 2) % count];
        handle_piece(
            precision,
            (p1.x + p2.x) * 0.5, (p1.y + p2.y) * 0.5, (p1.speed + p2.speed) * 0.5,
            p2.x, p2.y, p2.speed,
            (p2.x + p3.x) * 0.5, (p2.y + p3.y) * 0.5, (p2.speed + p3.speed) * 0.5);
    }

    if (!closed) {
        const RuntimePathPoint& last = points[count - 1u];
        intpoints.push_back(RuntimePathPoint{last.x, last.y, last.speed, 0.0});
    } else if (!intpoints.empty()) {
        intpoints.push_back(RuntimePathPoint{intpoints[0].x, intpoints[0].y, intpoints[0].speed, 0.0});
    } else {
        intpoints.push_back(RuntimePathPoint{points[0].x, points[0].y, points[0].speed, 0.0});
    }
}

void RuntimePath::compute_internal() {
    if (kind == 1) {
        compute_curved();
    } else {
        compute_linear();
    }
    compute_length();
}

void RuntimePath::sample(double pos, double& out_x, double& out_y, double& out_speed) const noexcept {
    if (intpoints.empty()) {
        out_x = 0.0;
        out_y = 0.0;
        out_speed = 100.0;
        return;
    }
    if (intpoints.size() == 1u || length <= 0.0 || pos <= 0.0) {
        out_x = intpoints[0].x;
        out_y = intpoints[0].y;
        out_speed = intpoints[0].speed;
        return;
    }
    if (pos >= 1.0) {
        const RuntimePathPoint& last = intpoints.back();
        out_x = last.x;
        out_y = last.y;
        out_speed = last.speed;
        return;
    }

    const double target_len = length * pos;
    // Binary search for segment containing target_len
    std::size_t lo = 0;
    std::size_t hi = intpoints.size() - 2u;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo + 1u) / 2u;
        if (intpoints[mid].length <= target_len) {
            lo = mid;
        } else {
            hi = mid - 1u;
        }
    }

    const RuntimePathPoint& a = intpoints[lo];
    const RuntimePathPoint& b = intpoints[lo + 1u];
    const double seg_len = b.length - a.length;
    if (seg_len > 0.0) {
        const double t = (target_len - a.length) / seg_len;
        out_x = a.x + (b.x - a.x) * t;
        out_y = a.y + (b.y - a.y) * t;
        out_speed = a.speed + (b.speed - a.speed) * t;
    } else {
        out_x = a.x;
        out_y = a.y;
        out_speed = a.speed;
    }
}

void RuntimePath::compute_center(double& cx, double& cy) const noexcept {
    if (points.empty()) {
        cx = 0.0;
        cy = 0.0;
        return;
    }
    double xmin = points[0].x;
    double xmax = points[0].x;
    double ymin = points[0].y;
    double ymax = points[0].y;
    for (std::size_t i = 1; i < points.size(); ++i) {
        xmin = std::min(xmin, points[i].x);
        xmax = std::max(xmax, points[i].x);
        ymin = std::min(ymin, points[i].y);
        ymax = std::max(ymax, points[i].y);
    }
    cx = (xmin + xmax) * 0.5;
    cy = (ymin + ymax) * 0.5;
}

void PathManager::init(const GameData& data) {
    paths_.clear();
    paths_.reserve(data.paths.size());
    for (const PathAsset& src : data.paths) {
        RuntimePath rp{};
        rp.exists = true;
        rp.name = src.name;
        rp.kind = src.is_smooth ? 1 : 0;
        rp.closed = src.is_closed;
        rp.precision = std::clamp(static_cast<std::int32_t>(src.precision), 0, 8);
        rp.points.reserve(src.points.size());
        for (const PathPoint& pt : src.points) {
            rp.points.push_back(RuntimePathPoint{
                static_cast<double>(pt.x),
                static_cast<double>(pt.y),
                static_cast<double>(pt.speed),
                0.0});
        }
        rp.compute_internal();
        paths_.push_back(std::move(rp));
    }
}

void PathManager::clear() {
    paths_.clear();
}

const RuntimePath* PathManager::find(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= paths_.size()) return nullptr;
    const RuntimePath& p = paths_[static_cast<std::size_t>(id)];
    return p.exists ? &p : nullptr;
}

RuntimePath* PathManager::find_mut(std::int32_t id) noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= paths_.size()) return nullptr;
    RuntimePath& p = paths_[static_cast<std::size_t>(id)];
    return p.exists ? &p : nullptr;
}

bool PathManager::exists(std::int32_t id) const noexcept {
    return find(id) != nullptr;
}

std::int32_t PathManager::add() {
    const std::int32_t id = static_cast<std::int32_t>(paths_.size());
    RuntimePath rp{};
    rp.exists = true;
    rp.name = "__newpath" + std::to_string(id);
    rp.kind = 0;
    rp.closed = true;
    rp.precision = 4;
    paths_.push_back(std::move(rp));
    return id;
}

std::int32_t PathManager::duplicate(std::int32_t id) {
    const RuntimePath* src = find(id);
    if (src == nullptr) return -1;
    RuntimePath copy = *src;
    copy.exists = true;
    const std::int32_t new_id = static_cast<std::int32_t>(paths_.size());
    paths_.push_back(std::move(copy));
    return new_id;
}

void PathManager::remove(std::int32_t id) {
    if (RuntimePath* p = find_mut(id)) {
        p->exists = false;
        p->points.clear();
        p->intpoints.clear();
        p->length = 0.0;
    }
}

void PathManager::assign(std::int32_t dst_id, std::int32_t src_id) {
    if (dst_id == src_id) return;
    RuntimePath* dst = find_mut(dst_id);
    const RuntimePath* src = find(src_id);
    if (dst == nullptr || src == nullptr) return;
    const std::string keep_name = dst->name;
    *dst = *src;
    dst->exists = true;
    if (dst->name.empty()) {
        dst->name = keep_name;
    }
}

void PathManager::append(std::int32_t dst_id, std::int32_t src_id) {
    RuntimePath* dst = find_mut(dst_id);
    const RuntimePath* src = find(src_id);
    if (dst == nullptr || src == nullptr || src->points.empty()) return;
    // Copy first in case dst_id == src_id
    std::vector<RuntimePathPoint> extra = src->points;
    dst->points.insert(dst->points.end(), extra.begin(), extra.end());
    dst->compute_internal();
}

void PathManager::set_kind(std::int32_t id, std::int32_t kind) {
    if (RuntimePath* p = find_mut(id)) {
        p->kind = (kind == 1) ? 1 : 0;
        p->compute_internal();
    }
}

void PathManager::set_closed(std::int32_t id, bool closed) {
    if (RuntimePath* p = find_mut(id)) {
        p->closed = closed;
        p->compute_internal();
    }
}

void PathManager::set_precision(std::int32_t id, std::int32_t precision) {
    if (RuntimePath* p = find_mut(id)) {
        p->precision = std::clamp(precision, 0, 8);
        p->compute_internal();
    }
}

void PathManager::clear_points(std::int32_t id) {
    if (RuntimePath* p = find_mut(id)) {
        p->points.clear();
        p->intpoints.clear();
        p->length = 0.0;
    }
}

void PathManager::add_point(std::int32_t id, double x, double y, double speed) {
    if (RuntimePath* p = find_mut(id)) {
        p->points.push_back(RuntimePathPoint{x, y, speed, 0.0});
        p->compute_internal();
    }
}

void PathManager::insert_point(std::int32_t id, std::int32_t index, double x, double y, double speed) {
    if (RuntimePath* p = find_mut(id)) {
        if (index < 0 || static_cast<std::size_t>(index) > p->points.size()) return;
        p->points.insert(p->points.begin() + index, RuntimePathPoint{x, y, speed, 0.0});
        p->compute_internal();
    }
}

void PathManager::change_point(std::int32_t id, std::int32_t index, double x, double y, double speed) {
    if (RuntimePath* p = find_mut(id)) {
        if (index < 0 || static_cast<std::size_t>(index) >= p->points.size()) return;
        RuntimePathPoint& pt = p->points[static_cast<std::size_t>(index)];
        pt.x = x;
        pt.y = y;
        pt.speed = speed;
        p->compute_internal();
    }
}

void PathManager::delete_point(std::int32_t id, std::int32_t index) {
    if (RuntimePath* p = find_mut(id)) {
        if (index < 0 || static_cast<std::size_t>(index) >= p->points.size()) return;
        p->points.erase(p->points.begin() + index);
        p->compute_internal();
    }
}

void PathManager::shift(std::int32_t id, double xshift, double yshift) {
    if (RuntimePath* p = find_mut(id)) {
        for (RuntimePathPoint& pt : p->points) {
            pt.x += xshift;
            pt.y += yshift;
        }
        p->compute_internal();
    }
}

void PathManager::rescale(std::int32_t id, double xscale, double yscale) {
    if (RuntimePath* p = find_mut(id)) {
        if (p->points.empty()) return;
        double cx = 0.0, cy = 0.0;
        p->compute_center(cx, cy);
        for (RuntimePathPoint& pt : p->points) {
            pt.x = cx + (pt.x - cx) * xscale;
            pt.y = cy + (pt.y - cy) * yscale;
        }
        p->compute_internal();
    }
}

void PathManager::rotate(std::int32_t id, double angle_deg) {
    if (RuntimePath* p = find_mut(id)) {
        if (p->points.empty()) return;
        double cx = 0.0, cy = 0.0;
        p->compute_center(cx, cy);
        const double th = angle_deg * (kPi / 180.0);
        const double cs = std::cos(th);
        const double sn = std::sin(th);
        for (RuntimePathPoint& pt : p->points) {
            const double dx = pt.x - cx;
            const double dy = pt.y - cy;
            pt.x = cx + dx * cs + dy * sn;
            pt.y = cy + dy * cs - dx * sn;
        }
        p->compute_internal();
    }
}

void PathManager::reverse(std::int32_t id) {
    if (RuntimePath* p = find_mut(id)) {
        if (p->points.size() <= 1u) return;
        std::reverse(p->points.begin(), p->points.end());
        p->compute_internal();
    }
}

void PathManager::flip(std::int32_t id) {
    if (RuntimePath* p = find_mut(id)) {
        if (p->points.empty()) return;
        double cx = 0.0, cy = 0.0;
        p->compute_center(cx, cy);
        for (RuntimePathPoint& pt : p->points) {
            pt.y = cy - (pt.y - cy);
        }
        p->compute_internal();
    }
}

void PathManager::mirror(std::int32_t id) {
    if (RuntimePath* p = find_mut(id)) {
        if (p->points.empty()) return;
        double cx = 0.0, cy = 0.0;
        p->compute_center(cx, cy);
        for (RuntimePathPoint& pt : p->points) {
            pt.x = cx - (pt.x - cx);
        }
        p->compute_internal();
    }
}

void PathManager::start_instance_path(
    InstanceObject& inst,
    std::int32_t path_id,
    double speed,
    std::int32_t endaction,
    bool absolute) const {
    inst.path_index = -1;
    const RuntimePath* p = find(path_id);
    if (p == nullptr || p->length <= 0.0) return;

    inst.path_index = path_id;
    inst.path_speed = speed;
    inst.path_position = (speed >= 0.0) ? 0.0 : 1.0;
    inst.path_positionprevious = inst.path_position;
    inst.path_scale = 1.0;
    inst.path_orientation = 0.0;
    inst.path_endaction = endaction;

    double x0 = 0.0, y0 = 0.0, s0 = 100.0;
    double x1 = 0.0, y1 = 0.0, s1 = 100.0;
    p->sample(0.0, x0, y0, s0);
    p->sample(1.0, x1, y1, s1);

    if (absolute) {
        inst.x = (speed >= 0.0) ? x0 : x1;
        inst.y = (speed >= 0.0) ? y0 : y1;
        inst.path_xstart = x0;
        inst.path_ystart = y0;
        inst.mark_bbox_dirty();
    } else {
        inst.path_xstart = inst.x;
        inst.path_ystart = inst.y;
    }
}

void PathManager::end_instance_path(InstanceObject& inst) const {
    inst.path_index = -1;
}

bool PathManager::advance_instance_path(InstanceObject& inst) const {
    if (inst.path_index < 0) return false;
    const RuntimePath* p = find(inst.path_index);
    if (p == nullptr || p->length <= 0.0) return false;

    double px = 0.0, py = 0.0, pspd = 100.0;
    p->sample(inst.path_position, px, py, pspd);

    const double scale = (inst.path_scale > 1e-6) ? inst.path_scale : 1.0;
    const double sp = pspd / (100.0 * scale);
    inst.path_position += inst.path_speed * sp / p->length;

    double x0 = 0.0, y0 = 0.0, s0 = 100.0;
    p->sample(0.0, x0, y0, s0);

    const double orient = inst.path_orientation * (kPi / 180.0);
    const double cs = std::cos(orient);
    const double sn = std::sin(orient);

    bool at_path_end = false;
    if (inst.path_position >= 1.0 || inst.path_position <= 0.0) {
        at_path_end = (inst.path_speed != 0.0);
        switch (inst.path_endaction) {
            case 0: // path_action_stop
                if (inst.path_speed != 0.0) {
                    inst.path_position = 1.0;
                    inst.path_index = -1;
                }
                break;
            case 1: // path_action_restart
                if (inst.path_position < 0.0) {
                    inst.path_position += 1.0;
                } else {
                    inst.path_position -= 1.0;
                }
                break;
            case 2: { // path_action_continue
                double x1 = 0.0, y1 = 0.0, s1 = 100.0;
                p->sample(1.0, x1, y1, s1);
                const double dx = x1 - x0;
                const double dy = y1 - y0;
                const double xdif = inst.path_scale * (dx * cs + dy * sn);
                const double ydif = inst.path_scale * (dy * cs - dx * sn);
                if (inst.path_position < 0.0) {
                    inst.path_xstart -= xdif;
                    inst.path_ystart -= ydif;
                    inst.path_position += 1.0;
                } else {
                    inst.path_xstart += xdif;
                    inst.path_ystart += ydif;
                    inst.path_position -= 1.0;
                }
                break;
            }
            case 3: // path_action_reverse
                if (inst.path_position < 0.0) {
                    inst.path_position = -inst.path_position;
                    inst.path_speed = std::fabs(inst.path_speed);
                } else {
                    inst.path_position = 2.0 - inst.path_position;
                    inst.path_speed = -std::fabs(inst.path_speed);
                }
                break;
            default:
                inst.path_position = 1.0;
                inst.path_index = -1;
                break;
        }
    }

    p->sample(inst.path_position, px, py, pspd);
    const double rel_x = px - x0;
    const double rel_y = py - y0;
    const double new_x = inst.path_xstart + inst.path_scale * (rel_x * cs + rel_y * sn);
    const double new_y = inst.path_ystart + inst.path_scale * (rel_y * cs - rel_x * sn);

    const double vx = new_x - inst.x;
    const double vy = new_y - inst.y;
    if (std::fabs(vx) > 1e-9 || std::fabs(vy) > 1e-9) {
        double deg = std::atan2(-vy, vx) * (180.0 / kPi);
        if (deg < 0.0) deg += 360.0;
        inst.direction = deg;
    }
    inst.hspeed = 0.0;
    inst.vspeed = 0.0;
    inst.speed = 0.0;

    if (inst.x != new_x || inst.y != new_y) {
        inst.x = new_x;
        inst.y = new_y;
        inst.mark_bbox_dirty();
    }

    return at_path_end;
}

} // namespace gms
