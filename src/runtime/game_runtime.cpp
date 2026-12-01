#include "runtime/game_runtime.h"

#include "core/log.h"
#include "runtime/builtins_2d.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr std::int32_t kEvAlarm = 2;
constexpr std::int32_t kEvStep = 3;
constexpr std::int32_t kEvCollision = 4;
constexpr std::int32_t kEvKeyboard = 5;
constexpr std::int32_t kEvMouse = 6;
constexpr std::int32_t kEvOther = 7;
constexpr std::int32_t kEvDraw = 8;
constexpr std::int32_t kEvKeyPress = 9;
constexpr std::int32_t kEvKeyRelease = 10;

constexpr std::int32_t kEvStepNormal = 0;
constexpr std::int32_t kEvStepBegin = 1;
constexpr std::int32_t kEvStepEnd = 2;

constexpr std::int32_t kEvOtherOutsideRoom = 0;
constexpr std::int32_t kEvOtherIntersectBoundary = 1;
constexpr std::int32_t kEvOtherAnimEnd = 7;

constexpr std::int32_t kEvDrawNormal = 0;
constexpr std::int32_t kEvDrawGui = 64;
constexpr std::int32_t kEvDrawBegin = 72;
constexpr std::int32_t kEvDrawEnd = 73;
constexpr std::int32_t kEvDrawGuiBegin = 74;
constexpr std::int32_t kEvDrawGuiEnd = 75;

constexpr std::int32_t kVkNoKey = 0;
constexpr std::int32_t kVkAnyKey = 1;

} // namespace

GameRuntime::~GameRuntime() {
    shutdown();
}

Status GameRuntime::init(const GameData& data, Renderer2D* renderer, const RuntimeConfig& config) {
    shutdown();
    data_ = &data;
    renderer_ = renderer;
    config_ = config;
    input_.clear_all();

    if (const Status s = vm_.init(data); !s) {
        return s;
    }

    vm_.set_user_data(this);
    vm_.set_extra_builtin_hooks(&GameRuntime::extra_builtin_read, &GameRuntime::extra_builtin_write);
    vm_.set_room_loaded_callback([this](std::int32_t room_idx) { on_room_loaded(room_idx); });

    register_2d_builtins(*this);

    if (const Status s = audio_.init(data, !config.headless && config.enable_audio_device); !s) {
        log_warn("runtime", s.error().message);
    }

    if (renderer_ != nullptr && !config.headless && !renderer_->is_initialized()) {
        if (const Status s = renderer_->init(data); !s) {
            return s;
        }
    }

    return Status::ok_result();
}

void GameRuntime::shutdown() {
    audio_.shutdown();
    if (renderer_ != nullptr) {
        renderer_->shutdown();
        renderer_ = nullptr;
    }
    data_ = nullptr;
}

Status GameRuntime::start_game() {
    if (data_ == nullptr) {
        return Error::make(ErrorCode::InvalidFormat, "GameRuntime not initialized");
    }
    input_.clear_all();
    action_relative_ = false;
    return vm_.start_game();
}

void GameRuntime::on_room_loaded(std::int32_t room_index) {
    if (data_ == nullptr || room_index < 0 ||
        static_cast<std::size_t>(room_index) >= data_->rooms.size()) {
        return;
    }
    const RoomAsset& room = data_->rooms[static_cast<std::size_t>(room_index)];
    log_debug(
        "runtime",
        log_format(
            "Loaded room %d (%s) at frame %llu (instances=%zu)",
            room_index,
            room.name.c_str(),
            static_cast<unsigned long long>(vm_.frame_counter()),
            room.instances.size()));

    view_enabled_ = (room.flags & 1u) != 0u;
    view_current_ = 0;
    for (std::size_t i = 0; i < views_.size(); ++i) {
        ActiveView& av = views_[i];
        av = ActiveView{};
        if (i < room.views.size()) {
            const RoomView& rv = room.views[i];
            av.visible = rv.enabled;
            av.view_x = static_cast<double>(rv.view_x);
            av.view_y = static_cast<double>(rv.view_y);
            av.view_w = static_cast<double>(rv.view_w > 0 ? rv.view_w : static_cast<std::int32_t>(room.width));
            av.view_h = static_cast<double>(rv.view_h > 0 ? rv.view_h : static_cast<std::int32_t>(room.height));
            av.port_x = static_cast<double>(rv.port_x);
            av.port_y = static_cast<double>(rv.port_y);
            av.port_w = static_cast<double>(rv.port_w > 0 ? rv.port_w : static_cast<std::int32_t>(room.width));
            av.port_h = static_cast<double>(rv.port_h > 0 ? rv.port_h : static_cast<std::int32_t>(room.height));
            av.hborder = static_cast<double>(rv.border_x);
            av.vborder = static_cast<double>(rv.border_y);
            av.hspeed = static_cast<double>(rv.speed_x);
            av.vspeed = static_cast<double>(rv.speed_y);
            av.follow_object = rv.object_id;
        }
    }

    bg_color_ = room.bg_color & 0x00FFFFFFu;
    bg_show_color_ = room.draw_bg_color;
    for (std::size_t i = 0; i < backgrounds_.size(); ++i) {
        ActiveBackground& ab = backgrounds_[i];
        ab = ActiveBackground{};
        if (i < room.backgrounds.size()) {
            const RoomBackground& rb = room.backgrounds[i];
            ab.visible = rb.enabled;
            ab.foreground = rb.foreground;
            ab.index = rb.background_id;
            ab.x = static_cast<double>(rb.x);
            ab.y = static_cast<double>(rb.y);
            ab.tile_x = rb.tile_x;
            ab.tile_y = rb.tile_y;
            ab.hspeed = static_cast<double>(rb.speed_x);
            ab.vspeed = static_cast<double>(rb.speed_y);
            ab.stretch = rb.stretch;
            ab.alpha = 1.0;
        }
    }

    if (!room.caption.empty()) {
        set_room_caption(room.caption);
    } else if (room_caption_.empty() && !data_->gen8.display_name.empty()) {
        set_room_caption(data_->gen8.display_name);
    }
}

void GameRuntime::set_room_caption(std::string cap) {
    room_caption_ = std::move(cap);
    if (window_bridge_.set_caption) {
        window_bridge_.set_caption(room_caption_);
    }
}

std::int32_t GameRuntime::next_room_id() const {
    if (data_ == nullptr) return -1;
    const std::int32_t cur = vm_.current_room();
    const auto& order = data_->gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 0; i + 1u < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == cur) {
                return static_cast<std::int32_t>(order[i + 1u]);
            }
        }
        return -1;
    }
    return (cur + 1 < static_cast<std::int32_t>(data_->rooms.size())) ? (cur + 1) : -1;
}

