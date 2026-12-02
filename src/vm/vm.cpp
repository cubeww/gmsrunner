#include "vm/vm.h"

#include "core/log.h"
#include "vm/bytecode_linker.h"
#include "vm/vm_intrinsics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace gms {

namespace {

constexpr std::int32_t kEvCreate = 0;
constexpr std::int32_t kEvDestroy = 1;
constexpr std::int32_t kEvAlarm = 2;
constexpr std::int32_t kEvStep = 3;
constexpr std::int32_t kEvCollision = 4;
constexpr std::int32_t kEvKeyboard = 5;
constexpr std::int32_t kEvMouse = 6;
constexpr std::int32_t kEvOther = 7;
constexpr std::int32_t kEvDraw = 8;
constexpr std::int32_t kEvKeyPress = 9;
constexpr std::int32_t kEvKeyRelease = 10;
constexpr std::int32_t kEvCleanUp = 12;
constexpr std::int32_t kEvPreCreate = 14;

constexpr std::int32_t kEvStepNormal = 0;
constexpr std::int32_t kEvStepBegin = 1;
constexpr std::int32_t kEvStepEnd = 2;

constexpr std::int32_t kEvOtherOutsideRoom = 0;
constexpr std::int32_t kEvOtherIntersectBoundary = 1;
constexpr std::int32_t kEvOtherGameStart = 2;
constexpr std::int32_t kEvOtherGameEnd = 3;
constexpr std::int32_t kEvOtherRoomStart = 4;
constexpr std::int32_t kEvOtherRoomEnd = 5;
constexpr std::int32_t kEvOtherNoMoreLives = 6;
constexpr std::int32_t kEvOtherNoMoreHealth = 9;

constexpr double kPi = 3.14159265358979323846;

constexpr std::uint64_t make_event_key(std::int32_t event_type, std::int32_t subtype) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event_type)) << 32u) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(subtype));
}

constexpr std::int32_t kVkAnyKey = 1;

constexpr std::int32_t kScopeSelf = -1;
constexpr std::int32_t kScopeOther = -2;
constexpr std::int32_t kScopeAll = -3;
constexpr std::int32_t kScopeNoone = -4;
constexpr std::int32_t kScopeGlobal = -5;
constexpr std::int32_t kScopeBuiltin = -6;
constexpr std::int32_t kScopeLocal = -7;
constexpr std::int32_t kScopeStackTop = -9;
constexpr std::int32_t kScopeArg = -15;
constexpr std::int32_t kScopeStatic = -16;

constexpr std::uint8_t kRefArray = 0x00u;
constexpr std::uint8_t kRefArrayPushAF = 0x10u;
constexpr std::uint8_t kRefStackTop = 0x80u;
constexpr std::uint8_t kRefArrayPopAF = 0x90u;
constexpr std::uint8_t kRefRoomInstance = 0xE0u;

bool is_indexed_builtin_arg(std::int32_t scope, const LinkedVarSymbol* sym) noexcept {
    return scope == kScopeBuiltin && sym != nullptr && sym->arg_index >= 0;
}

// A struct can have a field named "room". Only builtin-scope access in a
// struct method should invoke the runner's getter or setter for that name.
bool uses_builtin_vars(const YYObjectBase* target, std::int32_t scope, const YYObjectBase* explicit_obj) noexcept {
    return target == nullptr || target->object_kind() != ObjectKind::Struct ||
           (scope == kScopeBuiltin && explicit_obj == nullptr);
}

// DoDup addresses the VM stack in bytes. A boxed integer takes a full RValue
// slot, while the same integer from push.i or conv.v.i takes four bytes.
constexpr std::uint8_t operand_width(VmDataType type) noexcept {
    switch (type) {
        case VmDataType::Variable: return sizeof(RValue);
        case VmDataType::String:   return sizeof(RefString*);
        case VmDataType::Double:
        case VmDataType::Int64:    return 8;
        default:                   return 4;
    }
}

// WAD 16 DoPop and DoConvIntToVariable box raw integer operands as GM reals.
RValue box_variable(RValue value, VmDataType operand_type, const FormatProfile& profile) {
    if (profile.wad_version == 16 && !profile.is_gms2 &&
        (operand_type == VmDataType::Int32 || operand_type == VmDataType::Int64)) {
        return RValue::make_real(value.as_real());
    }
    return value;
}

constexpr std::uint8_t binary_result_width(const VmInstruction& insn) noexcept {
    const VmDataType a = insn.type1;
    const VmDataType b = insn.type2;
    if (a == VmDataType::String || b == VmDataType::String) {
        if (insn.op != VmOp::Add && insn.op != VmOp::Mul &&
            !(insn.op == VmOp::Rem && (a == VmDataType::Variable || b == VmDataType::Variable))) {
            return operand_width(VmDataType::Double);
        }
        // GML2VM ranks strings alongside 32-bit operands for promotion even
        // when a native string pointer occupies eight bytes.
        const auto rank = [](VmDataType t) { return t == VmDataType::String ? 4 : operand_width(t); };
        const auto result = rank(a) == rank(b) ? std::min(a, b) : (rank(a) > rank(b) ? a : b);
        return operand_width(result);
    }
    return std::max(operand_width(a), operand_width(b));
}

} // namespace

Vm::Vm() {
    global_.set_pinned(true);
    stack_.reserve(512u);
    locals_stack_.reserve(1024u);
    frame_args_stack_.reserve(256u);
    debug_cb_ = [](std::string_view msg) {
        std::printf("%.*s\n", static_cast<int>(msg.size()), msg.data());
    };
}

Vm::~Vm() {
    clear_program_state();
}

void Vm::clear_program_state() {
    frames_.clear();
    env_stack_.clear();
    stack_.clear();
    locals_stack_.clear();
    frame_args_stack_.clear();
    builtin_arg_pool_.clear();
    builtin_arg_depth_ = 0u;
    current_exception_ = RValue::make_undefined();
    clear_all_instances();
    global_.clear_references();
    for (StaticObject* scope : static_scopes_) {
        if (scope != nullptr) {
            scope->set_pinned(false);
            scope->release();
        }
    }
    static_scopes_.clear();
    for (RefString* s : interned_strings_) {
        if (s != nullptr) {
            s->release();
        }
    }
    interned_strings_.clear();
}

std::int32_t Vm::register_builtin_var(
    std::string_view name,
    BuiltinVarGetFn get_fn,
    BuiltinVarSetFn set_fn,
    bool is_instance_var) {
    const std::string key(name);
    std::int32_t id = -1;
    if (const auto it = builtin_var_name_to_id_.find(key); it != builtin_var_name_to_id_.end()) {
        id = it->second;
        BuiltinVarEntry& e = builtin_vars_[static_cast<std::size_t>(id)];
        e.get_fn = get_fn;
        e.set_fn = set_fn;
        e.is_instance_var = is_instance_var;
    } else {
        id = static_cast<std::int32_t>(builtin_vars_.size());
        builtin_vars_.push_back(BuiltinVarEntry{key, get_fn, set_fn, is_instance_var});
        builtin_var_name_to_id_.emplace(key, id);
    }

    for (LinkedVarSymbol& sym : program_.var_symbols) {
        if (sym.name == name) {
            sym.builtin_var_id = id;
        }
    }
    return id;
}

void Vm::rebind_var_symbols() {
    for (LinkedVarSymbol& sym : program_.var_symbols) {
        sym.name_id = heap_.intern_var_name(sym.name);
        if (const auto it = builtin_var_name_to_id_.find(sym.name); it != builtin_var_name_to_id_.end()) {
            sym.builtin_var_id = it->second;
        } else {
            sym.builtin_var_id = -1;
        }
    }
    for (LinkedFuncSymbol& fsym : program_.func_symbols) {
        fsym.name_id = heap_.intern_var_name(fsym.name);
    }
}

RValue& Vm::ensure_current_arg_slot(std::size_t index) {
    CallFrame& cf = frames_.back();
    if (index >= cf.arg_slot_count) {
        frame_args_stack_.resize(cf.arg_base + index + 1u, RValue::make_undefined());
        cf.arg_slot_count = index + 1u;
    }
    return frame_args_stack_[cf.arg_base + index];
}

Vm::ScopedArgBuffer::ScopedArgBuffer(Vm& v, std::size_t argc) : vm(v) {
    if (argc == 0u) {
        return;
    }
    const std::size_t depth = vm.builtin_arg_depth_++;
    if (depth >= vm.builtin_arg_pool_.size()) {
        vm.builtin_arg_pool_.resize(depth + 1u);
    }
    buf = &vm.builtin_arg_pool_[depth];
    buf->clear();
    if (buf->capacity() < argc) {
        buf->reserve(argc);
    }
    vm.pop_args_into_vector(argc, *buf);
}

Vm::ScopedArgBuffer::~ScopedArgBuffer() {
    if (buf != nullptr) {
        buf->clear();
        if (vm.builtin_arg_depth_ > 0u) {
            --vm.builtin_arg_depth_;
        }
    }
}

void Vm::pop_args_into_vector(std::size_t argc, std::vector<RValue>& dst) {
    if (argc == 0u) {
        return;
    }
    const std::size_t n = stack_.size();
    const std::size_t take = std::min(argc, operand_count());
    for (std::size_t i = 0; i < take; ++i) {
        dst.push_back(std::move(stack_[n - 1u - i].value));
    }
    stack_.resize(n - take);
    for (std::size_t i = take; i < argc; ++i) {
        dst.push_back(RValue::make_undefined());
    }
}

void Vm::register_builtin(std::string_view name, BuiltinFn fn) {
    const std::string key(name);
    builtin_registry_[key] = fn;
    if (!name.starts_with("@@")) {
        if (const auto bit = builtin_name_to_idx_.find(key); bit != builtin_name_to_idx_.end()) {
            builtin_fns_[bit->second] = fn;
        } else {
            builtin_name_to_idx_[key] = builtin_names_.size();
            builtin_names_.push_back(key);
            builtin_fns_.push_back(fn);
        }
    }
    if (const auto it = program_.func_name_to_id.find(key); it != program_.func_name_to_id.end()) {
        const std::uint32_t fid = it->second;
        if (fid < func_builtins_.size()) {
            func_builtins_[fid] = fn;
        }
        if (fid < program_.func_symbols.size() &&
            program_.func_symbols[fid].kind == FuncTargetKind::Unresolved) {
            program_.func_symbols[fid].kind = FuncTargetKind::Builtin;
        }
    }
}

void Vm::rebind_func_builtins() {
    func_builtins_.assign(program_.func_symbols.size(), nullptr);
    for (std::size_t i = 0; i < program_.func_symbols.size(); ++i) {
        const auto& sym = program_.func_symbols[i];
        const auto it = builtin_registry_.find(sym.name);
        if (it != builtin_registry_.end()) {
            func_builtins_[i] = it->second;
            if (sym.kind == FuncTargetKind::Unresolved) {
                program_.func_symbols[i].kind = FuncTargetKind::Builtin;
            }
        }
    }
}

void Vm::emit_debug_message(std::string_view msg) {
    if (debug_cb_) {
        debug_cb_(msg);
    }
}

Status Vm::init(const GameData& data) {
    auto linked = link_bytecode(data);
    if (!linked) {
        return linked.error();
    }
    if (data_ != nullptr) {
        // Detach the previous world's instances before replacing their object lists.
        clear_program_state();
        current_create_counter_ = 0u;
        current_array_owner_ = 0;
        saved_array_container_ = nullptr;
        current_array_container_ = nullptr;
        unwinding_exception_ = false;
        exception_pending_dispatch_ = false;
        unhandled_exception_ = false;
        unhandled_error_message_.clear();
        held_keys_.clear();
        queued_key_presses_.clear();
        room_persistent_ = false;
        math_epsilon_ = kDefaultMathEpsilon;
    }
    data_ = &data;
    program_ = std::move(linked.value());
    heap_.init_legacy_variable_ids(data.profile.wad_version >= 8 && data.profile.wad_version <= 12,
                                   program_.var_symbols);

    // Intern all STRG entries for zero-allocation PushImmString.
    interned_strings_.reserve(data.strings.size());
    for (const std::string& str : data.strings) {
        RefString* rs = RefString::create(str);
        rs->add_ref();
        interned_strings_.push_back(rs);
    }

    static_scopes_.assign(program_.code_entries.size(), nullptr);

    object_parent_.assign(data.objects.size(), -1);
    for (std::size_t i = 0; i < data.objects.size(); ++i) {
        object_parent_[i] = data.objects[i].parent_id;
    }
    build_object_runtime_tables();

    register_core_builtin_vars();
    register_core_builtins(*this);
    rebind_func_builtins();
    rebind_var_symbols();

    room_speed_ = (data.gen8.game_speed_fps > 0.0f) ? static_cast<double>(data.gen8.game_speed_fps) : 60.0;
    room_width_ = static_cast<double>(data.gen8.default_window_width);
    room_height_ = static_cast<double>(data.gen8.default_window_height);
    next_instance_id_ = static_cast<std::int64_t>(std::max(100000, data.gen8.last_object_id)) + 1;
    current_room_index_ = -1;
    pending_room_goto_ = -1;
    first_room_loaded_ = false;
    game_ended_ = false;
    game_end_dispatched_ = false;
    game_restart_requested_ = false;
    score_ = 0.0;
    lives_ = -1.0;
    health_ = 100.0;
    frame_counter_ = 0;

    return Status::ok_result();
}

// ---------------------------------------------------------------------------
// World & Room Lifecycle
// ---------------------------------------------------------------------------

Status Vm::start_game() {
    if (data_ == nullptr) {
        return Error::make(ErrorCode::InvalidFormat, "VM not initialized");
    }
    if (current_room_index_ >= 0) {
        if (const Status s = end_game(); !s) return s;
        current_room_index_ = -1;
        pending_room_goto_ = -1;
        first_room_loaded_ = false;
        game_ended_ = false;
        game_end_dispatched_ = false;
        game_restart_requested_ = false;
        score_ = 0.0;
        lives_ = -1.0;
    }

    // 1. Execute all GLOB global init scripts with self = global (GMS 2.3+).
    for (std::int32_t code_id : data_->global_init_scripts) {
        if (code_id >= 0 && static_cast<std::size_t>(code_id) < program_.code_entries.size()) {
            const auto res = execute_code(static_cast<std::uint32_t>(code_id), &global_, &global_);
            if (!res) {
                return res.error();
            }
        }
    }

    // 2. Load first room.
    std::int32_t first_room = -1;
    if (!data_->gen8.room_order.empty()) {
        first_room = static_cast<std::int32_t>(data_->gen8.room_order[0]);
    } else if (!data_->rooms.empty()) {
        first_room = 0;
    }

    if (game_ended_) return end_game();
    if (first_room >= 0) {
        return load_room(first_room);
    }
    return Status::ok_result();
}

Status Vm::leave_room(bool ending_game) {
    if (current_room_index_ < 0) return Status::ok_result();

    if (const Status s = perform_event_all(kEvOther, kEvOtherRoomEnd); !s) return s;
    if (ending_game) {
        if (const Status s = perform_event_all(kEvOther, kEvOtherGameEnd); !s) return s;
    }
    if (!ending_game && room_persistent_ && suspend_room_cb_) {
        flush_destroyed_instances();
        std::vector<InstanceHandle> residents;
        for (auto& handle : instances_) {
            InstanceObject* inst = handle.get();
            if (inst->persistent && inst->active) continue;
            unlink_instance_from_all_lists(inst);
            id_to_instance_.erase(inst->instance_id);
            if (inst->active) --active_instance_count_;
            residents.push_back(std::move(handle));
        }
        std::erase(instances_, nullptr);
        suspend_room_cb_(current_room_index_, std::move(residents));
        return Status::ok_result();
    }

    // Clean Up can create instances in the outgoing room. Those new instances
    // leave with the room without receiving the in-progress cleanup pass.
    const std::size_t departing_count = instances_.size();
    for (std::size_t i = 0; i < departing_count; ++i) {
        InstanceObject* inst = instances_[i].get();
        if (inst && (ending_game || !inst->persistent)) {
            if (const Status s = destroy_instance(inst, false); !s) return s;
        }
    }
    for (std::size_t i = departing_count; i < instances_.size(); ++i) {
        if (instances_[i]->active && !instances_[i]->destroyed && active_instance_count_ > 0u) {
            --active_instance_count_;
        }
        instances_[i]->active = false;
        instances_[i]->destroyed = true;
    }
    update_active_lists();
    flush_destroyed_instances();
    return Status::ok_result();
}

Status Vm::end_game() {
    game_ended_ = true;
    if (game_end_dispatched_) return Status::ok_result();
    game_end_dispatched_ = true;
    return leave_room(true);
}

Status Vm::load_room(std::int32_t room_index) {
    if (data_ == nullptr || room_index < 0 ||
        static_cast<std::size_t>(room_index) >= data_->rooms.size()) {
        return Error::make(ErrorCode::OutOfBounds, log_format("Invalid room index %d", room_index));
    }

    if (const Status s = leave_room(false); !s) return s;
    const RoomAsset& room = data_->rooms[static_cast<std::size_t>(room_index)];
    current_room_index_ = room_index;
    pending_room_goto_ = -1;
    room_width_ = static_cast<double>(room.width);
    room_height_ = static_cast<double>(room.height);
    room_speed_ = (room.speed > 0u) ? static_cast<double>(room.speed) : room_speed_;
    room_persistent_ = room.persistent;

    if (room_loaded_cb_) {
        room_loaded_cb_(room_index);
    }
    if (resume_room_cb_ && resume_room_cb_(room_index)) {
        const Status status = perform_event_all(kEvOther, kEvOtherRoomStart);
        flush_destroyed_instances();
        return status;
    }

    // Instantiate all room instances first (so cross-references by ID exist during Create).
    struct PendingCreate {
        InstanceObject* inst = nullptr;
        std::int32_t creation_code_id = -1;
        std::int32_t pre_create_code_id = -1;
    };
    std::vector<PendingCreate> created;
    created.reserve(room.instances.size());

    for (const RoomInstance& ri : room.instances) {
        if (ri.object_id < 0 || find_instance_by_id(ri.instance_id) != nullptr) continue;
        InstanceObject* inst = create_instance(
            static_cast<double>(ri.x),
            static_cast<double>(ri.y),
            ri.object_id,
            ri.instance_id,
            false,
            -1,
            -1);
        if (inst != nullptr) {
            inst->image_xscale = static_cast<double>(ri.scale_x);
            inst->image_yscale = static_cast<double>(ri.scale_y);
            inst->image_angle = static_cast<double>(ri.rotation);
            inst->mark_bbox_dirty();
            inst->image_blend = ri.color & 0x00FFFFFFu;
            inst->image_alpha = static_cast<float>((ri.color >> 24u) & 0xFFu) / 255.0f;
            if (ri.image_index >= 0) {
                inst->image_index = static_cast<double>(ri.image_index);
            }
            if (ri.image_speed >= 0.0f) {
                inst->image_speed = static_cast<double>(ri.image_speed);
            }
            created.push_back(PendingCreate{inst, ri.creation_code_id, ri.pre_create_code_id});
        }
    }

    if (!first_room_loaded_ && !room.instance_creation_order.empty()) {
        std::unordered_map<std::int32_t, std::size_t> rank;
        for (std::int32_t id : room.instance_creation_order) {
            rank.try_emplace(id, rank.size());
        }
        auto creation_rank = [&](const PendingCreate& pc) {
            const auto it = rank.find(pc.inst->instance_id);
            return it == rank.end() ? rank.size() : it->second;
        };
        std::stable_sort(created.begin(), created.end(), [&](const PendingCreate& a, const PendingCreate& b) {
            return creation_rank(a) < creation_rank(b);
        });
    }

    // Fire PreCreate -> Create -> Instance Creation Code for each newly created instance.
    for (const PendingCreate& pc : created) {
        if (pc.inst->destroyed) {
            continue;
        }
        if (pre_create_inst_cb_) {
            pre_create_inst_cb_(*pc.inst);
        }
        if (const Status s = perform_event_on_instance(pc.inst, pc.inst, kEvPreCreate, 0); !s) {
            return s;
        }
        if (pc.pre_create_code_id >= 0 &&
            static_cast<std::size_t>(pc.pre_create_code_id) < program_.code_entries.size()) {
            const auto r = execute_code(static_cast<std::uint32_t>(pc.pre_create_code_id), pc.inst, pc.inst);
            if (!r) return r.error();
        }
        if (!pc.inst->destroyed) {
            if (const Status s = perform_event_on_instance(pc.inst, pc.inst, kEvCreate, 0); !s) {
                return s;
            }
        }
        if (!pc.inst->destroyed && pc.creation_code_id >= 0 &&
            static_cast<std::size_t>(pc.creation_code_id) < program_.code_entries.size()) {
            const auto r = execute_code(static_cast<std::uint32_t>(pc.creation_code_id), pc.inst, pc.inst);
            if (!r) return r.error();
        }
    }

    // Fire Game Start once on the first room.
    update_active_lists();
    if (!first_room_loaded_) {
        first_room_loaded_ = true;
        if (const Status s = perform_event_all(kEvOther, kEvOtherGameStart); !s) {
            return s;
        }
        update_active_lists();
    }

    // Room creation code
    if (room.creation_code_id >= 0 &&
        static_cast<std::size_t>(room.creation_code_id) < program_.code_entries.size()) {
        const auto r = execute_code(static_cast<std::uint32_t>(room.creation_code_id), &global_, &global_);
        if (!r) return r.error();
        update_active_lists();
    }

    // Room Start
    if (const Status s = perform_event_all(kEvOther, kEvOtherRoomStart); !s) {
        return s;
    }

    update_active_lists();
    flush_destroyed_instances();
    return game_ended_ ? end_game() : Status::ok_result();
}

