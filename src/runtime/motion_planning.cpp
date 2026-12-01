#include "runtime/motion_planning.h"

#include "gfx/renderer_2d.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;

double wrap_deg(double d) noexcept {
    d = std::fmod(d, 360.0);
    if (d < 0.0) d += 360.0;
    return d;
}

double angle_diff_deg(double target, double current) noexcept {
    double diff = std::fmod(target - current + 540.0, 360.0) - 180.0;
    return diff;
}

} // namespace

void MotionPlanning::init(const Vm* vm, const CollisionEngine* collision, PathManager* paths) {
    clear_all();
    vm_ = vm;
    collision_ = collision;
    paths_ = paths;
}

void MotionPlanning::clear_all() {
    grids_.clear();
    next_grid_id_ = 0;
    pot_maxrot_ = 30.0;
    pot_rotstep_ = 10.0;
    pot_ahead_ = 3.0;
    pot_onspot_ = true;
}

bool MotionPlanning::place_free_filter(
    const InstanceObject& inst, double x, double y, std::int32_t obj_filter, bool solid_only) const {
    if (collision_ == nullptr) return true;
    return collision_->instance_place_at(inst, x, y, obj_filter, solid_only, true) == nullptr;
}

bool MotionPlanning::linear_step_impl(
    InstanceObject& inst, double xgoal, double ygoal, double stepsize,
    std::int32_t obj_filter, bool solid_only) const {
    const double dx = xgoal - inst.x;
    const double dy = ygoal - inst.y;
    const double dist = std::hypot(dx, dy);
    if (dist < 1e-6) return true;

    const double dir = wrap_deg(std::atan2(-dy, dx) / kDeg2Rad);
    if (dist <= stepsize) {
        if (place_free_filter(inst, xgoal, ygoal, obj_filter, solid_only)) {
            inst.x = xgoal;
            inst.y = ygoal;
            inst.mark_bbox_dirty();
            inst.direction = dir;
            return true;
        }
        return false;
    }
    const double nx = inst.x + (dx / dist) * stepsize;
    const double ny = inst.y + (dy / dist) * stepsize;
    if (place_free_filter(inst, nx, ny, obj_filter, solid_only)) {
        inst.x = nx;
        inst.y = ny;
        inst.mark_bbox_dirty();
        inst.direction = dir;
    }
    return false;
}

bool MotionPlanning::linear_step(InstanceObject& inst, double xgoal, double ygoal, double stepsize, bool checkall) const {
    return linear_step_impl(inst, xgoal, ygoal, stepsize, -3, !checkall);
}

bool MotionPlanning::linear_step_object(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj) const {
    return linear_step_impl(inst, xgoal, ygoal, stepsize, obj, false);
}

bool MotionPlanning::linear_path(
    InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, bool checkall) const {
    return linear_path_object(inst, path_id, xgoal, ygoal, stepsize, checkall ? -3 : -4);
}

bool MotionPlanning::linear_path_object(
    InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, std::int32_t obj) const {
    if (paths_ == nullptr || !paths_->exists(path_id) || stepsize <= 0.0) return false;
    const bool solid_only = (obj == -4);
    const std::int32_t filter = solid_only ? -3 : obj;

    paths_->clear_points(path_id);
    paths_->set_closed(path_id, false);
    paths_->add_point(path_id, inst.x, inst.y, 100.0);

    const double saved_x = inst.x;
    const double saved_y = inst.y;
    const double saved_dir = inst.direction;

    const double total_dist = std::hypot(xgoal - saved_x, ygoal - saved_y);
    const int max_iters = std::max(1, static_cast<int>(std::ceil(total_dist / stepsize)) + 2);
    bool reached = false;
    for (int i = 0; i < max_iters; ++i) {
        const double prev_x = inst.x, prev_y = inst.y;
        reached = linear_step_impl(inst, xgoal, ygoal, stepsize, filter, solid_only);
        if (inst.x == prev_x && inst.y == prev_y && !reached) break;
        paths_->add_point(path_id, inst.x, inst.y, 100.0);
        if (reached) break;
    }

    inst.x = saved_x;
    inst.y = saved_y;
    inst.mark_bbox_dirty();
    inst.direction = saved_dir;
    return reached;
}