std::int32_t GameRuntime::previous_room_id() const {
    if (data_ == nullptr) return -1;
    const std::int32_t cur = vm_.current_room();
    const auto& order = data_->gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 1; i < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == cur) {
                return static_cast<std::int32_t>(order[i - 1u]);
            }
        }
        return -1;
    }
    return (cur > 0) ? (cur - 1) : -1;
}

void GameRuntime::compute_app_surface_size(int& out_w, int& out_h) const noexcept {
    if (view_enabled_) {
        int max_x = 0;
        int max_y = 0;
        for (const ActiveView& v : views_) {
            if (v.visible) {
                max_x = std::max(max_x, static_cast<int>(std::lround(v.port_x + v.port_w)));
                max_y = std::max(max_y, static_cast<int>(std::lround(v.port_y + v.port_h)));
            }
        }
        if (max_x > 0 && max_y > 0) {
            out_w = max_x;
            out_h = max_y;
            return;
        }
    }
    out_w = std::max(1, static_cast<int>(std::lround(vm_.room_width())));
    out_h = std::max(1, static_cast<int>(std::lround(vm_.room_height())));
}

double GameRuntime::gui_width() const noexcept {
    if (gui_size_custom_) return gui_w_;
    int w = 0, h = 0;
    compute_app_surface_size(w, h);
    return static_cast<double>(w);
}

double GameRuntime::gui_height() const noexcept {
    if (gui_size_custom_) return gui_h_;
    int w = 0, h = 0;
    compute_app_surface_size(w, h);
    return static_cast<double>(h);
}

void GameRuntime::update_room_mouse_coords(int window_w, int window_h) {
    int app_w = 1, app_h = 1;
    compute_app_surface_size(app_w, app_h);

    PresentRect pr{0, 0, std::max(1, window_w), std::max(1, window_h)};
    if (renderer_ != nullptr && renderer_->last_present_rect().width > 0) {
        pr = renderer_->last_present_rect();
    }

    const double u = (static_cast<double>(input_.window_mouse_x()) - static_cast<double>(pr.x)) /
                     static_cast<double>(std::max(1, pr.width));
    const double v = (static_cast<double>(input_.window_mouse_y()) - static_cast<double>(pr.y)) /
                     static_cast<double>(std::max(1, pr.height));
    const double app_x = u * static_cast<double>(app_w);
    const double app_y = v * static_cast<double>(app_h);

    if (view_enabled_) {
        for (const ActiveView& av : views_) {
            if (av.visible &&
                app_x >= av.port_x && app_x < av.port_x + av.port_w &&
                app_y >= av.port_y && app_y < av.port_y + av.port_h) {
                const double rx = av.view_x + ((app_x - av.port_x) / std::max(1.0, av.port_w)) * av.view_w;
                const double ry = av.view_y + ((app_y - av.port_y) / std::max(1.0, av.port_h)) * av.view_h;
                input_.set_room_mouse(rx, ry);
                return;
            }
        }
        // Fallback to first visible view
        for (const ActiveView& av : views_) {
            if (av.visible) {
                const double rx = av.view_x + ((app_x - av.port_x) / std::max(1.0, av.port_w)) * av.view_w;
                const double ry = av.view_y + ((app_y - av.port_y) / std::max(1.0, av.port_h)) * av.view_h;
                input_.set_room_mouse(rx, ry);
                return;
            }
        }
    }

    input_.set_room_mouse(app_x, app_y);
}

// ---------------------------------------------------------------------------
// Draw State Mirroring
// ---------------------------------------------------------------------------

void GameRuntime::set_draw_font(std::int32_t f) {
    draw_font_ = f;
    if (renderer_ != nullptr) renderer_->set_font(f);
}
void GameRuntime::set_draw_color(std::uint32_t bgr) {
    draw_color_ = bgr & 0x00FFFFFFu;
    if (renderer_ != nullptr) renderer_->set_color(draw_color_);
}
void GameRuntime::set_draw_alpha(float a) {
    draw_alpha_ = a;
    if (renderer_ != nullptr) renderer_->set_alpha(a);
}
void GameRuntime::set_draw_halign(std::int32_t h) {
    draw_halign_ = h;
    if (renderer_ != nullptr) renderer_->set_halign(h);
}
void GameRuntime::set_draw_valign(std::int32_t v) {
    draw_valign_ = v;
    if (renderer_ != nullptr) renderer_->set_valign(v);
}

// ---------------------------------------------------------------------------
// Collision Engine
// ---------------------------------------------------------------------------

GameRuntime::BBox GameRuntime::compute_bbox(const InstanceObject& inst, double at_x, double at_y) const {
    BBox box{};
    const std::int32_t spr_id = (inst.mask_index >= 0) ? inst.mask_index : inst.sprite_index;
    if (data_ == nullptr || spr_id < 0 || static_cast<std::size_t>(spr_id) >= data_->sprites.size()) {
        return box;
    }
    const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(spr_id)];

    const double lx0 = static_cast<double>(spr.bbox_left - spr.origin_x) * inst.image_xscale;
    const double lx1 = static_cast<double>(spr.bbox_right + 1 - spr.origin_x) * inst.image_xscale;
    const double ly0 = static_cast<double>(spr.bbox_top - spr.origin_y) * inst.image_yscale;
    const double ly1 = static_cast<double>(spr.bbox_bottom + 1 - spr.origin_y) * inst.image_yscale;

    if (std::fabs(inst.image_angle) < 1e-4) {
        box.left = at_x + std::min(lx0, lx1);
        box.right = at_x + std::max(lx0, lx1);
        box.top = at_y + std::min(ly0, ly1);
        box.bottom = at_y + std::max(ly0, ly1);
        box.valid = true;
        return box;
    }

    const double rad = inst.image_angle * (kPi / 180.0);
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    const double xs[4] = {lx0, lx1, lx1, lx0};
    const double ys[4] = {ly0, ly0, ly1, ly1};
    double min_x = 1e30, max_x = -1e30, min_y = 1e30, max_y = -1e30;
    for (int i = 0; i < 4; ++i) {
        const double rx = at_x + xs[i] * c + ys[i] * s;
        const double ry = at_y - xs[i] * s + ys[i] * c;
        min_x = std::min(min_x, rx);
        max_x = std::max(max_x, rx);
        min_y = std::min(min_y, ry);
        max_y = std::max(max_y, ry);
    }
    box.left = min_x;
    box.right = max_x;
    box.top = min_y;
    box.bottom = max_y;
    box.valid = true;
    return box;
}