Status Vm::step_frame() {
    if (game_ended_) {
        return end_game();
    }
    ++frame_counter_;

    if (const Status s = run_step_events(); !s) return s;
    flush_destroyed_instances();

    (void)step_gc();

    if (game_ended_) return end_game();
    if (consume_game_restart()) return start_game();
    const std::int32_t target = consume_pending_room_goto();
    if (target >= 0) return load_room(target);

    return Status::ok_result();
}

// Room changes take effect between event phases. All recipients of the
// current phase finish before the runner skips the rest of the room's step.
bool Vm::finish_event_phase() {
    update_active_lists();
    return has_pending_transition();
}

Status Vm::run_step_events() {
    for (auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed) {
            inst->xprevious = inst->x;
            inst->yprevious = inst->y;
            inst->path_positionprevious = inst->path_position;
        }
    }

    // Begin Step
    if (const Status s = perform_event_all(kEvStep, kEvStepBegin); !s) return s;
    if (finish_event_phase()) return Status::ok_result();

    if (const Status s = dispatch_alarms(); !s) return s;
    if (finish_event_phase()) return Status::ok_result();

    // Injected key presses (KeyPress event + vk_anykey)
    if (!queued_key_presses_.empty()) {
        const std::vector<std::int32_t> presses = std::move(queued_key_presses_);
        queued_key_presses_.clear();
        for (std::int32_t vk : presses) {
            if (const Status s = perform_event_all(kEvKeyPress, vk); !s) return s;
            if (vk != kVkAnyKey) {
                if (const Status s = perform_event_all(kEvKeyPress, kVkAnyKey); !s) return s;
            }
        }
        if (finish_event_phase()) return Status::ok_result();
    }

    // Held keys (Keyboard event)
    if (!held_keys_.empty()) {
        for (std::int32_t vk : held_keys_) {
            if (const Status s = perform_event_all(kEvKeyboard, vk); !s) return s;
        }
        if (const Status s = perform_event_all(kEvKeyboard, kVkAnyKey); !s) return s;
        if (finish_event_phase()) return Status::ok_result();
    }

    // Normal Step
    if (const Status s = perform_event_all(kEvStep, kEvStepNormal); !s) return s;
    if (finish_event_phase()) return Status::ok_result();

    // Basic motion integration
    for (auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed) {
            inst->adapt_speed();
            if (inst->hspeed != 0.0 || inst->vspeed != 0.0) {
                inst->x += inst->hspeed;
                inst->y += inst->vspeed;
                inst->mark_bbox_dirty();
            }
        }
    }

    // Bbox collision events
    if (const Status s = dispatch_collisions([this](const InstanceObject& a, const InstanceObject& b) {
            return instances_collide_bbox(a, b);
        }); !s) return s;
    if (finish_event_phase()) return Status::ok_result();

    // End Step
    if (const Status s = perform_event_all(kEvStep, kEvStepEnd); !s) return s;
    update_active_lists();

    return Status::ok_result();
}

void Vm::inject_key_press(std::int32_t vk) {
    queued_key_presses_.push_back(vk);
}

void Vm::set_key_down(std::int32_t vk, bool down) {
    if (down) {
        held_keys_.insert(vk);
    } else {
        held_keys_.erase(vk);
    }
}

bool Vm::is_key_down(std::int32_t vk) const {
    return held_keys_.find(vk) != held_keys_.end();
}

// ---------------------------------------------------------------------------
// Object Runtime Tables, Intrusive Lists, & Event Dispatch
// ---------------------------------------------------------------------------

