#include "runtime/camera_manager.h"

#include "runtime/game_runtime.h"

#include <algorithm>
#include <cmath>

namespace gms {

namespace {

constexpr float kPi = 3.14159265358979323846f;

} // namespace

void CameraManager::clear_all() {
    cameras_.clear();
    view_cameras_.fill(-1);
    default_camera_id_ = -1;
    active_camera_id_ = -1;
    room_camera_overrides_.clear();
}

void CameraManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    for (const Camera& c : cameras_) {
        if (!c.alive) continue;
        roots.values.push_back(&c.begin_script);
        roots.values.push_back(&c.end_script);
        roots.values.push_back(&c.update_script);
    }
}

void CameraManager::rebuild_2d_matrices(Camera& c) noexcept {
    const float x = static_cast<float>(c.view_x);
    const float y = static_cast<float>(c.view_y);
    const float w = (std::fabs(c.view_w) > 1e-4) ? static_cast<float>(c.view_w) : 640.0f;
    const float h = (std::fabs(c.view_h) > 1e-4) ? static_cast<float>(c.view_h) : 480.0f;
    const float rad = -static_cast<float>(c.view_angle) * (kPi / 180.0f);

    const Vec3 from{x + w * 0.5f, y + h * 0.5f, -16000.0f};
    const Vec3 to{x + w * 0.5f, y + h * 0.5f, 0.0f};
    const Vec3 up{std::sin(rad), std::cos(rad), 0.0f};
    c.view_mat = Mat4::look_at_lh(from, to, up);
    c.proj_mat = Mat4::ortho_lh_gl(w, -h, 1.0f, 32000.0f);
}

std::int32_t CameraManager::create() {
    Camera c{};
    c.id = static_cast<std::int32_t>(cameras_.size());
    c.alive = true;
    c.is_2d = false;
    c.custom_view_mat = true;
    c.custom_proj_mat = true;
    c.view_mat = Mat4::identity();
    c.proj_mat = Mat4::identity();
    cameras_.push_back(std::move(c));
    return cameras_.back().id;
}

std::int32_t CameraManager::create_view(
    double x, double y, double w, double h,
    double angle_deg, std::int32_t target,
    double xspeed, double yspeed, double xborder, double yborder,
    bool auto_owned) {
    Camera c{};
    c.id = static_cast<std::int32_t>(cameras_.size());
    c.alive = true;
    c.is_2d = true;
    c.custom_view_mat = false;
    c.custom_proj_mat = false;
    c.auto_owned_by_room = auto_owned;
    c.view_x = x;
    c.view_y = y;
    c.view_w = w;
    c.view_h = h;
    c.view_angle = angle_deg;
    c.target_instance = target;
    c.speed_x = xspeed;
    c.speed_y = yspeed;
    c.border_x = xborder;
    c.border_y = yborder;
    rebuild_2d_matrices(c);
    cameras_.push_back(std::move(c));
    return cameras_.back().id;
}

void CameraManager::destroy(std::int32_t id) {
    Camera* c = get_mut(id);
    if (c == nullptr) return;
    c->alive = false;
    c->begin_script = RValue::make_real(-1.0);
    c->end_script = RValue::make_real(-1.0);
    c->update_script = RValue::make_real(-1.0);
    for (std::int32_t& vc : view_cameras_) {
        if (vc == id) vc = -1;
    }
    if (default_camera_id_ == id) default_camera_id_ = -1;
    if (active_camera_id_ == id) active_camera_id_ = -1;
}

bool CameraManager::exists(std::int32_t id) const noexcept {
    return get(id) != nullptr;
}

const Camera* CameraManager::get(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= cameras_.size()) return nullptr;
    const Camera& c = cameras_[static_cast<std::size_t>(id)];
    return c.alive ? &c : nullptr;
}

Camera* CameraManager::get_mut(std::int32_t id) noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= cameras_.size()) return nullptr;
    Camera& c = cameras_[static_cast<std::size_t>(id)];
    return c.alive ? &c : nullptr;
}