bool GameRuntime::bboxes_overlap(const BBox& a, const BBox& b) const noexcept {
    if (!a.valid || !b.valid) return false;
    return (a.left < b.right) && (a.right > b.left) && (a.top < b.bottom) && (a.bottom > b.top);
}

bool GameRuntime::point_in_bbox(double px, double py, const BBox& b) const noexcept {
    if (!b.valid) return false;
    return (px >= b.left) && (px < b.right) && (py >= b.top) && (py < b.bottom);
}

bool GameRuntime::circle_overlaps_bbox(double cx, double cy, double r, const BBox& b) const noexcept {
    if (!b.valid) return false;
    const double closest_x = std::clamp(cx, b.left, b.right);
    const double closest_y = std::clamp(cy, b.top, b.bottom);
    const double dx = cx - closest_x;
    const double dy = cy - closest_y;
    return (dx * dx + dy * dy) <= (r * r);
}

bool GameRuntime::line_overlaps_bbox(double x1, double y1, double x2, double y2, const BBox& b) const noexcept {
    if (!b.valid) return false;
    // Liang-Barsky slab intersection test
    const double dx = x2 - x1;
    const double dy = y2 - y1;
    double t0 = 0.0;
    double t1 = 1.0;

    auto clip = [&](double p, double q) -> bool {
        if (std::fabs(p) < 1e-12) {
            return q >= 0.0;
        }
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

    return clip(-dx, x1 - b.left) &&
           clip(dx, b.right - x1) &&
           clip(-dy, y1 - b.top) &&
           clip(dy, b.bottom - y1);
}

bool GameRuntime::matches_object_filter(const InstanceObject& inst, std::int32_t obj_or_inst) const {
    if (!inst.active || inst.destroyed) return false;
    if (obj_or_inst == -3) return true; // all
    if (obj_or_inst == -4) return false; // noone
    if (obj_or_inst >= 100000) return inst.instance_id == obj_or_inst;
    if (obj_or_inst >= 0) return vm_.is_object_or_ancestor(inst.object_index, obj_or_inst);
    return false;
}

InstanceObject* GameRuntime::instance_place_at(
    const InstanceObject& self,
    double x,
    double y,
    std::int32_t target,
    bool solid_only) const {
    const BBox self_box = compute_bbox(self, x, y);
    if (!self_box.valid) return nullptr;

    for (const auto& inst : vm_.instances()) {
        if (!inst || inst.get() == &self || !inst->active || inst->destroyed) continue;
        if (solid_only && !inst->solid) continue;
        if (!matches_object_filter(*inst, target)) continue;
        if (bboxes_overlap(self_box, compute_bbox(*inst, inst->x, inst->y))) {
            return inst.get();
        }
    }
    return nullptr;
}

InstanceObject* GameRuntime::instance_at_point(
    double x,
    double y,
    std::int32_t target,
    const InstanceObject* ignore) const {
    for (const auto& inst : vm_.instances()) {
        if (!inst || inst.get() == ignore || !inst->active || inst->destroyed) continue;
        if (!matches_object_filter(*inst, target)) continue;
        if (point_in_bbox(x, y, compute_bbox(*inst, inst->x, inst->y))) {
            return inst.get();
        }
    }
    return nullptr;
}

InstanceObject* GameRuntime::collision_rect(
    double x1,
    double y1,
    double x2,
    double y2,
    std::int32_t target,
    const InstanceObject* ignore) const {
    BBox rbox{std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2), true};
    for (const auto& inst : vm_.instances()) {
        if (!inst || inst.get() == ignore || !inst->active || inst->destroyed) continue;
        if (!matches_object_filter(*inst, target)) continue;
        if (bboxes_overlap(rbox, compute_bbox(*inst, inst->x, inst->y))) {
            return inst.get();
        }
    }
    return nullptr;
}

InstanceObject* GameRuntime::collision_circle(
    double cx,
    double cy,
    double rad,
    std::int32_t target,
    const InstanceObject* ignore) const {
    for (const auto& inst : vm_.instances()) {
        if (!inst || inst.get() == ignore || !inst->active || inst->destroyed) continue;
        if (!matches_object_filter(*inst, target)) continue;
        if (circle_overlaps_bbox(cx, cy, rad, compute_bbox(*inst, inst->x, inst->y))) {
            return inst.get();
        }
    }
    return nullptr;
}

InstanceObject* GameRuntime::collision_line(
    double x1,
    double y1,
    double x2,
    double y2,
    std::int32_t target,
    const InstanceObject* ignore) const {
    for (const auto& inst : vm_.instances()) {
        if (!inst || inst.get() == ignore || !inst->active || inst->destroyed) continue;
        if (!matches_object_filter(*inst, target)) continue;
        if (line_overlaps_bbox(x1, y1, x2, y2, compute_bbox(*inst, inst->x, inst->y))) {
            return inst.get();
        }
    }
    return nullptr;
}

void GameRuntime::move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) {
    const double rad = dir_deg * (kPi / 180.0);
    const double dx = std::cos(rad);
    const double dy = -std::sin(rad);
    const int limit = (max_dist <= 0.0) ? 1000 : static_cast<int>(std::floor(max_dist));

    // If already colliding, do not move
    if (instance_place_at(inst, inst.x, inst.y, -3, solid_only) != nullptr) {
        return;
    }

    double cur_x = inst.x;
    double cur_y = inst.y;
    for (int step = 1; step <= limit; ++step) {
        const double nx = inst.x + dx * static_cast<double>(step);
        const double ny = inst.y + dy * static_cast<double>(step);
        if (instance_place_at(inst, nx, ny, -3, solid_only) != nullptr) {
            break;
        }
        cur_x = nx;
        cur_y = ny;
    }
    inst.x = cur_x;
    inst.y = cur_y;
}

