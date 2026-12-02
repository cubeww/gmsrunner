#pragma once

#include <memory>

#include "vm/rvalue.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gms {

enum class ObjectKind : std::uint8_t {
    Struct = 0,
    Method = 1,
    Instance = 2,
    Global = 3,
    Static = 4,
};

class YYObjectBase {
public:
    explicit YYObjectBase(ObjectKind kind, GcHeap* heap = nullptr, bool pinned = false) noexcept;
    virtual ~YYObjectBase();

    YYObjectBase(const YYObjectBase&) = delete;
    YYObjectBase& operator=(const YYObjectBase&) = delete;

    ObjectKind object_kind() const noexcept { return kind_; }

    void add_ref() noexcept { ++ref_count_; }
    void release() noexcept;
    std::uint32_t ref_count() const noexcept { return ref_count_; }
    bool is_pinned() const noexcept { return pinned_; }
    void set_pinned(bool p) noexcept { pinned_ = p; }

    YYObjectBase* prototype() const noexcept { return prototype_; }
    void set_prototype(YYObjectBase* proto) noexcept;

    // Own dynamic variable table (keyed by interned numeric ID; preserves insertion order for struct_get_names).
    static constexpr std::uint32_t kInvalidVarId = 0xFFFFFFFFu;

    bool has_own_var_id(std::uint32_t var_id) const noexcept;
    bool has_var_id(std::uint32_t var_id) const noexcept;
    const RValue* find_own_var_id(std::uint32_t var_id) const noexcept;
    const RValue* find_var_id(std::uint32_t var_id) const noexcept;
    RValue* find_own_var_mut_id(std::uint32_t var_id) noexcept;
    RValue& get_or_create_var_id(std::uint32_t var_id);
    void set_var_id(std::uint32_t var_id, RValue value);
    bool remove_var_id(std::uint32_t var_id);

    bool has_own_var(std::string_view name) const;
    bool has_var(std::string_view name) const;
    const RValue* find_own_var(std::string_view name) const;
    const RValue* find_var(std::string_view name) const;
    bool get_var(std::string_view name, RValue& out) const {
        if (const RValue* p = find_var(name)) {
            out = *p;
            return true;
        }
        return false;
    }
    RValue* find_own_var_mut(std::string_view name);
    RValue& get_or_create_var(std::string_view name);
    void set_var(std::string_view name, RValue value);
    bool remove_var(std::string_view name);

    const std::vector<std::uint32_t>& var_order_ids() const noexcept { return var_order_; }
    std::size_t var_count() const noexcept { return var_order_.size(); }
    std::vector<std::string> var_names() const;

    virtual void trace_references(GcHeap& heap) const;
    virtual void clear_references() noexcept;

    // GC bookkeeping
    static constexpr std::size_t kNotInWorklist = static_cast<std::size_t>(-1);
    GcHeap* gc_heap() const noexcept { return heap_; }
    std::size_t gc_index = 0;
    std::size_t gc_worklist_idx = kNotInWorklist;
    std::uint32_t gc_mark_epoch = 0;
    std::uint8_t gc_gen = 0;
    bool gc_releasing = false;

protected:
    ObjectKind kind_ = ObjectKind::Struct;
    GcHeap* heap_ = nullptr;
    std::uint32_t ref_count_ = 0;
    bool pinned_ = false;
    YYObjectBase* prototype_ = nullptr;

    std::unordered_map<std::uint32_t, RValue> vars_;
    std::vector<std::uint32_t> var_order_;
};

class StructObject final : public YYObjectBase {
public:
    explicit StructObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Struct, heap, false) {}

    std::string constructor_name;
    bool is_weak_ref = false;
    YYObjectBase* weak_target = nullptr;
};

struct ReleaseStruct {
    void operator()(StructObject* object) const noexcept { object->release(); }
};
using StructHandle = std::unique_ptr<StructObject, ReleaseStruct>;

