#pragma once

#include "core/result.h"
#include "vm/instruction.h"
#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gms {

class Vm;

struct ReleaseInstance {
    void operator()(InstanceObject* instance) const noexcept { instance->release(); }
};
using InstanceHandle = std::unique_ptr<InstanceObject, ReleaseInstance>;

// Native signature for builtins and @@...@@ compiler intrinsics.
using BuiltinFn = RValue (*)(
    Vm& vm,
    YYObjectBase* self,
    YYObjectBase* other,
    const RValue* args,
    std::size_t argc);

using BuiltinVarGetFn = bool (*)(
    Vm& vm,
    YYObjectBase* target,
    std::int32_t array_idx,
    RValue& out);
using BuiltinVarSetFn = bool (*)(
    Vm& vm,
    YYObjectBase* target,
    std::int32_t array_idx,
    const RValue& val);

struct BuiltinVarEntry {
    std::string name;
    BuiltinVarGetFn get_fn = nullptr;
    BuiltinVarSetFn set_fn = nullptr;
    bool is_instance_var = false;
};

using DebugMessageCallback = std::function<void(std::string_view)>;
using ExtraBuiltinReadFn = bool (*)(
    void* user_data,
    std::string_view name,
    YYObjectBase* target,
    std::int32_t array_idx,
    RValue& out);
using ExtraBuiltinWriteFn = bool (*)(
    void* user_data,
    std::string_view name,
    YYObjectBase* target,
    std::int32_t array_idx,
    const RValue& val);
using RoomLoadedCallback = std::function<void(std::int32_t room_index)>;
using GcRootsCallback = std::function<void(GcHeap::GcRoots& roots)>;
using SpriteLookupFn = const SpriteAsset* (*)(void* user_data, std::int32_t sprite_index);

struct TryHandler {
    std::int32_t catch_ip = -1;
    std::int32_t finally_ip = -1;
    std::size_t stack_depth = 0;
    std::size_t env_depth = 0;
    YYObjectBase* saved_self = nullptr;
    YYObjectBase* saved_other = nullptr;
    bool in_catch_entry = false;
    bool armed_finally_from_catch = false;
};

struct EnvFrame {
    YYObjectBase* saved_self = nullptr;
    YYObjectBase* saved_other = nullptr;
    RValue target_value;
    std::vector<YYObjectBase*> targets;
    std::size_t cursor = 0;
};

struct CallFrame {
    std::uint32_t code_id = 0;
    std::uint32_t blob_index = 0;
    std::uint32_t ip = 0;
    std::uint32_t end_ip = 0;
    YYObjectBase* self = nullptr;
    YYObjectBase* other = nullptr;
    RValue receiver_value;
    std::size_t stack_base = 0;
    std::size_t env_base = 0;
    std::size_t arg_base = 0;
    std::size_t arg_count = 0; // Number supplied by the caller.
    std::size_t arg_slot_count = 0;
    std::size_t local_base = 0;
    std::uint16_t local_count = 0;
    std::unordered_map<std::uint32_t, RValue> extra_locals;
    std::vector<TryHandler> try_stack;
    bool is_constructor = false;
    std::int32_t event_owner_obj = -1;
    std::int32_t event_type = -1;
    std::int32_t event_subtype = -1;
};

struct EffectiveEventHandler {
    std::int32_t owner_obj = -1;
    std::vector<std::int32_t> code_ids;
};

struct ObjectRuntimeInfo {
    std::int32_t parent_id = -1;
    std::int32_t sprite_index = -1;
    std::int32_t mask_index = -1;
    double depth = 0.0;
    bool visible = true;
    bool solid = false;
    bool persistent = false;
    std::vector<std::int32_t> ancestors; // [self_obj, parent, grandparent, ...]
    std::list<InstanceObject*> direct_instances;
    std::list<InstanceObject*> recursive_instances;
    std::vector<std::int32_t> collision_targets; // concrete partner types, each object pair owned by one side
    std::unordered_map<std::uint64_t, EffectiveEventHandler> effective_events;
    const EffectiveEventHandler* draw_normal_handler = nullptr;
    bool has_per_instance_mouse_events = false;
    bool has_outside_room_event = false;
    bool has_intersect_boundary_event = false;
};