void GameRuntime::move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) {
    const double rad = dir_deg * (kPi / 180.0);
    const double dx = std::cos(rad);
    const double dy = -std::sin(rad);
    const int limit = (max_dist <= 0.0) ? 1000 : static_cast<int>(std::floor(max_dist));

    if (instance_place_at(inst, inst.x, inst.y, -3, solid_only) == nullptr) {
        return;
    }
    for (int step = 1; step <= limit; ++step) {
        const double nx = inst.x + dx * static_cast<double>(step);
        const double ny = inst.y + dy * static_cast<double>(step);
        if (instance_place_at(inst, nx, ny, -3, solid_only) == nullptr) {
            inst.x = nx;
            inst.y = ny;
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Frame Simulation (Canonical GameMaker Event Order)
// ---------------------------------------------------------------------------

Status GameRuntime::dispatch_keyboard_events() {
    // KeyPress events (Event 9)
    const auto& pressed = input_.frame_keys_pressed();
    if (!pressed.empty()) {
        for (std::int32_t vk : pressed) {
            if (const Status s = vm_.perform_event_all(kEvKeyPress, vk); !s) return s;
        }
        if (const Status s = vm_.perform_event_all(kEvKeyPress, kVkAnyKey); !s) return s;
    }

    // KeyRelease events (Event 10)
    const auto& released = input_.frame_keys_released();
    if (!released.empty()) {
        for (std::int32_t vk : released) {
            if (const Status s = vm_.perform_event_all(kEvKeyRelease, vk); !s) return s;
        }
        if (const Status s = vm_.perform_event_all(kEvKeyRelease, kVkAnyKey); !s) return s;
    }

    // Keyboard held events (Event 5)
    bool any_down = false;
    for (std::int32_t vk = 2; vk < static_cast<std::int32_t>(InputState::kMaxKeys); ++vk) {
        if (input_.key_down(vk)) {
            any_down = true;
            if (const Status s = vm_.perform_event_all(kEvKeyboard, vk); !s) return s;
        }
    }
    if (any_down) {
        if (const Status s = vm_.perform_event_all(kEvKeyboard, kVkAnyKey); !s) return s;
    } else {
        if (const Status s = vm_.perform_event_all(kEvKeyboard, kVkNoKey); !s) return s;
    }
    return Status::ok_result();
}

Status GameRuntime::dispatch_mouse_events() {
    const double mx = input_.room_mouse_x();
    const double my = input_.room_mouse_y();

    // Global mouse events (subtypes 50..58)
    if (input_.mouse_down(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 50); !s) return s; }
    if (input_.mouse_down(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 51); !s) return s; }
    if (input_.mouse_down(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 52); !s) return s; }
    if (input_.mouse_pressed(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 53); !s) return s; }
    if (input_.mouse_pressed(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 54); !s) return s; }
    if (input_.mouse_pressed(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 55); !s) return s; }
    if (input_.mouse_released(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 56); !s) return s; }
    if (input_.mouse_released(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 57); !s) return s; }
    if (input_.mouse_released(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 58); !s) return s; }
    if (input_.mouse_wheel_up()) { if (const Status s = vm_.perform_event_all(kEvMouse, 60); !s) return s; }
    if (input_.mouse_wheel_down()) { if (const Status s = vm_.perform_event_all(kEvMouse, 61); !s) return s; }

    // Per-instance mouse events (0..2 down, 4..6 pressed, 7..9 released, 10 enter, 11 leave)
    std::vector<InstanceObject*> snapshot;
    snapshot.reserve(vm_.instances().size());
    for (const auto& inst : vm_.instances()) {
        if (inst && inst->active && !inst->destroyed) {
            snapshot.push_back(inst.get());
        }
    }

    for (InstanceObject* inst : snapshot) {
        if (inst->destroyed) continue;
        const bool over = point_in_bbox(mx, my, compute_bbox(*inst, inst->x, inst->y));
        if (over && !inst->mouse_hovering) {
            inst->mouse_hovering = true;
            if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 10); !s) return s;
        } else if (!over && inst->mouse_hovering) {
            inst->mouse_hovering = false;
            if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 11); !s) return s;
        }
        if (over && !inst->destroyed) {
            if (input_.mouse_down(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 0); !s) return s; }
            if (input_.mouse_down(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 1); !s) return s; }
            if (input_.mouse_down(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 2); !s) return s; }
            if (input_.mouse_pressed(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 4); !s) return s; }
            if (input_.mouse_pressed(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 5); !s) return s; }
            if (input_.mouse_pressed(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 6); !s) return s; }
            if (input_.mouse_released(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 7); !s) return s; }
            if (input_.mouse_released(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 8); !s) return s; }
            if (input_.mouse_released(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 9); !s) return s; }
        }
    }

    return Status::ok_result();
}

Status GameRuntime::dispatch_step_collisions() {
    if (data_ == nullptr) return Status::ok_result();

    std::vector<InstanceObject*> snapshot;
    snapshot.reserve(vm_.instances().size());
    for (const auto& inst : vm_.instances()) {
        if (inst && inst->active && !inst->destroyed) {
            snapshot.push_back(inst.get());
        }
    }

    for (InstanceObject* inst : snapshot) {
        if (inst->destroyed || inst->object_index < 0 ||
            static_cast<std::size_t>(inst->object_index) >= data_->objects.size()) {
            continue;
        }

        std::vector<std::int32_t> target_objs;
        std::int32_t cur = inst->object_index;
        int depth = 0;
        while (cur >= 0 && static_cast<std::size_t>(cur) < data_->objects.size() && depth < 64) {
            const ObjectAsset& oa = data_->objects[static_cast<std::size_t>(cur)];
            if (static_cast<std::size_t>(kEvCollision) < oa.events.size()) {
                for (const EventEntry& ev : oa.events[static_cast<std::size_t>(kEvCollision)]) {
                    const std::int32_t st = static_cast<std::int32_t>(ev.subtype);
                    if (std::find(target_objs.begin(), target_objs.end(), st) == target_objs.end()) {
                        target_objs.push_back(st);
                    }
                }
            }
            cur = oa.parent_id;
            ++depth;
        }
        if (target_objs.empty()) continue;
        std::sort(target_objs.begin(), target_objs.end());

        for (std::int32_t target_obj : target_objs) {
            for (InstanceObject* other : snapshot) {
                if (inst->destroyed) break;
                if (other == inst || other->destroyed) continue;
                if (!vm_.is_object_or_ancestor(other->object_index, target_obj)) continue;
                if (bboxes_overlap(compute_bbox(*inst, inst->x, inst->y), compute_bbox(*other, other->x, other->y))) {
                    if (other->solid) {
                        inst->x = inst->xprevious;
                        inst->y = inst->yprevious;
                    }
                    if (const Status s = vm_.perform_event_on_instance(inst, other, kEvCollision, target_obj); !s) {
                        return s;
                    }
                }
            }
        }
    }
    return Status::ok_result();
}