inline StructHandle retain_struct(StructObject* object) noexcept {
    if (object) object->add_ref();
    return StructHandle(object);
}

class StaticObject final : public YYObjectBase {
public:
    explicit StaticObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Static, heap, true) {}
    bool initialized = false;
    std::string constructor_name;
};

class GlobalScope final : public YYObjectBase {
public:
    explicit GlobalScope(GcHeap* heap = nullptr) noexcept : YYObjectBase(ObjectKind::Global, heap, true) {}
    std::vector<std::uint8_t> declared_variables;
    void clear_references() noexcept override {
        YYObjectBase::clear_references();
        declared_variables.clear();
    }
};

class MethodObject final : public YYObjectBase {
public:
    explicit MethodObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Method, heap, false) {}
    ~MethodObject() override;

    std::int32_t func_id = -1;       // LinkedFuncSymbol index (or -1)
    std::int32_t code_id = -1;       // LinkedCodeEntry index (or -1 if builtin)
    std::int32_t builtin_index = -1; // Vm::builtin_names() index (or -1)
    std::int32_t bound_object_index = -1; // When bound to an object asset ref via method(obj, fn)
    bool unbound = false;            // True when bound to @@NullObject@@ / undefined

    YYObjectBase* bound_self() const noexcept { return bound_self_; }
    void set_bound_self(YYObjectBase* self_obj) noexcept;

    void trace_references(GcHeap& heap) const override;
    void clear_references() noexcept override;

private:
    YYObjectBase* bound_self_ = nullptr;
};

struct InstanceBBox {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    bool valid = false;
};

class InstanceObject final : public YYObjectBase {
public:
    static constexpr std::int32_t kAlarmCount = 12;

    explicit InstanceObject(GcHeap* heap = nullptr) noexcept : YYObjectBase(ObjectKind::Instance, heap, true) {
        alarm.fill(-1);
    }

    std::int32_t instance_id = 0;
    std::int32_t object_index = -1;
    std::int32_t layer_id = -1;

    double x = 0.0;
    double y = 0.0;
    double xstart = 0.0;
    double ystart = 0.0;
    double xprevious = 0.0;
    double yprevious = 0.0;

    double hspeed = 0.0;
    double vspeed = 0.0;
    double speed = 0.0;
    double direction = 0.0;
    double gravity = 0.0;
    double gravity_direction = 270.0;
    double friction = 0.0;
    void adapt_speed() noexcept;
    double depth = 0.0;
    double current_depth = 0.0;

    std::int32_t sprite_index = -1;
    std::int32_t mask_index = -1;
    double image_index = 0.0;
    double image_speed = 1.0;
    double image_xscale = 1.0;
    double image_yscale = 1.0;
    double image_angle = 0.0;
    float image_alpha = 1.0f;
    std::uint32_t image_blend = 0xFFFFFFu;

    bool visible = true;
    bool solid = false;
    bool persistent = false;
    bool active = true;
    bool destroying = false;
    bool running_change_destroy = false;
    bool destroyed = false;
    bool mouse_hovering = false;

    std::array<std::int32_t, kAlarmCount> alarm{};

    // Path following state (GMS 1.x / 2.x built-in instance variables)
    std::int32_t path_index = -1;
    double path_position = 0.0;
    double path_positionprevious = 0.0;
    double path_speed = 0.0;
    double path_scale = 1.0;
    double path_orientation = 0.0;
    std::int32_t path_endaction = 0;
    double path_xstart = 0.0;
    double path_ystart = 0.0;

    // Timeline playback state (GMS 1.x / 2.x built-in instance variables)
    std::int32_t timeline_index = -1;
    double timeline_position = 0.0;
    double timeline_prevposition = 0.0;
    double timeline_speed = 1.0;
    bool timeline_running = false;
    bool timeline_loop = false;

