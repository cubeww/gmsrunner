#pragma once

#include "runtime/collision.h"
#include "runtime/path_manager.h"

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace gms {

class Renderer2D;

struct MpGrid {
    double left = 0.0;
    double top = 0.0;
    int hcells = 1;
    int vcells = 1;
    double cell_w = 16.0;
    double cell_h = 16.0;
    std::vector<std::int8_t> cells; // 0 = free, -1 = forbidden
};

// Complete GMS 1.x motion planning subsystem:
// mp_linear_*, mp_potential_*, and A* mp_grid_*.
class MotionPlanning {
public:
    void init(const Vm* vm, const CollisionEngine* collision, PathManager* paths);
    void clear_all();

    // Potential step settings
    void set_potential_settings(double maxrot, double rotstep, double ahead, bool onspot) noexcept {
        pot_maxrot_ = maxrot;
        pot_rotstep_ = (rotstep > 0.0) ? rotstep : 10.0;
        pot_ahead_ = (ahead > 0.0) ? ahead : 3.0;
        pot_onspot_ = onspot;
    }

    // Linear & potential stepping/pathing
    bool linear_step(InstanceObject& inst, double xgoal, double ygoal, double stepsize, bool checkall) const;
    bool linear_step_object(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj) const;
    bool linear_path(InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, bool checkall) const;
    bool linear_path_object(InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, std::int32_t obj) const;

    bool potential_step(InstanceObject& inst, double xgoal, double ygoal, double stepsize, bool checkall) const;
    bool potential_step_object(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj) const;
    bool potential_path(InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, double factor, bool checkall) const;
    bool potential_path_object(InstanceObject& inst, std::int32_t path_id, double xgoal, double ygoal, double stepsize, double factor, std::int32_t obj) const;

    // MP Grid
    std::int32_t grid_create(double left, double top, int hcells, int vcells, double cellw, double cellh);
    void grid_destroy(std::int32_t id);
    [[nodiscard]] const MpGrid* get_grid(std::int32_t id) const noexcept;
    [[nodiscard]] MpGrid* get_grid_mut(std::int32_t id) noexcept;
    void grid_clear_all(std::int32_t id);
    void grid_clear_cell(std::int32_t id, int h, int v);
    void grid_clear_rectangle(std::int32_t id, double x1, double y1, double x2, double y2);
    void grid_add_cell(std::int32_t id, int h, int v);
    void grid_add_rectangle(std::int32_t id, double x1, double y1, double x2, double y2);
    void grid_add_instances(std::int32_t id, std::int32_t obj, bool prec);
    [[nodiscard]] int grid_get_cell(std::int32_t id, int h, int v) const noexcept;
    bool grid_path(std::int32_t id, std::int32_t path_id, double xstart, double ystart,
                   double xgoal, double ygoal, bool allowdiag) const;
    void grid_draw(std::int32_t id, Renderer2D& renderer) const;

private:
    bool place_free_filter(const InstanceObject& inst, double x, double y, std::int32_t obj_filter, bool solid_only) const;
    bool linear_step_impl(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj_filter, bool solid_only) const;
    bool potential_step_impl(InstanceObject& inst, double xgoal, double ygoal, double stepsize, std::int32_t obj_filter, bool solid_only) const;

    const Vm* vm_ = nullptr;
    const CollisionEngine* collision_ = nullptr;
    PathManager* paths_ = nullptr;

    double pot_maxrot_ = 30.0;
    double pot_rotstep_ = 10.0;
    double pot_ahead_ = 3.0;
    bool pot_onspot_ = true;

    std::int32_t next_grid_id_ = 0;
    std::unordered_map<std::int32_t, MpGrid> grids_;
};

} // namespace gms