void GameRuntime::update_views() {
    if (!view_enabled_) return;
    const double rw = vm_.room_width();
    const double rh = vm_.room_height();

    for (ActiveView& v : views_) {
        if (!v.visible || v.follow_object < 0) continue;
        InstanceObject* target = vm_.find_first_instance_of(v.follow_object);
        if (target == nullptr) continue;

        double dest_x = v.view_x;
        double dest_y = v.view_y;

        if (target->x < v.view_x + v.hborder) {
            dest_x = target->x - v.hborder;
        } else if (target->x > v.view_x + v.view_w - v.hborder) {
            dest_x = target->x - (v.view_w - v.hborder);
        }
        if (target->y < v.view_y + v.vborder) {
            dest_y = target->y - v.vborder;
        } else if (target->y > v.view_y + v.view_h - v.vborder) {
            dest_y = target->y - (v.view_h - v.vborder);
        }

        dest_x = std::clamp(dest_x, 0.0, std::max(0.0, rw - v.view_w));
        dest_y = std::clamp(dest_y, 0.0, std::max(0.0, rh - v.view_h));

        if (v.hspeed >= 0.0) {
            const double diff = dest_x - v.view_x;
            v.view_x += std::clamp(diff, -v.hspeed, v.hspeed);
        } else {
            v.view_x = dest_x;
        }
        if (v.vspeed >= 0.0) {
            const double diff = dest_y - v.view_y;
            v.view_y += std::clamp(diff, -v.vspeed, v.vspeed);
        } else {
            v.view_y = dest_y;
        }
    }
}

void GameRuntime::update_backgrounds() {
    for (ActiveBackground& bg : backgrounds_) {
        if (bg.visible) {
            bg.x += bg.hspeed;
            bg.y += bg.vspeed;
        }
    }
}

Status GameRuntime::step_frame(double dt_seconds) {
    if (vm_.is_game_ended()) {
        return end_game();
    }

    input_.begin_frame();
    vm_.advance_frame_counter();

    for (const auto& inst : vm_.instances()) {
        if (inst && inst->active && !inst->destroyed) {
            inst->xprevious = inst->x;
            inst->yprevious = inst->y;
        }
    }

    // 1. Begin Step
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepBegin); !s) return s;

    // 2. Alarms
    {
        std::vector<InstanceObject*> snapshot;
        snapshot.reserve(vm_.instances().size());
        for (const auto& inst : vm_.instances()) {
            if (inst && inst->active && !inst->destroyed) snapshot.push_back(inst.get());
        }
        for (InstanceObject* inst : snapshot) {
            if (inst->destroyed) continue;
            for (std::size_t a = 0; a < inst->alarm.size(); ++a) {
                if (inst->alarm[a] >= 0.0) {
                    inst->alarm[a] -= 1.0;
                    if (inst->alarm[a] <= 0.0) {
                        inst->alarm[a] = -1.0;
                        if (const Status s = vm_.perform_event_on_instance(
                                inst, inst, kEvAlarm, static_cast<std::int32_t>(a));
                            !s) {
                            return s;
                        }
                    }
                }
            }
        }
    }

    // 3. Keyboard & Mouse events
    if (const Status s = dispatch_keyboard_events(); !s) return s;
    if (const Status s = dispatch_mouse_events(); !s) return s;

    // 4. Normal Step
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepNormal); !s) return s;

    // 5. Built-in instance motion integration
    for (const auto& inst : vm_.instances()) {
        if (!inst || !inst->active || inst->destroyed) continue;
        if (inst->friction != 0.0 && inst->speed != 0.0) {
            const double ns = (std::fabs(inst->speed) <= inst->friction)
                ? 0.0
                : (inst->speed - std::copysign(inst->friction, inst->speed));
            inst->speed = ns;
            const double rad = inst->direction * (kPi / 180.0);
            inst->hspeed = inst->speed * std::cos(rad);
            inst->vspeed = -inst->speed * std::sin(rad);
        }
        if (inst->gravity != 0.0) {
            const double rad = inst->gravity_direction * (kPi / 180.0);
            inst->hspeed += inst->gravity * std::cos(rad);
            inst->vspeed -= inst->gravity * std::sin(rad);
            inst->speed = std::hypot(inst->hspeed, inst->vspeed);
            if (inst->speed > 0.0) {
                double deg = std::atan2(-inst->vspeed, inst->hspeed) * (180.0 / kPi);
                if (deg < 0.0) deg += 360.0;
                inst->direction = deg;
            }
        }
        inst->x += inst->hspeed;
        inst->y += inst->vspeed;
    }

    // 6. Collisions & Outside Room / Intersect Boundary
    if (const Status s = dispatch_step_collisions(); !s) return s;
    {
        const double rw = vm_.room_width();
        const double rh = vm_.room_height();
        std::vector<InstanceObject*> snapshot;
        snapshot.reserve(vm_.instances().size());
        for (const auto& inst : vm_.instances()) {
            if (inst && inst->active && !inst->destroyed) snapshot.push_back(inst.get());
        }
        for (InstanceObject* inst : snapshot) {
            if (inst->destroyed) continue;
            const BBox box = compute_bbox(*inst, inst->x, inst->y);
            if (box.valid) {
                if (box.right < 0.0 || box.left > rw || box.bottom < 0.0 || box.top > rh) {
                    if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherOutsideRoom); !s) return s;
                } else if (box.left < 0.0 || box.right > rw || box.top < 0.0 || box.bottom > rh) {
                    if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherIntersectBoundary); !s) return s;
                }
            }
        }
    }

    // 7. End Step
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepEnd); !s) return s;

    // 8. Sprite animation advancement + Animation End event
    {
        std::vector<InstanceObject*> snapshot;
        snapshot.reserve(vm_.instances().size());
        for (const auto& inst : vm_.instances()) {
            if (inst && inst->active && !inst->destroyed) snapshot.push_back(inst.get());
        }
        for (InstanceObject* inst : snapshot) {
            if (inst->destroyed || inst->image_speed == 0.0 || inst->sprite_index < 0 ||
                static_cast<std::size_t>(inst->sprite_index) >= data_->sprites.size()) {
                continue;
            }
            const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(inst->sprite_index)];
            const std::size_t num_frames = spr.frame_tpag_indices.size();
            if (num_frames == 0u) continue;
            const double prev = inst->image_index;
            double step = inst->image_speed;
            if (data_->profile.is_gms2 && spr.is_special) {
                step *= spr.playback_speed;
                if (spr.playback_speed_type == 0u) step /= target_fps();
            }
            inst->image_index += step;
            const double nf = static_cast<double>(num_frames);
            if (inst->image_index >= nf || (prev >= 0.0 && inst->image_index < 0.0)) {
                inst->image_index = std::fmod(inst->image_index, nf);
                if (inst->image_index < 0.0) inst->image_index += nf;
                if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherAnimEnd); !s) return s;
            }
        }
    }

    // 9. Views, Backgrounds, Audio, GC, Room Transitions
    update_views();
    update_backgrounds();
    audio_.update(dt_seconds);
    vm_.flush_destroyed_instances();

    if (vm_.heap().should_collect()) {
        (void)vm_.collect_gc_cycles();
    }

    if (vm_.is_game_ended()) return end_game();
    if (vm_.consume_game_restart()) {
        audio_.stop_all();
        return start_game();
    }

    const std::int32_t next_room = vm_.consume_pending_room_goto();
    if (next_room >= 0 && !vm_.is_game_ended()) {
        return vm_.load_room(next_room);
    }

    return Status::ok_result();
}