    // Event creation cutoff & intrusive active/object/depth list bookkeeping (WAD 15 runner model).
    std::uint64_t create_counter = 0;
    bool depth_change_queued = false;
    bool active_change_queued = false;
    std::int32_t previous_object_index = -1; // List membership until the next UpdateActiveLists.
    bool in_depth_list = false;
    std::list<InstanceObject*>::iterator depth_list_it{};
    bool in_object_lists = false;
    std::list<InstanceObject*>::iterator direct_list_it{};
    std::vector<std::pair<std::int32_t, std::list<InstanceObject*>::iterator>> recursive_list_iters;
    bool in_collidable_list = false;
    std::list<InstanceObject*>::iterator collidable_list_it{};

    // Cached collision bounding box (invalidated on x/y/sprite/mask/scale/angle change).
    mutable InstanceBBox cached_bbox{};
    mutable bool bbox_dirty = true;
    void mark_bbox_dirty() const noexcept { bbox_dirty = true; }
};

// Hybrid Reference-Counting + Generational Frame-Budgeted Incremental Cycle Collector.
// Acyclic objects/arrays are freed deterministically on ref_count == 0;
// cyclic graphs are reclaimed incrementally across frames within a configurable time budget.
class GcHeap {
public:
    static constexpr std::size_t kNumGenerations = 5u;

    GcHeap() = default;
    ~GcHeap();

    GcHeap(const GcHeap&) = delete;
    GcHeap& operator=(const GcHeap&) = delete;

    StructObject* alloc_struct();
    StructObject* alloc_weak_ref(YYObjectBase* target);
    InstanceObject* alloc_instance();
    MethodObject* alloc_method();
    StaticObject* alloc_static();
    RefArray* alloc_array(std::size_t initial_size = 0, std::int64_t owner_id = 0);
    RefArray* clone_array(const RefArray& src, std::int64_t new_owner_id);

    void untrack_object(YYObjectBase* obj) noexcept;
    void untrack_array(RefArray* arr) noexcept;

    struct GcRoots {
        std::vector<YYObjectBase*> objects;
        std::vector<const RValue*> values;
    };

    struct GcStats {
        bool did_gc = false;
        std::size_t objects_touched = 0;
        std::size_t objects_collected = 0;
        std::uint64_t traversal_time_us = 0;
        std::uint64_t collection_time_us = 0;
        std::uint64_t gc_frame = 0;
        std::int32_t generation_collected = 0;
        std::array<std::size_t, kNumGenerations> num_objects_in_generation{};
    };

    // Marks reachable objects/arrays from roots and reclaims unreachable cycles synchronously.
    std::size_t collect_cycles(const GcRoots& roots);
    // Advances incremental generational cyclic GC within target_frame_time_us_ budget.
    std::size_t step_collect(const GcRoots& roots);

    [[nodiscard]] bool should_step_gc() const noexcept {
        return gc_phase_ != GcPhase::Idle || force_full_gc_ || (gc_enabled_ && allocs_since_gc_ >= gc_threshold_);
    }
    [[nodiscard]] bool should_collect() const noexcept { return should_step_gc(); }
    void set_gc_threshold(std::size_t threshold) noexcept { gc_threshold_ = threshold; }

    // WAD 17 GC configuration & telemetry API (gc_collect / gc_enable / gc_target_frame_time / gc_get_stats)
    void request_full_collect() noexcept { force_full_gc_ = true; next_gen_to_collect_ = kNumGenerations - 1u; }
    void set_enabled(bool enabled) noexcept { gc_enabled_ = enabled; }
    [[nodiscard]] bool is_enabled() const noexcept { return gc_enabled_; }
    void set_target_frame_time_us(std::int64_t us) noexcept { target_frame_time_us_ = us; }
    [[nodiscard]] std::int64_t target_frame_time_us() const noexcept { return target_frame_time_us_; }
    [[nodiscard]] GcStats stats() const noexcept;