class Vm {
public:
    Vm();
    ~Vm();

    Vm(const Vm&) = delete;
    Vm& operator=(const Vm&) = delete;

    // Links bytecode, interns strings, binds builtins & intrinsics.
    Status init(const GameData& data);

    // Register a custom or built-in function by name (can be called before or after init).
    void register_builtin(std::string_view name, BuiltinFn fn);
    [[nodiscard]] const std::vector<std::string>& builtin_names() const noexcept { return builtin_names_; }
    [[nodiscard]] BuiltinFn builtin_by_index(std::size_t idx) const noexcept {
        return idx < builtin_fns_.size() ? builtin_fns_[idx] : nullptr;
    }

    // Register a built-in variable accessor by name (bound to numeric ID on LinkedVarSymbol).
    std::int32_t register_builtin_var(
        std::string_view name,
        BuiltinVarGetFn get_fn,
        BuiltinVarSetFn set_fn,
        bool is_instance_var = false);

    // Frame argument helpers (backed by flat frame_args_stack_).
    std::size_t current_arg_count() const noexcept {
        const CallFrame* cf = current_frame();
        return (cf != nullptr) ? cf->arg_count : 0u;
    }
    const RValue* current_arg_ptr(std::size_t index) const noexcept {
        const CallFrame* cf = current_frame();
        if (cf != nullptr && index < cf->arg_slot_count) {
            return &frame_args_stack_[cf->arg_base + index];
        }
        return nullptr;
    }
    RValue& ensure_current_arg_slot(std::size_t index);

    void set_debug_callback(DebugMessageCallback cb) { debug_cb_ = std::move(cb); }
    void emit_debug_message(std::string_view msg);

    void set_user_data(void* ptr) noexcept { user_data_ = ptr; }
    [[nodiscard]] void* user_data() const noexcept { return user_data_; }
    void set_extra_builtin_hooks(ExtraBuiltinReadFn read_fn, ExtraBuiltinWriteFn write_fn) noexcept {
        extra_read_fn_ = read_fn;
        extra_write_fn_ = write_fn;
    }
    void set_instance_layer_callbacks(std::function<bool(InstanceObject&, bool)> bind,
                                      std::function<void(InstanceObject&, double)> depth,
                                      std::function<void(std::int32_t)> remove) {
        bind_layer_cb_ = std::move(bind);
        layer_depth_cb_ = std::move(depth);
        remove_layer_cb_ = std::move(remove);
    }
    void set_instance_lifecycle_callbacks(std::function<void(InstanceObject&)> pre_create,
                                          std::function<void(std::int32_t)> destroyed) {
        pre_create_inst_cb_ = std::move(pre_create);
        destroyed_inst_cb_ = std::move(destroyed);
    }
    void set_room_loaded_callback(RoomLoadedCallback cb) { room_loaded_cb_ = std::move(cb); }
    void set_persistent_room_callbacks(
        std::function<void(std::int32_t, std::vector<InstanceHandle>)> suspend,
        std::function<bool(std::int32_t)> resume) {
        suspend_room_cb_ = std::move(suspend);
        resume_room_cb_ = std::move(resume);
    }
    // A builtin may re-enter GML (and the collector) while constructing its result.
    class ScopedRoot {
    public:
        ScopedRoot(Vm& vm, const RValue& value) : vm_(vm) { vm_.builtin_roots_.push_back(&value); }
        ~ScopedRoot() { vm_.builtin_roots_.pop_back(); }
        ScopedRoot(const ScopedRoot&) = delete;
        ScopedRoot& operator=(const ScopedRoot&) = delete;
    private:
        Vm& vm_;
    };
    void set_gc_roots_callback(GcRootsCallback cb) { gc_roots_cb_ = std::move(cb); }
    void set_extension_fallback(
        std::function<bool(std::string_view, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t, RValue&)> cb) {
        extension_fallback_cb_ = std::move(cb);
    }
    void set_sprite_lookup_hook(SpriteLookupFn fn) noexcept { sprite_lookup_fn_ = fn; }
    [[nodiscard]] const SpriteAsset* lookup_sprite(std::int32_t sprite_index) const noexcept;