bool MotionPlanning::potential_step_impl(
    InstanceObject& inst, double xgoal, double ygoal, double stepsize,
    std::int32_t obj_filter, bool solid_only) const {
    const double dx = xgoal - inst.x;
    const double dy = ygoal - inst.y;
    const double dist = std::hypot(dx, dy);
    if (dist < 1e-6) return true;

    const double goal_dir = wrap_deg(std::atan2(-dy, dx) / kDeg2Rad);
    if (dist <= stepsize && place_free_filter(inst, xgoal, ygoal, obj_filter, solid_only)) {
        inst.x = xgoal;
        inst.y = ygoal;
        inst.mark_bbox_dirty();
        inst.direction = goal_dir;
        return true;
    }

    auto try_dir = [&](double cand_dir) -> bool {
        const double rad = cand_dir * kDeg2Rad;
        const double ux = std::cos(rad);
        const double uy = -std::sin(rad);
        // Check look-ahead step and immediate step
        const double nx = inst.x + ux * stepsize;
        const double ny = inst.y + uy * stepsize;
        if (!place_free_filter(inst, nx, ny, obj_filter, solid_only)) return false;
        const double ax = inst.x + ux * stepsize * pot_ahead_;
        const double ay = inst.y + uy * stepsize * pot_ahead_;
        if (!place_free_filter(inst, ax, ay, obj_filter, solid_only)) return false;
        return true;
    };

    auto try_dir_immediate = [&](double cand_dir) -> bool {
        const double rad = cand_dir * kDeg2Rad;
        return place_free_filter(inst, inst.x + std::cos(rad) * stepsize, inst.y - std::sin(rad) * stepsize, obj_filter, solid_only);
    };

    double chosen_dir = goal_dir;
    bool found = false;

    // First try turning toward goal within maxrot, searching outward in pot_rotstep increments
    const double step = std::max(1.0, pot_rotstep_);
    for (int pass = 0; pass < 2 && !found; ++pass) {
        auto check = [&](double d) { return (pass == 0) ? try_dir(d) : try_dir_immediate(d); };
        if (check(goal_dir)) {
            chosen_dir = goal_dir;
            found = true;
            break;
        }
        for (double off = step; off <= 180.0; off += step) {
            const double d_plus = wrap_deg(goal_dir + off);
            const double d_minus = wrap_deg(goal_dir - off);
            // Prefer direction closer to current inst.direction
            const bool plus_first = std::fabs(angle_diff_deg(d_plus, inst.direction)) <=
                                    std::fabs(angle_diff_deg(d_minus, inst.direction));
            const double first_d = plus_first ? d_plus : d_minus;
            const double second_d = plus_first ? d_minus : d_plus;
            if (check(first_d)) {
                chosen_dir = first_d;
                found = true;
                break;
            }
            if (check(second_d)) {
                chosen_dir = second_d;
                found = true;
                break;
            }
        }
    }

    if (!found) {
        if (pot_onspot_) {
            inst.direction = wrap_deg(inst.direction + pot_maxrot_);
        }
        return false;
    }

    // Clamp turn rate to pot_maxrot_ if moving (when pot_maxrot_ < 180)
    const double diff = angle_diff_deg(chosen_dir, inst.direction);
    if (std::fabs(diff) > pot_maxrot_ && pot_maxrot_ > 0.0 && pot_maxrot_ < 180.0) {
        const double clamped = wrap_deg(inst.direction + (diff > 0.0 ? pot_maxrot_ : -pot_maxrot_));
        if (try_dir_immediate(clamped)) {
            chosen_dir = clamped;
        } else if (pot_onspot_) {
            inst.direction = clamped;
            return false;
        }
    }

    const double rad = chosen_dir * kDeg2Rad;
    inst.x += std::cos(rad) * stepsize;
    inst.y -= std::sin(rad) * stepsize;
    inst.mark_bbox_dirty();
    inst.direction = chosen_dir;
    return std::hypot(xgoal - inst.x, ygoal - inst.y) < 1e-3;
}

bool MotionPlanning::potential_step(InstanceObject& inst, double xgoal, double ygoal, double stepsize, bool checkall) const {
    return potential_step_impl(inst, xgoal, ygoal, stepsize, -3, !checkall);
}

bool MotionPlanning::potential_step_object(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj) const {
    return potential_step_impl(inst, xgoal, ygoal, stepsize, obj, false);
}