    // Incremental marking & tri-color write barriers (called from RValue / YYObjectBase mutators).
    [[nodiscard]] bool is_marking() const noexcept { return gc_phase_ == GcPhase::Marking; }
    void mark_object(YYObjectBase* obj) noexcept;
    void mark_array(RefArray* arr) noexcept;
    void mark_value(const RValue* rv) noexcept;
    void write_barrier_object(YYObjectBase* obj) noexcept {
        if (gc_phase_ == GcPhase::Marking) {
            mark_object(obj);
        }
    }
    void write_barrier_array(RefArray* arr) noexcept {
        if (gc_phase_ == GcPhase::Marking) {
            mark_array(arr);
        }
    }

    std::size_t live_objects() const noexcept { return objects_.size(); }
    std::size_t live_arrays() const noexcept { return arrays_.size(); }

    // Interned variable name table (numeric ID <-> string for reflection & diagnostics).
    std::uint32_t intern_var_name(std::string_view name);
    std::uint32_t find_var_name(std::string_view name) const noexcept;
    const std::string& var_name_by_id(std::uint32_t id) const noexcept;
    void init_legacy_variable_ids(bool enabled, const std::vector<LinkedVarSymbol>& variables);
    std::uint32_t field_name_id(std::string_view name, bool create);
    std::int32_t legacy_variable_id(std::uint32_t field_id) const;
    std::uint32_t legacy_field_id(std::int32_t variable_id);

private:
    enum class GcPhase : std::uint8_t {
        Idle = 0,
        Marking = 1,
        BreakingCycles = 2,
        Deleting = 3,
    };

    struct TransparentStringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
        std::size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    void track_object(YYObjectBase* obj);
    void track_array(RefArray* arr);
    void begin_cycle(const GcRoots& roots, bool force_full);
    void mark_roots(const GcRoots& roots, bool include_older_generations) noexcept;
    void finish_marking_and_partition();
    void complete_cycle();

    std::vector<YYObjectBase*> objects_;
    std::vector<RefArray*> arrays_;
    std::unordered_map<YYObjectBase*, std::vector<StructObject*>> weak_refs_by_target_;
    std::array<std::size_t, kNumGenerations> gen_counts_{};
    std::vector<std::string> var_names_;
    std::unordered_map<std::string, std::uint32_t, TransparentStringHash, std::equal_to<>> var_name_to_id_;
    struct LegacyVariableIds {
        std::int32_t next = 100000;
        std::unordered_map<std::uint32_t, std::int32_t> native;
        std::unordered_map<std::int32_t, std::uint32_t> fields;
    };
    std::optional<LegacyVariableIds> legacy_ids_;

    std::size_t allocs_since_gc_ = 0;
    std::size_t gc_threshold_ = 2048u;
    bool gc_enabled_ = true;
    bool force_full_gc_ = false;
    bool synchronous_cycle_ = false;
    std::int64_t target_frame_time_us_ = 100; // WAD 17 default 100us incremental frame budget
    bool shutting_down_ = false;

    // Incremental state across frames
    GcPhase gc_phase_ = GcPhase::Idle;
    std::uint32_t mark_epoch_ = 0;
    std::size_t active_target_gen_ = 0;
    std::size_t next_gen_to_collect_ = 0;
    std::uint64_t gc_frame_ = 0;

    std::vector<YYObjectBase*> obj_worklist_;
    std::vector<RefArray*> arr_worklist_;
    std::vector<YYObjectBase*> pending_free_objs_;
    std::vector<RefArray*> pending_free_arrs_;
    std::size_t break_obj_idx_ = 0;
    std::size_t break_arr_idx_ = 0;
    std::size_t del_obj_idx_ = 0;
    std::size_t del_arr_idx_ = 0;

    std::size_t cycle_touched_ = 0;
    std::size_t cycle_collected_ = 0;
    std::uint64_t cycle_traversal_us_ = 0;
    std::uint64_t cycle_collection_us_ = 0;
    GcStats last_stats_{};
};

} // namespace gms