    // Headless / Runtime lifecycle
    Status start_game();
    Status end_game();
    Status load_room(std::int32_t room_index);
    Status step_frame();
    Status dispatch_collisions(
        const std::function<bool(const InstanceObject&, const InstanceObject&)>& collide,
        const std::function<void(InstanceObject&)>& advance_path = {});

    // Direct code execution
    Result<RValue> execute_code(
        std::uint32_t code_id,
        YYObjectBase* self,
        YYObjectBase* other,
        const RValue* args = nullptr,
        std::size_t argc = 0,
        bool is_constructor = false,
        std::int32_t event_owner_obj = -1,
        std::int32_t event_type = -1,
        std::int32_t event_subtype = -1);

    // Input simulation for headless verification (also populated by SDL in Phase 3)
    void inject_key_press(std::int32_t vk);
    void set_key_down(std::int32_t vk, bool down);
    bool is_key_down(std::int32_t vk) const;

    // World / Instance management API (used by builtins and Phase 3 runtime)
    InstanceObject* create_instance(
        double x,
        double y,
        std::int32_t object_index,
        std::int32_t forced_id = -1,
        bool run_create_events = true,
        std::int32_t creation_code_id = -1,
        std::int32_t pre_create_code_id = -1,
        bool override_depth = false,
        double initial_depth = 0.0,
        std::int32_t layer_id = -1,
        const RValue* initial_vars = nullptr);
    Status destroy_instance(InstanceObject* inst, bool run_destroy_event = true);
    Status change_instance(InstanceObject* inst, std::int32_t new_object_index, bool perform_events = true);
    void set_instance_depth(InstanceObject* inst, double new_depth);
    void set_instance_active(InstanceObject* inst, bool active);
    void update_active_lists();
    // Returns true when a room change, restart or game end interrupts the step.
    [[nodiscard]] bool finish_event_phase();
    [[nodiscard]] std::uint64_t advance_create_counter() noexcept { return current_create_counter_++; }
    [[nodiscard]] std::size_t active_instance_count() const noexcept { return active_instance_count_; }
    [[nodiscard]] const std::list<InstanceObject*>& depth_ordered_instances() const noexcept { return depth_ordered_active_; }
    [[nodiscard]] const std::list<InstanceObject*>& collidable_instances() const noexcept { return collidable_instances_; }
    [[nodiscard]] const ObjectRuntimeInfo* object_info(std::int32_t object_index) const noexcept;
    [[nodiscard]] ObjectRuntimeInfo* object_info_mut(std::int32_t object_index) noexcept {
        return (object_index >= 0 && static_cast<std::size_t>(object_index) < object_info_.size())
            ? &object_info_[static_cast<std::size_t>(object_index)] : nullptr;
    }
    [[nodiscard]] bool has_pending_active_changes() const noexcept { return !pending_active_changes_.empty(); }
    [[nodiscard]] bool has_any_per_instance_mouse_events() const noexcept { return has_any_per_instance_mouse_events_; }
    [[nodiscard]] bool has_any_outside_or_boundary_events() const noexcept { return has_any_outside_or_boundary_events_; }

    InstanceObject* find_instance_by_id(std::int32_t instance_id) const;
    InstanceObject* find_first_instance_of(std::int32_t object_index) const;
    std::vector<InstanceObject*> find_all_instances_of(std::int32_t object_index) const;
    std::size_t count_instances_of(std::int32_t object_index) const;
    bool is_object_or_ancestor(std::int32_t child_obj, std::int32_t target_obj) const noexcept;