bool MotionPlanning::potential_path(
    InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal,
    double stepsize, double factor, bool checkall) const {
    return potential_path_object(inst, path_id, xgoal, ygoal, stepsize, factor, checkall ? -3 : -4);
}

bool MotionPlanning::potential_path_object(
    InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal,
    double stepsize, double factor, std::int32_t obj) const {
    if (paths_ == nullptr || !paths_->exists(path_id) || stepsize <= 0.0) return false;
    const bool solid_only = (obj == -4);
    const std::int32_t filter = solid_only ? -3 : obj;

    paths_->clear_points(path_id);
    paths_->set_closed(path_id, false);
    paths_->add_point(path_id, inst.x, inst.y, 100.0);

    const double saved_x = inst.x;
    const double saved_y = inst.y;
    const double saved_dir = inst.direction;

    const double total_dist = std::hypot(xgoal - saved_x, ygoal - saved_y);
    const double max_len = std::max(stepsize * 4.0, total_dist * std::max(1.0, factor));
    const int max_iters = std::clamp(static_cast<int>(std::ceil(max_len / stepsize)) + 4, 4, 2000);
    bool reached = false;
    for (int i = 0; i < max_iters; ++i) {
        reached = potential_step_impl(inst, xgoal, ygoal, stepsize, filter, solid_only);
        paths_->add_point(path_id, inst.x, inst.y, 100.0);
        if (reached) break;
    }

    inst.x = saved_x;
    inst.y = saved_y;
    inst.mark_bbox_dirty();
    inst.direction = saved_dir;
    return reached;
}

// ---------------------------------------------------------------------------
// MP Grid & A* Pathfinding
// ---------------------------------------------------------------------------

std::int32_t MotionPlanning::grid_create(double left, double top, int hcells, int vcells, double cellw, double cellh) {
    MpGrid g{};
    g.left = left;
    g.top = top;
    g.hcells = std::max(1, hcells);
    g.vcells = std::max(1, vcells);
    g.cell_w = std::max(1.0, cellw);
    g.cell_h = std::max(1.0, cellh);
    g.cells.assign(static_cast<std::size_t>(g.hcells) * static_cast<std::size_t>(g.vcells), 0);
    const std::int32_t id = next_grid_id_++;
    grids_[id] = std::move(g);
    return id;
}

void MotionPlanning::grid_destroy(std::int32_t id) {
    grids_.erase(id);
}

const MpGrid* MotionPlanning::get_grid(std::int32_t id) const noexcept {
    const auto it = grids_.find(id);
    return (it != grids_.end()) ? &it->second : nullptr;
}

MpGrid* MotionPlanning::get_grid_mut(std::int32_t id) noexcept {
    const auto it = grids_.find(id);
    return (it != grids_.end()) ? &it->second : nullptr;
}

void MotionPlanning::grid_clear_all(std::int32_t id) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr) return;
    std::fill(g->cells.begin(), g->cells.end(), static_cast<std::int8_t>(0));
}

void MotionPlanning::grid_clear_cell(std::int32_t id, int h, int v) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr || h < 0 || v < 0 || h >= g->hcells || v >= g->vcells) return;
    g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] = 0;
}

void MotionPlanning::grid_add_cell(std::int32_t id, int h, int v) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr || h < 0 || v < 0 || h >= g->hcells || v >= g->vcells) return;
    g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] = -1;
}

void MotionPlanning::grid_clear_rectangle(std::int32_t id, double x1, double y1, double x2, double y2) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr) return;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const int hx0 = std::max(static_cast<int>(std::floor((x1 - g->left) / g->cell_w)), 0);
    const int hx1 = std::min(static_cast<int>(std::floor((x2 - g->left) / g->cell_w)), g->hcells - 1);
    const int vy0 = std::max(static_cast<int>(std::floor((y1 - g->top) / g->cell_h)), 0);
    const int vy1 = std::min(static_cast<int>(std::floor((y2 - g->top) / g->cell_h)), g->vcells - 1);
    for (int v = vy0; v <= vy1; ++v) {
        for (int h = hx0; h <= hx1; ++h) {
            g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] = 0;
        }
    }
}