void Vm::build_object_runtime_tables() {
    object_info_.clear();
    event_objects_.clear();
    for (auto& list : step_event_objects_) {
        list.clear();
    }
    has_any_per_instance_mouse_events_ = false;
    has_any_outside_or_boundary_events_ = false;

    if (data_ == nullptr) {
        return;
    }

    const std::size_t n = data_->objects.size();
    object_info_.resize(n);

    for (std::size_t i = 0; i < n; ++i) {
        ObjectRuntimeInfo& info = object_info_[i];
        const ObjectAsset& src_oa = data_->objects[i];
        info.parent_id = src_oa.parent_id;
        info.sprite_index = src_oa.sprite_index;
        info.mask_index = src_oa.mask_index;
        info.depth = static_cast<double>(src_oa.depth);
        info.visible = src_oa.visible;
        info.solid = src_oa.solid;
        info.persistent = src_oa.persistent;

        // Build ancestor chain [self, parent, grandparent, ...], cycle-safe.
        std::int32_t cur = static_cast<std::int32_t>(i);
        int depth = 0;
        while (cur >= 0 && static_cast<std::size_t>(cur) < n && depth < 64) {
            if (std::find(info.ancestors.begin(), info.ancestors.end(), cur) != info.ancestors.end()) {
                break;
            }
            info.ancestors.push_back(cur);
            cur = data_->objects[static_cast<std::size_t>(cur)].parent_id;
            ++depth;
        }

        // Precompute effective event handlers along the inheritance chain.
        // First object in ancestor order defining (etype, subtype) wins (even if empty, matching GM).
        std::unordered_set<std::uint64_t> seen_events;
        for (std::int32_t anc : info.ancestors) {
            const ObjectAsset& oa = data_->objects[static_cast<std::size_t>(anc)];
            for (std::size_t et = 0; et < oa.events.size(); ++et) {
                for (const EventEntry& ev : oa.events[et]) {
                    const std::int32_t etype = static_cast<std::int32_t>(et);
                    const std::int32_t subtype = static_cast<std::int32_t>(ev.subtype);
                    const std::uint64_t key = make_event_key(etype, subtype);
                    if (!seen_events.insert(key).second) {
                        continue;
                    }
                    EffectiveEventHandler handler{};
                    handler.owner_obj = anc;
                    for (const EventAction& act : ev.actions) {
                        if (act.code_id >= 0) {
                            handler.code_ids.push_back(act.code_id);
                        }
                    }
                    if (!handler.code_ids.empty()) {
                        info.effective_events.emplace(key, std::move(handler));
                    }
                }
            }
        }

        // Populate fast lookup tables from effective events.
        for (const auto& [key, handler] : info.effective_events) {
            const std::int32_t etype = static_cast<std::int32_t>(static_cast<std::uint32_t>(key >> 32u));
            const std::int32_t subtype = static_cast<std::int32_t>(static_cast<std::uint32_t>(key & 0xFFFFFFFFu));
            const std::int32_t obj_idx = static_cast<std::int32_t>(i);
            event_objects_[key].push_back(obj_idx);

            if (etype == kEvStep && subtype >= 0 && subtype < 3) {
                step_event_objects_[static_cast<std::size_t>(subtype)].push_back(obj_idx);
            } else if (etype == kEvCollision) {
                info.collision_targets.push_back(subtype);
            } else if (etype == kEvDraw && subtype == 0) {
                info.draw_normal_handler = &handler;
            } else if (etype == kEvMouse && subtype >= 0 && subtype <= 11) {
                info.has_per_instance_mouse_events = true;
                has_any_per_instance_mouse_events_ = true;
            } else if (etype == kEvOther && subtype == kEvOtherOutsideRoom) {
                info.has_outside_room_event = true;
                has_any_outside_or_boundary_events_ = true;
            } else if (etype == kEvOther && subtype == kEvOtherIntersectBoundary) {
                info.has_intersect_boundary_event = true;
                has_any_outside_or_boundary_events_ = true;
            }
        }
    }

    // Expand inherited collision events to concrete pairs once. Both handlers run on
    // a single contact, even if they were declared on different ancestor objects.
    std::vector<std::vector<std::int32_t>> descendants(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (const auto ancestor : object_info_[i].ancestors) {
            descendants[ancestor].push_back(static_cast<std::int32_t>(i));
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        auto& targets = object_info_[i].collision_targets;
        std::vector<std::int32_t> partners;
        for (const auto target : targets) {
            if (target < 0 || static_cast<std::size_t>(target) >= n) continue;
            for (const auto partner : descendants[target]) {
                if (static_cast<std::size_t>(partner) < i &&
                    has_event(partner, kEvCollision, static_cast<std::int32_t>(i))) continue;
                partners.push_back(partner);
            }
        }
        std::sort(partners.begin(), partners.end());
        partners.erase(std::unique(partners.begin(), partners.end()), partners.end());
        targets = std::move(partners);
    }
}

const ObjectRuntimeInfo* Vm::object_info(std::int32_t object_index) const noexcept {
    if (object_index < 0 || static_cast<std::size_t>(object_index) >= object_info_.size()) {
        return nullptr;
    }
    return &object_info_[static_cast<std::size_t>(object_index)];
}

void Vm::link_instance_to_object_lists(InstanceObject* inst) {
    if (inst == nullptr || inst->in_object_lists) {
        return;
    }
    if (inst->object_index < 0 || static_cast<std::size_t>(inst->object_index) >= object_info_.size()) {
        return;
    }
    ObjectRuntimeInfo& info = object_info_[static_cast<std::size_t>(inst->object_index)];
    info.direct_instances.push_back(inst);
    inst->direct_list_it = std::prev(info.direct_instances.end());

    inst->recursive_list_iters.clear();
    inst->recursive_list_iters.reserve(info.ancestors.size());
    for (std::int32_t anc : info.ancestors) {
        auto& rlist = object_info_[static_cast<std::size_t>(anc)].recursive_instances;
        rlist.push_back(inst);
        inst->recursive_list_iters.emplace_back(anc, std::prev(rlist.end()));
    }
    inst->in_object_lists = true;

    if (!info.collision_targets.empty() && !inst->in_collidable_list) {
        collidable_instances_.push_back(inst);
        inst->collidable_list_it = std::prev(collidable_instances_.end());
        inst->in_collidable_list = true;
    }
}

void Vm::unlink_instance_from_object_lists(InstanceObject* inst) {
    if (inst == nullptr) {
        return;
    }
    if (inst->in_object_lists) {
        const auto linked_type = inst->previous_object_index >= 0 ? inst->previous_object_index : inst->object_index;
        if (linked_type >= 0 && static_cast<std::size_t>(linked_type) < object_info_.size()) {
            object_info_[static_cast<std::size_t>(linked_type)].direct_instances.erase(inst->direct_list_it);
        }
        for (const auto& [anc, it] : inst->recursive_list_iters) {
            if (anc >= 0 && static_cast<std::size_t>(anc) < object_info_.size()) {
                object_info_[static_cast<std::size_t>(anc)].recursive_instances.erase(it);
            }
        }
        inst->recursive_list_iters.clear();
        inst->in_object_lists = false;
    }
    if (inst->in_collidable_list) {
        collidable_instances_.erase(inst->collidable_list_it);
        inst->in_collidable_list = false;
    }
}

void Vm::link_instance_to_depth_list(InstanceObject* inst) {
    if (inst == nullptr || inst->in_depth_list) {
        return;
    }
    const double d = inst->depth;
    // Exact mirror of official WAD 15 Run_Room->m_Active (which stores ascending depth with
    // equal-depth ties appended after older instances, and draws backwards from m_pLast to
    // m_pFirst). Storing the reversed order here gives:
    //   - begin()->end(): descending depth, newest-first at equal depth (DoSlowDrawRoom / ExecuteDrawEvent)
    //   - rbegin()->rend(): ascending depth, oldest-first at equal depth (Perform_Event_All)
    auto it = depth_ordered_active_.begin();
    while (it != depth_ordered_active_.end() && (*it)->current_depth > d) {
        ++it;
    }
    inst->current_depth = d;
    inst->depth_list_it = depth_ordered_active_.insert(it, inst);
    inst->in_depth_list = true;
}

void Vm::unlink_instance_from_depth_list(InstanceObject* inst) {
    if (inst == nullptr || !inst->in_depth_list) {
        return;
    }
    depth_ordered_active_.erase(inst->depth_list_it);
    inst->in_depth_list = false;
}

void Vm::unlink_instance_from_all_lists(InstanceObject* inst) {
    unlink_instance_from_object_lists(inst);
    unlink_instance_from_depth_list(inst);
}

void Vm::set_instance_depth(InstanceObject* inst, double new_depth) {
    if (inst == nullptr) {
        return;
    }
    if (layer_depth_cb_ && !inst->destroyed) layer_depth_cb_(*inst, new_depth);
    inst->depth = new_depth;
    if (!inst->destroyed && inst->in_depth_list && inst->depth != inst->current_depth && !inst->depth_change_queued) {
        inst->depth_change_queued = true;
        pending_depth_changes_.push_back(inst);
    }
}

void Vm::set_instance_active(InstanceObject* inst, bool active) {
    if (inst == nullptr || inst->destroyed) {
        return;
    }
    if (inst->active == active) {
        return;
    }
    inst->active = active;
    if (active) {
        ++active_instance_count_;
    } else if (active_instance_count_ > 0u) {
        --active_instance_count_;
    }
    if (!inst->active_change_queued) {
        inst->active_change_queued = true;
        pending_active_changes_.push_back(inst);
    }
}

void Vm::update_active_lists() {
    // ChangeInstanceTypes runs before depth and activation changes. Event handlers
    // can change the type of the next node in the list currently being traversed.
    for (InstanceObject* inst : pending_object_changes_) {
        unlink_instance_from_object_lists(inst);
        inst->previous_object_index = -1;
        if (inst->active && !inst->destroyed) {
            link_instance_to_object_lists(inst);
        }
    }
    pending_object_changes_.clear();

    // Apply deferred depth changes (WAD 15 ChangeInstanceDepths).
    if (!pending_depth_changes_.empty()) {
        for (InstanceObject* inst : pending_depth_changes_) {
            if (inst != nullptr) {
                inst->depth_change_queued = false;
                if (inst->in_depth_list) {
                    unlink_instance_from_depth_list(inst);
                }
            }
        }
        for (InstanceObject* inst : pending_depth_changes_) {
            if (inst != nullptr && !inst->destroyed && inst->active) {
                link_instance_to_depth_list(inst);
            }
        }
        pending_depth_changes_.clear();
    }

    // 2. Apply deferred activate/deactivate list moves (WAD 15 CRoom::UpdateActive).
    if (!pending_active_changes_.empty()) {
        for (InstanceObject* inst : pending_active_changes_) {
            if (inst == nullptr) continue;
            inst->active_change_queued = false;
            if (!inst->destroyed && inst->active) {
                link_instance_to_object_lists(inst);
                link_instance_to_depth_list(inst);
            } else {
                unlink_instance_from_all_lists(inst);
            }
        }
        pending_active_changes_.clear();
    }
}

InstanceObject* Vm::create_instance(
    double x,
    double y,
    std::int32_t object_index,
    std::int32_t forced_id,
    bool run_create_events,
    std::int32_t creation_code_id,
    std::int32_t pre_create_code_id,
    bool override_depth,
    double initial_depth,
    std::int32_t layer_id,
    const RValue* initial_vars) {
    if (object_index < 0 || data_ == nullptr ||
        static_cast<std::size_t>(object_index) >= data_->objects.size()) {
        return nullptr;
    }
    if (forced_id < 0 && next_instance_id_ > std::numeric_limits<std::int32_t>::max()) return nullptr;
    InstanceHandle inst(heap_.alloc_instance());
    inst->add_ref(); // The world holds one reference until the instance is removed.
    if (forced_id >= 0) {
        inst->instance_id = forced_id;
        next_instance_id_ = std::max(next_instance_id_, static_cast<std::int64_t>(forced_id) + 1);
    } else {
        inst->instance_id = static_cast<std::int32_t>(next_instance_id_++);
    }

    inst->object_index = object_index;
    inst->x = x;
    inst->y = y;
    inst->xstart = x;
    inst->ystart = y;
    inst->xprevious = x;
    inst->yprevious = y;

    const ObjectRuntimeInfo& oi = object_info_[static_cast<std::size_t>(object_index)];
    inst->sprite_index = oi.sprite_index;
    inst->mask_index = oi.mask_index;
    inst->visible = oi.visible;
    inst->solid = oi.solid;
    inst->persistent = oi.persistent;
    inst->depth = override_depth ? initial_depth : oi.depth;
    inst->layer_id = layer_id;
    if (bind_layer_cb_ && !bind_layer_cb_(*inst, forced_id >= 0)) return nullptr;
    inst->current_depth = inst->depth;
    inst->create_counter = current_create_counter_;
    inst->bbox_dirty = true;

    InstanceObject* raw = inst.get();
    id_to_instance_[raw->instance_id] = raw;
    instances_.push_back(std::move(inst));
    ++active_instance_count_;
    link_instance_to_object_lists(raw);
    link_instance_to_depth_list(raw);

    if (run_create_events) {
        if (pre_create_inst_cb_) {
            pre_create_inst_cb_(*raw);
        }
        (void)perform_event_on_instance(raw, raw, kEvPreCreate, 0);
        if (pre_create_code_id >= 0 &&
            static_cast<std::size_t>(pre_create_code_id) < program_.code_entries.size()) {
            (void)execute_code(static_cast<std::uint32_t>(pre_create_code_id), raw, raw);
        }
        if (!raw->destroyed && initial_vars && initial_vars->is_object()) {
            const auto* vars = initial_vars->v.obj;
            for (auto id : vars->var_order_ids()) {
                const auto* field = vars->find_own_var_id(id);
                if (!field) continue;
                RValue value = *field;
                if (value.is_method()) {
                    const auto* method = static_cast<const MethodObject*>(value.v.obj);
                    if (method->bound_self() == vars) {
                        auto* bound = heap_.alloc_method();
                        bound->code_id = method->code_id;
                        bound->func_id = method->func_id;
                        bound->set_bound_self(raw);
                        value = RValue::make_method(bound);
                    }
                }
                const auto it = builtin_var_name_to_id_.find(heap_.var_name_by_id(id));
                if (it != builtin_var_name_to_id_.end() && builtin_vars_[it->second].is_instance_var) {
                    write_builtin_var_by_id(it->second, raw, 0, value);
                } else {
                    raw->set_var_id(id, std::move(value));
                }
            }
        }
        if (!raw->destroyed) {
            (void)perform_event_on_instance(raw, raw, kEvCreate, 0);
        }
        if (!raw->destroyed && creation_code_id >= 0 &&
            static_cast<std::size_t>(creation_code_id) < program_.code_entries.size()) {
            (void)execute_code(static_cast<std::uint32_t>(creation_code_id), raw, raw);
        }
    }

    return raw;
}

Status Vm::destroy_instance(InstanceObject* inst, bool run_destroy_event) {
    if (inst == nullptr || inst->destroyed || inst->destroying) return Status::ok_result();
    inst->destroying = true;
    Status result;
    if (run_destroy_event) {
        result = perform_event_on_instance(inst, inst, kEvDestroy, 0);
    }
    if (result) {
        result = perform_event_on_instance(inst, inst, kEvCleanUp, 0);
    }
    if (inst->active && active_instance_count_ > 0u) {
        --active_instance_count_;
    }
    if (remove_layer_cb_) remove_layer_cb_(inst->instance_id);
    if (destroyed_inst_cb_) destroyed_inst_cb_(inst->instance_id);
    inst->destroyed = true;
    inst->active = false;
    return result;
}

Status Vm::change_instance(InstanceObject* inst, std::int32_t new_object_index, bool perform_events) {
    if (inst == nullptr || inst->destroyed || data_ == nullptr || inst->object_index == new_object_index ||
        new_object_index < 0 || static_cast<std::size_t>(new_object_index) >= data_->objects.size()) {
        return Status::ok_result();
    }
    const bool modern = data_->profile.is_gms2;
    if (perform_events && !inst->destroying && !inst->running_change_destroy) {
        inst->running_change_destroy = true;
        Status s = perform_event_on_instance(inst, inst, kEvDestroy, 0);
        if (s && modern && !inst->destroyed) {
            s = perform_event_on_instance(inst, inst, kEvCleanUp, 0);
        }
        inst->running_change_destroy = false;
        if (!s) return s;
        if (inst->destroyed) return Status::ok_result();
    }
    if (inst->previous_object_index < 0) {
        inst->previous_object_index = inst->object_index;
        pending_object_changes_.push_back(inst);
    }
    const ObjectRuntimeInfo& oi = object_info_[static_cast<std::size_t>(new_object_index)];
    inst->object_index = new_object_index;
    if (!modern || oi.sprite_index != inst->sprite_index) {
        inst->sprite_index = oi.sprite_index;
        const SpriteAsset* sprite = lookup_sprite(oi.sprite_index);
        const auto frame_count = sprite ? sprite->frame_count() : 0u;
        if (std::trunc(inst->image_index) >= static_cast<double>(frame_count)) {
            inst->image_index = 0.0;
        }
    }
    inst->mask_index = oi.mask_index;
    inst->visible = oi.visible;
    inst->solid = oi.solid;
    inst->persistent = oi.persistent;
    if (!modern) set_instance_depth(inst, oi.depth);
    inst->mark_bbox_dirty();
    if (perform_events && !inst->destroyed) {
        if (modern) {
            if (const Status s = perform_event_on_instance(inst, inst, kEvPreCreate, 0); !s) return s;
        }
        return perform_event_on_instance(inst, inst, kEvCreate, 0);
    }
    return Status::ok_result();
}

const SpriteAsset* Vm::lookup_sprite(std::int32_t sprite_index) const noexcept {
    if (sprite_lookup_fn_ != nullptr) {
        return sprite_lookup_fn_(user_data_, sprite_index);
    }
    if (data_ != nullptr && sprite_index >= 0 &&
        static_cast<std::size_t>(sprite_index) < data_->sprites.size()) {
        return &data_->sprites[static_cast<std::size_t>(sprite_index)];
    }
    return nullptr;
}

void Vm::flush_destroyed_instances() {
    update_active_lists();
    std::erase_if(instances_, [this](const InstanceHandle& inst) {
        if (!inst) return true;
        if (!inst->destroyed) return false;
        unlink_instance_from_all_lists(inst.get());
        const auto it = id_to_instance_.find(inst->instance_id);
        if (it != id_to_instance_.end() && it->second == inst.get()) {
            id_to_instance_.erase(it);
        }
        return true;
    });
}

void Vm::restore_game_state(std::int32_t room, std::int32_t pending_room, std::int32_t last_id,
                            double score, double lives, double health, GlobalScope& globals) {
    clear_all_instances();
    global_.clear_references();
    for (const auto id : globals.var_order_ids()) {
        global_.set_var_id(id, *globals.find_own_var_id(id));
    }
    global_.declared_variables = std::move(globals.declared_variables);
    current_room_index_ = room;
    pending_room_goto_ = pending_room;
    next_instance_id_ = static_cast<std::int64_t>(last_id) + 1;
    score_ = score;
    lives_ = lives;
    health_ = health;
    first_room_loaded_ = true;
}

void Vm::restore_room_state(double width, double height, double speed, bool persistent,
                            std::vector<InstanceHandle> instances) {
    room_width_ = width;
    room_height_ = height;
    room_speed_ = speed;
    room_persistent_ = persistent;
    for (auto& handle : instances) {
        InstanceObject* inst = handle.get();
        if (id_to_instance_.contains(inst->instance_id)) continue;
        id_to_instance_[inst->instance_id] = inst;
        inst->create_counter = current_create_counter_;
        inst->mark_bbox_dirty();
        inst->current_depth = inst->depth;
        if (inst->active && !inst->destroyed) {
            ++active_instance_count_;
            link_instance_to_object_lists(inst);
            link_instance_to_depth_list(inst);
        }
        instances_.push_back(std::move(handle));
    }
}

void Vm::clear_all_instances() {
    pending_object_changes_.clear();
    pending_depth_changes_.clear();
    pending_active_changes_.clear();
    depth_ordered_active_.clear();
    collidable_instances_.clear();
    for (ObjectRuntimeInfo& info : object_info_) {
        info.direct_instances.clear();
        info.recursive_instances.clear();
    }
    for (const auto& inst : instances_) {
        if (inst) {
            inst->active = false;
            inst->destroyed = true;
            inst->in_depth_list = false;
            inst->in_object_lists = false;
            inst->previous_object_index = -1;
            inst->in_collidable_list = false;
            inst->depth_change_queued = false;
            inst->active_change_queued = false;
            inst->recursive_list_iters.clear();
        }
    }
    active_instance_count_ = 0u;
    id_to_instance_.clear();
    instances_.clear();
}

const EffectiveEventHandler* Vm::find_event_handler(
    std::int32_t object_index,
    std::int32_t event_type,
    std::int32_t subtype) const noexcept {
    if (object_index < 0 || static_cast<std::size_t>(object_index) >= object_info_.size()) {
        return nullptr;
    }
    const ObjectRuntimeInfo& info = object_info_[static_cast<std::size_t>(object_index)];
    if (event_type == kEvDraw && subtype == 0) {
        return info.draw_normal_handler;
    }
    if (event_type == kEvCollision) {
        if (const ObjectRuntimeInfo* target = object_info(subtype)) {
            for (const auto ancestor : target->ancestors) {
                const auto it = info.effective_events.find(make_event_key(event_type, ancestor));
                if (it != info.effective_events.end()) return &it->second;
            }
            return nullptr;
        }
    }
    const auto it = info.effective_events.find(make_event_key(event_type, subtype));
    return (it != info.effective_events.end()) ? &it->second : nullptr;
}

bool Vm::has_event(std::int32_t object_index, std::int32_t event_type, std::int32_t subtype) const {
    return find_event_handler(object_index, event_type, subtype) != nullptr;
}

InstanceObject* Vm::find_instance_by_id(std::int32_t instance_id) const {
    const auto it = id_to_instance_.find(instance_id);
    if (it != id_to_instance_.end() && it->second != nullptr && !it->second->destroyed) {
        return it->second;
    }
    return nullptr;
}

bool Vm::is_object_or_ancestor(std::int32_t child_obj, std::int32_t target_obj) const noexcept {
    if (child_obj < 0 || target_obj < 0) {
        return false;
    }
    if (child_obj == target_obj) {
        return true;
    }
    if (static_cast<std::size_t>(child_obj) < object_info_.size()) {
        const auto& anc = object_info_[static_cast<std::size_t>(child_obj)].ancestors;
        return std::find(anc.begin(), anc.end(), target_obj) != anc.end();
    }
    std::int32_t cur = child_obj;
    int depth = 0;
    while (cur >= 0 && static_cast<std::size_t>(cur) < object_parent_.size() && depth < 64) {
        if (cur == target_obj) {
            return true;
        }
        cur = object_parent_[static_cast<std::size_t>(cur)];
        ++depth;
    }
    return false;
}

InstanceObject* Vm::find_first_instance_of(std::int32_t object_index) const {
    InstanceObject* found = nullptr;
    for_each_matching_instance(object_index, [&](InstanceObject* inst) {
        found = inst;
        return false;
    });
    return found;
}

std::vector<InstanceObject*> Vm::find_all_instances_of(std::int32_t object_index) const {
    std::vector<InstanceObject*> result;
    for_each_matching_instance(object_index, [&](InstanceObject* inst) {
        result.push_back(inst);
        return true;
    });
    return result;
}

std::size_t Vm::count_instances_of(std::int32_t object_index) const {
    if (object_index == kScopeAll) {
        return active_instance_count_;
    }
    std::size_t count = 0;
    for_each_matching_instance(object_index, [&](InstanceObject*) {
        ++count;
        return true;
    });
    return count;
}

Status Vm::execute_event_handler(
    InstanceObject* inst,
    InstanceObject* other,
    std::int32_t event_type,
    std::int32_t subtype,
    const EffectiveEventHandler& handler) {
    if (inst == nullptr || inst->destroyed) {
        return Status::ok_result();
    }
    for (std::int32_t cid : handler.code_ids) {
        if (inst->destroyed) break;
        if (cid >= 0 && static_cast<std::size_t>(cid) < program_.code_entries.size()) {
            const auto res = execute_code(
                static_cast<std::uint32_t>(cid),
                inst,
                (other != nullptr) ? other : inst,
                nullptr,
                0,
                false,
                handler.owner_obj,
                event_type,
                subtype);
            if (!res) {
                return res.error();
            }
        }
    }
    return Status::ok_result();
}

Status Vm::perform_event_on_instance(
    InstanceObject* inst,
    InstanceObject* other,
    std::int32_t event_type,
    std::int32_t subtype) {
    if (inst == nullptr || inst->destroyed) {
        return Status::ok_result();
    }
    const EffectiveEventHandler* handler = find_event_handler(inst->object_index, event_type, subtype);
    if (handler == nullptr) {
        return Status::ok_result();
    }
    return execute_event_handler(inst, other, event_type, subtype, *handler);
}

Status Vm::dispatch_alarms() {
    const auto cutoff = advance_create_counter();
    for (std::int32_t slot = 0; slot < InstanceObject::kAlarmCount; ++slot) {
        const auto it = event_objects_.find(make_event_key(kEvAlarm, slot));
        if (it != event_objects_.end()) {
            if (const Status s = dispatch_object_event(it->second, kEvAlarm, slot, cutoff); !s) return s;
        }
    }
    return Status::ok_result();
}

Status Vm::perform_event_all(std::int32_t event_type, std::int32_t subtype) {
    const std::uint64_t key = make_event_key(event_type, subtype);

    // Draw events (Draw Begin/End, Draw GUI Begin/Normal/End) iterate in maintained depth order
    // (higher depth first, equal depth in creation order), matching WAD 15 ExecuteDrawEvent.
    if (event_type == kEvDraw) {
        const auto eit = event_objects_.find(key);
        if (eit == event_objects_.end() || eit->second.empty()) {
            return Status::ok_result();
        }
        const std::uint64_t cutoff = current_create_counter_++;
        for (auto it = depth_ordered_active_.begin(); it != depth_ordered_active_.end();) {
            InstanceObject* inst = *it;
            ++it;
            if (inst == nullptr || inst->destroyed || !inst->active || !inst->visible ||
                inst->create_counter > cutoff) {
                continue;
            }
            const EffectiveEventHandler* handler = find_event_handler(inst->object_index, event_type, subtype);
            if (handler != nullptr) {
                if (const Status s = execute_event_handler(inst, inst, event_type, subtype, *handler); !s) {
                    return s;
                }
            }
        }
        return Status::ok_result();
    }

    const std::vector<std::int32_t>* eligible_objs = nullptr;
    if (event_type == kEvStep && subtype >= 0 && subtype < 3) {
        eligible_objs = &step_event_objects_[static_cast<std::size_t>(subtype)];
    } else {
        const auto eit = event_objects_.find(key);
        if (eit != event_objects_.end()) {
            eligible_objs = &eit->second;
        }
    }
    if (eligible_objs == nullptr || eligible_objs->empty()) {
        return Status::ok_result();
    }

    const std::uint64_t cutoff = current_create_counter_++;
    // HandleStep, HandleKey/Press/Release and HandleMouseGlobal use per-object lists.
    // Perform_Event_All broadcasts (including Room Start/End) traverse the room's
    // active list from lowest depth to highest, retaining insertion order at equal depth
    // (exact reverse of depth_ordered_active_).
    if (event_type != kEvStep && event_type != kEvKeyboard && event_type != kEvKeyPress &&
        event_type != kEvKeyRelease && event_type != kEvMouse) {
        std::vector<std::int32_t> recipients;
        recipients.reserve(depth_ordered_active_.size());
        for (auto it = depth_ordered_active_.rbegin(); it != depth_ordered_active_.rend(); ++it) {
            InstanceObject* inst = *it;
            if (inst->active && !inst->destroyed && has_event(inst->object_index, event_type, subtype)) {
                recipients.push_back(inst->instance_id);
            }
        }
        for (std::int32_t id : recipients) {
            InstanceObject* inst = find_instance_by_id(id);
            if (!inst || !inst->active || inst->create_counter > cutoff) continue;
            if (const Status s = perform_event_on_instance(inst, inst, event_type, subtype); !s) return s;
        }
        return Status::ok_result();
    }

    return dispatch_object_event(*eligible_objs, event_type, subtype, cutoff);
}

Status Vm::dispatch_object_event(const std::vector<std::int32_t>& objects, std::int32_t event_type,
                                 std::int32_t subtype, std::uint64_t cutoff) {
    for (std::int32_t obj_idx : objects) {
        const ObjectRuntimeInfo& oinfo = object_info_[static_cast<std::size_t>(obj_idx)];
        if (oinfo.direct_instances.empty()) {
            continue;
        }
        const EffectiveEventHandler* handler = find_event_handler(obj_idx, event_type, subtype);
        if (handler == nullptr) {
            continue;
        }
        for (auto it = oinfo.direct_instances.begin(); it != oinfo.direct_instances.end();) {
            InstanceObject* inst = *it;
            ++it;
            if (inst == nullptr || inst->destroyed || !inst->active || inst->create_counter > cutoff) {
                continue;
            }
            // List membership is stable during dispatch; the effective handler belongs
            // to the instance's current type if an earlier recipient changed it.
            const auto* current = inst->object_index == obj_idx ? handler
                : find_event_handler(inst->object_index, event_type, subtype);
            if (current == nullptr) continue;
            if (event_type == kEvAlarm) {
                auto& timer = inst->alarm[static_cast<std::size_t>(subtype)];
                // Leave zero visible to the handler. On the next tick it becomes -1.
                if (timer < 0 || --timer != 0) continue;
            }
            if (const Status s = execute_event_handler(inst, inst, event_type, subtype, *current); !s) return s;
        }
    }
    return Status::ok_result();
}

Status Vm::perform_inherited_event() {
    CallFrame* f = current_frame();
    if (f == nullptr || f->event_owner_obj < 0 || f->event_type < 0) {
        return Status::ok_result();
    }
    if (static_cast<std::size_t>(f->event_owner_obj) >= object_parent_.size()) {
        return Status::ok_result();
    }
    const std::int32_t parent_obj = object_parent_[static_cast<std::size_t>(f->event_owner_obj)];
    if (parent_obj < 0) {
        return Status::ok_result();
    }

    const EffectiveEventHandler* handler = find_event_handler(parent_obj, f->event_type, f->event_subtype);
    if (handler == nullptr) {
        return Status::ok_result();
    }
    for (std::int32_t cid : handler->code_ids) {
        if (cid >= 0 && static_cast<std::size_t>(cid) < program_.code_entries.size()) {
            const auto res = execute_code(
                static_cast<std::uint32_t>(cid),
                f->self,
                f->other,
                nullptr,
                0,
                false,
                handler->owner_obj,
                f->event_type,
                f->event_subtype);
            if (!res) {
                return res.error();
            }
        }
    }
    return Status::ok_result();
}

namespace {

bool uses_wad16_collision_bounds(const GameData& data) noexcept {
    return data.profile.wad_version == 16 && !data.profile.is_gms2;
}

// WAD 16 stores integer pixel bounds. Keep the upper edges exclusive here
// so the same box can be used by all of the runtime's collision queries.
InstanceBBox wad16_collision_bounds(const InstanceObject& inst, const SpriteAsset& spr,
                                    double at_x, double at_y, bool truncate) {
    const auto pixel = [truncate](float value) {
        return truncate ? std::trunc(value) : std::nearbyint(value);
    };
    const float x = static_cast<float>(at_x);
    const float y = static_cast<float>(at_y);
    const float sx = static_cast<float>(inst.image_xscale);
    const float sy = static_cast<float>(inst.image_yscale);
    const float left = static_cast<float>(spr.bbox_left - spr.origin_x) * sx;
    const float top = static_cast<float>(spr.bbox_top - spr.origin_y) * sy;
    if (inst.image_angle == 0.0) {
        // The far edge is measured from the already quantized near edge.
        const float x0 = pixel(x + left);
        const float y0 = pixel(y + top);
        const float x1 = pixel(x0 + static_cast<float>(spr.bbox_right - spr.bbox_left + 1) * sx);
        const float y1 = pixel(y0 + static_cast<float>(spr.bbox_bottom - spr.bbox_top + 1) * sy);
        return {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1), true};
    }

    const float right = static_cast<float>(spr.bbox_right + 1 - spr.origin_x) * sx;
    const float bottom = static_cast<float>(spr.bbox_bottom + 1 - spr.origin_y) * sy;
    const float radians = static_cast<float>(inst.image_angle) * static_cast<float>(kPi / 180.0);
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {
        pixel((x + std::min(c * left, c * right)) + std::min(s * top, s * bottom)),
        pixel((std::min(c * top, c * bottom) - std::max(s * left, s * right)) + y),
        pixel((std::max(c * left, c * right) + std::max(s * top, s * bottom)) + x),
        pixel((std::max(c * top, c * bottom) - std::min(s * left, s * right)) + y),
        true
    };
}

} // namespace