    // Cached bounding box (leaves cached_bbox intact when querying hypothetical positions).
    InstanceBBox compute_instance_bbox(const InstanceObject& inst, double at_x, double at_y) const;
    const InstanceBBox& get_instance_bbox(const InstanceObject& inst) const;
    InstanceBBox get_runner_bbox(const InstanceObject& inst) const;

    // Visits active, non-destroyed instances matching `target` (-3 all, >=100000 instance_id,
    // >=0 object_index + descendants) in creation order. Stops early if fn(inst) returns false.
    template <typename Fn>
    void for_each_matching_instance(std::int32_t target, Fn&& fn) const {
        if (target == -4) {
            return;
        }
        if (target >= 100000) {
            if (InstanceObject* inst = find_instance_by_id(target); inst != nullptr && inst->active && !inst->destroyed) {
                (void)fn(inst);
            }
            return;
        }
        if (target == -3) {
            for (const auto& inst : instances_) {
                if (inst && inst->active && !inst->destroyed) {
                    if (!fn(inst.get())) return;
                }
            }
            return;
        }
        if (target >= 0 && static_cast<std::size_t>(target) < object_info_.size()) {
            if (pending_active_changes_.empty() && pending_object_changes_.empty()) {
                for (InstanceObject* inst : object_info_[static_cast<std::size_t>(target)].recursive_instances) {
                    if (inst != nullptr && inst->active && !inst->destroyed) {
                        if (!fn(inst)) return;
                    }
                }
            } else {
                // Object queries see the current type even before event lists have been relinked.
                for (const auto& inst : instances_) {
                    if (inst && inst->active && !inst->destroyed &&
                        is_object_or_ancestor(inst->object_index, target)) {
                        if (!fn(inst.get())) return;
                    }
                }
            }
        }
    }

    // Event dispatch
    bool has_event(std::int32_t object_index, std::int32_t event_type, std::int32_t subtype) const;
    const EffectiveEventHandler* find_event_handler(
        std::int32_t object_index,
        std::int32_t event_type,
        std::int32_t subtype) const noexcept;
    Status execute_event_handler(
        InstanceObject* inst,
        InstanceObject* other,
        std::int32_t event_type,
        std::int32_t subtype,
        const EffectiveEventHandler& handler);
    Status perform_event_on_instance(
        InstanceObject* inst,
        InstanceObject* other,
        std::int32_t event_type,
        std::int32_t subtype);
    Status perform_event_all(std::int32_t event_type, std::int32_t subtype);
    Status perform_inherited_event();
    Status dispatch_alarms();
    void flush_destroyed_instances();
    void advance_frame_counter() noexcept { ++frame_counter_; }
    [[nodiscard]] std::uint64_t frame_counter() const noexcept { return frame_counter_; }
    void clear_all_instances();
    std::int64_t next_instance_id() const noexcept { return next_instance_id_; }
    void restore_game_state(std::int32_t room, std::int32_t pending_room, std::int32_t last_id,
                            double score, double lives, double health, GlobalScope& globals);
    void restore_room_state(double width, double height, double speed, bool persistent,
                            std::vector<InstanceHandle> instances);

    // Exception mechanism (used by @@try_hook@@, @@throw@@, runtime errors)
    void try_hook(std::int32_t catch_byte_off, std::int32_t finally_byte_off);
    void try_unhook();
    void finish_catch();
    void finish_finally();
    void throw_value(RValue value);
    void throw_runtime_error(std::string_view message);

    // Static scope helpers
    StaticObject* get_or_create_static_scope(std::uint32_t code_id);
    StaticObject* current_static_scope();
    CallFrame* current_frame() noexcept { return frames_.empty() ? nullptr : &frames_.back(); }
    const CallFrame* current_frame() const noexcept { return frames_.empty() ? nullptr : &frames_.back(); }