void MotionPlanning::grid_add_rectangle(std::int32_t id, double x1, double y1, double x2, double y2) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr) return;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const int hx0 = std::max(static_cast<int>(std::floor((x1 - g->left) / g->cell_w)), 0);
    const int hx1 = std::min(static_cast<int>(std::floor((x2 - g->left) / g->cell_w)), g->hcells - 1);
    const int vy0 = std::max(static_cast<int>(std::floor((y1 - g->top) / g->cell_h)), 0);
    const int vy1 = std::min(static_cast<int>(std::floor((y2 - g->top) / g->cell_h)), g->vcells - 1);
    for (int v = vy0; v <= vy1; ++v) {
        for (int h = hx0; h <= hx1; ++h) {
            g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] = -1;
        }
    }
}

void MotionPlanning::grid_add_instances(std::int32_t id, std::int32_t obj, bool prec) {
    MpGrid* g = get_grid_mut(id);
    if (g == nullptr || vm_ == nullptr || collision_ == nullptr) return;
    vm_->for_each_matching_instance(obj, [&](const InstanceObject* inst) {
        const InstanceBBox& b = vm_->get_instance_bbox(*inst);
        if (!b.valid) return true;
        const int hx0 = std::max(static_cast<int>(std::floor((b.left - g->left) / g->cell_w)), 0);
        const int hx1 = std::min(static_cast<int>(std::ceil((b.right - g->left) / g->cell_w)) - 1, g->hcells - 1);
        const int vy0 = std::max(static_cast<int>(std::floor((b.top - g->top) / g->cell_h)), 0);
        const int vy1 = std::min(static_cast<int>(std::ceil((b.bottom - g->top) / g->cell_h)) - 1, g->vcells - 1);
        for (int v = vy0; v <= vy1; ++v) {
            const double cy0 = g->top + static_cast<double>(v) * g->cell_h;
            const double cy1 = cy0 + g->cell_h - 1e-4;
            for (int h = hx0; h <= hx1; ++h) {
                const double cx0 = g->left + static_cast<double>(h) * g->cell_w;
                const double cx1 = cx0 + g->cell_w - 1e-4;
                if (!prec || collision_->rect_collides_instance(cx0, cy0, cx1, cy1, *inst, true)) {
                    g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] = -1;
                }
            }
        }
        return true;
    });
}

int MotionPlanning::grid_get_cell(std::int32_t id, int h, int v) const noexcept {
    const MpGrid* g = get_grid(id);
    if (g == nullptr || h < 0 || v < 0 || h >= g->hcells || v >= g->vcells) return -1;
    return static_cast<int>(g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)]);
}

