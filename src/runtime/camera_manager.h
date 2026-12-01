#pragma once

#include "gfx/mat4.h"
#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gms {

struct ActiveView;

struct Camera {
    std::int32_t id = -1;
    bool alive = false;
    bool is_2d = true;
    bool custom_view_mat = false;
    bool custom_proj_mat = false;
    bool auto_owned_by_room = false;

    Mat4 view_mat = Mat4::identity();
    Mat4 proj_mat = Mat4::identity();

    double view_x = 0.0;
    double view_y = 0.0;
    double view_w = 640.0;
    double view_h = 480.0;
    double view_angle = 0.0;
    double border_x = 0.0;
    double border_y = 0.0;
    double speed_x = -1.0;
    double speed_y = -1.0;
    std::int32_t target_instance = -1;

    RValue begin_script = RValue::make_real(-1.0);
    RValue end_script = RValue::make_real(-1.0);
    RValue update_script = RValue::make_real(-1.0);
};

// Manages GMS2 cameras (camera_*) and per-view / per-room camera bindings (view_camera[0..7]).
class CameraManager {
public:
    void clear_all();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    std::int32_t create();
    std::int32_t create_view(
        double x, double y, double w, double h,
        double angle_deg = 0.0,
        std::int32_t target = -1,
        double xspeed = -1.0, double yspeed = -1.0,
        double xborder = 0.0, double yborder = 0.0,
        bool auto_owned = false);
    void destroy(std::int32_t id);
    [[nodiscard]] bool exists(std::int32_t id) const noexcept;
    [[nodiscard]] const Camera* get(std::int32_t id) const noexcept;
    [[nodiscard]] Camera* get_mut(std::int32_t id) noexcept;

    void set_view_mat(std::int32_t id, const Mat4& m);
    void set_proj_mat(std::int32_t id, const Mat4& m);
    [[nodiscard]] Mat4 get_view_mat(std::int32_t id) const noexcept;
    [[nodiscard]] Mat4 get_proj_mat(std::int32_t id) const noexcept;

    void set_view_pos(std::int32_t id, double x, double y);
    void set_view_size(std::int32_t id, double w, double h);
    void set_view_angle(std::int32_t id, double angle_deg);
    void set_view_border(std::int32_t id, double bx, double by);
    void set_view_speed(std::int32_t id, double sx, double sy);
    void set_view_target(std::int32_t id, std::int32_t target);
    void set_begin_script(std::int32_t id, RValue fn);
    void set_end_script(std::int32_t id, RValue fn);
    void set_update_script(std::int32_t id, RValue fn);

    void copy_transforms(std::int32_t dst_id, std::int32_t src_id);

    [[nodiscard]] std::int32_t default_camera() const noexcept { return default_camera_id_; }
    void set_default_camera(std::int32_t id) noexcept { default_camera_id_ = id; }
    [[nodiscard]] std::int32_t active_camera() const noexcept { return active_camera_id_; }
    void set_active_camera(std::int32_t id) noexcept { active_camera_id_ = id; }

    [[nodiscard]] std::int32_t view_camera(int view_idx) const noexcept;
    void set_view_camera(int view_idx, std::int32_t cam_id) noexcept;

    // Room-template camera overrides (room_set_camera / room_get_camera)
    void room_set_camera(std::int32_t room_id, int view_idx, std::int32_t cam_id);
    [[nodiscard]] std::int32_t room_get_camera(std::int32_t room_id, int view_idx, std::int32_t current_room_id) const noexcept;

    // Called on room transition to clean up auto-owned cameras and bind view_camera[0..7]
    void on_room_loaded(std::int32_t room_id, const std::array<ActiveView, 8>& views);

    // Bidirectional sync helpers with legacy ActiveView fields
    void sync_camera_to_view(int view_idx, ActiveView& av) const noexcept;
    void sync_view_to_camera(int view_idx, const ActiveView& av) noexcept;
    [[nodiscard]] int find_view_for_camera(std::int32_t cam_id) const noexcept;

    static void rebuild_2d_matrices(Camera& c) noexcept;

private:
    std::vector<Camera> cameras_;
    std::array<std::int32_t, 8> view_cameras_{-1, -1, -1, -1, -1, -1, -1, -1};
    std::int32_t default_camera_id_ = -1;
    std::int32_t active_camera_id_ = -1;
    std::unordered_map<std::int32_t, std::array<std::int32_t, 8>> room_camera_overrides_;
};

} // namespace gms
