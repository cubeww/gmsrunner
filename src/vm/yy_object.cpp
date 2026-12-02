#include "vm/yy_object.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <utility>

namespace gms {

namespace {

// The v540 format writes variable IDs, not names. The native VARI linker
// numbers user variables starting at 100000, skipping these built-ins.
// This table is shared by the WAD 8–12 runners, including their physics API.
constexpr std::string_view kLegacyBuiltinNames[] = {
    "alarm", "argument", "argument0", "argument1",
    "argument10", "argument11", "argument12", "argument13",
    "argument14", "argument15", "argument2", "argument3",
    "argument4", "argument5", "argument6", "argument7",
    "argument8", "argument9", "argument_count", "argument_relative",
    "async_load", "background_alpha", "background_blend", "background_color",
    "background_foreground", "background_height", "background_hspeed", "background_htiled",
    "background_index", "background_showcolor", "background_visible", "background_vspeed",
    "background_vtiled", "background_width", "background_x", "background_xscale",
    "background_y", "background_yscale", "bbox_bottom", "bbox_left",
    "bbox_right", "bbox_top", "browser_height", "browser_width",
    "caption_health", "caption_lives", "caption_score", "current_day",
    "current_hour", "current_minute", "current_month", "current_second",
    "current_time", "current_weekday", "current_year", "cursor_sprite",
    "debug_mode", "delta_time", "depth", "direction",
    "display_aa", "error_last", "error_occurred", "event_action",
    "event_number", "event_object", "event_type", "fps",
    "friction", "game_guid", "game_id", "gamemaker_pro",
    "gamemaker_registered", "gravity", "gravity_direction", "health",
    "hspeed", "id", "image_alpha", "image_angle",
    "image_blend", "image_index", "image_number", "image_single",
    "image_speed", "image_xscale", "image_yscale", "instance_count",
    "instance_id", "keyboard_key", "keyboard_lastchar", "keyboard_lastkey",
    "keyboard_string", "lives", "mask_index", "mouse_button",
    "mouse_lastbutton", "mouse_x", "mouse_y", "object_index",
    "os_browser", "os_device", "os_type", "os_version",
    "path_endaction", "path_index", "path_orientation", "path_position",
    "path_positionprevious", "path_scale", "path_speed", "persistent",
    "phy_active", "phy_angular_velocity", "phy_bullet", "phy_col_normal_x",
    "phy_col_normal_y", "phy_collision_points", "phy_collision_x", "phy_collision_y",
    "phy_com_x", "phy_com_y", "phy_dynamic", "phy_fixed_rotation",
    "phy_inertia", "phy_kinematic", "phy_linear_velocity_x", "phy_linear_velocity_y",
    "phy_mass", "phy_position_x", "phy_position_y", "phy_rotation",
    "phy_sleeping", "phy_speed_x", "phy_speed_y", "program_directory",
    "room", "room_caption", "room_first", "room_height",
    "room_last", "room_persistent", "room_speed", "room_width",
    "score", "secure_mode", "show_health", "show_lives",
    "show_score", "solid", "speed", "sprite_height",
    "sprite_index", "sprite_width", "sprite_xoffset", "sprite_yoffset",
    "temp_directory", "timeline_index", "timeline_loop", "timeline_position",
    "timeline_running", "timeline_speed", "transition_kind", "transition_steps",
    "view_angle", "view_current", "view_enabled", "view_hborder",
    "view_hport", "view_hspeed", "view_hview", "view_object",
    "view_surface_id", "view_vborder", "view_visible", "view_vspeed",
    "view_wport", "view_wview", "view_xport", "view_xview",
    "view_yport", "view_yview", "visible", "vspeed",
    "webgl_enabled", "working_directory", "x", "xprevious",
    "xstart", "y", "yprevious", "ystart",
};

inline std::uint64_t gc_now_us() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

} // namespace

// ---------------------------------------------------------------------------
// YYObjectBase
// ---------------------------------------------------------------------------

YYObjectBase::YYObjectBase(ObjectKind kind, GcHeap* heap, bool pinned) noexcept
    : kind_(kind), heap_(heap), pinned_(pinned) {}

YYObjectBase::~YYObjectBase() {
    clear_references();
}

void YYObjectBase::release() noexcept {
    if (ref_count_ > 0u) {
        --ref_count_;
    }
    if (ref_count_ == 0u && !pinned_ && !gc_releasing) {
        gc_releasing = true;
        if (heap_ != nullptr) {
            heap_->untrack_object(this);
        }
        clear_references();
        delete this;
    }
}

void YYObjectBase::set_prototype(YYObjectBase* proto) noexcept {
    if (prototype_ == proto) {
        return;
    }
    if (proto != nullptr) {
        proto->add_ref();
        if (heap_ != nullptr && heap_->is_marking()) {
            heap_->write_barrier_object(proto);
        }
    }
    YYObjectBase* old = prototype_;
    prototype_ = proto;
    if (old != nullptr) {
        if (old->ref_count() > 1u && heap_ != nullptr && heap_->is_marking()) {
            heap_->write_barrier_object(old);
        }
        old->release();
    }
}

bool YYObjectBase::has_own_var_id(std::uint32_t var_id) const noexcept {
    if (var_id == kInvalidVarId) return false;
    return vars_.find(var_id) != vars_.end();
}

bool YYObjectBase::has_var_id(std::uint32_t var_id) const noexcept {
    if (var_id == kInvalidVarId) return false;
    const YYObjectBase* cur = this;
    int depth = 0;
    while (cur != nullptr && depth < 32) {
        if (cur->vars_.find(var_id) != cur->vars_.end()) {
            return true;
        }
        cur = cur->prototype_;
        ++depth;
    }
    return false;
}

const RValue* YYObjectBase::find_own_var_id(std::uint32_t var_id) const noexcept {
    if (var_id == kInvalidVarId) return nullptr;
    const auto it = vars_.find(var_id);
    return (it != vars_.end()) ? &it->second : nullptr;
}

const RValue* YYObjectBase::find_var_id(std::uint32_t var_id) const noexcept {
    if (var_id == kInvalidVarId) return nullptr;
    const YYObjectBase* cur = this;
    int depth = 0;
    while (cur != nullptr && depth < 32) {
        const auto it = cur->vars_.find(var_id);
        if (it != cur->vars_.end()) {
            return &it->second;
        }
        cur = cur->prototype_;
        ++depth;
    }
    return nullptr;
}

RValue* YYObjectBase::find_own_var_mut_id(std::uint32_t var_id) noexcept {
    if (var_id == kInvalidVarId) return nullptr;
    const auto it = vars_.find(var_id);
    return (it != vars_.end()) ? &it->second : nullptr;
}

RValue& YYObjectBase::get_or_create_var_id(std::uint32_t var_id) {
    const auto it = vars_.find(var_id);
    if (it != vars_.end()) {
        return it->second;
    }
    var_order_.push_back(var_id);
    auto [inserted, _] = vars_.emplace(var_id, RValue::make_undefined());
    return inserted->second;
}

void YYObjectBase::set_var_id(std::uint32_t var_id, RValue value) {
    const auto it = vars_.find(var_id);
    if (it != vars_.end()) {
        it->second = std::move(value);
        return;
    }
    var_order_.push_back(var_id);
    vars_.emplace(var_id, std::move(value));
}

bool YYObjectBase::remove_var_id(std::uint32_t var_id) {
    if (var_id == kInvalidVarId) return false;
    const auto it = vars_.find(var_id);
    if (it == vars_.end()) {
        return false;
    }
    vars_.erase(it);
    const auto oit = std::find(var_order_.begin(), var_order_.end(), var_id);
    if (oit != var_order_.end()) {
        var_order_.erase(oit);
    }
    return true;
}

bool YYObjectBase::has_own_var(std::string_view name) const {
    if (heap_ == nullptr) return false;
    return has_own_var_id(heap_->field_name_id(name, false));
}

bool YYObjectBase::has_var(std::string_view name) const {
    if (heap_ == nullptr) return false;
    return has_var_id(heap_->field_name_id(name, false));
}

const RValue* YYObjectBase::find_own_var(std::string_view name) const {
    if (heap_ == nullptr) return nullptr;
    return find_own_var_id(heap_->field_name_id(name, false));
}

const RValue* YYObjectBase::find_var(std::string_view name) const {
    if (heap_ == nullptr) return nullptr;
    return find_var_id(heap_->field_name_id(name, false));
}

RValue* YYObjectBase::find_own_var_mut(std::string_view name) {
    if (heap_ == nullptr) return nullptr;
    return find_own_var_mut_id(heap_->field_name_id(name, false));
}

RValue& YYObjectBase::get_or_create_var(std::string_view name) {
    const std::uint32_t id = (heap_ != nullptr) ? heap_->field_name_id(name, true) : 0u;
    return get_or_create_var_id(id);
}

void YYObjectBase::set_var(std::string_view name, RValue value) {
    const std::uint32_t id = (heap_ != nullptr) ? heap_->field_name_id(name, true) : 0u;
    set_var_id(id, std::move(value));
}

bool YYObjectBase::remove_var(std::string_view name) {
    if (heap_ == nullptr) return false;
    return remove_var_id(heap_->field_name_id(name, false));
}

std::vector<std::string> YYObjectBase::var_names() const {
    std::vector<std::string> out;
    if (heap_ == nullptr) return out;
    out.reserve(var_order_.size());
    for (std::uint32_t id : var_order_) {
        out.push_back(heap_->var_name_by_id(id));
    }
    return out;
}

void YYObjectBase::trace_references(GcHeap& heap) const {
    if (prototype_ != nullptr) {
        heap.mark_object(prototype_);
    }
    for (const auto& [_, val] : vars_) {
        heap.mark_value(&val);
    }
}

void YYObjectBase::clear_references() noexcept {
    if (prototype_ != nullptr) {
        YYObjectBase* p = prototype_;
        prototype_ = nullptr;
        p->release();
    }
    vars_.clear();
    var_order_.clear();
}

// ---------------------------------------------------------------------------
// MethodObject
// ---------------------------------------------------------------------------

MethodObject::~MethodObject() {
    clear_references();
}

void MethodObject::set_bound_self(YYObjectBase* self_obj) noexcept {
    if (bound_self_ == self_obj) {
        return;
    }
    if (self_obj != nullptr) {
        self_obj->add_ref();
        if (heap_ != nullptr && heap_->is_marking()) {
            heap_->write_barrier_object(self_obj);
        }
    }
    YYObjectBase* old = bound_self_;
    bound_self_ = self_obj;
    if (old != nullptr) {
        if (old->ref_count() > 1u && heap_ != nullptr && heap_->is_marking()) {
            heap_->write_barrier_object(old);
        }
        old->release();
    }
}

void MethodObject::trace_references(GcHeap& heap) const {
    YYObjectBase::trace_references(heap);
    if (bound_self_ != nullptr) {
        heap.mark_object(bound_self_);
    }
}

void MethodObject::clear_references() noexcept {
    if (bound_self_ != nullptr) {
        YYObjectBase* old = bound_self_;
        bound_self_ = nullptr;
        old->release();
    }
    YYObjectBase::clear_references();
}

void InstanceObject::adapt_speed() noexcept {
    constexpr double radians_per_degree = std::numbers::pi / 180.0;
    if (friction != 0.0 && speed != 0.0) {
        // Friction changes the magnitude while preserving the direction of travel.
        speed = speed > 0.0 ? std::max(0.0, speed - friction) : std::min(0.0, speed + friction);
        const double angle = direction * radians_per_degree;
        hspeed = speed * std::cos(angle);
        vspeed = -speed * std::sin(angle);
    }
    if (gravity != 0.0) {
        const double angle = gravity_direction * radians_per_degree;
        hspeed += gravity * std::cos(angle);
        vspeed -= gravity * std::sin(angle);
        speed = std::hypot(hspeed, vspeed);
        if (speed > 0.0) {
            direction = std::atan2(-vspeed, hspeed) / radians_per_degree;
            if (direction < 0.0) direction += 360.0;
        }
    }
}

// ---------------------------------------------------------------------------
// GcHeap (Generational, Incremental, Frame-Budgeted Cycle Collector)
// ---------------------------------------------------------------------------

GcHeap::~GcHeap() {
    shutting_down_ = true;
    gc_phase_ = GcPhase::Idle;
    obj_worklist_.clear();
    arr_worklist_.clear();

    // Pending nodes can own the last reference to a tracked node. Suppress
    // reference-count deletion across both sets before breaking either graph.
    for (YYObjectBase* obj : objects_) {
        obj->gc_releasing = true;
    }
    for (RefArray* arr : arrays_) {
        arr->gc_releasing = true;
    }
    for (std::size_t i = break_obj_idx_; i < pending_free_objs_.size(); ++i) {
        pending_free_objs_[i]->clear_references();
    }
    for (std::size_t i = break_arr_idx_; i < pending_free_arrs_.size(); ++i) {
        pending_free_arrs_[i]->elements.clear();
    }
    for (YYObjectBase* obj : objects_) {
        obj->clear_references();
    }
    for (RefArray* arr : arrays_) {
        arr->elements.clear();
    }
    for (std::size_t i = del_obj_idx_; i < pending_free_objs_.size(); ++i) {
        delete pending_free_objs_[i];
    }
    for (std::size_t i = del_arr_idx_; i < pending_free_arrs_.size(); ++i) {
        delete pending_free_arrs_[i];
    }
    for (YYObjectBase* obj : objects_) {
        delete obj;
    }
    for (RefArray* arr : arrays_) {
        delete arr;
    }
    objects_.clear();
    arrays_.clear();
    weak_refs_by_target_.clear();
    gen_counts_.fill(0u);
}

void GcHeap::track_object(YYObjectBase* obj) {
    obj->gc_index = objects_.size();
    obj->gc_worklist_idx = YYObjectBase::kNotInWorklist;
    obj->gc_gen = 0u;
    // Objects allocated during an active mark phase survive the in-flight cycle (born black).
    obj->gc_mark_epoch = (gc_phase_ == GcPhase::Marking) ? mark_epoch_ : 0u;
    objects_.push_back(obj);
    ++gen_counts_[0];
    ++allocs_since_gc_;
}

void GcHeap::track_array(RefArray* arr) {
    arr->gc_index = arrays_.size();
    arr->gc_worklist_idx = RefArray::kNotInWorklist;
    arr->gc_gen = 0u;
    arr->gc_mark_epoch = (gc_phase_ == GcPhase::Marking) ? mark_epoch_ : 0u;
    arrays_.push_back(arr);
    ++gen_counts_[0];
    ++allocs_since_gc_;
}

void GcHeap::untrack_object(YYObjectBase* obj) noexcept {
    if (shutting_down_ || obj == nullptr) {
        return;
    }
    // Invalidate any weak_ref pointing to obj
    if (const auto wit = weak_refs_by_target_.find(obj); wit != weak_refs_by_target_.end()) {
        for (StructObject* wr : wit->second) {
            if (wr != nullptr) wr->weak_target = nullptr;
        }
        weak_refs_by_target_.erase(wit);
    }
    // If obj itself is a weak_ref, unlink it from its target's list
    if (obj->object_kind() == ObjectKind::Struct) {
        auto* so = static_cast<StructObject*>(obj);
        if (so->is_weak_ref && so->weak_target != nullptr) {
            if (const auto tit = weak_refs_by_target_.find(so->weak_target); tit != weak_refs_by_target_.end()) {
                auto& vec = tit->second;
                vec.erase(std::remove(vec.begin(), vec.end(), so), vec.end());
                if (vec.empty()) weak_refs_by_target_.erase(tit);
            }
            so->weak_target = nullptr;
        }
    }
    if (obj->gc_worklist_idx != YYObjectBase::kNotInWorklist) {
        if (obj->gc_worklist_idx < obj_worklist_.size() &&
            obj_worklist_[obj->gc_worklist_idx] == obj) {
            obj_worklist_[obj->gc_worklist_idx] = nullptr;
        }
        obj->gc_worklist_idx = YYObjectBase::kNotInWorklist;
    }
    if (obj->gc_index >= objects_.size()) {
        return;
    }
    if (obj->gc_gen < kNumGenerations && gen_counts_[obj->gc_gen] > 0u) {
        --gen_counts_[obj->gc_gen];
    }
    const std::size_t idx = obj->gc_index;
    YYObjectBase* last = objects_.back();
    objects_[idx] = last;
    last->gc_index = idx;
    objects_.pop_back();
    obj->gc_index = static_cast<std::size_t>(-1);
}

void GcHeap::untrack_array(RefArray* arr) noexcept {
    if (shutting_down_ || arr == nullptr) {
        return;
    }
    if (arr->gc_worklist_idx != RefArray::kNotInWorklist) {
        if (arr->gc_worklist_idx < arr_worklist_.size() &&
            arr_worklist_[arr->gc_worklist_idx] == arr) {
            arr_worklist_[arr->gc_worklist_idx] = nullptr;
        }
        arr->gc_worklist_idx = RefArray::kNotInWorklist;
    }
    if (arr->gc_index >= arrays_.size()) {
        return;
    }
    if (arr->gc_gen < kNumGenerations && gen_counts_[arr->gc_gen] > 0u) {
        --gen_counts_[arr->gc_gen];
    }
    const std::size_t idx = arr->gc_index;
    RefArray* last = arrays_.back();
    arrays_[idx] = last;
    last->gc_index = idx;
    arrays_.pop_back();
    arr->gc_index = static_cast<std::size_t>(-1);
}

StructObject* GcHeap::alloc_struct() {
    auto* obj = new StructObject(this);
    track_object(obj);
    return obj;
}

StructObject* GcHeap::alloc_weak_ref(YYObjectBase* target) {
    auto* obj = alloc_struct();
    obj->is_weak_ref = true;
    obj->weak_target = target;
    if (target != nullptr) {
        weak_refs_by_target_[target].push_back(obj);
    }
    return obj;
}

InstanceObject* GcHeap::alloc_instance() {
    auto* obj = new InstanceObject(this);
    track_object(obj);
    obj->set_pinned(false);
    return obj;
}

MethodObject* GcHeap::alloc_method() {
    auto* obj = new MethodObject(this);
    track_object(obj);
    return obj;
}

StaticObject* GcHeap::alloc_static() {
    auto* obj = new StaticObject(this);
    track_object(obj);
    return obj;
}

RefArray* GcHeap::alloc_array(std::size_t initial_size, std::int64_t owner_id) {
    auto* arr = new RefArray();
    arr->heap = this;
    arr->owner_id = owner_id;
    if (initial_size > 0u) {
        arr->resize(initial_size);
    }
    track_array(arr);
    return arr;
}

RefArray* GcHeap::clone_array(const RefArray& src, std::int64_t new_owner_id) {
    auto* dst = alloc_array(0u, new_owner_id);
    dst->is_legacy_2d = src.is_legacy_2d;
    dst->elements = src.elements;
    return dst;
}

void GcHeap::mark_object(YYObjectBase* obj) noexcept {
    if (obj == nullptr || obj->gc_releasing || obj->gc_mark_epoch == mark_epoch_) {
        return;
    }
    obj->gc_mark_epoch = mark_epoch_;
    try {
        obj->gc_worklist_idx = obj_worklist_.size();
        obj_worklist_.push_back(obj);
    } catch (...) {
        obj->gc_worklist_idx = YYObjectBase::kNotInWorklist;
    }
}

void GcHeap::mark_array(RefArray* arr) noexcept {
    if (arr == nullptr || arr->gc_releasing || arr->gc_mark_epoch == mark_epoch_) {
        return;
    }
    arr->gc_mark_epoch = mark_epoch_;
    try {
        arr->gc_worklist_idx = arr_worklist_.size();
        arr_worklist_.push_back(arr);
    } catch (...) {
        arr->gc_worklist_idx = RefArray::kNotInWorklist;
    }
}

void GcHeap::mark_value(const RValue* rv) noexcept {
    if (rv == nullptr) return;
    if ((rv->kind == ValueKind::Object || rv->kind == ValueKind::Method) && rv->v.obj != nullptr) {
        mark_object(rv->v.obj);
    } else if (rv->kind == ValueKind::Array && rv->v.arr != nullptr) {
        mark_array(rv->v.arr);
    }
}

void GcHeap::mark_roots(const GcRoots& roots, bool include_older_generations) noexcept {
    for (YYObjectBase* obj : objects_) {
        if (obj->is_pinned() || (include_older_generations && obj->gc_gen > active_target_gen_)) {
            mark_object(obj);
        }
    }
    // Older nodes stay allocated throughout a minor collection, so all of
    // their outgoing references must survive, even from an unreachable cycle.
    if (include_older_generations) {
        for (RefArray* arr : arrays_) {
            if (arr->gc_gen > active_target_gen_) mark_array(arr);
        }
    }
    for (YYObjectBase* r : roots.objects) {
        mark_object(r);
    }
    for (const RValue* rv : roots.values) {
        mark_value(rv);
    }
}

void GcHeap::begin_cycle(const GcRoots& roots, bool force_full) {
    allocs_since_gc_ = 0u;
    synchronous_cycle_ = force_full;
    active_target_gen_ = force_full ? (kNumGenerations - 1u) : next_gen_to_collect_;
    force_full_gc_ = false;

    ++mark_epoch_;
    if (mark_epoch_ == 0u) {
        // Handle 32-bit epoch wraparound cleanly.
        for (YYObjectBase* obj : objects_) obj->gc_mark_epoch = 0u;
        for (RefArray* arr : arrays_) arr->gc_mark_epoch = 0u;
        for (YYObjectBase* r : roots.objects) {
            if (r != nullptr) r->gc_mark_epoch = 0u;
        }
        mark_epoch_ = 1u;
    }

    obj_worklist_.clear();
    arr_worklist_.clear();
    pending_free_objs_.clear();
    pending_free_arrs_.clear();
    break_obj_idx_ = 0u;
    break_arr_idx_ = 0u;
    del_obj_idx_ = 0u;
    del_arr_idx_ = 0u;

    cycle_touched_ = 0u;
    cycle_collected_ = 0u;
    cycle_traversal_us_ = 0u;
    cycle_collection_us_ = 0u;

    gc_phase_ = GcPhase::Marking;
    mark_roots(roots, active_target_gen_ < kNumGenerations - 1u);
}

void GcHeap::finish_marking_and_partition() {
    pending_free_objs_.clear();
    pending_free_arrs_.clear();

    // Partition live vs dead cyclic objects in generations <= active_target_gen_,
    // promoting survivors one generation up (WAD 17 generational promotion).
    for (YYObjectBase* obj : objects_) {
        if (obj->gc_mark_epoch == mark_epoch_) {
            if (obj->gc_gen <= active_target_gen_ && obj->gc_gen + 1u < kNumGenerations) {
                --gen_counts_[obj->gc_gen];
                ++obj->gc_gen;
                ++gen_counts_[obj->gc_gen];
            }
        } else if (!obj->is_pinned() && obj->gc_gen <= active_target_gen_) {
            obj->gc_releasing = true;
            pending_free_objs_.push_back(obj);
        }
    }

    for (RefArray* arr : arrays_) {
        if (arr->gc_mark_epoch == mark_epoch_) {
            if (arr->gc_gen <= active_target_gen_ && arr->gc_gen + 1u < kNumGenerations) {
                --gen_counts_[arr->gc_gen];
                ++arr->gc_gen;
                ++gen_counts_[arr->gc_gen];
            }
        } else if (arr->gc_gen <= active_target_gen_) {
            arr->gc_releasing = true;
            pending_free_arrs_.push_back(arr);
        }
    }

    for (YYObjectBase* obj : pending_free_objs_) {
        untrack_object(obj);
    }
    for (RefArray* arr : pending_free_arrs_) {
        untrack_array(arr);
    }

    cycle_collected_ = pending_free_objs_.size() + pending_free_arrs_.size();
    break_obj_idx_ = 0u;
    break_arr_idx_ = 0u;
    del_obj_idx_ = 0u;
    del_arr_idx_ = 0u;

    if (cycle_collected_ == 0u) {
        complete_cycle();
    } else {
        gc_phase_ = GcPhase::BreakingCycles;
    }
}

void GcHeap::complete_cycle() {
    pending_free_objs_.clear();
    pending_free_arrs_.clear();
    break_obj_idx_ = 0u;
    break_arr_idx_ = 0u;
    del_obj_idx_ = 0u;
    del_arr_idx_ = 0u;

    ++gc_frame_;
    last_stats_.did_gc = true;
    last_stats_.objects_touched = cycle_touched_;
    last_stats_.objects_collected = cycle_collected_;
    last_stats_.traversal_time_us = cycle_traversal_us_;
    last_stats_.collection_time_us = cycle_collection_us_;
    last_stats_.gc_frame = gc_frame_;
    last_stats_.generation_collected = static_cast<std::int32_t>(active_target_gen_);
    last_stats_.num_objects_in_generation = gen_counts_;

    // WAD 17-inspired generation escalation: escalate when current gen grew/reclaimed/exceeded
    // time threshold, otherwise return to gen 0 (with periodic promotion sweeps of older gens).
    if (cycle_collected_ > 0u ||
        gen_counts_[active_target_gen_] > 256u ||
        cycle_traversal_us_ > 500u) {
        next_gen_to_collect_ = (active_target_gen_ + 1u < kNumGenerations) ? (active_target_gen_ + 1u) : 0u;
    } else if (active_target_gen_ > 0u) {
        next_gen_to_collect_ = 0u;
    } else if ((gc_frame_ & 3u) == 0u &&
               (gen_counts_[1] + gen_counts_[2] + gen_counts_[3] + gen_counts_[4]) > 0u) {
        next_gen_to_collect_ = 1u;
    }

    synchronous_cycle_ = false;
    gc_phase_ = GcPhase::Idle;
}

GcHeap::GcStats GcHeap::stats() const noexcept {
    GcStats out = last_stats_;
    out.num_objects_in_generation = gen_counts_;
    return out;
}

std::size_t GcHeap::step_collect(const GcRoots& roots) {
    if (gc_phase_ == GcPhase::Idle) {
        if (!force_full_gc_ && (!gc_enabled_ || allocs_since_gc_ < gc_threshold_)) {
            return 0u;
        }
        begin_cycle(roots, force_full_gc_);
    } else if (force_full_gc_ && gc_phase_ == GcPhase::Marking) {
        // A minor mark treats excluded generations as roots. Restart marking
        // from the actual roots before collecting those generations as well.
        begin_cycle(roots, true);
    } else if (force_full_gc_) {
        // The sweep set is fixed. Finish it and leave the full mark queued.
        synchronous_cycle_ = true;
    }

    const std::uint64_t budget_us = (synchronous_cycle_ || target_frame_time_us_ == 0)
        ? std::numeric_limits<std::uint64_t>::max()
        : static_cast<std::uint64_t>(std::llabs(target_frame_time_us_));
    const std::uint64_t slice_start = gc_now_us();

    auto budget_exceeded = [&]() noexcept -> bool {
        return budget_us != std::numeric_limits<std::uint64_t>::max() &&
               (gc_now_us() - slice_start) >= budget_us;
    };

    if (gc_phase_ == GcPhase::Marking) {
        constexpr std::size_t kMarkChunk = 32u;
        while (!obj_worklist_.empty() || !arr_worklist_.empty()) {
            std::size_t steps = 0u;
            while (steps < kMarkChunk && !obj_worklist_.empty()) {
                YYObjectBase* obj = obj_worklist_.back();
                obj_worklist_.pop_back();
                if (obj == nullptr) continue;
                obj->gc_worklist_idx = YYObjectBase::kNotInWorklist;
                ++cycle_touched_;
                obj->trace_references(*this);
                ++steps;
            }
            while (steps < kMarkChunk && !arr_worklist_.empty()) {
                RefArray* arr = arr_worklist_.back();
                arr_worklist_.pop_back();
                if (arr == nullptr) continue;
                arr->gc_worklist_idx = RefArray::kNotInWorklist;
                ++cycle_touched_;
                for (const RValue& elem : arr->elements) {
                    mark_value(&elem);
                }
                ++steps;
            }
            if (budget_exceeded() && (!obj_worklist_.empty() || !arr_worklist_.empty())) {
                cycle_traversal_us_ += gc_now_us() - slice_start;
                return 0u;
            }
        }

        // Final root verification before sweeping to pick up any roots added between frame slices.
        mark_roots(roots, false);
        while (!obj_worklist_.empty() || !arr_worklist_.empty()) {
            std::size_t steps = 0u;
            while (steps < kMarkChunk && !obj_worklist_.empty()) {
                YYObjectBase* obj = obj_worklist_.back();
                obj_worklist_.pop_back();
                if (obj == nullptr) continue;
                obj->gc_worklist_idx = YYObjectBase::kNotInWorklist;
                ++cycle_touched_;
                obj->trace_references(*this);
                ++steps;
            }
            while (steps < kMarkChunk && !arr_worklist_.empty()) {
                RefArray* arr = arr_worklist_.back();
                arr_worklist_.pop_back();
                if (arr == nullptr) continue;
                arr->gc_worklist_idx = RefArray::kNotInWorklist;
                ++cycle_touched_;
                for (const RValue& elem : arr->elements) {
                    mark_value(&elem);
                }
                ++steps;
            }
            if (budget_exceeded() && (!obj_worklist_.empty() || !arr_worklist_.empty())) {
                cycle_traversal_us_ += gc_now_us() - slice_start;
                return 0u;
            }
        }

        cycle_traversal_us_ += gc_now_us() - slice_start;
        finish_marking_and_partition();
        if (gc_phase_ == GcPhase::Idle) {
            return cycle_collected_;
        }
        if (budget_exceeded()) {
            return 0u;
        }
    }

    const std::uint64_t sweep_start = gc_now_us();

    if (gc_phase_ == GcPhase::BreakingCycles) {
        constexpr std::size_t kBreakChunk = 32u;
        while (break_obj_idx_ < pending_free_objs_.size()) {
            const std::size_t end = std::min(break_obj_idx_ + kBreakChunk, pending_free_objs_.size());
            while (break_obj_idx_ < end) {
                pending_free_objs_[break_obj_idx_++]->clear_references();
            }
            if (budget_exceeded()) {
                cycle_collection_us_ += gc_now_us() - sweep_start;
                return 0u;
            }
        }
        while (break_arr_idx_ < pending_free_arrs_.size()) {
            const std::size_t end = std::min(break_arr_idx_ + kBreakChunk, pending_free_arrs_.size());
            while (break_arr_idx_ < end) {
                pending_free_arrs_[break_arr_idx_++]->elements.clear();
            }
            if (budget_exceeded()) {
                cycle_collection_us_ += gc_now_us() - sweep_start;
                return 0u;
            }
        }
        gc_phase_ = GcPhase::Deleting;
    }

    if (gc_phase_ == GcPhase::Deleting) {
        constexpr std::size_t kDelChunk = 64u;
        while (del_obj_idx_ < pending_free_objs_.size()) {
            const std::size_t end = std::min(del_obj_idx_ + kDelChunk, pending_free_objs_.size());
            while (del_obj_idx_ < end) {
                delete pending_free_objs_[del_obj_idx_++];
            }
            if (budget_exceeded()) {
                cycle_collection_us_ += gc_now_us() - sweep_start;
                return 0u;
            }
        }
        while (del_arr_idx_ < pending_free_arrs_.size()) {
            const std::size_t end = std::min(del_arr_idx_ + kDelChunk, pending_free_arrs_.size());
            while (del_arr_idx_ < end) {
                delete pending_free_arrs_[del_arr_idx_++];
            }
            if (budget_exceeded()) {
                cycle_collection_us_ += gc_now_us() - sweep_start;
                return 0u;
            }
        }
        cycle_collection_us_ += gc_now_us() - sweep_start;
        const std::size_t reclaimed = cycle_collected_;
        complete_cycle();
        return reclaimed;
    }

    return 0u;
}

std::size_t GcHeap::collect_cycles(const GcRoots& roots) {
    request_full_collect();
    std::size_t total = 0u;
    do {
        total += step_collect(roots);
    } while (gc_phase_ != GcPhase::Idle || force_full_gc_);
    return total;
}

std::uint32_t GcHeap::intern_var_name(std::string_view name) {
    if (const auto it = var_name_to_id_.find(name); it != var_name_to_id_.end()) {
        return it->second;
    }
    const std::uint32_t id = static_cast<std::uint32_t>(var_names_.size());
    std::string key(name);
    var_names_.push_back(key);
    var_name_to_id_.emplace(std::move(key), id);
    return id;
}

void GcHeap::init_legacy_variable_ids(bool enabled, const std::vector<LinkedVarSymbol>& variables) {
    legacy_ids_.reset();
    if (!enabled) return;
    auto& ids = legacy_ids_.emplace();
    for (const auto name : kLegacyBuiltinNames) ids.native.emplace(intern_var_name(name), -1);
    for (const auto& variable : variables) field_name_id(variable.name, true);
}

std::uint32_t GcHeap::field_name_id(std::string_view name, bool create) {
    if (!legacy_ids_) return create ? intern_var_name(name) : find_var_name(name);

    // Code_Variable_Find assigns an ID even for a reflective existence check.
    const auto name_id = intern_var_name(name);
    auto& ids = *legacy_ids_;
    if (const auto it = ids.native.find(name_id); it != ids.native.end()) {
        return it->second < 0 ? name_id : ids.fields.at(it->second);
    }
    if (ids.next == std::numeric_limits<std::int32_t>::max()) return YYObjectBase::kInvalidVarId;
    const auto slot = ids.next++;
    ids.native.emplace(name_id, slot);
    const auto [it, inserted] = ids.fields.emplace(slot, name_id);
    if (!inserted) var_names_[it->second] = var_names_[name_id];
    return it->second;
}

std::int32_t GcHeap::legacy_variable_id(std::uint32_t field_id) const {
    if (legacy_ids_) {
        const auto it = legacy_ids_->native.find(field_id);
        if (it != legacy_ids_->native.end()) return it->second;
    }
    return -1;
}

std::uint32_t GcHeap::legacy_field_id(std::int32_t variable_id) {
    if (!legacy_ids_ || variable_id < 100000) return YYObjectBase::kInvalidVarId;
    auto& ids = *legacy_ids_;
    if (const auto it = ids.fields.find(variable_id); it != ids.fields.end()) return it->second;
    // A fresh process can load values for names the game hasn't looked up
    // yet. Keep their numeric IDs without advancing the name allocation order.
    const auto field_id = static_cast<std::uint32_t>(var_names_.size());
    var_names_.emplace_back();
    ids.fields.emplace(variable_id, field_id);
    ids.native.emplace(field_id, variable_id);
    return field_id;
}

std::uint32_t GcHeap::find_var_name(std::string_view name) const noexcept {
    if (const auto it = var_name_to_id_.find(name); it != var_name_to_id_.end()) {
        return it->second;
    }
    return YYObjectBase::kInvalidVarId;
}

const std::string& GcHeap::var_name_by_id(std::uint32_t id) const noexcept {
    static const std::string kEmpty;
    return (id < var_names_.size()) ? var_names_[id] : kEmpty;
}

} // namespace gms