    // Accessors for intrinsics & builtins
    const GameData& game_data() const noexcept { return *data_; }
    const LinkedProgram& program() const noexcept { return program_; }
    GcHeap& heap() noexcept { return heap_; }
    GlobalScope& global_scope() noexcept { return global_; }
    const std::vector<InstanceHandle>& instances() const noexcept { return instances_; }

    // Global runtime properties
    double math_epsilon() const noexcept { return math_epsilon_; }
    void set_math_epsilon(double eps) noexcept { math_epsilon_ = eps; }
    std::int64_t current_array_owner() const noexcept { return current_array_owner_; }
    bool cow_enabled() const noexcept { return data_ != nullptr && data_->profile.compat.copy_on_write_enabled; }

    std::int32_t current_room() const noexcept { return current_room_index_; }
    bool has_pending_transition() const noexcept {
        return pending_room_goto_ != -1 || game_restart_requested_ || game_ended_;
    }
    std::int32_t pending_room_goto() const noexcept { return pending_room_goto_; }
    std::int32_t consume_pending_room_goto() noexcept {
        const std::int32_t r = pending_room_goto_;
        pending_room_goto_ = -1;
        return r;
    }
    double room_width() const noexcept { return room_width_; }
    double room_height() const noexcept { return room_height_; }
    double room_speed() const noexcept { return room_speed_; }
    bool room_persistent() const noexcept { return room_persistent_; }
    void set_room_width(double w) noexcept { room_width_ = w; }
    void set_room_height(double h) noexcept { room_height_ = h; }
    void set_room_speed(double s) noexcept { room_speed_ = s; }
    void set_room_persistent(bool p) noexcept { room_persistent_ = p; }
    void request_room_goto(std::int32_t room_index) noexcept { pending_room_goto_ = room_index; }
    void request_game_restart() noexcept { game_restart_requested_ = true; }
    bool consume_game_restart() noexcept {
        const bool r = game_restart_requested_;
        game_restart_requested_ = false;
        return r;
    }
    void request_game_end() noexcept { game_ended_ = true; }
    bool is_game_ended() const noexcept { return game_ended_; }

    double score() const noexcept { return score_; }
    void set_score(double v) noexcept { score_ = v; }
    double lives() const noexcept { return lives_; }
    void set_lives(double v);
    double health() const noexcept { return health_; }
    void set_health(double v);

    // Resolve an RValue (struct, instance, global, object asset ref, or instance id) to YYObjectBase*
    YYObjectBase* resolve_object_target(const RValue& val, YYObjectBase* current_self) const;

    // Trigger cycle collection safely using all active VM roots
    std::size_t collect_gc_cycles();
    // Advance generational frame-budgeted cyclic GC slice
    std::size_t step_gc();

    // Invoke a callable value (MethodObject, Function Ref, or code/script index) synchronously
    Result<RValue> call_value(
        const RValue& callee,
        YYObjectBase* receiver_self,
        YYObjectBase* caller_self,
        const RValue* args,
        std::size_t argc,
        bool is_constructor = false);

private:
    friend struct CoreBuiltinVars;

    void clear_program_state();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;
    Status leave_room(bool ending_game);
    Status run_step_events();
    Status dispatch_object_event(const std::vector<std::int32_t>& objects, std::int32_t event_type,
                                 std::int32_t subtype, std::uint64_t cutoff);
    Status run_loop(std::size_t target_frame_depth);
    void finish_frame(RValue result);
    void register_core_builtin_vars();
    void rebind_func_builtins();
    void rebind_var_symbols();

    std::int32_t resolve_byte_offset_to_ip(std::uint32_t blob_index, std::int32_t byte_off) const noexcept;

