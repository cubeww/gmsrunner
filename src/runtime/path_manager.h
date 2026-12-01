#pragma once

#include "wad/game_data.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gms {

class InstanceObject;

struct RuntimePathPoint {
    double x = 0.0;
    double y = 0.0;
    double speed = 100.0;
    double length = 0.0; // Cumulative arc length (used in internal polyline)
};

struct RuntimePath {
    bool exists = false;
    std::string name;
    std::int32_t kind = 0;      // 0 = straight, 1 = smooth (quadratic B-spline)
    bool closed = true;
    std::int32_t precision = 4; // 0..8
    double length = 0.0;
    std::vector<RuntimePathPoint> points;    // Waypoints
    std::vector<RuntimePathPoint> intpoints; // Subdivided internal polyline

    void compute_internal();
    void sample(double pos, double& out_x, double& out_y, double& out_speed) const noexcept;
    void compute_center(double& cx, double& cy) const noexcept;

private:
    void compute_linear();
    void compute_curved();
    void handle_piece(
        int depth,
        double x1, double y1, double s1,
        double x2, double y2, double s2,
        double x3, double y3, double s3);
    void compute_length();
};

// Manages WAD-loaded and dynamically created paths and per-instance path following.
class PathManager {
public:
    void init(const GameData& data);
    void clear();

    [[nodiscard]] bool exists(std::int32_t id) const noexcept;
    [[nodiscard]] const RuntimePath* find(std::int32_t id) const noexcept;
    [[nodiscard]] RuntimePath* find_mut(std::int32_t id) noexcept;

    std::int32_t add();
    std::int32_t duplicate(std::int32_t id);
    void remove(std::int32_t id);
    void assign(std::int32_t dst_id, std::int32_t src_id);
    void append(std::int32_t dst_id, std::int32_t src_id);

    void set_kind(std::int32_t id, std::int32_t kind);
    void set_closed(std::int32_t id, bool closed);
    void set_precision(std::int32_t id, std::int32_t precision);

    void clear_points(std::int32_t id);
    void add_point(std::int32_t id, double x, double y, double speed);
    void insert_point(std::int32_t id, std::int32_t index, double x, double y, double speed);
    void change_point(std::int32_t id, std::int32_t index, double x, double y, double speed);
    void delete_point(std::int32_t id, std::int32_t index);

    void shift(std::int32_t id, double xshift, double yshift);
    void rescale(std::int32_t id, double xscale, double yscale);
    void rotate(std::int32_t id, double angle_deg);
    void reverse(std::int32_t id);
    void flip(std::int32_t id);
    void mirror(std::int32_t id);

    // Instance path assignment & per-step advancement (returns true if Path End event should fire).
    void start_instance_path(
        InstanceObject& inst,
        std::int32_t path_id,
        double speed,
        std::int32_t endaction,
        bool absolute) const;
    void end_instance_path(InstanceObject& inst) const;
    bool advance_instance_path(InstanceObject& inst) const;

private:
    std::vector<RuntimePath> paths_;
};

} // namespace gms