InstanceBBox Vm::compute_instance_bbox(const InstanceObject& inst, double at_x, double at_y) const {
    InstanceBBox box{};
    const std::int32_t spr_id = (inst.mask_index >= 0) ? inst.mask_index : inst.sprite_index;
    const SpriteAsset* spr_ptr = lookup_sprite(spr_id);
    if (spr_ptr == nullptr) {
        return box;
    }
    const SpriteAsset& spr = *spr_ptr;
    if (uses_wad16_collision_bounds(*data_)) {
        constexpr std::uint64_t use_fast_collision = 1ull << 26;
        const bool truncate = (data_->options.flags & use_fast_collision) != 0 &&
                              !data_->profile.compat.collision_compatibility;
        return wad16_collision_bounds(inst, spr, at_x, at_y, truncate);
    }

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

const InstanceBBox& Vm::get_instance_bbox(const InstanceObject& inst) const {
    if (inst.bbox_dirty) {
        inst.cached_bbox = compute_instance_bbox(inst, inst.x, inst.y);
        inst.bbox_dirty = false;
    }
    return inst.cached_bbox;
}

InstanceBBox Vm::get_runner_bbox(const InstanceObject& inst) const {
    InstanceBBox box = get_instance_bbox(inst);
    const bool legacy = !data_->profile.is_gms2;
    if (!box.valid) {
        const double x = legacy ? std::trunc(static_cast<float>(inst.x)) : inst.x;
        const double y = legacy ? std::trunc(static_cast<float>(inst.y)) : inst.y;
        return {x, y, x, y, true};
    }
    if (legacy || data_->profile.compat.collision_compatibility) {
        // The collision engine uses exclusive far edges. Older runners store
        // the last occupied pixel in the rectangle passed to distance queries.
        box.left = std::trunc(box.left);
        box.top = std::trunc(box.top);
        box.right = std::trunc(box.right) - 1.0;
        box.bottom = std::trunc(box.bottom) - 1.0;
    }
    return box;
}

bool Vm::instances_collide_bbox(const InstanceObject& a, const InstanceObject& b) const {
    const InstanceBBox& ab = get_instance_bbox(a);
    const InstanceBBox& bb = get_instance_bbox(b);
    if (!ab.valid || !bb.valid) {
        return false;
    }
    return (ab.left < bb.right) && (ab.right > bb.left) && (ab.top < bb.bottom) && (ab.bottom > bb.top);
}

Status Vm::dispatch_collisions(
    const std::function<bool(const InstanceObject&, const InstanceObject&)>& collide,
    const std::function<void(InstanceObject&)>& advance_path) {
    if (data_ == nullptr || collidable_instances_.empty()) return Status::ok_result();

    const bool retry_motion = !data_->profile.is_gms2 || data_->profile.compat.collision_compatibility;
    auto restore_position = [](InstanceObject& inst) {
        inst.x = inst.xprevious;
        inst.y = inst.yprevious;
        inst.path_position = inst.path_positionprevious;
        inst.mark_bbox_dirty();
    };
    auto retry_position = [&](InstanceObject& inst) {
        if (inst.path_index >= 0 && advance_path) advance_path(inst);
        inst.x += inst.hspeed;
        inst.y += inst.vspeed;
        inst.mark_bbox_dirty();
    };

    const std::uint64_t cutoff = advance_create_counter();
    for (auto it = collidable_instances_.begin(); it != collidable_instances_.end();) {
        InstanceObject* inst = *it++;
        if (inst->destroyed || !inst->active || inst->create_counter > cutoff) continue;
        const auto source_object = inst->object_index;
        const ObjectRuntimeInfo* info = object_info(source_object);
        if (info == nullptr) continue;
        for (const auto target : info->collision_targets) {
            if (inst->destroyed || !inst->active || inst->object_index != source_object) break;
            const auto& candidates = object_info_[target].direct_instances;
            for (auto oit = candidates.begin(); oit != candidates.end();) {
                InstanceObject* other = *oit++;
                if (inst->destroyed || !inst->active || inst->object_index != source_object) break;
                if (other->destroyed || !other->active || other->create_counter > cutoff ||
                    other->object_index != target ||
                    (target == source_object && other->instance_id <= inst->instance_id)) continue;
                if (!collide(*inst, *other)) continue;

                if (inst->solid || other->solid) {
                    restore_position(*inst);
                    restore_position(*other);
                }
                if (const Status s = perform_event_on_instance(inst, other, kEvCollision, target); !s) return s;
                if (const Status s = perform_event_on_instance(other, inst, kEvCollision, inst->object_index); !s) return s;

                // GMS1 retries with the velocities left by both collision events.
                // Gravity, friction and the End of Path event already ran this step.
                if (retry_motion && (inst->solid || other->solid)) {
                    retry_position(*inst);
                    retry_position(*other);
                    if (!inst->destroyed && !other->destroyed && inst->active && other->active && collide(*inst, *other)) {
                        restore_position(*inst);
                        restore_position(*other);
                    }
                }
            }
        }
    }
    return Status::ok_result();
}

void Vm::set_lives(double v) {
    const double prev = lives_;
    lives_ = v;
    // Verified from SV_Lives in GameMaker runner: No More Lives event fires INLINE!
    if (prev > 0.0 && lives_ <= 0.0) {
        (void)perform_event_all(kEvOther, kEvOtherNoMoreLives);
    }
}

void Vm::set_health(double v) {
    const double prev = health_;
    health_ = v;
    if (prev > 0.0 && health_ <= 0.0) {
        (void)perform_event_all(kEvOther, kEvOtherNoMoreHealth);
    }
}

// ---------------------------------------------------------------------------
// Static Scopes, Target Resolution & GC
// ---------------------------------------------------------------------------

StaticObject* Vm::get_or_create_static_scope(std::uint32_t code_id) {
    if (code_id >= static_scopes_.size()) {
        return nullptr;
    }
    if (static_scopes_[code_id] == nullptr) {
        static_scopes_[code_id] = heap_.alloc_static();
        static_scopes_[code_id]->add_ref();
    }
    return static_scopes_[code_id];
}

StaticObject* Vm::current_static_scope() {
    CallFrame* f = current_frame();
    if (f == nullptr) {
        return nullptr;
    }
    return get_or_create_static_scope(f->code_id);
}

YYObjectBase* Vm::resolve_object_target(const RValue& val, YYObjectBase* current_self) const {
    if (val.kind == ValueKind::Object || val.kind == ValueKind::Method) {
        return val.v.obj;
    }
    if (val.kind == ValueKind::Ref) {
        const AssetRefType rt = val.ref_type();
        const std::int32_t idx = val.ref_index();
        if (rt == AssetRefType::Instance || rt == AssetRefType::RoomInstance) {
            return find_instance_by_id(idx);
        }
        if (rt == AssetRefType::Object) {
            return find_first_instance_of(idx);
        }
        return nullptr;
    }
    if (val.is_numeric()) {
        const std::int32_t id = val.as_int32();
        if (id == kScopeSelf) return current_self;
        if (id == kScopeGlobal) return const_cast<GlobalScope*>(&global_);
        if (id == kScopeNoone) return nullptr;
        if (id >= 100000) return find_instance_by_id(id);
        if (id >= 0) return find_first_instance_of(id);
    }
    return nullptr;
}

void Vm::gather_gc_roots(GcHeap::GcRoots& roots) const {
    roots.objects.clear();
    roots.values.assign(builtin_roots_.begin(), builtin_roots_.end());
    if (gc_roots_cb_) gc_roots_cb_(roots);
    roots.objects.push_back(const_cast<GlobalScope*>(&global_));
    for (const auto& inst : instances_) {
        if (inst) {
            roots.objects.push_back(inst.get());
        }
    }
    for (StaticObject* st : static_scopes_) {
        if (st != nullptr) {
            roots.objects.push_back(st);
        }
    }
    for (const StackOperand& operand : stack_) {
        roots.values.push_back(&operand.value);
    }
    for (const RValue& lv : locals_stack_) {
        roots.values.push_back(&lv);
    }
    for (const RValue& av : frame_args_stack_) {
        roots.values.push_back(&av);
    }
    for (std::size_t d = 0; d < builtin_arg_depth_ && d < builtin_arg_pool_.size(); ++d) {
        for (const RValue& av : builtin_arg_pool_[d]) {
            roots.values.push_back(&av);
        }
    }
    roots.values.push_back(&current_exception_);
    for (const CallFrame& f : frames_) {
        roots.values.push_back(&f.receiver_value);
        if (f.self != nullptr) roots.objects.push_back(f.self);
        if (f.other != nullptr) roots.objects.push_back(f.other);
        for (const auto& [_, lv] : f.extra_locals) {
            roots.values.push_back(&lv);
        }
    }
    for (const EnvFrame& e : env_stack_) {
        roots.values.push_back(&e.target_value);
        if (e.saved_self != nullptr) roots.objects.push_back(e.saved_self);
        if (e.saved_other != nullptr) roots.objects.push_back(e.saved_other);
        for (YYObjectBase* t : e.targets) {
            if (t != nullptr) roots.objects.push_back(t);
        }
    }
}

std::size_t Vm::collect_gc_cycles() {
    GcHeap::GcRoots roots;
    gather_gc_roots(roots);
    return heap_.collect_cycles(roots);
}

std::size_t Vm::step_gc() {
    if (!heap_.should_step_gc()) {
        return 0u;
    }
    GcHeap::GcRoots roots;
    gather_gc_roots(roots);
    return heap_.step_collect(roots);
}

// ---------------------------------------------------------------------------
// Stack & Byte-Offset Lookup
// ---------------------------------------------------------------------------

bool Vm::take_stack_bytes(std::size_t& end, std::size_t bytes, std::size_t base) const noexcept {
    while (bytes != 0 && end > base) {
        const auto width = stack_[end - 1u].width;
        if (width > bytes) return false;
        bytes -= width;
        --end;
    }
    return bytes == 0;
}

RValue Vm::pop() {
    if (operand_count() == 0) {
        return RValue::make_undefined();
    }
    RValue top = std::move(stack_.back().value);
    stack_.pop_back();
    return top;
}

const RValue& Vm::peek(std::size_t from_top) const {
    static const RValue kUndefined = RValue::make_undefined();
    if (from_top >= operand_count()) {
        return kUndefined;
    }
    return stack_[stack_.size() - 1u - from_top].value;
}

std::int32_t Vm::resolve_byte_offset_to_ip(std::uint32_t blob_index, std::int32_t byte_off) const noexcept {
    if (byte_off < 0 || blob_index >= program_.blobs.size()) {
        return -1;
    }
    const auto& insns = program_.blobs[blob_index].instructions;
    const std::uint32_t target = static_cast<std::uint32_t>(byte_off);
    const auto it = std::lower_bound(
        insns.begin(),
        insns.end(),
        target,
        [](const VmInstruction& a, std::uint32_t off) { return a.raw_offset < off; });
    if (it != insns.end() && it->raw_offset == target) {
        return static_cast<std::int32_t>(std::distance(insns.begin(), it));
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Exception Handling (@@try_hook@@ / @@try_unhook@@ / @@throw@@ / finish_*)
// ---------------------------------------------------------------------------

void Vm::try_hook(std::int32_t catch_byte_off, std::int32_t finally_byte_off) {
    CallFrame* f = current_frame();
    if (f == nullptr) return;

    TryHandler h{};
    h.catch_ip = resolve_byte_offset_to_ip(f->blob_index, catch_byte_off);
    h.finally_ip = resolve_byte_offset_to_ip(f->blob_index, finally_byte_off);
    // The 2 arguments to @@try_hook@@ have already been popped by Call, and Call will push
    // a dummy return value which the immediately following POPZ discards.
    h.stack_depth = stack_.size();
    h.env_depth = env_stack_.size();
    h.saved_self = f->self;
    h.saved_other = f->other;
    f->try_stack.push_back(h);
}

void Vm::try_unhook() {
    CallFrame* f = current_frame();
    if (f == nullptr || f->try_stack.empty()) return;

    TryHandler& top = f->try_stack.back();
    if (top.in_catch_entry) {
        // Entering a catch block that also has a finally block:
        // keep the finally handler armed while the catch body executes.
        top.in_catch_entry = false;
        top.armed_finally_from_catch = true;
        return;
    }

    f->self = top.saved_self;
    f->other = top.saved_other;
    f->try_stack.pop_back();
}

void Vm::finish_catch() {
    unwinding_exception_ = false;
    current_exception_ = RValue::make_undefined();

    CallFrame* f = current_frame();
    if (f != nullptr && !f->try_stack.empty() && f->try_stack.back().armed_finally_from_catch) {
        f->try_stack.pop_back();
    }
}

void Vm::finish_finally() {
    if (unwinding_exception_) {
        (void)unwind_exception_internal(0u);
    }
}

void Vm::throw_value(RValue value) {
    current_exception_ = std::move(value);
    unwinding_exception_ = true;
    (void)unwind_exception_internal(0u);
}

void Vm::throw_runtime_error(std::string_view message) {
    StructObject* exc = heap_.alloc_struct();
    std::string script_name = "<unknown>";
    if (!frames_.empty() && frames_.back().code_id < program_.code_entries.size()) {
        script_name = program_.code_entries[frames_.back().code_id].name;
    }

    RefArray* trace = heap_.alloc_array(0u, current_array_owner_);
    for (std::size_t i = frames_.size(); i > 0u; --i) {
        const CallFrame& cf = frames_[i - 1u];
        const std::string& cname = (cf.code_id < program_.code_entries.size())
            ? program_.code_entries[cf.code_id].name
            : script_name;
        trace->elements.push_back(RValue::make_string(
            log_format("%s (ip %u)", cname.c_str(), cf.ip)));
    }

    std::string long_msg = log_format(
        "ERROR in %s: %.*s",
        script_name.c_str(),
        static_cast<int>(message.size()),
        message.data());

    exc->set_var("message", RValue::make_string(message));
    exc->set_var("longMessage", RValue::make_string(std::move(long_msg)));
    exc->set_var("script", RValue::make_string(std::move(script_name)));
    exc->set_var("stacktrace", RValue::make_array(trace));

    throw_value(RValue::make_object(exc));
}

bool Vm::unwind_exception_internal(std::size_t min_frame_depth) {
    // Walk CallFrames from innermost to outermost searching for an active TryHandler.
    for (std::size_t fi = frames_.size(); fi > min_frame_depth; --fi) {
        CallFrame& f = frames_[fi - 1u];
        while (!f.try_stack.empty()) {
            TryHandler& h = f.try_stack.back();
            if (h.catch_ip >= 0) {
                const std::uint32_t target_ip = static_cast<std::uint32_t>(h.catch_ip);
                const std::size_t target_stack = h.stack_depth;
                const std::size_t target_env = h.env_depth;
                YYObjectBase* saved_self = h.saved_self;
                YYObjectBase* saved_other = h.saved_other;

                h.catch_ip = -1;
                if (h.finally_ip >= 0) {
                    h.in_catch_entry = true;
                }

                // Pop all inner call frames above fi - 1.
                frames_.resize(fi);
                locals_stack_.resize(frames_.back().local_base + frames_.back().local_count);
                frame_args_stack_.resize(frames_.back().arg_base + frames_.back().arg_slot_count);
                if (stack_.size() > target_stack) {
                    stack_.resize(target_stack);
                }
                if (env_stack_.size() > target_env) {
                    env_stack_.resize(target_env);
                }
                frames_.back().self = saved_self;
                frames_.back().other = saved_other;
                frames_.back().ip = target_ip;
                push(current_exception_);
                exception_pending_dispatch_ = true;
                return true;
            }
            if (h.finally_ip >= 0) {
                const std::uint32_t target_ip = static_cast<std::uint32_t>(h.finally_ip);
                const std::size_t target_stack = h.stack_depth;
                const std::size_t target_env = h.env_depth;
                YYObjectBase* saved_self = h.saved_self;
                YYObjectBase* saved_other = h.saved_other;

                h.finally_ip = -1;
                h.in_catch_entry = false;
                h.armed_finally_from_catch = false;

                frames_.resize(fi);
                locals_stack_.resize(frames_.back().local_base + frames_.back().local_count);
                frame_args_stack_.resize(frames_.back().arg_base + frames_.back().arg_slot_count);
                if (stack_.size() > target_stack) {
                    stack_.resize(target_stack);
                }
                if (env_stack_.size() > target_env) {
                    env_stack_.resize(target_env);
                }
                frames_.back().self = saved_self;
                frames_.back().other = saved_other;
                frames_.back().ip = target_ip;
                exception_pending_dispatch_ = true;
                return true;
            }
            f.try_stack.pop_back();
        }
    }

    // No handler found anywhere: record unhandled exception and abort execution cleanly.
    unhandled_exception_ = true;
    unwinding_exception_ = false;
    unhandled_error_message_ = "Unhandled GML exception: " + current_exception_.to_gml_string();
    log_error("vm", unhandled_error_message_);
    if (min_frame_depth < frames_.size()) {
        stack_.resize(frames_[min_frame_depth].stack_base);
        env_stack_.resize(frames_[min_frame_depth].env_base);
    }
    frames_.resize(min_frame_depth);
    if (frames_.empty()) {
        locals_stack_.clear();
        frame_args_stack_.clear();
    } else {
        locals_stack_.resize(frames_.back().local_base + frames_.back().local_count);
        frame_args_stack_.resize(frames_.back().arg_base + frames_.back().arg_slot_count);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Built-in Variable Accessor Table (WAD 17 ID-indexed dispatch)
// ---------------------------------------------------------------------------

struct CoreBuiltinVars {
    static bool get_room_width(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.room_width_); return true; }
    static bool get_room_height(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.room_height_); return true; }
    static bool get_room_speed(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.room_speed_); return true; }
    static bool set_room_speed(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.room_speed_ = val.as_real(); return true; }
    static bool get_room(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        // Global initializers see room 0 until the first room is entered.
        out = RValue::make_real(std::max(0, vm.current_room_index_));
        return true;
    }
    static bool set_room(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.request_room_goto(val.as_int32()); return true; }
    static bool get_room_first(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        const std::int32_t first = (!vm.data_->gen8.room_order.empty())
            ? static_cast<std::int32_t>(vm.data_->gen8.room_order.front()) : 0;
        out = RValue::make_real(static_cast<double>(first));
        return true;
    }
    static bool get_room_last(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        const std::int32_t last = (!vm.data_->gen8.room_order.empty())
            ? static_cast<std::int32_t>(vm.data_->gen8.room_order.back())
            : static_cast<std::int32_t>(vm.data_->rooms.size()) - 1;
        out = RValue::make_real(static_cast<double>(last));
        return true;
    }
    static bool get_room_persistent(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(vm.room_persistent_); return true; }
    static bool set_room_persistent(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.room_persistent_ = val.as_bool(); return true; }
    static bool get_score(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.score_); return true; }
    static bool set_score(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.set_score(val.as_real()); return true; }
    static bool get_lives(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.lives_); return true; }
    static bool set_lives(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.set_lives(val.as_real()); return true; }
    static bool get_health(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.health_); return true; }
    static bool set_health(Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) { vm.set_health(val.as_real()); return true; }
    static bool get_instance_count(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(vm.active_instance_count_)); return true; }
    static bool get_fps(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(vm.room_speed_); return true; }
    static bool get_current_time(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(vm.frame_counter_) * (1000.0 / vm.room_speed_)); return true; }
    static bool get_delta_time(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(1000000.0 / vm.room_speed_); return true; }
    static bool get_argument_count(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(vm.current_arg_count())); return true; }
    static bool get_argument(Vm& vm, YYObjectBase*, std::int32_t array_idx, RValue& out) {
        if (array_idx >= 0) {
            if (const RValue* p = vm.current_arg_ptr(static_cast<std::size_t>(array_idx)); p != nullptr) {
                out = *p;
                return true;
            }
        }
        out = RValue::make_undefined();
        return true;
    }
    static bool set_argument(Vm& vm, YYObjectBase*, std::int32_t index, const RValue& value) {
        if (vm.current_frame() == nullptr) return false;
        vm.ensure_current_arg_slot(index >= 0 && index < 16 ? static_cast<std::size_t>(index) : 0u) = value;
        return true;
    }
    template <std::size_t N>
    static bool set_arg_n(Vm& vm, YYObjectBase* target, std::int32_t, const RValue& value) {
        return set_argument(vm, target, N, value);
    }
    template <std::size_t N>
    static bool get_arg_n(Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        if (const RValue* p = vm.current_arg_ptr(N); p != nullptr) {
            out = *p;
        } else {
            out = (vm.data_ != nullptr && vm.data_->profile.bytecode_era == BytecodeEra::Legacy_8_14)
                ? RValue::make_real(0.0)
                : RValue::make_undefined();
        }
        return true;
    }

    // Instance built-in accessors (target is guaranteed to be InstanceObject*)
    static bool get_id(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->instance_id)); return true; }
    static bool get_object_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->object_index)); return true; }
    static bool get_x(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->x); return true; }
    static bool set_x(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const double v = val.as_real();
        if (inst->x != v) { inst->x = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_y(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->y); return true; }
    static bool set_y(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const double v = val.as_real();
        if (inst->y != v) { inst->y = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_xstart(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->xstart); return true; }
    static bool set_xstart(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->xstart = val.as_real(); return true; }
    static bool get_ystart(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->ystart); return true; }
    static bool set_ystart(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->ystart = val.as_real(); return true; }
    static bool get_xprevious(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->xprevious); return true; }
    static bool set_xprevious(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->xprevious = val.as_real(); return true; }
    static bool get_yprevious(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->yprevious); return true; }
    static bool set_yprevious(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->yprevious = val.as_real(); return true; }
    static bool get_hspeed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->hspeed); return true; }
    static bool set_hspeed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        inst->hspeed = val.as_real();
        inst->speed = std::hypot(inst->hspeed, inst->vspeed);
        if (inst->speed > 0.0) {
            double deg = std::atan2(-inst->vspeed, inst->hspeed) * 180.0 / kPi;
            if (deg < 0.0) deg += 360.0;
            inst->direction = deg;
        }
        return true;
    }
    static bool get_vspeed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->vspeed); return true; }
    static bool set_vspeed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        inst->vspeed = val.as_real();
        inst->speed = std::hypot(inst->hspeed, inst->vspeed);
        if (inst->speed > 0.0) {
            double deg = std::atan2(-inst->vspeed, inst->hspeed) * 180.0 / kPi;
            if (deg < 0.0) deg += 360.0;
            inst->direction = deg;
        }
        return true;
    }
    static bool get_speed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->speed); return true; }
    static bool set_speed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        inst->speed = val.as_real();
        const double rad = inst->direction * kPi / 180.0;
        inst->hspeed = inst->speed * std::cos(rad);
        inst->vspeed = -inst->speed * std::sin(rad);
        return true;
    }
    static bool get_direction(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->direction); return true; }
    static bool set_direction(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        inst->direction = val.as_real();
        const double rad = inst->direction * kPi / 180.0;
        inst->hspeed = inst->speed * std::cos(rad);
        inst->vspeed = -inst->speed * std::sin(rad);
        return true;
    }
    static bool get_gravity(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->gravity); return true; }
    static bool set_gravity(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->gravity = val.as_real(); return true; }
    static bool get_gravity_direction(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->gravity_direction); return true; }
    static bool set_gravity_direction(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->gravity_direction = val.as_real(); return true; }
    static bool get_friction(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->friction); return true; }
    static bool set_friction(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->friction = val.as_real(); return true; }
    static bool get_depth(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->depth); return true; }
    static bool set_depth(Vm& vm, YYObjectBase* t, std::int32_t, const RValue& val) { vm.set_instance_depth(static_cast<InstanceObject*>(t), val.as_real()); return true; }
    static bool get_sprite_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->sprite_index)); return true; }
    static bool set_sprite_index(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const std::int32_t v = val.as_int32();
        if (inst->sprite_index != v) { inst->sprite_index = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_mask_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->mask_index)); return true; }
    static bool set_mask_index(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const std::int32_t v = val.as_int32();
        if (inst->mask_index != v) { inst->mask_index = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_image_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_index); return true; }
    static bool set_image_index(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->image_index = val.as_real(); return true; }
    static bool get_image_speed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_speed); return true; }
    static bool set_image_speed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->image_speed = val.as_real(); return true; }
    static bool get_image_xscale(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_xscale); return true; }
    static bool set_image_xscale(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const double v = val.as_real();
        if (inst->image_xscale != v) { inst->image_xscale = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_image_yscale(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_yscale); return true; }
    static bool set_image_yscale(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const double v = val.as_real();
        if (inst->image_yscale != v) { inst->image_yscale = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_image_angle(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_angle); return true; }
    static bool set_image_angle(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const double v = val.as_real();
        if (inst->image_angle != v) { inst->image_angle = v; inst->mark_bbox_dirty(); }
        return true;
    }
    static bool get_image_alpha(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<const InstanceObject*>(t)->image_alpha); return true; }
    static bool set_image_alpha(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->image_alpha = static_cast<float>(val.as_real()); return true; }
    static bool get_image_blend(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->image_blend)); return true; }
    static bool set_image_blend(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->image_blend = static_cast<std::uint32_t>(val.as_int32()) & 0xFFFFFFu; return true; }
    static bool get_visible(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_bool(static_cast<const InstanceObject*>(t)->visible); return true; }
    static bool set_visible(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->visible = val.as_bool(); return true; }
    static bool get_solid(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_bool(static_cast<const InstanceObject*>(t)->solid); return true; }
    static bool set_solid(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->solid = val.as_bool(); return true; }
    static bool get_persistent(Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = RValue::make_bool(static_cast<const InstanceObject*>(t)->persistent); return true; }
    static bool set_persistent(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { static_cast<InstanceObject*>(t)->persistent = val.as_bool(); return true; }
    static bool get_alarm(Vm&, YYObjectBase* t, std::int32_t array_idx, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const std::size_t idx = (array_idx >= 0 && array_idx < InstanceObject::kAlarmCount) ? static_cast<std::size_t>(array_idx) : 0u;
        out = RValue::make_real(inst->alarm[idx]);
        return true;
    }
    static bool set_alarm(Vm& vm, YYObjectBase* t, std::int32_t array_idx, const RValue& val) {
        auto* inst = static_cast<InstanceObject*>(t);
        const std::size_t idx = (array_idx >= 0 && array_idx < InstanceObject::kAlarmCount) ? static_cast<std::size_t>(array_idx) : 0u;
        // GMS1 writes alarm[] through its single-precision round-to-integer setter.
        const double ticks = vm.game_data().profile.is_gms2
            ? std::trunc(val.as_real())
            : std::nearbyint(static_cast<float>(val.as_real()));
        inst->alarm[idx] = (ticks >= INT32_MIN && ticks <= INT32_MAX)
            ? static_cast<std::int32_t>(ticks) : INT32_MIN;
        return true;
    }

    static const SpriteAsset* get_inst_sprite(const Vm& vm, const InstanceObject* inst) noexcept {
        return vm.lookup_sprite(inst->sprite_index);
    }
    static const SpriteAsset* get_inst_mask_sprite(const Vm& vm, const InstanceObject* inst) noexcept {
        const std::int32_t mask_id = (inst->mask_index >= 0) ? inst->mask_index : inst->sprite_index;
        return vm.lookup_sprite(mask_id);
    }

    static bool get_sprite_width(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const SpriteAsset* spr = get_inst_sprite(vm, inst);
        out = RValue::make_real(spr ? static_cast<double>(spr->width) * inst->image_xscale : 0.0);
        return true;
    }
    static bool get_sprite_height(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const SpriteAsset* spr = get_inst_sprite(vm, inst);
        out = RValue::make_real(spr ? static_cast<double>(spr->height) * inst->image_yscale : 0.0);
        return true;
    }
    static bool get_sprite_xoffset(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const SpriteAsset* spr = get_inst_sprite(vm, inst);
        out = RValue::make_real(spr ? static_cast<double>(spr->origin_x) * inst->image_xscale : 0.0);
        return true;
    }
    static bool get_sprite_yoffset(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const SpriteAsset* spr = get_inst_sprite(vm, inst);
        out = RValue::make_real(spr ? static_cast<double>(spr->origin_y) * inst->image_yscale : 0.0);
        return true;
    }
    static bool get_image_number(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        const auto* inst = static_cast<const InstanceObject*>(t);
        const SpriteAsset* spr = get_inst_sprite(vm, inst);
        out = RValue::make_real(spr ? static_cast<double>(spr->frame_count()) : 0.0);
        return true;
    }
    static InstanceBBox script_bbox(Vm& vm, const InstanceObject& inst) {
        if (uses_wad16_collision_bounds(vm.game_data())) {
            return vm.get_runner_bbox(inst);
        }
        const SpriteAsset* spr = get_inst_mask_sprite(vm, &inst);
        if (!spr) return {inst.x, inst.y, inst.x, inst.y, true};
        const double x0 = inst.x + (spr->bbox_left - spr->origin_x) * inst.image_xscale;
        const double x1 = inst.x + (spr->bbox_right - spr->origin_x) * inst.image_xscale;
        const double y0 = inst.y + (spr->bbox_top - spr->origin_y) * inst.image_yscale;
        const double y1 = inst.y + (spr->bbox_bottom - spr->origin_y) * inst.image_yscale;
        return {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1), true};
    }

    static bool get_bbox_left(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(script_bbox(vm, *static_cast<InstanceObject*>(t)).left);
        return true;
    }
    static bool get_bbox_right(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(script_bbox(vm, *static_cast<InstanceObject*>(t)).right);
        return true;
    }
    static bool get_bbox_top(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(script_bbox(vm, *static_cast<InstanceObject*>(t)).top);
        return true;
    }
    static bool get_bbox_bottom(Vm& vm, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(script_bbox(vm, *static_cast<InstanceObject*>(t)).bottom);
        return true;
    }

    static bool get_pointer_null(Vm&, YYObjectBase*, std::int32_t, RValue& out) {
        out = RValue::make_ptr(nullptr);
        return true;
    }
    static bool get_path_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->path_index));
        return true;
    }
    static bool get_path_position(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->path_position);
        return true;
    }
    static bool set_path_position(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_position = val.as_real();
        return true;
    }
    static bool get_path_positionprevious(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->path_positionprevious);
        return true;
    }
    static bool set_path_positionprevious(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_positionprevious = val.as_real();
        return true;
    }
    static bool get_path_speed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->path_speed);
        return true;
    }
    static bool set_path_speed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_speed = val.as_real();
        return true;
    }
    static bool get_path_scale(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->path_scale);
        return true;
    }
    static bool set_path_scale(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_scale = val.as_real();
        return true;
    }
    static bool get_path_orientation(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->path_orientation);
        return true;
    }
    static bool set_path_orientation(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_orientation = val.as_real();
        return true;
    }
    static bool get_path_endaction(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->path_endaction));
        return true;
    }
    static bool set_path_endaction(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->path_endaction = val.as_int32();
        return true;
    }
    static bool get_timeline_index(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<double>(static_cast<const InstanceObject*>(t)->timeline_index));
        return true;
    }
    static bool set_timeline_index(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->timeline_index = val.as_int32();
        return true;
    }
    static bool get_timeline_position(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->timeline_position);
        return true;
    }
    static bool set_timeline_position(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->timeline_position = val.as_real();
        return true;
    }
    static bool get_timeline_speed(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_real(static_cast<const InstanceObject*>(t)->timeline_speed);
        return true;
    }
    static bool set_timeline_speed(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->timeline_speed = val.as_real();
        return true;
    }
    static bool get_timeline_running(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_bool(static_cast<const InstanceObject*>(t)->timeline_running);
        return true;
    }
    static bool set_timeline_running(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->timeline_running = val.as_bool();
        return true;
    }
    static bool get_timeline_loop(Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
        out = RValue::make_bool(static_cast<const InstanceObject*>(t)->timeline_loop);
        return true;
    }
    static bool set_timeline_loop(Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
        static_cast<InstanceObject*>(t)->timeline_loop = val.as_bool();
        return true;
    }
};