    // Stack helpers
    struct StackOperand {
        RValue value;
        std::uint8_t width = sizeof(RValue);
    };
    void push(RValue v, std::uint8_t width = sizeof(RValue)) {
        stack_.push_back({std::move(v), width});
    }
    bool take_stack_bytes(std::size_t& end, std::size_t bytes, std::size_t base) const noexcept;
    std::size_t operand_count() const noexcept {
        return stack_.size() - (frames_.empty() ? 0u : frames_.back().stack_base);
    }
    RValue pop();
    const RValue& peek(std::size_t from_top = 0) const;

    // Reusable per-call-depth argument buffer for built-in / dynamic calls (zero heap allocs after warmup).
    struct ScopedArgBuffer {
        Vm& vm;
        std::vector<RValue>* buf = nullptr;
        ScopedArgBuffer(Vm& v, std::size_t argc);
        ~ScopedArgBuffer();
        ScopedArgBuffer(const ScopedArgBuffer&) = delete;
        ScopedArgBuffer& operator=(const ScopedArgBuffer&) = delete;
        const RValue* data() const noexcept { return (buf != nullptr && !buf->empty()) ? buf->data() : nullptr; }
        std::size_t size() const noexcept { return (buf != nullptr) ? buf->size() : 0u; }
    };
    void pop_args_into_vector(std::size_t argc, std::vector<RValue>& dst);