// ---------------------------------------------------------------------------
// 2D Render Pipeline (Views, Backgrounds, Layers, Depth-Sorted Instances, GUI)
// ---------------------------------------------------------------------------

void GameRuntime::draw_instance_self(const InstanceObject& inst) {
    if (renderer_ == nullptr || !inst.visible || inst.sprite_index < 0) return;
    renderer_->draw_sprite(
        inst.sprite_index,
        static_cast<std::int32_t>(std::floor(inst.image_index)),
        static_cast<float>(inst.x),
        static_cast<float>(inst.y),
        static_cast<float>(inst.image_xscale),
        static_cast<float>(inst.image_yscale),
        static_cast<float>(inst.image_angle),
        inst.image_blend,
        static_cast<float>(inst.image_alpha));
}

void GameRuntime::render_gms2_layer(const RoomLayer& layer, float vx, float vy, float vw, float vh) {
    if (!layer.visible || renderer_ == nullptr) return;
    switch (layer.type) {
        case RoomLayerType::Background: {
            const float alpha = static_cast<float>((layer.bg_color >> 24u) & 0xFFu) / 255.0f;
            const std::uint32_t bgr = layer.bg_color & 0x00FFFFFFu;
            if (layer.bg_sprite_index >= 0) {
                if (layer.bg_stretch) {
                    renderer_->draw_sprite_stretched(
                        layer.bg_sprite_index, static_cast<std::int32_t>(layer.bg_first_frame),
                        vx, vy, vw, vh, bgr, alpha);
                } else if (layer.bg_h_tiled || layer.bg_v_tiled) {
                    renderer_->draw_sprite_tiled(
                        layer.bg_sprite_index, static_cast<std::int32_t>(layer.bg_first_frame),
                        layer.x_offset, layer.y_offset, 1.0f, 1.0f, bgr, alpha, vx, vy, vw, vh);
                } else {
                    renderer_->draw_sprite(
                        layer.bg_sprite_index, static_cast<std::int32_t>(layer.bg_first_frame),
                        layer.x_offset, layer.y_offset, 1.0f, 1.0f, 0.0f, bgr, alpha);
                }
            } else {
                renderer_->draw_rectangle(vx, vy, vx + vw, vy + vh, false, bgr, bgr, bgr, bgr, alpha);
            }
            break;
        }
        case RoomLayerType::Asset: {
            for (const RoomTile& rt : layer.asset_tiles) {
                renderer_->draw_room_tile(rt);
            }
            for (const LayerSpriteAsset& ls : layer.asset_sprites) {
                const float alpha = static_cast<float>((ls.color >> 24u) & 0xFFu) / 255.0f;
                renderer_->draw_sprite(
                    ls.sprite_index,
                    static_cast<std::int32_t>(ls.frame_index),
                    static_cast<float>(ls.x) + layer.x_offset,
                    static_cast<float>(ls.y) + layer.y_offset,
                    ls.scale_x,
                    ls.scale_y,
                    ls.rotation,
                    ls.color & 0x00FFFFFFu,
                    alpha);
            }
            break;
        }
        case RoomLayerType::Tile: {
            if (layer.tile_background_id < 0 ||
                static_cast<std::size_t>(layer.tile_background_id) >= data_->backgrounds.size()) {
                break;
            }
            const BackgroundAsset& bg = data_->backgrounds[static_cast<std::size_t>(layer.tile_background_id)];
            if (bg.tile_width == 0u || bg.tile_height == 0u || bg.tile_columns == 0u) break;
            for (std::uint32_t ty = 0; ty < layer.tile_map_height; ++ty) {
                for (std::uint32_t tx = 0; tx < layer.tile_map_width; ++tx) {
                    const std::size_t idx = static_cast<std::size_t>(ty) * layer.tile_map_width + tx;
                    if (idx >= layer.tile_data.size()) break;
                    const std::uint32_t raw = layer.tile_data[idx];
                    const std::uint32_t tile_id = raw & 0x0007FFFFu;
                    if (tile_id == 0u) continue;
                    const std::uint32_t col = tile_id % bg.tile_columns;
                    const std::uint32_t row = tile_id / bg.tile_columns;
                    RoomTile rt{};
                    rt.asset_id = layer.tile_background_id;
                    rt.x = static_cast<std::int32_t>(tx * bg.tile_width) + static_cast<std::int32_t>(layer.x_offset);
                    rt.y = static_cast<std::int32_t>(ty * bg.tile_height) + static_cast<std::int32_t>(layer.y_offset);
                    rt.src_x = static_cast<std::int32_t>(bg.border_x + col * (bg.tile_width + 2u * bg.border_x));
                    rt.src_y = static_cast<std::int32_t>(bg.border_y + row * (bg.tile_height + 2u * bg.border_y));
                    rt.width = static_cast<std::int32_t>(bg.tile_width);
                    rt.height = static_cast<std::int32_t>(bg.tile_height);
                    rt.scale_x = 1.0f;
                    rt.scale_y = 1.0f;
                    rt.color = 0xFFFFFFFFu;
                    renderer_->draw_room_tile(rt);
                }
            }
            break;
        }
        default:
            break;
    }
}