void Vm::register_core_builtin_vars() {
    // Global built-ins
    register_builtin_var("room_width", &CoreBuiltinVars::get_room_width, nullptr, false);
    register_builtin_var("room_height", &CoreBuiltinVars::get_room_height, nullptr, false);
    register_builtin_var("room_speed", &CoreBuiltinVars::get_room_speed, &CoreBuiltinVars::set_room_speed, false);
    register_builtin_var("room", &CoreBuiltinVars::get_room, &CoreBuiltinVars::set_room, false);
    register_builtin_var("room_first", &CoreBuiltinVars::get_room_first, nullptr, false);
    register_builtin_var("room_last", &CoreBuiltinVars::get_room_last, nullptr, false);
    register_builtin_var("room_persistent", &CoreBuiltinVars::get_room_persistent, &CoreBuiltinVars::set_room_persistent, false);
    register_builtin_var("score", &CoreBuiltinVars::get_score, &CoreBuiltinVars::set_score, false);
    register_builtin_var("lives", &CoreBuiltinVars::get_lives, &CoreBuiltinVars::set_lives, false);
    register_builtin_var("health", &CoreBuiltinVars::get_health, &CoreBuiltinVars::set_health, false);
    register_builtin_var("instance_count", &CoreBuiltinVars::get_instance_count, nullptr, false);
    register_builtin_var("fps", &CoreBuiltinVars::get_fps, nullptr, false);
    register_builtin_var("fps_real", &CoreBuiltinVars::get_fps, nullptr, false);
    register_builtin_var("current_time", &CoreBuiltinVars::get_current_time, nullptr, false);
    register_builtin_var("delta_time", &CoreBuiltinVars::get_delta_time, nullptr, false);
    register_builtin_var("argument_count", &CoreBuiltinVars::get_argument_count, nullptr, false);
    register_builtin_var("argument", &CoreBuiltinVars::get_argument, &CoreBuiltinVars::set_argument, false);
    register_builtin_var("argument0", &CoreBuiltinVars::get_arg_n<0>, &CoreBuiltinVars::set_arg_n<0>, false);
    register_builtin_var("argument1", &CoreBuiltinVars::get_arg_n<1>, &CoreBuiltinVars::set_arg_n<1>, false);
    register_builtin_var("argument2", &CoreBuiltinVars::get_arg_n<2>, &CoreBuiltinVars::set_arg_n<2>, false);
    register_builtin_var("argument3", &CoreBuiltinVars::get_arg_n<3>, &CoreBuiltinVars::set_arg_n<3>, false);
    register_builtin_var("argument4", &CoreBuiltinVars::get_arg_n<4>, &CoreBuiltinVars::set_arg_n<4>, false);
    register_builtin_var("argument5", &CoreBuiltinVars::get_arg_n<5>, &CoreBuiltinVars::set_arg_n<5>, false);
    register_builtin_var("argument6", &CoreBuiltinVars::get_arg_n<6>, &CoreBuiltinVars::set_arg_n<6>, false);
    register_builtin_var("argument7", &CoreBuiltinVars::get_arg_n<7>, &CoreBuiltinVars::set_arg_n<7>, false);
    register_builtin_var("argument8", &CoreBuiltinVars::get_arg_n<8>, &CoreBuiltinVars::set_arg_n<8>, false);
    register_builtin_var("argument9", &CoreBuiltinVars::get_arg_n<9>, &CoreBuiltinVars::set_arg_n<9>, false);
    register_builtin_var("argument10", &CoreBuiltinVars::get_arg_n<10>, &CoreBuiltinVars::set_arg_n<10>, false);
    register_builtin_var("argument11", &CoreBuiltinVars::get_arg_n<11>, &CoreBuiltinVars::set_arg_n<11>, false);
    register_builtin_var("argument12", &CoreBuiltinVars::get_arg_n<12>, &CoreBuiltinVars::set_arg_n<12>, false);
    register_builtin_var("argument13", &CoreBuiltinVars::get_arg_n<13>, &CoreBuiltinVars::set_arg_n<13>, false);
    register_builtin_var("argument14", &CoreBuiltinVars::get_arg_n<14>, &CoreBuiltinVars::set_arg_n<14>, false);
    register_builtin_var("argument15", &CoreBuiltinVars::get_arg_n<15>, &CoreBuiltinVars::set_arg_n<15>, false);

    // Instance built-ins (fire only when target is an InstanceObject)
    register_builtin_var("id", &CoreBuiltinVars::get_id, nullptr, true);
    register_builtin_var("object_index", &CoreBuiltinVars::get_object_index, nullptr, true);
    register_builtin_var("x", &CoreBuiltinVars::get_x, &CoreBuiltinVars::set_x, true);
    register_builtin_var("y", &CoreBuiltinVars::get_y, &CoreBuiltinVars::set_y, true);
    register_builtin_var("xstart", &CoreBuiltinVars::get_xstart, &CoreBuiltinVars::set_xstart, true);
    register_builtin_var("ystart", &CoreBuiltinVars::get_ystart, &CoreBuiltinVars::set_ystart, true);
    register_builtin_var("xprevious", &CoreBuiltinVars::get_xprevious, &CoreBuiltinVars::set_xprevious, true);
    register_builtin_var("yprevious", &CoreBuiltinVars::get_yprevious, &CoreBuiltinVars::set_yprevious, true);
    register_builtin_var("hspeed", &CoreBuiltinVars::get_hspeed, &CoreBuiltinVars::set_hspeed, true);
    register_builtin_var("vspeed", &CoreBuiltinVars::get_vspeed, &CoreBuiltinVars::set_vspeed, true);
    register_builtin_var("speed", &CoreBuiltinVars::get_speed, &CoreBuiltinVars::set_speed, true);
    register_builtin_var("direction", &CoreBuiltinVars::get_direction, &CoreBuiltinVars::set_direction, true);
    register_builtin_var("gravity", &CoreBuiltinVars::get_gravity, &CoreBuiltinVars::set_gravity, true);
    register_builtin_var("gravity_direction", &CoreBuiltinVars::get_gravity_direction, &CoreBuiltinVars::set_gravity_direction, true);
    register_builtin_var("friction", &CoreBuiltinVars::get_friction, &CoreBuiltinVars::set_friction, true);
    register_builtin_var("depth", &CoreBuiltinVars::get_depth, &CoreBuiltinVars::set_depth, true);
    register_builtin_var("sprite_index", &CoreBuiltinVars::get_sprite_index, &CoreBuiltinVars::set_sprite_index, true);
    register_builtin_var("mask_index", &CoreBuiltinVars::get_mask_index, &CoreBuiltinVars::set_mask_index, true);
    register_builtin_var("image_index", &CoreBuiltinVars::get_image_index, &CoreBuiltinVars::set_image_index, true);
    register_builtin_var("image_speed", &CoreBuiltinVars::get_image_speed, &CoreBuiltinVars::set_image_speed, true);
    register_builtin_var("image_xscale", &CoreBuiltinVars::get_image_xscale, &CoreBuiltinVars::set_image_xscale, true);
    register_builtin_var("image_yscale", &CoreBuiltinVars::get_image_yscale, &CoreBuiltinVars::set_image_yscale, true);
    register_builtin_var("image_angle", &CoreBuiltinVars::get_image_angle, &CoreBuiltinVars::set_image_angle, true);
    register_builtin_var("image_alpha", &CoreBuiltinVars::get_image_alpha, &CoreBuiltinVars::set_image_alpha, true);
    register_builtin_var("image_blend", &CoreBuiltinVars::get_image_blend, &CoreBuiltinVars::set_image_blend, true);
    register_builtin_var("visible", &CoreBuiltinVars::get_visible, &CoreBuiltinVars::set_visible, true);
    register_builtin_var("solid", &CoreBuiltinVars::get_solid, &CoreBuiltinVars::set_solid, true);
    register_builtin_var("persistent", &CoreBuiltinVars::get_persistent, &CoreBuiltinVars::set_persistent, true);
    register_builtin_var("alarm", &CoreBuiltinVars::get_alarm, &CoreBuiltinVars::set_alarm, true);
    register_builtin_var("sprite_width", &CoreBuiltinVars::get_sprite_width, nullptr, true);
    register_builtin_var("sprite_height", &CoreBuiltinVars::get_sprite_height, nullptr, true);
    register_builtin_var("sprite_xoffset", &CoreBuiltinVars::get_sprite_xoffset, nullptr, true);
    register_builtin_var("sprite_yoffset", &CoreBuiltinVars::get_sprite_yoffset, nullptr, true);
    register_builtin_var("image_number", &CoreBuiltinVars::get_image_number, nullptr, true);
    register_builtin_var("bbox_left", &CoreBuiltinVars::get_bbox_left, nullptr, true);
    register_builtin_var("bbox_right", &CoreBuiltinVars::get_bbox_right, nullptr, true);
    register_builtin_var("bbox_top", &CoreBuiltinVars::get_bbox_top, nullptr, true);
    register_builtin_var("bbox_bottom", &CoreBuiltinVars::get_bbox_bottom, nullptr, true);
    register_builtin_var("pointer_null", &CoreBuiltinVars::get_pointer_null, nullptr, false);
    register_builtin_var("path_index", &CoreBuiltinVars::get_path_index, nullptr, true);
    register_builtin_var("path_position", &CoreBuiltinVars::get_path_position, &CoreBuiltinVars::set_path_position, true);
    register_builtin_var("path_positionprevious", &CoreBuiltinVars::get_path_positionprevious, &CoreBuiltinVars::set_path_positionprevious, true);
    register_builtin_var("path_speed", &CoreBuiltinVars::get_path_speed, &CoreBuiltinVars::set_path_speed, true);
    register_builtin_var("path_scale", &CoreBuiltinVars::get_path_scale, &CoreBuiltinVars::set_path_scale, true);
    register_builtin_var("path_orientation", &CoreBuiltinVars::get_path_orientation, &CoreBuiltinVars::set_path_orientation, true);
    register_builtin_var("path_endaction", &CoreBuiltinVars::get_path_endaction, &CoreBuiltinVars::set_path_endaction, true);
    register_builtin_var("timeline_index", &CoreBuiltinVars::get_timeline_index, &CoreBuiltinVars::set_timeline_index, true);
    register_builtin_var("timeline_position", &CoreBuiltinVars::get_timeline_position, &CoreBuiltinVars::set_timeline_position, true);
    register_builtin_var("timeline_speed", &CoreBuiltinVars::get_timeline_speed, &CoreBuiltinVars::set_timeline_speed, true);
    register_builtin_var("timeline_running", &CoreBuiltinVars::get_timeline_running, &CoreBuiltinVars::set_timeline_running, true);
    register_builtin_var("timeline_loop", &CoreBuiltinVars::get_timeline_loop, &CoreBuiltinVars::set_timeline_loop, true);
}