bool MotionPlanning::grid_path(
    std::int32_t id, std::int32_t path_id, double xstart, double ystart,
    double xgoal, double ygoal, bool allowdiag) const {
    const MpGrid* g = get_grid(id);
    if (g == nullptr || paths_ == nullptr || !paths_->exists(path_id)) return false;

    const int sx = static_cast<int>(std::floor((xstart - g->left) / g->cell_w));
    const int sy = static_cast<int>(std::floor((ystart - g->top) / g->cell_h));
    const int gx = static_cast<int>(std::floor((xgoal - g->left) / g->cell_w));
    const int gy = static_cast<int>(std::floor((ygoal - g->top) / g->cell_h));

    auto in_bounds = [&](int x, int y) { return x >= 0 && y >= 0 && x < g->hcells && y < g->vcells; };
    auto is_free = [&](int x, int y) {
        return in_bounds(x, y) &&
               g->cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(x)] == 0;
    };

    if (!is_free(sx, sy) || !is_free(gx, gy)) {
        return false;
    }

    if (sx == gx && sy == gy) {
        paths_->clear_points(path_id);
        paths_->set_closed(path_id, false);
        paths_->add_point(path_id, xstart, ystart, 100.0);
        paths_->add_point(path_id, xgoal, ygoal, 100.0);
        return true;
    }

    const int total = g->hcells * g->vcells;
    const int start_idx = sy * g->hcells + sx;
    const int goal_idx = gy * g->hcells + gx;

    std::vector<double> g_score(static_cast<std::size_t>(total), std::numeric_limits<double>::infinity());
    std::vector<int> came_from(static_cast<std::size_t>(total), -1);
    std::vector<std::uint8_t> closed(static_cast<std::size_t>(total), 0u);

    struct Node {
        double f;
        int idx;
        bool operator>(const Node& o) const noexcept { return f > o.f; }
    };
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

    auto heuristic = [&](int x, int y) -> double {
        const double dx = std::fabs(static_cast<double>(gx - x));
        const double dy = std::fabs(static_cast<double>(gy - y));
        return allowdiag ? (std::max(dx, dy) + 0.41421356237 * std::min(dx, dy)) : (dx + dy);
    };

    g_score[static_cast<std::size_t>(start_idx)] = 0.0;
    open.push({heuristic(sx, sy), start_idx});

    static constexpr int kDirs[8][2] = {
        {1, 0}, {-1, 0}, {0, 1}, {0, -1},
        {1, 1}, {1, -1}, {-1, 1}, {-1, -1},
    };
    const int dir_count = allowdiag ? 8 : 4;

    bool found = false;
    while (!open.empty()) {
        const Node cur = open.top();
        open.pop();
        if (closed[static_cast<std::size_t>(cur.idx)]) continue;
        closed[static_cast<std::size_t>(cur.idx)] = 1u;
        if (cur.idx == goal_idx) {
            found = true;
            break;
        }
        const int cx = cur.idx % g->hcells;
        const int cy = cur.idx / g->hcells;
        const double cg = g_score[static_cast<std::size_t>(cur.idx)];

        for (int d = 0; d < dir_count; ++d) {
            const int nx = cx + kDirs[d][0];
            const int ny = cy + kDirs[d][1];
            if (!is_free(nx, ny)) continue;
            // Disallow cutting across blocked corners when moving diagonally (matches GM)
            if (d >= 4 && (!is_free(cx + kDirs[d][0], cy) || !is_free(cx, cy + kDirs[d][1]))) {
                continue;
            }
            const int nidx = ny * g->hcells + nx;
            if (closed[static_cast<std::size_t>(nidx)]) continue;
            const double step_cost = (d < 4) ? 1.0 : 1.41421356237;
            const double ng = cg + step_cost;
            if (ng < g_score[static_cast<std::size_t>(nidx)]) {
                g_score[static_cast<std::size_t>(nidx)] = ng;
                came_from[static_cast<std::size_t>(nidx)] = cur.idx;
                open.push({ng + heuristic(nx, ny), nidx});
            }
        }
    }

    if (!found) return false;

    std::vector<int> chain;
    for (int cur = goal_idx; cur != -1; cur = came_from[static_cast<std::size_t>(cur)]) {
        chain.push_back(cur);
    }
    std::reverse(chain.begin(), chain.end());

    paths_->clear_points(path_id);
    paths_->set_closed(path_id, false);
    paths_->add_point(path_id, xstart, ystart, 100.0);
    for (std::size_t i = 1; i + 1u < chain.size(); ++i) {
        const int cx = chain[i] % g->hcells;
        const int cy = chain[i] / g->hcells;
        paths_->add_point(
            path_id,
            g->left + (static_cast<double>(cx) + 0.5) * g->cell_w,
            g->top + (static_cast<double>(cy) + 0.5) * g->cell_h,
            100.0);
    }
    paths_->add_point(path_id, xgoal, ygoal, 100.0);
    return true;
}

void MotionPlanning::grid_draw(std::int32_t id, Renderer2D& renderer) const {
    const MpGrid* g = get_grid(id);
    if (g == nullptr || !renderer.is_initialized()) return;
    const float alpha = renderer.get_alpha();
    for (int v = 0; v < g->vcells; ++v) {
        const float y0 = static_cast<float>(g->top + static_cast<double>(v) * g->cell_h);
        const float y1 = static_cast<float>(y0 + g->cell_h - 1.0);
        for (int h = 0; h < g->hcells; ++h) {
            const float x0 = static_cast<float>(g->left + static_cast<double>(h) * g->cell_w);
            const float x1 = static_cast<float>(x0 + g->cell_w - 1.0);
            const bool blocked = g->cells[static_cast<std::size_t>(v) * static_cast<std::size_t>(g->hcells) + static_cast<std::size_t>(h)] != 0;
            const std::uint32_t col = blocked ? 0x0000FFu : 0x008000u; // c_red / c_green (BGR)
            renderer.draw_rectangle(x0, y0, x1, y1, false, col, col, col, col, alpha);
        }
    }
}

} // namespace gms