void CameraManager::set_view_mat(std::int32_t id, const Mat4& m) {
    if (Camera* c = get_mut(id)) {
        c->view_mat = m;
        c->custom_view_mat = true;
        c->is_2d = false;
    }
}

void CameraManager::set_proj_mat(std::int32_t id, const Mat4& m) {
    if (Camera* c = get_mut(id)) {
        c->proj_mat = m;
        c->custom_proj_mat = true;
        c->is_2d = false;
    }
}

Mat4 CameraManager::get_view_mat(std::int32_t id) const noexcept {
    const Camera* c = get(id);
    return (c != nullptr) ? c->view_mat : Mat4::identity();
}

Mat4 CameraManager::get_proj_mat(std::int32_t id) const noexcept {
    const Camera* c = get(id);
    return (c != nullptr) ? c->proj_mat : Mat4::identity();
}

void CameraManager::set_view_pos(std::int32_t id, double x, double y) {
    if (Camera* c = get_mut(id)) {
        c->view_x = x;
        c->view_y = y;
        c->is_2d = true;
        c->custom_view_mat = false;
        rebuild_2d_matrices(*c);
    }
}

void CameraManager::set_view_size(std::int32_t id, double w, double h) {
    if (Camera* c = get_mut(id)) {
        c->view_w = w;
        c->view_h = h;
        c->is_2d = true;
        c->custom_proj_mat = false;
        rebuild_2d_matrices(*c);
    }
}

void CameraManager::set_view_angle(std::int32_t id, double angle_deg) {
    if (Camera* c = get_mut(id)) {
        c->view_angle = angle_deg;
        c->is_2d = true;
        c->custom_view_mat = false;
        rebuild_2d_matrices(*c);
    }
}

void CameraManager::set_view_border(std::int32_t id, double bx, double by) {
    if (Camera* c = get_mut(id)) {
        c->border_x = bx;
        c->border_y = by;
    }
}

void CameraManager::set_view_speed(std::int32_t id, double sx, double sy) {
    if (Camera* c = get_mut(id)) {
        c->speed_x = sx;
        c->speed_y = sy;
    }
}

void CameraManager::set_view_target(std::int32_t id, std::int32_t target) {
    if (Camera* c = get_mut(id)) {
        c->target_instance = target;
    }
}

void CameraManager::set_begin_script(std::int32_t id, RValue fn) {
    if (Camera* c = get_mut(id)) c->begin_script = std::move(fn);
}

void CameraManager::set_end_script(std::int32_t id, RValue fn) {
    if (Camera* c = get_mut(id)) c->end_script = std::move(fn);
}

void CameraManager::set_update_script(std::int32_t id, RValue fn) {
    if (Camera* c = get_mut(id)) c->update_script = std::move(fn);
}

void CameraManager::copy_transforms(std::int32_t dst_id, std::int32_t src_id) {
    Camera* dst = get_mut(dst_id);
    const Camera* src = get(src_id);
    if (dst == nullptr || src == nullptr || dst == src) return;
    dst->is_2d = src->is_2d;
    dst->custom_view_mat = src->custom_view_mat;
    dst->custom_proj_mat = src->custom_proj_mat;
    dst->view_mat = src->view_mat;
    dst->proj_mat = src->proj_mat;
    dst->view_x = src->view_x;
    dst->view_y = src->view_y;
    dst->view_w = src->view_w;
    dst->view_h = src->view_h;
    dst->view_angle = src->view_angle;
    dst->border_x = src->border_x;
    dst->border_y = src->border_y;
    dst->speed_x = src->speed_x;
    dst->speed_y = src->speed_y;
    dst->target_instance = src->target_instance;
}

std::int32_t CameraManager::view_camera(int view_idx) const noexcept {
    if (view_idx < 0 || view_idx >= 8) return -1;
    return view_cameras_[static_cast<std::size_t>(view_idx)];
}

void CameraManager::set_view_camera(int view_idx, std::int32_t cam_id) noexcept {
    if (view_idx < 0 || view_idx >= 8) return;
    view_cameras_[static_cast<std::size_t>(view_idx)] = cam_id;
}