bool Vm::read_builtin_var_by_id(std::int32_t builtin_id, YYObjectBase* target, std::int32_t array_idx, RValue& out) {
    if (builtin_id < 0 || static_cast<std::size_t>(builtin_id) >= builtin_vars_.size()) {
        return false;
    }
    const BuiltinVarEntry& e = builtin_vars_[static_cast<std::size_t>(builtin_id)];
    if (e.get_fn == nullptr) {
        return false;
    }
    if (e.is_instance_var && (target == nullptr || target->object_kind() != ObjectKind::Instance)) {
        return false;
    }
    return e.get_fn(*this, target, array_idx, out);
}

bool Vm::write_builtin_var_by_id(std::int32_t builtin_id, YYObjectBase* target, std::int32_t array_idx, const RValue& val) {
    if (builtin_id < 0 || static_cast<std::size_t>(builtin_id) >= builtin_vars_.size()) {
        return false;
    }
    const BuiltinVarEntry& e = builtin_vars_[static_cast<std::size_t>(builtin_id)];
    if (e.set_fn == nullptr) {
        return false;
    }
    if (e.is_instance_var && (target == nullptr || target->object_kind() != ObjectKind::Instance)) {
        return false;
    }
    return e.set_fn(*this, target, array_idx, val);
}

bool Vm::read_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, RValue& out) {
    if (const auto it = builtin_var_name_to_id_.find(std::string(name)); it != builtin_var_name_to_id_.end()) {
        if (read_builtin_var_by_id(it->second, target, array_idx, out)) {
            return true;
        }
    }
    if (extra_read_fn_ != nullptr && extra_read_fn_(user_data_, name, target, array_idx, out)) {
        return true;
    }
    return false;
}

