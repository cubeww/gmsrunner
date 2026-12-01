#pragma once

#include "vm/rvalue.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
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

    // Own dynamic variable table (preserves insertion order for struct_get_names).
    bool has_own_var(std::string_view name) const;
    bool has_var(std::string_view name) const;
    const RValue* find_own_var(std::string_view name) const;
    const RValue* find_var(std::string_view name) const;
    RValue* find_own_var_mut(std::string_view name);
    RValue& get_or_create_var(std::string_view name);
    void set_var(std::string_view name, RValue value);
    bool remove_var(std::string_view name);

    const std::vector<std::string>& var_names() const noexcept { return var_order_; }

    virtual void trace_references(std::vector<YYObjectBase*>& obj_worklist, std::vector<RefArray*>& arr_worklist) const;
    virtual void clear_references() noexcept;

    // GC bookkeeping
    GcHeap* gc_heap() const noexcept { return heap_; }
    std::size_t gc_index = 0;
    bool gc_marked = false;
    bool gc_releasing = false;

protected:
    ObjectKind kind_ = ObjectKind::Struct;
    GcHeap* heap_ = nullptr;
    std::uint32_t ref_count_ = 0;
    bool pinned_ = false;
    YYObjectBase* prototype_ = nullptr;

    std::unordered_map<std::string, RValue> vars_;
    std::vector<std::string> var_order_;
};

class StructObject final : public YYObjectBase {
public:
    explicit StructObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Struct, heap, false) {}
};

class StaticObject final : public YYObjectBase {
public:
    explicit StaticObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Static, heap, true) {}
    bool initialized = false;
};

class GlobalScope final : public YYObjectBase {
public:
    explicit GlobalScope(GcHeap* heap = nullptr) noexcept : YYObjectBase(ObjectKind::Global, heap, true) {}
};

class MethodObject final : public YYObjectBase {
public:
    explicit MethodObject(GcHeap* heap) noexcept : YYObjectBase(ObjectKind::Method, heap, false) {}
    ~MethodObject() override;

    std::int32_t func_id = -1;       // LinkedFuncSymbol index (or -1)
    std::int32_t code_id = -1;       // LinkedCodeEntry index (or -1 if builtin)
    std::int32_t bound_object_index = -1; // When bound to an object asset ref via method(obj, fn)
    bool unbound = false;            // True when bound to @@NullObject@@ / undefined

    YYObjectBase* bound_self() const noexcept { return bound_self_; }
    void set_bound_self(YYObjectBase* self_obj) noexcept;

    void trace_references(std::vector<YYObjectBase*>& obj_worklist, std::vector<RefArray*>& arr_worklist) const override;
    void clear_references() noexcept override;

private:
    YYObjectBase* bound_self_ = nullptr;
};

class InstanceObject final : public YYObjectBase {
public:
    explicit InstanceObject(GcHeap* heap = nullptr) noexcept : YYObjectBase(ObjectKind::Instance, heap, true) {
        alarm.fill(-1.0);
    }

    std::int32_t instance_id = 0;
    std::int32_t object_index = -1;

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
    double depth = 0.0;

    std::int32_t sprite_index = -1;
    std::int32_t mask_index = -1;
    double image_index = 0.0;
    double image_speed = 1.0;
    double image_xscale = 1.0;
    double image_yscale = 1.0;
    double image_angle = 0.0;
    double image_alpha = 1.0;
    std::uint32_t image_blend = 0xFFFFFFu;

    bool visible = true;
    bool solid = false;
    bool persistent = false;
    bool active = true;
    bool destroying = false;
    bool destroyed = false;
    bool mouse_hovering = false;

    std::array<double, 12> alarm{};
};

// Hybrid Reference-Counting + Mark-and-Sweep Cycle Collector.
// Acyclic objects/arrays are freed deterministically on ref_count == 0;
// cyclic graphs are reclaimed by collect_cycles().
class GcHeap {
public:
    GcHeap() = default;
    ~GcHeap();

    GcHeap(const GcHeap&) = delete;
    GcHeap& operator=(const GcHeap&) = delete;

    StructObject* alloc_struct();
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

    // Marks reachable objects/arrays from roots and breaks & frees unreachable cycles.
    // Returns number of cyclic nodes reclaimed.
    std::size_t collect_cycles(const GcRoots& roots);
    bool should_collect() const noexcept { return allocs_since_gc_ >= gc_threshold_; }
    void set_gc_threshold(std::size_t threshold) noexcept { gc_threshold_ = threshold; }

    std::size_t live_objects() const noexcept { return objects_.size(); }
    std::size_t live_arrays() const noexcept { return arrays_.size(); }

private:
    void track_object(YYObjectBase* obj);
    void track_array(RefArray* arr);

    std::vector<YYObjectBase*> objects_;
    std::vector<RefArray*> arrays_;
    std::size_t allocs_since_gc_ = 0;
    std::size_t gc_threshold_ = 2048u;
    bool shutting_down_ = false;
};

} // namespace gms