void GameRuntime::render_room_pass(float vx, float vy, float vw, float vh) {
    if (renderer_ == nullptr || data_ == nullptr) return;
    const std::int32_t ridx = vm_.current_room();
    const RoomAsset* room = (ridx >= 0 && static_cast<std::size_t>(ridx) < data_->rooms.size())
        ? &data_->rooms[static_cast<std::size_t>(ridx)] : nullptr;

    // 1. Background color clear
    if (bg_show_color_) {
        renderer_->clear_color(bg_color_, 1.0f);
    }

    // 2. Non-foreground GMS1 room backgrounds
    for (const ActiveBackground& bg : backgrounds_) {
        if (bg.visible && !bg.foreground && bg.index >= 0) {
            renderer_->draw_background(
                bg.index,
                static_cast<float>(bg.x),
                static_cast<float>(bg.y),
                bg.tile_x,
                bg.tile_y,
                bg.stretch,
                vx, vy, vw, vh,
                0xFFFFFFu,
                static_cast<float>(bg.alpha));
        }
    }

    // 3. Build depth-sorted draw list combining GMS2 layers, GMS1 tiles, and active visible instances.
    struct DrawItem {
        double depth = 0.0;
        std::size_t order = 0;
        std::uint8_t kind = 0; // 0=layer, 1=tile, 2=instance
        const void* ptr = nullptr;
    };
    std::vector<DrawItem> items;
    std::size_t order = 0;

    if (room != nullptr) {
        for (const RoomLayer& layer : room->layers) {
            if (layer.visible && layer.type != RoomLayerType::Instance && layer.type != RoomLayerType::Path) {
                items.push_back(DrawItem{static_cast<double>(layer.depth), order++, 0u, &layer});
            }
        }
        for (const RoomTile& tile : room->tiles) {
            items.push_back(DrawItem{static_cast<double>(tile.depth), order++, 1u, &tile});
        }
    }

    for (const auto& inst : vm_.instances()) {
        if (inst && inst->active && !inst->destroyed && inst->visible) {
            items.push_back(DrawItem{inst->depth, order++, 2u, inst.get()});
        }
    }

    // Higher depth renders first (further behind); equal depth preserves creation order.
    std::stable_sort(items.begin(), items.end(), [](const DrawItem& a, const DrawItem& b) {
        if (a.depth != b.depth) return a.depth > b.depth;
        return a.order < b.order;
    });

    // Draw Begin
    (void)vm_.perform_event_all(kEvDraw, kEvDrawBegin);

    for (const DrawItem& it : items) {
        if (it.kind == 0u) {
            render_gms2_layer(*static_cast<const RoomLayer*>(it.ptr), vx, vy, vw, vh);
        } else if (it.kind == 1u) {
            renderer_->draw_room_tile(*static_cast<const RoomTile*>(it.ptr));
        } else {
            auto* inst = const_cast<InstanceObject*>(static_cast<const InstanceObject*>(it.ptr));
            if (inst->destroyed || !inst->visible) continue;
            if (vm_.has_event(inst->object_index, kEvDraw, kEvDrawNormal)) {
                (void)vm_.perform_event_on_instance(inst, inst, kEvDraw, kEvDrawNormal);
            } else {
                draw_instance_self(*inst);
            }
        }
    }

    // Draw End
    (void)vm_.perform_event_all(kEvDraw, kEvDrawEnd);

    // 4. Foreground GMS1 room backgrounds
    for (const ActiveBackground& bg : backgrounds_) {
        if (bg.visible && bg.foreground && bg.index >= 0) {
            renderer_->draw_background(
                bg.index,
                static_cast<float>(bg.x),
                static_cast<float>(bg.y),
                bg.tile_x,
                bg.tile_y,
                bg.stretch,
                vx, vy, vw, vh,
                0xFFFFFFu,
                static_cast<float>(bg.alpha));
        }
    }
}

void GameRuntime::render_frame(int window_width, int window_height) {
    if (renderer_ == nullptr || !renderer_->is_initialized()) {
        return;
    }

    int app_w = 640, app_h = 480;
    compute_app_surface_size(app_w, app_h);
    renderer_->begin_frame(app_w, app_h);
    renderer_->clear_color(bg_show_color_ ? bg_color_ : 0x000000u, 1.0f);

    if (view_enabled_) {
        bool any_view = false;
        for (std::size_t i = 0; i < views_.size(); ++i) {
            const ActiveView& v = views_[i];
            if (!v.visible) continue;
            any_view = true;
            view_current_ = static_cast<std::int32_t>(i);
            renderer_->begin_view(
                static_cast<float>(v.view_x),
                static_cast<float>(v.view_y),
                static_cast<float>(v.view_w),
                static_cast<float>(v.view_h),
                static_cast<int>(std::lround(v.port_x)),
                static_cast<int>(std::lround(v.port_y)),
                static_cast<int>(std::lround(v.port_w)),
                static_cast<int>(std::lround(v.port_h)));
            render_room_pass(
                static_cast<float>(v.view_x),
                static_cast<float>(v.view_y),
                static_cast<float>(v.view_w),
                static_cast<float>(v.view_h));
        }
        view_current_ = 0;
        if (!any_view) {
            const float rw = static_cast<float>(vm_.room_width());
            const float rh = static_cast<float>(vm_.room_height());
            renderer_->begin_view(0.0f, 0.0f, rw, rh, 0, 0, app_w, app_h);
            render_room_pass(0.0f, 0.0f, rw, rh);
        }
    } else {
        const float rw = static_cast<float>(vm_.room_width());
        const float rh = static_cast<float>(vm_.room_height());
        renderer_->begin_view(0.0f, 0.0f, rw, rh, 0, 0, app_w, app_h);
        render_room_pass(0.0f, 0.0f, rw, rh);
    }

    // Draw GUI pass
    renderer_->begin_gui(static_cast<float>(gui_width()), static_cast<float>(gui_height()));
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGuiBegin);
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGui);
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGuiEnd);

    renderer_->end_frame_and_present(window_width, window_height, true);
    update_room_mouse_coords(window_width, window_height);
}

// ---------------------------------------------------------------------------
// Extra Runtime Built-in Variables (Views, Backgrounds, Input)
// ---------------------------------------------------------------------------