bool Vm::write_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, const RValue& val) {
    if (const auto it = builtin_var_name_to_id_.find(std::string(name)); it != builtin_var_name_to_id_.end()) {
        if (write_builtin_var_by_id(it->second, target, array_idx, val)) {
            return true;
        }
    }
    if (extra_write_fn_ != nullptr && extra_write_fn_(user_data_, name, target, array_idx, val)) {
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Variable Read / Write Execution
// ---------------------------------------------------------------------------

RefArray* Vm::prepare_array_for_write(RValue& slot) {
    if (!slot.is_array()) {
        RefArray* arr = heap_.alloc_array(0u, current_array_owner_);
        slot = RValue::make_array(arr);
        return arr;
    }
    RefArray* arr = slot.v.arr;
    if (cow_enabled() && arr->ref_count > 1u && arr->owner_id != current_array_owner_) {
        RefArray* cloned = heap_.clone_array(*arr, current_array_owner_);
        slot = RValue::make_array(cloned);
        return cloned;
    }
    if (arr->owner_id == 0) {
        arr->owner_id = current_array_owner_;
    }
    return arr;
}

RValue Vm::read_from_target(
    std::int32_t inst_type,
    YYObjectBase* explicit_obj,
    const LinkedVarSymbol* sym,
    std::uint16_t local_slot,
    bool has_array_index,
    std::int32_t array_index,
    CallFrame& frame) {
    auto index_array_value = [&](const RValue& container) -> RValue {
        if (!has_array_index) {
            return container;
        }
        if (!container.is_array()) {
            return (array_index == 0) ? container : RValue::make_undefined();
        }
        if (array_index < 0) {
            throw_runtime_error(log_format("Array index [%d] out of range", array_index));
            return RValue::make_undefined();
        }
        // Legacy WAD 8-16 2D array encoding: row * 32000 + col
        if (array_index >= 32000) {
            const std::size_t row = static_cast<std::size_t>(array_index / 32000);
            const std::size_t col = static_cast<std::size_t>(array_index % 32000);
            const RValue& row_val = container.v.arr->get(row);
            if (row_val.is_array()) {
                return row_val.v.arr->get(col);
            }
            return RValue::make_undefined();
        }
        if (container.v.arr->is_legacy_2d) {
            const RValue& row0 = container.v.arr->get(0u);
            if (row0.is_array()) {
                return row0.v.arr->get(static_cast<std::size_t>(array_index));
            }
            return RValue::make_undefined();
        }
        return container.v.arr->get(static_cast<std::size_t>(array_index));
    };

    const std::int32_t bid = (sym != nullptr) ? sym->builtin_var_id : -1;
    const std::uint32_t name_id = (sym != nullptr) ? sym->name_id : kInvalidVarNameId;

    // Arguments scope (-15)
    if (inst_type == kScopeArg || (has_array_index && is_indexed_builtin_arg(inst_type, sym))) {
        if (sym != nullptr && sym->arg_index >= 0) {
            if (const RValue* arg = current_arg_ptr(static_cast<std::size_t>(sym->arg_index))) {
                return index_array_value(*arg);
            }
            return RValue::make_undefined();
        }
        if (sym != nullptr && sym->arg_index == -2 && has_array_index) {
            if (array_index >= 0) {
                if (const RValue* arg = current_arg_ptr(static_cast<std::size_t>(array_index))) {
                    return *arg;
                }
            }
            return RValue::make_undefined();
        }
        RValue out;
        if (bid >= 0 && read_builtin_var_by_id(bid, frame.self, has_array_index ? array_index : 0, out)) {
            return out;
        }
        if (extra_read_fn_ != nullptr && sym != nullptr &&
            extra_read_fn_(user_data_, sym->name, frame.self, has_array_index ? array_index : 0, out)) {
            return out;
        }
        return RValue::make_undefined();
    }

    // Local variable scope (-7): O(1) numeric slot lookup (fallback to extra_locals if unbound).
    if (inst_type == kScopeLocal) {
        if (local_slot < frame.local_count) {
            return index_array_value(locals_stack_[frame.local_base + local_slot]);
        }
        if (name_id != kInvalidVarNameId) {
            const auto it = frame.extra_locals.find(name_id);
            if (it != frame.extra_locals.end()) {
                return index_array_value(it->second);
            }
        }
        return RValue::make_undefined();
    }

    // Static variable scope (-16)
    if (inst_type == kScopeStatic) {
        StaticObject* st = get_or_create_static_scope(frame.code_id);
        if (st != nullptr && name_id != kInvalidVarNameId) {
            if (const RValue* v = st->find_var_id(name_id); v != nullptr) {
                return index_array_value(*v);
            }
        }
        return RValue::make_undefined();
    }

    // Global variable scope (-5)
    if (inst_type == kScopeGlobal) {
        if (name_id != kInvalidVarNameId) {
            if (const RValue* v = global_.find_own_var_id(name_id); v != nullptr) {
                return index_array_value(*v);
            }
        }
        RValue out;
        if (bid >= 0 && read_builtin_var_by_id(bid, &global_, has_array_index ? array_index : 0, out)) {
            return out;
        }
        if (extra_read_fn_ != nullptr && sym != nullptr &&
            extra_read_fn_(user_data_, sym->name, &global_, has_array_index ? array_index : 0, out)) {
            return out;
        }
        return RValue::make_undefined();
    }

    // Resolve target YYObjectBase*
    YYObjectBase* target = explicit_obj;
    if (target == nullptr) {
        if (inst_type == kScopeSelf || inst_type == kScopeBuiltin) {
            target = frame.self;
        } else if (inst_type == kScopeOther) {
            target = frame.other;
        } else if (inst_type >= 100000) {
            target = find_instance_by_id(inst_type);
        } else if (inst_type >= 0) {
            target = find_first_instance_of(inst_type);
        } else if (inst_type == kScopeAll) {
            target = find_first_instance_of(kScopeAll);
        }
    }

    if (uses_builtin_vars(target, inst_type, explicit_obj)) {
        RValue builtin_val;
        if (bid >= 0 && read_builtin_var_by_id(bid, target, has_array_index ? array_index : 0, builtin_val)) {
            return builtin_val;
        }
        if (extra_read_fn_ != nullptr && sym != nullptr &&
            extra_read_fn_(user_data_, sym->name, target, has_array_index ? array_index : 0, builtin_val)) {
            return builtin_val;
        }
    }

    if (target != nullptr && name_id != kInvalidVarNameId) {
        if (target->object_kind() == ObjectKind::Struct) {
            auto* so = static_cast<StructObject*>(target);
            if (so->is_weak_ref && sym != nullptr && sym->name == "ref") {
                if (so->weak_target != nullptr) {
                    if (so->weak_target->object_kind() == ObjectKind::Instance &&
                        static_cast<InstanceObject*>(so->weak_target)->destroyed) {
                        return RValue::make_undefined();
                    }
                    return RValue::make_object(so->weak_target);
                }
                return RValue::make_undefined();
            }
        }
        if (const RValue* v = target->find_var_id(name_id); v != nullptr) {
            return index_array_value(*v);
        }
    }

    // In GMS 2.3+, unqualified global functions / global variables may live on global_
    if ((inst_type == kScopeBuiltin || inst_type == kScopeSelf) && name_id != kInvalidVarNameId) {
        if (const RValue* gv = global_.find_own_var_id(name_id); gv != nullptr) {
            return index_array_value(*gv);
        }
    }

    return RValue::make_undefined();
}

RValue Vm::prepare_array_popaf_target(
    std::int32_t inst_type,
    YYObjectBase* explicit_obj,
    const LinkedVarSymbol* sym,
    std::uint16_t local_slot,
    std::int32_t array_index,
    CallFrame& frame) {
    if (array_index < 0) {
        throw_runtime_error(log_format("Array index [%d] out of range", array_index));
        return RValue::make_undefined();
    }

    const std::uint32_t name_id = (sym != nullptr) ? sym->name_id : kInvalidVarNameId;
    RValue* slot = nullptr;

    if (inst_type == kScopeArg || is_indexed_builtin_arg(inst_type, sym)) {
        if (sym != nullptr && sym->arg_index >= 0) {
            slot = &ensure_current_arg_slot(static_cast<std::size_t>(sym->arg_index));
        }
    } else if (inst_type == kScopeLocal) {
        if (local_slot < frame.local_count) {
            slot = &locals_stack_[frame.local_base + local_slot];
        } else if (name_id != kInvalidVarNameId) {
            slot = &frame.extra_locals[name_id];
        }
    } else if (inst_type == kScopeStatic) {
        StaticObject* st = get_or_create_static_scope(frame.code_id);
        if (st != nullptr && name_id != kInvalidVarNameId) {
            slot = &st->get_or_create_var_id(name_id);
        }
    } else if (inst_type == kScopeGlobal) {
        if (name_id != kInvalidVarNameId) {
            slot = &global_.get_or_create_var_id(name_id);
        }
    } else {
        YYObjectBase* target = explicit_obj;
        if (target == nullptr) {
            if (inst_type == kScopeSelf || inst_type == kScopeBuiltin) {
                target = frame.self;
            } else if (inst_type == kScopeOther) {
                target = frame.other;
            } else if (inst_type >= 100000) {
                target = find_instance_by_id(inst_type);
            } else if (inst_type >= 0) {
                target = find_first_instance_of(inst_type);
            } else if (inst_type == kScopeAll) {
                target = find_first_instance_of(kScopeAll);
            }
        }
        if (target != nullptr && name_id != kInvalidVarNameId) {
            if (target->find_own_var_id(name_id) == nullptr) {
                if (const RValue* inherited = target->find_var_id(name_id); inherited != nullptr) {
                    RValue copy = *inherited;
                    target->set_var_id(name_id, std::move(copy));
                } else if (explicit_obj == nullptr &&
                           (inst_type == kScopeBuiltin || inst_type == kScopeSelf) &&
                           global_.find_own_var_id(name_id) != nullptr) {
                    slot = &global_.get_or_create_var_id(name_id);
                }
            }
            if (slot == nullptr) {
                slot = &target->get_or_create_var_id(name_id);
            }
        }
    }

    if (slot == nullptr) {
        return RValue::make_undefined();
    }

    RefArray* outer = prepare_array_for_write(*slot);
    const std::size_t idx = static_cast<std::size_t>(array_index);
    if (idx >= outer->elements.size()) {
        outer->resize(idx + 1u);
    }
    RefArray* inner = prepare_array_for_write(outer->elements[idx]);
    current_array_container_ = outer;
    return RValue::make_array(inner);
}

void Vm::write_to_target(
    std::int32_t inst_type,
    YYObjectBase* explicit_obj,
    const LinkedVarSymbol* sym,
    std::uint16_t local_slot,
    bool has_array_index,
    std::int32_t array_index,
    RValue value,
    CallFrame& frame) {
    auto write_slot = [&](RValue& slot) {
        if (!has_array_index) {
            slot = value;
            return;
        }
        if (array_index < 0) {
            throw_runtime_error(log_format("Array index [%d] out of range", array_index));
            return;
        }
        RefArray* arr = prepare_array_for_write(slot);
        if (array_index >= 32000) {
            if (!arr->is_legacy_2d) {
                // Promote existing 1D row-0 elements into arr[0] so a[0, col] and a[row>=1, col] coexist.
                RefArray* row0 = heap_.alloc_array(0u, arr->owner_id);
                row0->elements.swap(arr->elements);
                if (heap_.is_marking()) {
                    for (const RValue& elem : row0->elements) {
                        heap_.mark_value(&elem);
                    }
                }
                arr->elements.push_back(RValue::make_array(row0));
                arr->is_legacy_2d = true;
            }
            const std::size_t row = static_cast<std::size_t>(array_index / 32000);
            const std::size_t col = static_cast<std::size_t>(array_index % 32000);
            if (row >= arr->elements.size()) {
                arr->resize(row + 1u);
            }
            RefArray* inner = prepare_array_for_write(arr->elements[row]);
            inner->set(col, value);
            return;
        }
        if (arr->is_legacy_2d) {
            if (arr->elements.empty()) {
                arr->resize(1u);
            }
            RefArray* row0 = prepare_array_for_write(arr->elements[0]);
            row0->set(static_cast<std::size_t>(array_index), value);
            return;
        }
        arr->set(static_cast<std::size_t>(array_index), value);
    };

    const std::int32_t bid = (sym != nullptr) ? sym->builtin_var_id : -1;
    const std::uint32_t name_id = (sym != nullptr) ? sym->name_id : kInvalidVarNameId;

    if (inst_type == kScopeArg || (has_array_index && is_indexed_builtin_arg(inst_type, sym))) {
        if (sym != nullptr && sym->arg_index >= 0) {
            write_slot(ensure_current_arg_slot(static_cast<std::size_t>(sym->arg_index)));
        } else if (sym != nullptr && sym->arg_index == -2 && has_array_index && array_index >= 0) {
            ensure_current_arg_slot(static_cast<std::size_t>(array_index)) = std::move(value);
        }
        return;
    }

    if (inst_type == kScopeLocal) {
        if (local_slot < frame.local_count) {
            write_slot(locals_stack_[frame.local_base + local_slot]);
            return;
        }
        if (name_id != kInvalidVarNameId) {
            write_slot(frame.extra_locals[name_id]);
        }
        return;
    }

    if (inst_type == kScopeStatic) {
        StaticObject* st = get_or_create_static_scope(frame.code_id);
        if (st != nullptr && name_id != kInvalidVarNameId) {
            write_slot(st->get_or_create_var_id(name_id));
        }
        return;
    }

    if (inst_type == kScopeGlobal) {
        if (bid >= 0 && write_builtin_var_by_id(bid, &global_, has_array_index ? array_index : 0, value)) {
            return;
        }
        if (extra_write_fn_ != nullptr && sym != nullptr &&
            extra_write_fn_(user_data_, sym->name, &global_, has_array_index ? array_index : 0, value)) {
            return;
        }
        if (name_id != kInvalidVarNameId) {
            write_slot(global_.get_or_create_var_id(name_id));
        }
        return;
    }

    // Multiple-target writes (e.g., obj_enemy.hp = 0 or all.visible = false)
    if (explicit_obj == nullptr && (inst_type == kScopeAll || (inst_type >= 0 && inst_type < 100000))) {
        const std::vector<InstanceObject*> targets = find_all_instances_of(inst_type);
        for (InstanceObject* t : targets) {
            if (bid >= 0 && write_builtin_var_by_id(bid, t, has_array_index ? array_index : 0, value)) {
                continue;
            }
            if (extra_write_fn_ != nullptr && sym != nullptr &&
                extra_write_fn_(user_data_, sym->name, t, has_array_index ? array_index : 0, value)) {
                continue;
            }
            if (name_id != kInvalidVarNameId) {
                write_slot(t->get_or_create_var_id(name_id));
            }
        }
        return;
    }

    YYObjectBase* target = explicit_obj;
    if (target == nullptr) {
        if (inst_type == kScopeSelf || inst_type == kScopeBuiltin) {
            target = frame.self;
        } else if (inst_type == kScopeOther) {
            target = frame.other;
        } else if (inst_type >= 100000) {
            target = find_instance_by_id(inst_type);
        }
    }

    if (uses_builtin_vars(target, inst_type, explicit_obj)) {
        if (bid >= 0 && write_builtin_var_by_id(bid, target, has_array_index ? array_index : 0, value)) {
            return;
        }
        if (extra_write_fn_ != nullptr && sym != nullptr &&
            extra_write_fn_(user_data_, sym->name, target, has_array_index ? array_index : 0, value)) {
            return;
        }
    }

    if (target != nullptr && name_id != kInvalidVarNameId) {
        write_slot(target->get_or_create_var_id(name_id));
    }
}

RValue Vm::read_var_op(const VmInstruction& insn, CallFrame& frame) {
    const std::uint32_t vid = insn.imm.u32;
    const LinkedVarSymbol* sym = (vid < program_.var_symbols.size())
        ? &program_.var_symbols[vid]
        : nullptr;

    if (insn.op == VmOp::PushLocal) {
        if (insn.aux < frame.local_count) {
            return locals_stack_[frame.local_base + insn.aux];
        }
        return read_from_target(kScopeLocal, nullptr, sym, insn.aux, false, 0, frame);
    }
    if (insn.op == VmOp::PushGlobal) {
        return read_from_target(kScopeGlobal, nullptr, sym, kInvalidLocalSlot, false, 0, frame);
    }
    if (insn.op == VmOp::PushBuiltin) {
        return read_from_target(kScopeBuiltin, nullptr, sym, kInvalidLocalSlot, false, 0, frame);
    }

    const std::uint8_t ref_type = insn.extra;
    // Fast path for non-indexed local push via PushVar
    if (insn.inst_type == kScopeLocal && ref_type != kRefArray && ref_type != kRefArrayPushAF &&
        ref_type != kRefArrayPopAF && ref_type != kRefStackTop &&
        ref_type != kRefRoomInstance && insn.aux < frame.local_count) {
        return locals_stack_[frame.local_base + insn.aux];
    }

    bool has_array_idx = false;
    std::int32_t array_idx = 0;
    std::int32_t inst_type = static_cast<std::int32_t>(insn.inst_type);
    RValue target;
    YYObjectBase* explicit_obj = nullptr;

    if (ref_type == kRefArray || ref_type == kRefArrayPushAF || ref_type == kRefArrayPopAF) {
        has_array_idx = true;
        array_idx = pop().as_int32();
        target = pop();
        if (target.kind == ValueKind::Object || target.kind == ValueKind::Method) {
            explicit_obj = target.v.obj;
        } else {
            inst_type = target.as_int32();
            if (inst_type == kScopeStackTop) {
                target = pop();
                explicit_obj = resolve_object_target(target, frame.self);
                if (explicit_obj == nullptr && target.is_string()) {
                    throw_runtime_error(log_format("Unable to use string \"%s\" as struct",
                                                   std::string(target.as_string_view()).c_str()));
                    return RValue::make_undefined();
                }
            }
        }
        if (ref_type == kRefArrayPopAF) {
            return prepare_array_popaf_target(inst_type, explicit_obj, sym, insn.aux, array_idx, frame);
        }
    } else if (ref_type == kRefStackTop) {
        target = pop();
        if (target.kind == ValueKind::Object || target.kind == ValueKind::Method) {
            explicit_obj = target.v.obj;
        } else {
            inst_type = target.as_int32();
            if (inst_type == kScopeStackTop) {
                target = pop();
                if (target.is_string()) {
                    throw_runtime_error(log_format("Unable to use string \"%s\" as struct",
                                                   std::string(target.as_string_view()).c_str()));
                    return RValue::make_undefined();
                }
                explicit_obj = resolve_object_target(target, frame.self);
                if (explicit_obj == nullptr && target.is_undefined()) {
                    const std::string_view vname = (sym != nullptr) ? std::string_view(sym->name) : std::string_view{};
                    throw_runtime_error(log_format("Variable <undefined>.%.*s cannot be resolved",
                                                   static_cast<int>(vname.size()), vname.data()));
                    return RValue::make_undefined();
                }
            }
        }
    } else if (ref_type == kRefRoomInstance) {
        inst_type = static_cast<std::int32_t>(static_cast<std::uint16_t>(insn.inst_type)) + 100000;
    } else if (inst_type == kScopeStackTop) {
        target = pop();
        if (target.is_string()) {
            throw_runtime_error(log_format("Unable to use string \"%s\" as struct",
                                           std::string(target.as_string_view()).c_str()));
            return RValue::make_undefined();
        }
        explicit_obj = resolve_object_target(target, frame.self);
    }

    return read_from_target(inst_type, explicit_obj, sym, insn.aux, has_array_idx, array_idx, frame);
}

void Vm::write_var_op(const VmInstruction& insn, CallFrame& frame) {
    const std::uint8_t ref_type = insn.extra;
    // Fast path for non-indexed local pop
    if (insn.inst_type == kScopeLocal && ref_type != kRefArray && ref_type != kRefArrayPushAF &&
        ref_type != kRefArrayPopAF && ref_type != kRefStackTop &&
        ref_type != kRefRoomInstance && insn.aux < frame.local_count) {
        locals_stack_[frame.local_base + insn.aux] = box_variable(pop(), insn.type2, data_->profile);
        return;
    }

    const std::uint32_t vid = insn.imm.u32;
    const LinkedVarSymbol* sym = (vid < program_.var_symbols.size())
        ? &program_.var_symbols[vid]
        : nullptr;

    bool has_array_idx = false;
    std::int32_t array_idx = 0;
    std::int32_t inst_type = static_cast<std::int32_t>(insn.inst_type);
    RValue target;
    YYObjectBase* explicit_obj = nullptr;

    const bool value_on_top = (insn.type1 == VmDataType::Int32);
    RValue value;
    if (value_on_top) {
        value = pop();
    }

    if (ref_type == kRefArray || ref_type == kRefArrayPushAF || ref_type == kRefArrayPopAF) {
        has_array_idx = true;
        array_idx = pop().as_int32();
        target = pop();
        if (target.kind == ValueKind::Object || target.kind == ValueKind::Method) {
            explicit_obj = target.v.obj;
        } else {
            inst_type = target.as_int32();
            if (inst_type == kScopeStackTop) {
                target = pop();
                explicit_obj = resolve_object_target(target, frame.self);
            }
        }
    } else if (ref_type == kRefStackTop) {
        target = pop();
        if (target.kind == ValueKind::Object || target.kind == ValueKind::Method) {
            explicit_obj = target.v.obj;
        } else {
            inst_type = target.as_int32();
            if (inst_type == kScopeStackTop) {
                target = pop();
                explicit_obj = resolve_object_target(target, frame.self);
            }
        }
    } else if (ref_type == kRefRoomInstance) {
        inst_type = static_cast<std::int32_t>(static_cast<std::uint16_t>(insn.inst_type)) + 100000;
    } else if (inst_type == kScopeStackTop) {
        target = pop();
        explicit_obj = resolve_object_target(target, frame.self);
    }

    if (!value_on_top) {
        value = pop();
    }
    write_to_target(inst_type, explicit_obj, sym, insn.aux, has_array_idx, array_idx,
                    box_variable(std::move(value), insn.type2, data_->profile), frame);
}

// ---------------------------------------------------------------------------
// Direct Execution & Callable Invocation
// ---------------------------------------------------------------------------

Result<RValue> Vm::execute_code(
    std::uint32_t code_id,
    YYObjectBase* self,
    YYObjectBase* other,
    const RValue* args,
    std::size_t argc,
    bool is_constructor,
    std::int32_t event_owner_obj,
    std::int32_t event_type,
    std::int32_t event_subtype) {
    if (code_id >= program_.code_entries.size()) {
        return Error::make(ErrorCode::OutOfBounds, log_format("Invalid code_id %u", code_id));
    }

    const LinkedCodeEntry& entry = program_.code_entries[code_id];
    if (entry.entry_ip >= entry.end_ip) {
        return is_constructor ? RValue::make_object(self) : RValue::make_real(0.0);
    }

    const std::size_t base_depth = frames_.size();
    const std::size_t base_stack = stack_.size();
    const std::size_t base_env = env_stack_.size();
    const std::size_t base_args = frame_args_stack_.size();
    const std::size_t base_locals = locals_stack_.size();

    CallFrame frame{};
    frame.code_id = code_id;
    frame.blob_index = entry.blob_index;
    frame.ip = entry.entry_ip;
    frame.end_ip = entry.end_ip;
    frame.self = (self != nullptr) ? self : &global_;
    frame.other = (other != nullptr) ? other : frame.self;
    frame.stack_base = base_stack;
    frame.env_base = base_env;
    frame.arg_base = base_args;
    frame.arg_count = (args != nullptr) ? argc : 0u;
    frame.arg_slot_count = frame.arg_count;
    frame.local_base = base_locals;
    frame.local_count = entry.local_slot_count;
    frame.is_constructor = is_constructor;
    frame.event_owner_obj = event_owner_obj;
    frame.event_type = event_type;
    frame.event_subtype = event_subtype;
    if (args != nullptr && argc > 0u) {
        frame_args_stack_.insert(frame_args_stack_.end(), args, args + argc);
    }
    if (frame.local_count > 0u) {
        locals_stack_.resize(base_locals + frame.local_count, RValue::make_undefined());
    }

    frames_.push_back(std::move(frame));

    const Status st = run_loop(base_depth);
    if (!st) {
        return st.error();
    }

    // If an exception was thrown inside this re-entrant execute_code and caught by an outer frame,
    // do not pop from stack (the caught exception is sitting on top for the outer frame's catch).
    if (exception_pending_dispatch_) {
        return RValue::make_undefined();
    }

    if (stack_.size() > base_stack) {
        return pop();
    }
    return is_constructor ? RValue::make_object(self) : RValue::make_real(0.0);
}

Result<RValue> Vm::call_value(
    const RValue& callee,
    YYObjectBase* receiver_self,
    YYObjectBase* caller_self,
    const RValue* args,
    std::size_t argc,
    bool is_constructor) {
    if (callee.is_method()) {
        auto* m = static_cast<MethodObject*>(callee.v.obj);
        YYObjectBase* target_self = receiver_self;
        if (!is_constructor) {
            if (m->bound_self() != nullptr) {
                target_self = m->bound_self();
            } else if (m->bound_object_index >= 0) {
                target_self = find_first_instance_of(m->bound_object_index);
            }
        }
        if (target_self == nullptr) {
            target_self = (caller_self != nullptr) ? caller_self : &global_;
        }

        if (m->code_id >= 0 && static_cast<std::size_t>(m->code_id) < program_.code_entries.size()) {
            return execute_code(
                static_cast<std::uint32_t>(m->code_id),
                target_self,
                (caller_self != nullptr) ? caller_self : target_self,
                args,
                argc,
                is_constructor);
        }
        if (m->func_id >= 0 && static_cast<std::size_t>(m->func_id) < func_builtins_.size() &&
            func_builtins_[static_cast<std::size_t>(m->func_id)] != nullptr) {
            return func_builtins_[static_cast<std::size_t>(m->func_id)](
                *this,
                target_self,
                (caller_self != nullptr) ? caller_self : target_self,
                args,
                argc);
        }
        if (m->builtin_index >= 0) {
            if (BuiltinFn bfn = builtin_by_index(static_cast<std::size_t>(m->builtin_index))) {
                return bfn(
                    *this,
                    target_self,
                    (caller_self != nullptr) ? caller_self : target_self,
                    args,
                    argc);
            }
        }
    }

    if (callee.is_ref() && callee.ref_type() == AssetRefType::Function) {
        const std::int32_t fid = callee.ref_index();
        if (fid >= 0 && static_cast<std::size_t>(fid) < program_.func_symbols.size()) {
            const auto& fsym = program_.func_symbols[static_cast<std::size_t>(fid)];
            YYObjectBase* target_self = (receiver_self != nullptr) ? receiver_self : &global_;
            if (fsym.kind == FuncTargetKind::CodeEntry && fsym.code_id >= 0) {
                return execute_code(
                    static_cast<std::uint32_t>(fsym.code_id),
                    target_self,
                    (caller_self != nullptr) ? caller_self : target_self,
                    args,
                    argc,
                    is_constructor);
            }
            if (func_builtins_[static_cast<std::size_t>(fid)] != nullptr) {
                return func_builtins_[static_cast<std::size_t>(fid)](
                    *this,
                    target_self,
                    (caller_self != nullptr) ? caller_self : target_self,
                    args,
                    argc);
            }
        }
    }

    if (callee.is_numeric() || (callee.is_ref() && callee.ref_type() == AssetRefType::Script)) {
        const std::int32_t sid = callee.as_int32();
        if (data_ != nullptr && sid >= 0 && static_cast<std::size_t>(sid) < data_->scripts.size()) {
            const std::int32_t cid = data_->scripts[static_cast<std::size_t>(sid)].code_id;
            if (cid >= 0 && static_cast<std::size_t>(cid) < program_.code_entries.size()) {
                YYObjectBase* target_self = (receiver_self != nullptr) ? receiver_self : &global_;
                return execute_code(
                    static_cast<std::uint32_t>(cid),
                    target_self,
                    (caller_self != nullptr) ? caller_self : target_self,
                    args,
                    argc,
                    is_constructor);
            }
        }
    }

    throw_runtime_error(log_format(
        "Attempting to call non-callable value (%s)",
        callee.gml_typeof()));
    return RValue::make_undefined();
}

// ---------------------------------------------------------------------------
// Core VM Interpreter Loop
// ---------------------------------------------------------------------------

void Vm::finish_frame(RValue result) {
    const CallFrame& frame = frames_.back();
    if (frame.is_constructor) result = RValue::make_object(frame.self);
    stack_.resize(frame.stack_base);
    env_stack_.resize(frame.env_base);
    frame_args_stack_.resize(frame.arg_base);
    locals_stack_.resize(frame.local_base);
    frames_.pop_back();
    push(std::move(result));
}

Status Vm::run_loop(std::size_t target_frame_depth) {
    while (frames_.size() > target_frame_depth) {
        if (unhandled_exception_) {
            unhandled_exception_ = false;
            return Error::make(ErrorCode::VmError, unhandled_error_message_);
        }
        if (exception_pending_dispatch_) {
            exception_pending_dispatch_ = false;
        }

        CallFrame& frame = frames_.back();
        if (frame.ip >= frame.end_ip) {
            // Implicit return / fall-off end of code entry
            finish_frame(RValue::make_real(0.0));
            continue;
        }

        const VmInstruction& insn = program_.blobs[frame.blob_index].instructions[frame.ip];
        ++frame.ip;

        switch (insn.op) {
            case VmOp::Nop:
                break;

            case VmOp::Conv: {
                RValue val = pop();
                switch (insn.type2) {
                    case VmDataType::Double:
                    case VmDataType::Float:
                        push(RValue::make_real(val.as_real()), operand_width(insn.type2));
                        break;
                    case VmDataType::Int32:
                    case VmDataType::Int16:
                    case VmDataType::Uint32:
                        push(RValue::make_int32(val.as_int32()), operand_width(insn.type2));
                        break;
                    case VmDataType::Int64:
                        push(RValue::make_int64(val.as_int64()), operand_width(insn.type2));
                        break;
                    case VmDataType::Bool:
                        push(RValue::make_bool(val.as_bool()), operand_width(insn.type2));
                        break;
                    case VmDataType::String:
                        push(RValue::make_string(val.to_gml_string()), operand_width(insn.type2));
                        break;
                    case VmDataType::Variable:
                        push(box_variable(std::move(val), insn.type1, data_->profile), operand_width(insn.type2));
                        break;
                    default:
                        push(std::move(val), operand_width(insn.type2));
                        break;
                }
                break;
            }

            case VmOp::Add: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (lhs.is_string() || rhs.is_string() ||
                    insn.type1 == VmDataType::String || insn.type2 == VmDataType::String) {
                    std::string s = lhs.to_gml_string();
                    s += rhs.to_gml_string();
                    push(RValue::make_string(std::move(s)), binary_result_width(insn));
                } else if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 + rhs.v.i64), binary_result_width(insn));
                } else {
                    push(RValue::make_real(lhs.as_real() + rhs.as_real()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Sub: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 - rhs.v.i64), binary_result_width(insn));
                } else if (insn.type1 == VmDataType::Int32 && insn.type2 == VmDataType::Int32) {
                    push(RValue::make_int32(lhs.as_int32() - rhs.as_int32()), binary_result_width(insn));
                } else {
                    push(RValue::make_real(lhs.as_real() - rhs.as_real()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Mul: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 * rhs.v.i64), binary_result_width(insn));
                } else {
                    push(RValue::make_real(lhs.as_real() * rhs.as_real()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Div: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                const double d = rhs.as_real();
                const bool both_int =
                    (lhs.kind == ValueKind::Int32 || lhs.kind == ValueKind::Int64) &&
                    (rhs.kind == ValueKind::Int32 || rhs.kind == ValueKind::Int64);
                if (both_int && d == 0.0) {
                    throw_runtime_error("Division by zero");
                    break;
                }
                // Match official GameMaker DoDiv: floating-point division follows IEEE-754 (Inf/NaN) without throwing.
                push(RValue::make_real(lhs.as_real() / d), binary_result_width(insn));
                break;
            }

            case VmOp::Rem: {
                // GML `div` (integer quotient truncated toward zero)
                const RValue rhs = pop();
                const RValue lhs = pop();
                const double d = rhs.as_real();
                if (d == 0.0) {
                    throw_runtime_error("Division by zero");
                    break;
                }
                push(RValue::make_real(std::trunc(lhs.as_real() / d)), binary_result_width(insn));
                break;
            }

            case VmOp::Mod: {
                // GML `mod` / `%`
                const RValue rhs = pop();
                const RValue lhs = pop();
                const double d = rhs.as_real();
                if (d == 0.0) {
                    throw_runtime_error("Modulo by zero");
                    break;
                }
                push(RValue::make_real(std::fmod(lhs.as_real(), d)), binary_result_width(insn));
                break;
            }

            case VmOp::And: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() && rhs.as_bool()), binary_result_width(insn));
                } else {
                    push(RValue::make_int64(lhs.as_int64() & rhs.as_int64()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Or: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() || rhs.as_bool()), binary_result_width(insn));
                } else {
                    push(RValue::make_int64(lhs.as_int64() | rhs.as_int64()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Xor: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() != rhs.as_bool()), binary_result_width(insn));
                } else {
                    push(RValue::make_int64(lhs.as_int64() ^ rhs.as_int64()), binary_result_width(insn));
                }
                break;
            }

            case VmOp::Neg: {
                const RValue val = pop();
                if (val.kind == ValueKind::Int64) {
                    push(RValue::make_int64(-val.v.i64), operand_width(insn.type1));
                } else {
                    push(RValue::make_real(-val.as_real()), operand_width(insn.type1));
                }
                break;
            }

            case VmOp::Not: {
                const RValue val = pop();
                if (insn.type1 == VmDataType::Bool) {
                    push(RValue::make_bool(!val.as_bool()), operand_width(insn.type1));
                } else {
                    push(RValue::make_int64(~val.as_int64()), operand_width(insn.type1));
                }
                break;
            }

            case VmOp::Shl: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                push(RValue::make_int64(lhs.as_int64() << (rhs.as_int64() & 63)), binary_result_width(insn));
                break;
            }

            case VmOp::Shr: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                push(RValue::make_int64(lhs.as_int64() >> (rhs.as_int64() & 63)), binary_result_width(insn));
                break;
            }

            case VmOp::Cmp: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                const bool res = rvalue_compare(lhs, rhs, static_cast<VmCmpOp>(insn.extra), math_epsilon_);
                push(RValue::make_bool(res), operand_width(VmDataType::Bool));
                break;
            }

            case VmOp::PushImmInt16:
                push(RValue::make_int32(static_cast<std::int32_t>(insn.inst_type)), operand_width(VmDataType::Int32));
                break;

            case VmOp::PushImmInt32:
                push(RValue::make_int32(insn.imm.i32), operand_width(VmDataType::Int32));
                break;

            case VmOp::PushImmInt64:
                push(RValue::make_int64(insn.imm.i64), operand_width(VmDataType::Int64));
                break;

            case VmOp::PushImmFloat:
                push(RValue::make_real(static_cast<double>(insn.imm.f32)), operand_width(VmDataType::Float));
                break;

            case VmOp::PushImmDouble:
                push(RValue::make_real(insn.imm.f64), operand_width(VmDataType::Double));
                break;

            case VmOp::PushImmBool:
                push(RValue::make_bool(insn.imm.u32 != 0u), operand_width(VmDataType::Bool));
                break;

            case VmOp::PushImmString: {
                const std::uint32_t sid = insn.imm.u32;
                if (sid < interned_strings_.size() && interned_strings_[sid] != nullptr) {
                    push(RValue::make_string_ref(interned_strings_[sid]), operand_width(VmDataType::String));
                } else {
                    push(RValue::make_string(std::string_view{}), operand_width(VmDataType::String));
                }
                break;
            }

            case VmOp::PushFuncRef:
                push(RValue::make_ref(AssetRefType::Function, static_cast<std::int32_t>(insn.imm.u32)), operand_width(insn.type1));
                break;

            case VmOp::PushVarHash: {
                const std::uint32_t vid = insn.imm.u32;
                const std::uint32_t hid = (vid < program_.var_symbols.size())
                    ? program_.var_symbols[vid].name_id
                    : kInvalidVarNameId;
                push(RValue::make_int32(static_cast<std::int32_t>(hid)), operand_width(insn.type1));
                break;
            }

            case VmOp::PushRef: {
                const auto rtype = static_cast<AssetRefType>((insn.imm.u32 >> 24u) & 0xFFu);
                const std::int32_t ridx = static_cast<std::int32_t>(insn.imm.u32 & 0x00FFFFFFu);
                push(RValue::make_ref(rtype, ridx));
                break;
            }

            case VmOp::PushVar:
            case VmOp::PushLocal:
            case VmOp::PushGlobal:
            case VmOp::PushBuiltin: {
                RValue val = read_var_op(insn, frame);
                if (!exception_pending_dispatch_ && !unhandled_exception_) {
                    push(std::move(val));
                }
                break;
            }

            case VmOp::PopVar:
                write_var_op(insn, frame);
                break;

            case VmOp::PopSwap: {
                // Moves the top RValue beneath (aux - 4) addressing items on the stack.
                const std::size_t below = (insn.aux >= 5u) ? static_cast<std::size_t>(insn.aux - 4u) : 1u;
                if (operand_count() >= below + 1u) {
                    std::rotate(
                        stack_.end() - static_cast<std::ptrdiff_t>(below + 1u),
                        stack_.end() - 1,
                        stack_.end());
                }
                break;
            }

            case VmOp::Dup: {
                const std::size_t end = stack_.size();
                const std::size_t bytes = (static_cast<std::size_t>(insn.aux) + 1u) * operand_width(insn.type1);
                std::size_t start = end;
                if (!take_stack_bytes(start, bytes, frame.stack_base)) {
                    throw_runtime_error("DUP extends outside the current operands");
                    break;
                }
                for (std::size_t i = start; i < end; ++i) stack_.push_back(stack_[i]);
                break;
            }

            case VmOp::DupSwap: {
                // The .e form reverses the two encoded counts. Both .e and
                // .v count boxed values; .i counts four-byte words.
                const bool reverse = insn.type1 == VmDataType::Int16;
                const std::size_t unit = reverse ? sizeof(RValue) : operand_width(insn.type1);
                std::size_t middle = stack_.size();
                if (!take_stack_bytes(middle, (reverse ? insn.extra : insn.aux) * unit, frame.stack_base)) {
                    throw_runtime_error("DUP swap extends outside the current operands");
                    break;
                }
                std::size_t start = middle;
                if (!take_stack_bytes(start, (reverse ? insn.aux : insn.extra) * unit, frame.stack_base)) {
                    throw_runtime_error("DUP swap extends outside the current operands");
                    break;
                }
                std::rotate(stack_.begin() + static_cast<std::ptrdiff_t>(start),
                            stack_.begin() + static_cast<std::ptrdiff_t>(middle), stack_.end());
                break;
            }

            case VmOp::PopZ:
                (void)pop();
                break;

            case VmOp::Branch:
                frame.ip = insn.imm.u32;
                break;

            case VmOp::BranchTrue: {
                const RValue cond = pop();
                if (cond.as_bool()) {
                    frame.ip = insn.imm.u32;
                }
                break;
            }

            case VmOp::BranchFalse: {
                const RValue cond = pop();
                if (!cond.as_bool()) {
                    frame.ip = insn.imm.u32;
                }
                break;
            }

            case VmOp::PushEnv: {
                RValue target_val = pop();
                if (target_val.is_numeric() && target_val.as_int32() == kScopeStackTop) {
                    target_val = pop();
                }
                std::vector<YYObjectBase*> targets;

                if (target_val.kind == ValueKind::Object || target_val.kind == ValueKind::Method) {
                    if (target_val.v.obj != nullptr) {
                        targets.push_back(target_val.v.obj);
                    }
                } else if (target_val.is_ref()) {
                    const AssetRefType rt = target_val.ref_type();
                    const std::int32_t idx = target_val.ref_index();
                    if (rt == AssetRefType::Instance || rt == AssetRefType::RoomInstance) {
                        if (InstanceObject* inst = find_instance_by_id(idx)) {
                            targets.push_back(inst);
                        }
                    } else if (rt == AssetRefType::Object) {
                        for_each_matching_instance(idx, [&](InstanceObject* inst) {
                            targets.push_back(inst);
                            return true;
                        });
                    }
                } else if (target_val.is_numeric()) {
                    const std::int32_t id = target_val.as_int32();
                    if (id == kScopeSelf) {
                        if (frame.self != nullptr) targets.push_back(frame.self);
                    } else if (id == kScopeOther) {
                        if (frame.other != nullptr) targets.push_back(frame.other);
                    } else if (id == kScopeGlobal) {
                        targets.push_back(&global_);
                    } else if (id == kScopeAll) {
                        for_each_matching_instance(kScopeAll, [&](InstanceObject* inst) {
                            targets.push_back(inst);
                            return true;
                        });
                    } else if (id == kScopeNoone) {
                        // empty
                    } else if (id >= 100000) {
                        if (InstanceObject* inst = find_instance_by_id(id)) {
                            targets.push_back(inst);
                        }
                    } else if (id >= 0) {
                        for_each_matching_instance(id, [&](InstanceObject* inst) {
                            targets.push_back(inst);
                            return true;
                        });
                    }
                }

                if (targets.empty()) {
                    frame.ip = insn.imm.u32;
                } else {
                    EnvFrame env{};
                    env.saved_self = frame.self;
                    env.saved_other = frame.other;
                    env.target_value = std::move(target_val);
                    env.targets = std::move(targets);
                    env.cursor = 0u;
                    frame.other = frame.self;
                    frame.self = env.targets[0];
                    env_stack_.push_back(std::move(env));
                }
                break;
            }

            case VmOp::PopEnv: {
                if (env_stack_.size() > frame.env_base) {
                    EnvFrame& env = env_stack_.back();
                    ++env.cursor;
                    while (env.cursor < env.targets.size()) {
                        YYObjectBase* next = env.targets[env.cursor];
                        if (next != nullptr &&
                            (next->object_kind() != ObjectKind::Instance ||
                             !static_cast<InstanceObject*>(next)->destroyed)) {
                            break;
                        }
                        ++env.cursor;
                    }
                    if (env.cursor < env.targets.size()) {
                        frame.self = env.targets[env.cursor];
                        frame.ip = insn.imm.u32;
                    } else {
                        frame.self = env.saved_self;
                        frame.other = env.saved_other;
                        env_stack_.pop_back();
                    }
                }
                break;
            }

            case VmOp::PopEnvDrop: {
                if (env_stack_.size() > frame.env_base) {
                    const EnvFrame env = std::move(env_stack_.back());
                    env_stack_.pop_back();
                    frame.self = env.saved_self;
                    frame.other = env.saved_other;
                }
                break;
            }

            case VmOp::Call: {
                const std::uint32_t fid = insn.imm.u32;
                const std::size_t argc = static_cast<std::size_t>(insn.aux);

                if (fid >= program_.func_symbols.size()) {
                    const std::size_t drop = std::min(argc, operand_count());
                    stack_.resize(stack_.size() - drop);
                    throw_runtime_error(log_format("Invalid function index %u", fid));
                    break;
                }

                const LinkedFuncSymbol& fsym = program_.func_symbols[fid];
                if (fsym.kind == FuncTargetKind::CodeEntry &&
                    fsym.code_id >= 0 &&
                    static_cast<std::size_t>(fsym.code_id) < program_.code_entries.size()) {
                    const LinkedCodeEntry& callee_entry = program_.code_entries[static_cast<std::size_t>(fsym.code_id)];
                    if (callee_entry.entry_ip >= callee_entry.end_ip) {
                        const std::size_t drop = std::min(argc, operand_count());
                        stack_.resize(stack_.size() - drop);
                        push(RValue::make_real(0.0));
                    } else {
                        const std::size_t arg_base = frame_args_stack_.size();
                        pop_args_into_vector(argc, frame_args_stack_);
                        const std::size_t local_base = locals_stack_.size();
                        if (callee_entry.local_slot_count > 0u) {
                            locals_stack_.resize(local_base + callee_entry.local_slot_count, RValue::make_undefined());
                        }
                        CallFrame next{};
                        next.code_id = static_cast<std::uint32_t>(fsym.code_id);
                        next.blob_index = callee_entry.blob_index;
                        next.ip = callee_entry.entry_ip;
                        next.end_ip = callee_entry.end_ip;
                        next.self = frame.self;
                        next.other = frame.other;
                        next.stack_base = stack_.size();
                        next.env_base = env_stack_.size();
                        next.arg_base = arg_base;
                        next.arg_count = argc;
                        next.arg_slot_count = argc;
                        next.local_base = local_base;
                        next.local_count = callee_entry.local_slot_count;
                        frames_.push_back(std::move(next));
                    }
                    break;
                }

                // Built-in or dynamic call: pop arguments into reusable per-depth argument buffer.
                ScopedArgBuffer call_args(*this, argc);

                if (fid < func_builtins_.size() && func_builtins_[fid] != nullptr) {
                    RValue ret = func_builtins_[fid](
                        *this,
                        frame.self,
                        frame.other,
                        call_args.data(),
                        call_args.size());
                    if (!exception_pending_dispatch_ && !unhandled_exception_) {
                        push(std::move(ret));
                    }
                    break;
                }

                // Fallback: look up user function stored on self or global (GMS 2.3+)
                const RValue* dyn_fn = (frame.self != nullptr && fsym.name_id != kInvalidVarNameId)
                    ? frame.self->find_var_id(fsym.name_id) : nullptr;
                if (dyn_fn == nullptr && fsym.name_id != kInvalidVarNameId) {
                    dyn_fn = global_.find_own_var_id(fsym.name_id);
                }
                if (dyn_fn != nullptr && (dyn_fn->is_method() || dyn_fn->is_ref())) {
                    RValue fn_copy = *dyn_fn;
                    const auto res = call_value(
                        fn_copy,
                        frame.self,
                        frame.self,
                        call_args.data(),
                        call_args.size(),
                        false);
                    if (!res) {
                        return res.error();
                    }
                    if (!exception_pending_dispatch_ && !unhandled_exception_) {
                        push(res.value());
                    }
                    break;
                }

                if (extension_fallback_cb_) {
                    RValue ext_out = RValue::make_real(0.0);
                    if (extension_fallback_cb_(
                            fsym.name, frame.self, frame.other,
                            argc > 0u ? call_args.data() : nullptr, argc, ext_out)) {
                        push(std::move(ext_out));
                        break;
                    }
                }

                log_warn("vm", log_format("Unimplemented builtin '%s' (argc=%zu) -> returning 0",
                                          fsym.name.c_str(), argc));
                push(RValue::make_real(0.0));
                break;
            }

            case VmOp::CallV: {
                const std::size_t argc = static_cast<std::size_t>(insn.aux);
                // Stack (bottom -> top): [arg[argc-1], ..., arg[0], receiver_self, callee_fn]
                const RValue callee = pop();
                const RValue receiver_val = pop();

                YYObjectBase* receiver_obj = resolve_object_target(receiver_val, frame.self);
                if (receiver_obj == nullptr) {
                    receiver_obj = frame.self;
                }

                // Fast non-recursive path for MethodObject targeting a CodeEntry
                if (callee.is_method()) {
                    auto* m = static_cast<MethodObject*>(callee.v.obj);
                    YYObjectBase* target_self = receiver_obj;
                    if (m->bound_self() != nullptr) {
                        target_self = m->bound_self();
                    } else if (m->bound_object_index >= 0) {
                        target_self = find_first_instance_of(m->bound_object_index);
                        if (target_self == nullptr) target_self = receiver_obj;
                    }
                    if (m->code_id >= 0 &&
                        static_cast<std::size_t>(m->code_id) < program_.code_entries.size()) {
                        const LinkedCodeEntry& entry = program_.code_entries[static_cast<std::size_t>(m->code_id)];
                        if (entry.entry_ip >= entry.end_ip) {
                            const std::size_t drop = std::min(argc, operand_count());
                            stack_.resize(stack_.size() - drop);
                            push(RValue::make_real(0.0));
                        } else {
                            const std::size_t arg_base = frame_args_stack_.size();
                            pop_args_into_vector(argc, frame_args_stack_);
                            const std::size_t local_base = locals_stack_.size();
                            if (entry.local_slot_count > 0u) {
                                locals_stack_.resize(local_base + entry.local_slot_count, RValue::make_undefined());
                            }
                            CallFrame next{};
                            next.code_id = static_cast<std::uint32_t>(m->code_id);
                            next.blob_index = entry.blob_index;
                            next.ip = entry.entry_ip;
                            next.end_ip = entry.end_ip;
                            next.self = target_self;
                            next.receiver_value = RValue::make_object(target_self);
                            next.other = frame.self;
                            next.stack_base = stack_.size();
                            next.env_base = env_stack_.size();
                            next.arg_base = arg_base;
                            next.arg_count = argc;
                            next.arg_slot_count = argc;
                            next.local_base = local_base;
                            next.local_count = entry.local_slot_count;
                            frames_.push_back(std::move(next));
                        }
                        break;
                    }
                }

                ScopedArgBuffer call_args(*this, argc);
                const auto res = call_value(
                    callee,
                    receiver_obj,
                    frame.self,
                    call_args.data(),
                    call_args.size(),
                    false);
                if (!res) {
                    return res.error();
                }
                if (!exception_pending_dispatch_ && !unhandled_exception_) {
                    push(res.value());
                }
                break;
            }

            case VmOp::Ret: {
                finish_frame(pop());
                break;
            }

            case VmOp::Exit: {
                finish_frame(RValue::make_real(0.0));
                break;
            }

            case VmOp::ChkIndex: {
                const std::int32_t idx = peek().as_int32();
                if (idx < 0 || idx >= 32000) {
                    throw_runtime_error(log_format("Array index [%d] out of range [0..32000)", idx));
                }
                break;
            }

            case VmOp::PushAF: {
                const std::int32_t idx = pop().as_int32();
                const RValue arr_val = pop();
                if (!arr_val.is_array()) {
                    throw_runtime_error("PushAF: value is not an array");
                    break;
                }
                if (idx < 0 || static_cast<std::size_t>(idx) >= arr_val.v.arr->length()) {
                    throw_runtime_error(log_format("Variable Index [%d] out of range [%zu]",
                                                   idx, arr_val.v.arr->length()));
                    break;
                }
                push(arr_val.v.arr->get(static_cast<std::size_t>(idx)));
                break;
            }

            case VmOp::PopAF: {
                const std::int32_t idx = pop().as_int32();
                RValue arr_val = pop();
                RValue val = pop();
                if (!arr_val.is_array()) {
                    throw_runtime_error("PopAF: value is not an array");
                    break;
                }
                if (idx < 0) {
                    throw_runtime_error(log_format("PopAF: negative index %d", idx));
                    break;
                }
                arr_val.v.arr->set(static_cast<std::size_t>(idx), std::move(val));
                current_array_container_ = nullptr;
                break;
            }

            case VmOp::PushAC: {
                const std::int32_t idx = pop().as_int32();
                RValue arr_val = pop();
                if (!arr_val.is_array()) {
                    throw_runtime_error("PushAC: value is not an array");
                    break;
                }
                if (idx < 0) {
                    throw_runtime_error(log_format("PushAC: negative index %d", idx));
                    break;
                }
                RefArray* arr = arr_val.v.arr;
                if (static_cast<std::size_t>(idx) >= arr->elements.size()) {
                    arr->resize(static_cast<std::size_t>(idx) + 1u);
                }
                RefArray* sub = prepare_array_for_write(arr->elements[static_cast<std::size_t>(idx)]);
                current_array_container_ = arr;
                push(RValue::make_array(sub));
                break;
            }

            case VmOp::SetOwner:
                current_array_owner_ = pop().as_int64();
                break;

            case VmOp::IsStaticOK: {
                StaticObject* st = get_or_create_static_scope(frame.code_id);
                const bool ok = (st != nullptr && st->initialized);
                if (ok && frame.is_constructor && frame.self != nullptr && frame.self != st &&
                    frame.self->prototype() == nullptr) {
                    frame.self->set_prototype(st);
                }
                push(RValue::make_bool(ok), operand_width(VmDataType::Bool));
                break;
            }

            case VmOp::SetStatic: {
                StaticObject* st = get_or_create_static_scope(frame.code_id);
                if (st != nullptr) {
                    st->initialized = true;
                    if (st->constructor_name.empty() && frame.code_id < program_.code_entries.size()) {
                        std::string_view raw = program_.code_entries[frame.code_id].name;
                        if (raw.starts_with("gml_Script_")) raw.remove_prefix(11u);
                        else if (raw.starts_with("gml_GlobalScript_")) raw.remove_prefix(17u);
                        st->constructor_name = std::string(raw);
                    }
                    if (frame.is_constructor && frame.self != nullptr && frame.self != st) {
                        frame.self->set_prototype(st);
                    }
                }
                break;
            }

            case VmOp::SaveARef:
                saved_array_container_ = current_array_container_;
                break;

            case VmOp::RestoreARef:
                current_array_container_ = saved_array_container_;
                saved_array_container_ = nullptr;
                break;

            case VmOp::IsNullish:
                // Peeks top of stack (does NOT pop) and pushes bool
                push(RValue::make_bool(peek().is_nullish()), operand_width(VmDataType::Bool));
                break;

            case VmOp::Break:
                break;
        }
    }

    if (unhandled_exception_) {
        unhandled_exception_ = false;
        return Error::make(ErrorCode::VmError, unhandled_error_message_);
    }

    return Status::ok_result();
}

} // namespace gms