    // Variable & built-in property dispatch (numeric ID fast path + string fallback)
    bool read_builtin_var_by_id(std::int32_t builtin_id, YYObjectBase* target, std::int32_t array_idx, RValue& out);
    bool write_builtin_var_by_id(std::int32_t builtin_id, YYObjectBase* target, std::int32_t array_idx, const RValue& val);
    bool read_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, RValue& out);
    bool write_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, const RValue& val);

    RValue read_var_op(const VmInstruction& insn, CallFrame& frame);
    void write_var_op(const VmInstruction& insn, CallFrame& frame);

    RValue read_from_target(
        std::int32_t inst_type,
        YYObjectBase* explicit_obj,
        const LinkedVarSymbol* sym,
        std::uint16_t local_slot,
        bool has_array_index,
        std::int32_t array_index,
        CallFrame& frame);
    RValue prepare_array_popaf_target(
        std::int32_t inst_type,
        YYObjectBase* explicit_obj,
        const LinkedVarSymbol* sym,
        std::uint16_t local_slot,
        std::int32_t array_index,
        CallFrame& frame);
    void write_to_target(
        std::int32_t inst_type,
        YYObjectBase* explicit_obj,
        const LinkedVarSymbol* sym,
        std::uint16_t local_slot,
        bool has_array_index,
        std::int32_t array_index,
        RValue value,
        CallFrame& frame);

    // Array helpers
    RefArray* prepare_array_for_write(RValue& slot);

    // Exception unwinding
    bool unwind_exception_internal(std::size_t min_frame_depth);

    // Collision helper for Step collision events
    bool instances_collide_bbox(const InstanceObject& a, const InstanceObject& b) const;

    // Object-indexed & depth-ordered active list helpers
    void build_object_runtime_tables();
    void link_instance_to_object_lists(InstanceObject* inst);
    void unlink_instance_from_object_lists(InstanceObject* inst);
    void link_instance_to_depth_list(InstanceObject* inst);
    void unlink_instance_from_depth_list(InstanceObject* inst);
    void unlink_instance_from_all_lists(InstanceObject* inst);

    const GameData* data_ = nullptr;
    LinkedProgram program_{};
    // Heap nodes may hold a bound reference to global_ until heap teardown.
    GlobalScope global_{&heap_};
    GcHeap heap_{};

    std::vector<RefString*> interned_strings_;
    std::vector<StaticObject*> static_scopes_;
    std::vector<std::int32_t> object_parent_;
    std::vector<ObjectRuntimeInfo> object_info_;
    std::unordered_map<std::uint64_t, std::vector<std::int32_t>> event_objects_;
    std::array<std::vector<std::int32_t>, 3> step_event_objects_{};
    bool has_any_per_instance_mouse_events_ = false;
    bool has_any_outside_or_boundary_events_ = false;

    std::unordered_map<std::string, BuiltinFn> builtin_registry_;
    std::vector<std::string> builtin_names_;
    std::vector<BuiltinFn> builtin_fns_;
    std::unordered_map<std::string, std::size_t> builtin_name_to_idx_;
    std::vector<BuiltinFn> func_builtins_;
    std::vector<BuiltinVarEntry> builtin_vars_;
    std::unordered_map<std::string, std::int32_t> builtin_var_name_to_id_;

    std::vector<StackOperand> stack_;
    std::vector<RValue> locals_stack_;
    std::vector<RValue> frame_args_stack_;
    // Nested callbacks may append more slots while outer calls still hold theirs.
    std::deque<std::vector<RValue>> builtin_arg_pool_;
    std::size_t builtin_arg_depth_ = 0;
    std::vector<CallFrame> frames_;
    std::vector<EnvFrame> env_stack_;

    // Exception unwinding state
    bool unwinding_exception_ = false;
    bool exception_pending_dispatch_ = false;
    bool unhandled_exception_ = false;
    RValue current_exception_{};
    std::string unhandled_error_message_;

    // Array/CoW state
    std::int64_t current_array_owner_ = 0;
    RefArray* saved_array_container_ = nullptr;
    RefArray* current_array_container_ = nullptr;

    // World state
    std::vector<InstanceHandle> instances_;
    std::unordered_map<std::int32_t, InstanceObject*> id_to_instance_;
    std::list<InstanceObject*> depth_ordered_active_;
    std::list<InstanceObject*> collidable_instances_;
    std::vector<InstanceObject*> pending_depth_changes_;
    std::vector<InstanceObject*> pending_active_changes_;
    std::vector<InstanceObject*> pending_object_changes_;
    std::uint64_t current_create_counter_ = 0;
    std::size_t active_instance_count_ = 0;
    std::int64_t next_instance_id_ = 100001;

    std::int32_t current_room_index_ = -1;
    std::int32_t pending_room_goto_ = -1;
    double room_width_ = 640.0;
    double room_height_ = 480.0;
    double room_speed_ = 60.0;
    bool room_persistent_ = false;
    bool first_room_loaded_ = false;
    bool game_ended_ = false;
    bool game_end_dispatched_ = false;
    bool game_restart_requested_ = false;

    void* user_data_ = nullptr;
    ExtraBuiltinReadFn extra_read_fn_ = nullptr;
    ExtraBuiltinWriteFn extra_write_fn_ = nullptr;
    RoomLoadedCallback room_loaded_cb_;
    std::function<bool(InstanceObject&, bool)> bind_layer_cb_;
    std::function<void(InstanceObject&, double)> layer_depth_cb_;
    std::function<void(std::int32_t)> remove_layer_cb_;
    std::function<void(InstanceObject&)> pre_create_inst_cb_;
    std::function<void(std::int32_t)> destroyed_inst_cb_;
    std::function<void(std::int32_t, std::vector<InstanceHandle>)> suspend_room_cb_;
    std::function<bool(std::int32_t)> resume_room_cb_;
    GcRootsCallback gc_roots_cb_;
    std::function<bool(std::string_view, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t, RValue&)> extension_fallback_cb_;
    std::vector<const RValue*> builtin_roots_;
    SpriteLookupFn sprite_lookup_fn_ = nullptr;

    double math_epsilon_ = kDefaultMathEpsilon;
    double score_ = 0.0;
    double lives_ = -1.0;
    double health_ = 100.0;
    std::uint64_t frame_counter_ = 0;

    // Input state
    std::unordered_set<std::int32_t> held_keys_;
    std::vector<std::int32_t> queued_key_presses_;

    DebugMessageCallback debug_cb_;
};

} // namespace gms