void CameraManager::room_set_camera(std::int32_t room_id, int view_idx, std::int32_t cam_id) {
    if (view_idx < 0 || view_idx >= 8) return;
    auto it = room_camera_overrides_.find(room_id);
    if (it == room_camera_overrides_.end()) {
        std::array<std::int32_t, 8> arr{-1, -1, -1, -1, -1, -1, -1, -1};
        arr[static_cast<std::size_t>(view_idx)] = cam_id;
        room_camera_overrides_.emplace(room_id, arr);
    } else {
        it->second[static_cast<std::size_t>(view_idx)] = cam_id;
    }
}

std::int32_t CameraManager::room_get_camera(
    std::int32_t room_id, int view_idx, std::int32_t current_room_id) const noexcept {
    if (view_idx < 0 || view_idx >= 8) return -1;
    if (room_id == current_room_id) {
        return view_cameras_[static_cast<std::size_t>(view_idx)];
    }
    const auto it = room_camera_overrides_.find(room_id);
    if (it != room_camera_overrides_.end()) {
        return it->second[static_cast<std::size_t>(view_idx)];
    }
    return -1;
}

void CameraManager::on_room_loaded(std::int32_t room_id, const std::array<ActiveView, 8>& views) {
    // Destroy previous room's auto-created cameras
    for (Camera& c : cameras_) {
        if (c.alive && c.auto_owned_by_room && c.id != default_camera_id_) {
            c.alive = false;
            c.begin_script = RValue::make_real(-1.0);
            c.end_script = RValue::make_real(-1.0);
            c.update_script = RValue::make_real(-1.0);
        }
    }
    view_cameras_.fill(-1);

    const auto ov_it = room_camera_overrides_.find(room_id);
    for (int i = 0; i < 8; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        if (ov_it != room_camera_overrides_.end() && ov_it->second[idx] >= 0 && exists(ov_it->second[idx])) {
            view_cameras_[idx] = ov_it->second[idx];
        } else {
            const ActiveView& av = views[idx];
            view_cameras_[idx] = create_view(
                av.view_x, av.view_y, av.view_w, av.view_h,
                av.angle, av.follow_object, av.hspeed, av.vspeed,
                av.hborder, av.vborder, true);
        }
    }
    if (default_camera_id_ < 0 || !exists(default_camera_id_)) {
        default_camera_id_ = view_cameras_[0];
    }
    active_camera_id_ = view_cameras_[0];
}

void CameraManager::sync_camera_to_view(int view_idx, ActiveView& av) const noexcept {
    if (view_idx < 0 || view_idx >= 8) return;
    const Camera* c = get(view_cameras_[static_cast<std::size_t>(view_idx)]);
    if (c == nullptr) return;
    av.view_x = c->view_x;
    av.view_y = c->view_y;
    av.view_w = c->view_w;
    av.view_h = c->view_h;
    av.angle = c->view_angle;
    av.hborder = c->border_x;
    av.vborder = c->border_y;
    av.hspeed = c->speed_x;
    av.vspeed = c->speed_y;
    av.follow_object = c->target_instance;
}

void CameraManager::sync_view_to_camera(int view_idx, const ActiveView& av) noexcept {
    if (view_idx < 0 || view_idx >= 8) return;
    Camera* c = get_mut(view_cameras_[static_cast<std::size_t>(view_idx)]);
    if (c == nullptr) return;
    c->view_x = av.view_x;
    c->view_y = av.view_y;
    c->view_w = av.view_w;
    c->view_h = av.view_h;
    c->view_angle = av.angle;
    c->border_x = av.hborder;
    c->border_y = av.vborder;
    c->speed_x = av.hspeed;
    c->speed_y = av.vspeed;
    c->target_instance = av.follow_object;
    if (c->is_2d) {
        rebuild_2d_matrices(*c);
    }
}

int CameraManager::find_view_for_camera(std::int32_t cam_id) const noexcept {
    if (cam_id < 0) return -1;
    for (int i = 0; i < 8; ++i) {
        if (view_cameras_[static_cast<std::size_t>(i)] == cam_id) return i;
    }
    return -1;
}

} // namespace gms