bool GameRuntime::extra_builtin_read(
    void* ud,
    std::string_view name,
    YYObjectBase*,
    std::int32_t idx,
    RValue& out) {
    auto* rt = static_cast<GameRuntime*>(ud);
    if (rt == nullptr) return false;
    const std::size_t vi = (idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u;

    if (name == "view_enabled") { out = RValue::make_bool(rt->view_enabled_); return true; }
    if (name == "view_current") { out = RValue::make_real(static_cast<double>(rt->view_current_)); return true; }
    if (name == "view_visible") { out = RValue::make_bool(rt->views_[vi].visible); return true; }
    if (name == "view_xview") { out = RValue::make_real(rt->views_[vi].view_x); return true; }
    if (name == "view_yview") { out = RValue::make_real(rt->views_[vi].view_y); return true; }
    if (name == "view_wview") { out = RValue::make_real(rt->views_[vi].view_w); return true; }
    if (name == "view_hview") { out = RValue::make_real(rt->views_[vi].view_h); return true; }
    if (name == "view_xport") { out = RValue::make_real(rt->views_[vi].port_x); return true; }
    if (name == "view_yport") { out = RValue::make_real(rt->views_[vi].port_y); return true; }
    if (name == "view_wport") { out = RValue::make_real(rt->views_[vi].port_w); return true; }
    if (name == "view_hport") { out = RValue::make_real(rt->views_[vi].port_h); return true; }
    if (name == "view_hborder") { out = RValue::make_real(rt->views_[vi].hborder); return true; }
    if (name == "view_vborder") { out = RValue::make_real(rt->views_[vi].vborder); return true; }
    if (name == "view_hspeed") { out = RValue::make_real(rt->views_[vi].hspeed); return true; }
    if (name == "view_vspeed") { out = RValue::make_real(rt->views_[vi].vspeed); return true; }
    if (name == "view_object") { out = RValue::make_real(static_cast<double>(rt->views_[vi].follow_object)); return true; }

    if (name == "background_color" || name == "background_colour") {
        out = RValue::make_real(static_cast<double>(rt->bg_color_));
        return true;
    }
    if (name == "background_showcolor" || name == "background_showcolour") {
        out = RValue::make_bool(rt->bg_show_color_);
        return true;
    }
    if (name == "background_visible") { out = RValue::make_bool(rt->backgrounds_[vi].visible); return true; }
    if (name == "background_foreground") { out = RValue::make_bool(rt->backgrounds_[vi].foreground); return true; }
    if (name == "background_index") { out = RValue::make_real(static_cast<double>(rt->backgrounds_[vi].index)); return true; }
    if (name == "background_x") { out = RValue::make_real(rt->backgrounds_[vi].x); return true; }
    if (name == "background_y") { out = RValue::make_real(rt->backgrounds_[vi].y); return true; }
    if (name == "background_htiled") { out = RValue::make_bool(rt->backgrounds_[vi].tile_x); return true; }
    if (name == "background_vtiled") { out = RValue::make_bool(rt->backgrounds_[vi].tile_y); return true; }
    if (name == "background_hspeed") { out = RValue::make_real(rt->backgrounds_[vi].hspeed); return true; }
    if (name == "background_vspeed") { out = RValue::make_real(rt->backgrounds_[vi].vspeed); return true; }
    if (name == "background_alpha") { out = RValue::make_real(rt->backgrounds_[vi].alpha); return true; }

    if (name == "mouse_x") { out = RValue::make_real(rt->input_.room_mouse_x()); return true; }
    if (name == "mouse_y") { out = RValue::make_real(rt->input_.room_mouse_y()); return true; }
    if (name == "keyboard_key") { out = RValue::make_real(static_cast<double>(rt->input_.keyboard_key())); return true; }
    if (name == "keyboard_lastkey") { out = RValue::make_real(static_cast<double>(rt->input_.keyboard_lastkey())); return true; }
    if (name == "room_caption") { out = RValue::make_string(rt->room_caption_); return true; }

    return false;
}

bool GameRuntime::extra_builtin_write(
    void* ud,
    std::string_view name,
    YYObjectBase*,
    std::int32_t idx,
    const RValue& val) {
    auto* rt = static_cast<GameRuntime*>(ud);
    if (rt == nullptr) return false;
    const std::size_t vi = (idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u;

    if (name == "view_enabled") { rt->view_enabled_ = val.as_bool(); return true; }
    if (name == "view_visible") { rt->views_[vi].visible = val.as_bool(); return true; }
    if (name == "view_xview") { rt->views_[vi].view_x = val.as_real(); return true; }
    if (name == "view_yview") { rt->views_[vi].view_y = val.as_real(); return true; }
    if (name == "view_wview") { rt->views_[vi].view_w = val.as_real(); return true; }
    if (name == "view_hview") { rt->views_[vi].view_h = val.as_real(); return true; }
    if (name == "view_xport") { rt->views_[vi].port_x = val.as_real(); return true; }
    if (name == "view_yport") { rt->views_[vi].port_y = val.as_real(); return true; }
    if (name == "view_wport") { rt->views_[vi].port_w = val.as_real(); return true; }
    if (name == "view_hport") { rt->views_[vi].port_h = val.as_real(); return true; }
    if (name == "view_hborder") { rt->views_[vi].hborder = val.as_real(); return true; }
    if (name == "view_vborder") { rt->views_[vi].vborder = val.as_real(); return true; }
    if (name == "view_hspeed") { rt->views_[vi].hspeed = val.as_real(); return true; }
    if (name == "view_vspeed") { rt->views_[vi].vspeed = val.as_real(); return true; }
    if (name == "view_object") { rt->views_[vi].follow_object = val.as_int32(); return true; }

    if (name == "background_color" || name == "background_colour") {
        rt->bg_color_ = static_cast<std::uint32_t>(val.as_int32()) & 0x00FFFFFFu;
        return true;
    }
    if (name == "background_showcolor" || name == "background_showcolour") {
        rt->bg_show_color_ = val.as_bool();
        return true;
    }
    if (name == "background_visible") { rt->backgrounds_[vi].visible = val.as_bool(); return true; }
    if (name == "background_foreground") { rt->backgrounds_[vi].foreground = val.as_bool(); return true; }
    if (name == "background_index") { rt->backgrounds_[vi].index = val.as_int32(); return true; }
    if (name == "background_x") { rt->backgrounds_[vi].x = val.as_real(); return true; }
    if (name == "background_y") { rt->backgrounds_[vi].y = val.as_real(); return true; }
    if (name == "background_htiled") { rt->backgrounds_[vi].tile_x = val.as_bool(); return true; }
    if (name == "background_vtiled") { rt->backgrounds_[vi].tile_y = val.as_bool(); return true; }
    if (name == "background_hspeed") { rt->backgrounds_[vi].hspeed = val.as_real(); return true; }
    if (name == "background_vspeed") { rt->backgrounds_[vi].vspeed = val.as_real(); return true; }
    if (name == "background_alpha") { rt->backgrounds_[vi].alpha = val.as_real(); return true; }
    if (name == "room_caption") { rt->set_room_caption(val.to_gml_string()); return true; }

    return false;
}

} // namespace gms
