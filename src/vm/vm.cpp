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
constexpr std::int32_t kEvOther = 7;
constexpr std::int32_t kEvDraw = 8;
constexpr std::int32_t kEvKeyPress = 9;
constexpr std::int32_t kEvCleanUp = 12;
constexpr std::int32_t kEvPreCreate = 14;

constexpr std::int32_t kEvStepNormal = 0;
constexpr std::int32_t kEvStepBegin = 1;
constexpr std::int32_t kEvStepEnd = 2;

constexpr std::int32_t kEvOtherGameStart = 2;
constexpr std::int32_t kEvOtherGameEnd = 3;
constexpr std::int32_t kEvOtherRoomStart = 4;
constexpr std::int32_t kEvOtherRoomEnd = 5;
constexpr std::int32_t kEvOtherNoMoreLives = 6;
constexpr std::int32_t kEvOtherNoMoreHealth = 9;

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
constexpr std::uint8_t kRefStackTop = 0x80u;
constexpr std::uint8_t kRefRoomInstance = 0xE0u;

int parse_argument_index(std::string_view name) noexcept {
    if (!name.starts_with("argument") || name.size() <= 8u) {
        return -1;
    }
    const std::string_view suffix = name.substr(8u);
    if (suffix == "_count") {
        return -2;
    }
    int val = 0;
    for (char c : suffix) {
        if (c < '0' || c > '9') {
            return -1;
        }
        val = val * 10 + (c - '0');
    }
    return (val >= 0 && val <= 15) ? val : -1;
}

} // namespace

Vm::Vm() {
    global_.set_pinned(true);
    debug_cb_ = [](std::string_view msg) {
        std::printf("%.*s\n", static_cast<int>(msg.size()), msg.data());
    };
}

Vm::~Vm() {
    frames_.clear();
    env_stack_.clear();
    stack_.clear();
    current_exception_ = RValue::make_undefined();
    clear_all_instances();
    global_.clear_references();
    for (RefString* s : interned_strings_) {
        if (s != nullptr) {
            s->release();
        }
    }
    interned_strings_.clear();
}

void Vm::register_builtin(std::string_view name, BuiltinFn fn) {
    const std::string key(name);
    builtin_registry_[key] = fn;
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
    data_ = &data;

    auto linked = link_bytecode(data);
    if (!linked) {
        return linked.error();
    }
    program_ = std::move(linked.value());

    // Intern all STRG entries for zero-allocation PushImmString.
    for (RefString* s : interned_strings_) {
        if (s != nullptr) {
            s->release();
        }
    }
    interned_strings_.clear();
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

    register_core_builtins(*this);
    rebind_func_builtins();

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
        instances_[i]->active = false;
        instances_[i]->destroyed = true;
    }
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
            inst->image_blend = ri.color & 0x00FFFFFFu;
            inst->image_alpha = static_cast<double>((ri.color >> 24u) & 0xFFu) / 255.0;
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
    if (!first_room_loaded_) {
        first_room_loaded_ = true;
        if (const Status s = perform_event_all(kEvOther, kEvOtherGameStart); !s) {
            return s;
        }
    }

    // Room creation code
    if (room.creation_code_id >= 0 &&
        static_cast<std::size_t>(room.creation_code_id) < program_.code_entries.size()) {
        const auto r = execute_code(static_cast<std::uint32_t>(room.creation_code_id), &global_, &global_);
        if (!r) return r.error();
    }

    // Room Start
    if (const Status s = perform_event_all(kEvOther, kEvOtherRoomStart); !s) {
        return s;
    }

    flush_destroyed_instances();
    return game_ended_ ? end_game() : Status::ok_result();
}

Status Vm::step_frame() {
    if (game_ended_) {
        return end_game();
    }
    ++frame_counter_;

    for (auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed) {
            inst->xprevious = inst->x;
            inst->yprevious = inst->y;
        }
    }

    // Begin Step
    if (const Status s = perform_event_all(kEvStep, kEvStepBegin); !s) return s;

    // Alarms
    {
        std::vector<InstanceObject*> snapshot;
        snapshot.reserve(instances_.size());
        for (auto& inst : instances_) {
            if (inst && inst->active && !inst->destroyed) {
                snapshot.push_back(inst.get());
            }
        }
        for (InstanceObject* inst : snapshot) {
            if (inst->destroyed) continue;
            for (std::size_t a = 0; a < inst->alarm.size(); ++a) {
                if (inst->alarm[a] >= 0.0) {
                    inst->alarm[a] -= 1.0;
                    if (inst->alarm[a] <= 0.0) {
                        inst->alarm[a] = -1.0;
                        if (const Status s = perform_event_on_instance(
                                inst, inst, kEvAlarm, static_cast<std::int32_t>(a));
                            !s) {
                            return s;
                        }
                    }
                }
            }
        }
    }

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
    }

    // Held keys (Keyboard event)
    if (!held_keys_.empty()) {
        for (std::int32_t vk : held_keys_) {
            if (const Status s = perform_event_all(kEvKeyboard, vk); !s) return s;
        }
        if (const Status s = perform_event_all(kEvKeyboard, kVkAnyKey); !s) return s;
    }

    // Normal Step
    if (const Status s = perform_event_all(kEvStep, kEvStepNormal); !s) return s;

    // Basic motion integration
    for (auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed) {
            if (inst->friction != 0.0 && inst->speed != 0.0) {
                const double ns = (std::fabs(inst->speed) <= inst->friction)
                    ? 0.0
                    : (inst->speed - std::copysign(inst->friction, inst->speed));
                inst->speed = ns;
                const double rad = inst->direction * 3.14159265358979323846 / 180.0;
                inst->hspeed = inst->speed * std::cos(rad);
                inst->vspeed = -inst->speed * std::sin(rad);
            }
            if (inst->gravity != 0.0) {
                const double rad = inst->gravity_direction * 3.14159265358979323846 / 180.0;
                inst->hspeed += inst->gravity * std::cos(rad);
                inst->vspeed -= inst->gravity * std::sin(rad);
                inst->speed = std::hypot(inst->hspeed, inst->vspeed);
            }
            inst->x += inst->hspeed;
            inst->y += inst->vspeed;
        }
    }

    // Bbox collision events
    dispatch_collisions();

    // End Step
    if (const Status s = perform_event_all(kEvStep, kEvStepEnd); !s) return s;

    flush_destroyed_instances();

    if (heap_.should_collect()) {
        collect_gc_cycles();
    }

    if (game_ended_) return end_game();
    if (pending_room_goto_ >= 0) {
        const std::int32_t target = pending_room_goto_;
        pending_room_goto_ = -1;
        return load_room(target);
    }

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
// Instance & Event Helpers
// ---------------------------------------------------------------------------

InstanceObject* Vm::create_instance(
    double x,
    double y,
    std::int32_t object_index,
    std::int32_t forced_id,
    bool run_create_events,
    std::int32_t creation_code_id,
    std::int32_t pre_create_code_id) {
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

    const ObjectAsset& oa = data_->objects[static_cast<std::size_t>(object_index)];
    inst->sprite_index = oa.sprite_index;
    inst->mask_index = oa.mask_index;
    inst->visible = oa.visible;
    inst->solid = oa.solid;
    inst->persistent = oa.persistent;
    inst->depth = static_cast<double>(oa.depth);

    InstanceObject* raw = inst.get();
    id_to_instance_[raw->instance_id] = raw;
    instances_.push_back(std::move(inst));

    if (run_create_events) {
        (void)perform_event_on_instance(raw, raw, kEvPreCreate, 0);
        if (pre_create_code_id >= 0 &&
            static_cast<std::size_t>(pre_create_code_id) < program_.code_entries.size()) {
            (void)execute_code(static_cast<std::uint32_t>(pre_create_code_id), raw, raw);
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
    inst->destroyed = true;
    inst->active = false;
    return result;
}

void Vm::flush_destroyed_instances() {
    std::erase_if(instances_, [this](const InstanceHandle& inst) {
        if (!inst) return true;
        if (!inst->destroyed) return false;
        const auto it = id_to_instance_.find(inst->instance_id);
        if (it != id_to_instance_.end() && it->second == inst.get()) {
            id_to_instance_.erase(it);
        }
        return true;
    });
}

void Vm::clear_all_instances() {
    for (const auto& inst : instances_) {
        inst->active = false;
        inst->destroyed = true;
    }
    id_to_instance_.clear();
    instances_.clear();
}

bool Vm::has_event(std::int32_t object_index, std::int32_t event_type, std::int32_t subtype) const {
    std::int32_t owner_obj = -1;
    std::vector<std::int32_t> code_ids;
    return find_event_handlers(object_index, event_type, subtype, owner_obj, code_ids);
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
    for (const auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed &&
            is_object_or_ancestor(inst->object_index, object_index)) {
            return inst.get();
        }
    }
    return nullptr;
}

std::vector<InstanceObject*> Vm::find_all_instances_of(std::int32_t object_index) const {
    std::vector<InstanceObject*> result;
    for (const auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed &&
            is_object_or_ancestor(inst->object_index, object_index)) {
            result.push_back(inst.get());
        }
    }
    return result;
}

bool Vm::find_event_handlers(
    std::int32_t start_object_index,
    std::int32_t event_type,
    std::int32_t subtype,
    std::int32_t& out_owner_obj,
    std::vector<std::int32_t>& out_code_ids) const {
    out_code_ids.clear();
    if (data_ == nullptr || start_object_index < 0) {
        return false;
    }

    std::int32_t cur = start_object_index;
    int depth = 0;
    while (cur >= 0 && static_cast<std::size_t>(cur) < data_->objects.size() && depth < 64) {
        const ObjectAsset& oa = data_->objects[static_cast<std::size_t>(cur)];
        if (event_type >= 0 && static_cast<std::size_t>(event_type) < oa.events.size()) {
            for (const EventEntry& ev : oa.events[static_cast<std::size_t>(event_type)]) {
                if (static_cast<std::int32_t>(ev.subtype) == subtype) {
                    out_owner_obj = cur;
                    for (const EventAction& act : ev.actions) {
                        if (act.code_id >= 0) {
                            out_code_ids.push_back(act.code_id);
                        }
                    }
                    return !out_code_ids.empty();
                }
            }
        }
        cur = oa.parent_id;
        ++depth;
    }
    return false;
}

Status Vm::perform_event_on_instance(
    InstanceObject* inst,
    InstanceObject* other,
    std::int32_t event_type,
    std::int32_t subtype) {
    if (inst == nullptr || inst->destroyed) {
        return Status::ok_result();
    }
    std::int32_t owner_obj = -1;
    std::vector<std::int32_t> code_ids;
    if (!find_event_handlers(inst->object_index, event_type, subtype, owner_obj, code_ids)) {
        return Status::ok_result();
    }
    for (std::int32_t cid : code_ids) {
        if (inst->destroyed) break;
        if (cid >= 0 && static_cast<std::size_t>(cid) < program_.code_entries.size()) {
            const auto res = execute_code(
                static_cast<std::uint32_t>(cid),
                inst,
                (other != nullptr) ? other : inst,
                nullptr,
                0,
                false,
                owner_obj,
                event_type,
                subtype);
            if (!res) {
                return res.error();
            }
        }
    }
    return Status::ok_result();
}

Status Vm::perform_event_all(std::int32_t event_type, std::int32_t subtype) {
    // Snapshot active instances before dispatching (newly created instances during
    // the event do NOT receive the in-flight event).
    std::vector<InstanceObject*> snapshot;
    snapshot.reserve(instances_.size());
    for (const auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed && (event_type != kEvDraw || inst->visible)) {
            snapshot.push_back(inst.get());
        }
    }
    if (event_type == kEvDraw) {
        std::stable_sort(snapshot.begin(), snapshot.end(), [](const InstanceObject* a, const InstanceObject* b) {
            return a->depth > b->depth;
        });
    }
    for (InstanceObject* inst : snapshot) {
        if (inst->destroyed || (event_type == kEvDraw && !inst->visible)) continue;
        if (const Status s = perform_event_on_instance(inst, inst, event_type, subtype); !s) {
            return s;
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

    std::int32_t owner_obj = -1;
    std::vector<std::int32_t> code_ids;
    if (!find_event_handlers(parent_obj, f->event_type, f->event_subtype, owner_obj, code_ids)) {
        return Status::ok_result();
    }
    for (std::int32_t cid : code_ids) {
        if (cid >= 0 && static_cast<std::size_t>(cid) < program_.code_entries.size()) {
            const auto res = execute_code(
                static_cast<std::uint32_t>(cid),
                f->self,
                f->other,
                nullptr,
                0,
                false,
                owner_obj,
                f->event_type,
                f->event_subtype);
            if (!res) {
                return res.error();
            }
        }
    }
    return Status::ok_result();
}

bool Vm::instances_collide_bbox(const InstanceObject& a, const InstanceObject& b) const {
    auto get_box = [&](const InstanceObject& inst, double& l, double& t, double& r, double& bt) -> bool {
        const std::int32_t spr_id = (inst.mask_index >= 0) ? inst.mask_index : inst.sprite_index;
        if (data_ == nullptr || spr_id < 0 || static_cast<std::size_t>(spr_id) >= data_->sprites.size()) {
            return false;
        }
        const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(spr_id)];
        const double x0 = inst.x + (static_cast<double>(spr.bbox_left - spr.origin_x) * inst.image_xscale);
        const double x1 = inst.x + (static_cast<double>(spr.bbox_right + 1 - spr.origin_x) * inst.image_xscale);
        const double y0 = inst.y + (static_cast<double>(spr.bbox_top - spr.origin_y) * inst.image_yscale);
        const double y1 = inst.y + (static_cast<double>(spr.bbox_bottom + 1 - spr.origin_y) * inst.image_yscale);
        l = std::min(x0, x1);
        r = std::max(x0, x1);
        t = std::min(y0, y1);
        bt = std::max(y0, y1);
        return true;
    };

    double al = 0, at = 0, ar = 0, ab = 0;
    double bl = 0, bt = 0, br = 0, bb = 0;
    if (!get_box(a, al, at, ar, ab) || !get_box(b, bl, bt, br, bb)) {
        return false;
    }
    return (al < br) && (ar > bl) && (at < bb) && (ab > bt);
}

void Vm::dispatch_collisions() {
    if (data_ == nullptr) return;

    // GameMaker iterates collision events in ascending object-index order.
    std::vector<InstanceObject*> snapshot;
    snapshot.reserve(instances_.size());
    for (const auto& inst : instances_) {
        if (inst && inst->active && !inst->destroyed) {
            snapshot.push_back(inst.get());
        }
    }

    for (InstanceObject* inst : snapshot) {
        if (inst->destroyed || inst->object_index < 0 ||
            static_cast<std::size_t>(inst->object_index) >= data_->objects.size()) {
            continue;
        }

        // Collect all collision target object indices along inst's object hierarchy,
        // sorted by object index (ascending).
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
        if (target_objs.empty()) {
            continue;
        }
        std::sort(target_objs.begin(), target_objs.end());

        for (std::int32_t target_obj : target_objs) {
            for (InstanceObject* other : snapshot) {
                if (inst->destroyed) break;
                if (other == inst || other->destroyed) continue;
                if (!is_object_or_ancestor(other->object_index, target_obj)) continue;
                if (instances_collide_bbox(*inst, *other)) {
                    (void)perform_event_on_instance(inst, other, kEvCollision, target_obj);
                }
            }
        }
    }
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

std::size_t Vm::collect_gc_cycles() {
    GcHeap::GcRoots roots;
    roots.objects.push_back(&global_);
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
    for (const RValue& rv : stack_) {
        roots.values.push_back(&rv);
    }
    roots.values.push_back(&current_exception_);
    for (const CallFrame& f : frames_) {
        roots.values.push_back(&f.receiver_value);
        if (f.self != nullptr) roots.objects.push_back(f.self);
        if (f.other != nullptr) roots.objects.push_back(f.other);
        for (const RValue& a : f.args) {
            roots.values.push_back(&a);
        }
        for (const auto& [_, lv] : f.locals) {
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
    return heap_.collect_cycles(roots);
}

// ---------------------------------------------------------------------------
// Stack & Byte-Offset Lookup
// ---------------------------------------------------------------------------

RValue Vm::pop() {
    if (stack_.empty()) {
        return RValue::make_undefined();
    }
    RValue top = std::move(stack_.back());
    stack_.pop_back();
    return top;
}

const RValue& Vm::peek(std::size_t from_top) const {
    static const RValue kUndefined = RValue::make_undefined();
    if (from_top >= stack_.size()) {
        return kUndefined;
    }
    return stack_[stack_.size() - 1u - from_top];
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
    frames_.resize(min_frame_depth);
    return false;
}

// ---------------------------------------------------------------------------
// Built-in Variable Dispatch
// ---------------------------------------------------------------------------

bool Vm::read_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, RValue& out) {
    // Global built-ins
    if (name == "room_width") { out = RValue::make_real(room_width_); return true; }
    if (name == "room_height") { out = RValue::make_real(room_height_); return true; }
    if (name == "room_speed") { out = RValue::make_real(room_speed_); return true; }
    if (name == "room") { out = RValue::make_real(static_cast<double>(current_room_index_)); return true; }
    if (name == "room_first") {
        const std::int32_t first = (!data_->gen8.room_order.empty())
            ? static_cast<std::int32_t>(data_->gen8.room_order.front()) : 0;
        out = RValue::make_real(static_cast<double>(first));
        return true;
    }
    if (name == "room_last") {
        const std::int32_t last = (!data_->gen8.room_order.empty())
            ? static_cast<std::int32_t>(data_->gen8.room_order.back())
            : static_cast<std::int32_t>(data_->rooms.size()) - 1;
        out = RValue::make_real(static_cast<double>(last));
        return true;
    }
    if (name == "room_persistent") { out = RValue::make_bool(room_persistent_); return true; }
    if (name == "score") { out = RValue::make_real(score_); return true; }
    if (name == "lives") { out = RValue::make_real(lives_); return true; }
    if (name == "health") { out = RValue::make_real(health_); return true; }
    if (name == "instance_count") {
        std::size_t cnt = 0;
        for (const auto& inst : instances_) {
            if (inst && inst->active && !inst->destroyed) ++cnt;
        }
        out = RValue::make_real(static_cast<double>(cnt));
        return true;
    }
    if (name == "fps" || name == "fps_real") { out = RValue::make_real(room_speed_); return true; }
    if (name == "current_time") { out = RValue::make_real(static_cast<double>(frame_counter_) * (1000.0 / room_speed_)); return true; }
    if (name == "delta_time") { out = RValue::make_real(1000000.0 / room_speed_); return true; }
    if (name == "argument_count") {
        const CallFrame* cf = current_frame();
        out = RValue::make_real(cf != nullptr ? static_cast<double>(cf->args.size()) : 0.0);
        return true;
    }
    if (name == "argument") {
        const CallFrame* cf = current_frame();
        if (cf != nullptr && array_idx >= 0 && static_cast<std::size_t>(array_idx) < cf->args.size()) {
            out = cf->args[static_cast<std::size_t>(array_idx)];
        } else {
            out = RValue::make_undefined();
        }
        return true;
    }
    if (const int arg_i = parse_argument_index(name); arg_i >= 0) {
        const CallFrame* cf = current_frame();
        if (cf != nullptr && static_cast<std::size_t>(arg_i) < cf->args.size()) {
            out = cf->args[static_cast<std::size_t>(arg_i)];
        } else {
            out = (data_ != nullptr && data_->profile.bytecode_era == BytecodeEra::Legacy_8_14)
                ? RValue::make_real(0.0)
                : RValue::make_undefined();
        }
        return true;
    }

    // Instance built-ins (ONLY when target is actually an InstanceObject!)
    if (target != nullptr && target->object_kind() == ObjectKind::Instance) {
        const auto* inst = static_cast<const InstanceObject*>(target);
        if (name == "id") { out = RValue::make_real(static_cast<double>(inst->instance_id)); return true; }
        if (name == "object_index") { out = RValue::make_real(static_cast<double>(inst->object_index)); return true; }
        if (name == "x") { out = RValue::make_real(inst->x); return true; }
        if (name == "y") { out = RValue::make_real(inst->y); return true; }
        if (name == "xstart") { out = RValue::make_real(inst->xstart); return true; }
        if (name == "ystart") { out = RValue::make_real(inst->ystart); return true; }
        if (name == "xprevious") { out = RValue::make_real(inst->xprevious); return true; }
        if (name == "yprevious") { out = RValue::make_real(inst->yprevious); return true; }
        if (name == "hspeed") { out = RValue::make_real(inst->hspeed); return true; }
        if (name == "vspeed") { out = RValue::make_real(inst->vspeed); return true; }
        if (name == "speed") { out = RValue::make_real(inst->speed); return true; }
        if (name == "direction") { out = RValue::make_real(inst->direction); return true; }
        if (name == "gravity") { out = RValue::make_real(inst->gravity); return true; }
        if (name == "gravity_direction") { out = RValue::make_real(inst->gravity_direction); return true; }
        if (name == "friction") { out = RValue::make_real(inst->friction); return true; }
        if (name == "depth") { out = RValue::make_real(inst->depth); return true; }
        if (name == "sprite_index") { out = RValue::make_real(static_cast<double>(inst->sprite_index)); return true; }
        if (name == "mask_index") { out = RValue::make_real(static_cast<double>(inst->mask_index)); return true; }
        if (name == "image_index") { out = RValue::make_real(inst->image_index); return true; }
        if (name == "image_speed") { out = RValue::make_real(inst->image_speed); return true; }
        if (name == "image_xscale") { out = RValue::make_real(inst->image_xscale); return true; }
        if (name == "image_yscale") { out = RValue::make_real(inst->image_yscale); return true; }
        if (name == "image_angle") { out = RValue::make_real(inst->image_angle); return true; }
        if (name == "image_alpha") { out = RValue::make_real(inst->image_alpha); return true; }
        if (name == "image_blend") { out = RValue::make_real(static_cast<double>(inst->image_blend)); return true; }
        if (name == "visible") { out = RValue::make_bool(inst->visible); return true; }
        if (name == "solid") { out = RValue::make_bool(inst->solid); return true; }
        if (name == "persistent") { out = RValue::make_bool(inst->persistent); return true; }
        if (name == "alarm") {
            const std::size_t idx = (array_idx >= 0 && array_idx < 12) ? static_cast<std::size_t>(array_idx) : 0u;
            out = RValue::make_real(inst->alarm[idx]);
            return true;
        }
        if (name == "sprite_width" || name == "sprite_height" ||
            name == "sprite_xoffset" || name == "sprite_yoffset" ||
            name == "image_number" ||
            name == "bbox_left" || name == "bbox_right" ||
            name == "bbox_top" || name == "bbox_bottom") {
            const SpriteAsset* spr = nullptr;
            if (data_ != nullptr && inst->sprite_index >= 0 &&
                static_cast<std::size_t>(inst->sprite_index) < data_->sprites.size()) {
                spr = &data_->sprites[static_cast<std::size_t>(inst->sprite_index)];
            }
            if (name == "sprite_width") {
                out = RValue::make_real(spr ? static_cast<double>(spr->width) * inst->image_xscale : 0.0);
                return true;
            }
            if (name == "sprite_height") {
                out = RValue::make_real(spr ? static_cast<double>(spr->height) * inst->image_yscale : 0.0);
                return true;
            }
            if (name == "sprite_xoffset") {
                out = RValue::make_real(spr ? static_cast<double>(spr->origin_x) * inst->image_xscale : 0.0);
                return true;
            }
            if (name == "sprite_yoffset") {
                out = RValue::make_real(spr ? static_cast<double>(spr->origin_y) * inst->image_yscale : 0.0);
                return true;
            }
            if (name == "image_number") {
                out = RValue::make_real(spr ? static_cast<double>(spr->frame_tpag_indices.size()) : 0.0);
                return true;
            }
            const std::int32_t mask_id = (inst->mask_index >= 0) ? inst->mask_index : inst->sprite_index;
            const SpriteAsset* mspr = nullptr;
            if (data_ != nullptr && mask_id >= 0 &&
                static_cast<std::size_t>(mask_id) < data_->sprites.size()) {
                mspr = &data_->sprites[static_cast<std::size_t>(mask_id)];
            }
            if (mspr == nullptr) {
                out = RValue::make_real((name == "bbox_left" || name == "bbox_right") ? inst->x : inst->y);
                return true;
            }
            const double x0 = inst->x + static_cast<double>(mspr->bbox_left - mspr->origin_x) * inst->image_xscale;
            const double x1 = inst->x + static_cast<double>(mspr->bbox_right - mspr->origin_x) * inst->image_xscale;
            const double y0 = inst->y + static_cast<double>(mspr->bbox_top - mspr->origin_y) * inst->image_yscale;
            const double y1 = inst->y + static_cast<double>(mspr->bbox_bottom - mspr->origin_y) * inst->image_yscale;
            if (name == "bbox_left") { out = RValue::make_real(std::min(x0, x1)); return true; }
            if (name == "bbox_right") { out = RValue::make_real(std::max(x0, x1)); return true; }
            if (name == "bbox_top") { out = RValue::make_real(std::min(y0, y1)); return true; }
            if (name == "bbox_bottom") { out = RValue::make_real(std::max(y0, y1)); return true; }
        }
    }

    if (extra_read_fn_ != nullptr && extra_read_fn_(user_data_, name, target, array_idx, out)) {
        return true;
    }

    return false;
}

bool Vm::write_builtin_var(std::string_view name, YYObjectBase* target, std::int32_t array_idx, const RValue& val) {
    if (name == "score") { set_score(val.as_real()); return true; }
    if (name == "lives") { set_lives(val.as_real()); return true; }
    if (name == "health") { set_health(val.as_real()); return true; }
    if (name == "room_speed") { room_speed_ = val.as_real(); return true; }
    if (name == "room_persistent") { room_persistent_ = val.as_bool(); return true; }
    if (name == "room") { request_room_goto(val.as_int32()); return true; }

    if (target != nullptr && target->object_kind() == ObjectKind::Instance) {
        auto* inst = static_cast<InstanceObject*>(target);
        if (name == "x") { inst->x = val.as_real(); return true; }
        if (name == "y") { inst->y = val.as_real(); return true; }
        if (name == "xstart") { inst->xstart = val.as_real(); return true; }
        if (name == "ystart") { inst->ystart = val.as_real(); return true; }
        if (name == "xprevious") { inst->xprevious = val.as_real(); return true; }
        if (name == "yprevious") { inst->yprevious = val.as_real(); return true; }
        if (name == "hspeed") {
            inst->hspeed = val.as_real();
            inst->speed = std::hypot(inst->hspeed, inst->vspeed);
            if (inst->speed > 0.0) {
                double deg = std::atan2(-inst->vspeed, inst->hspeed) * 180.0 / 3.14159265358979323846;
                if (deg < 0.0) deg += 360.0;
                inst->direction = deg;
            }
            return true;
        }
        if (name == "vspeed") {
            inst->vspeed = val.as_real();
            inst->speed = std::hypot(inst->hspeed, inst->vspeed);
            if (inst->speed > 0.0) {
                double deg = std::atan2(-inst->vspeed, inst->hspeed) * 180.0 / 3.14159265358979323846;
                if (deg < 0.0) deg += 360.0;
                inst->direction = deg;
            }
            return true;
        }
        if (name == "speed") {
            inst->speed = val.as_real();
            const double rad = inst->direction * 3.14159265358979323846 / 180.0;
            inst->hspeed = inst->speed * std::cos(rad);
            inst->vspeed = -inst->speed * std::sin(rad);
            return true;
        }
        if (name == "direction") {
            inst->direction = val.as_real();
            const double rad = inst->direction * 3.14159265358979323846 / 180.0;
            inst->hspeed = inst->speed * std::cos(rad);
            inst->vspeed = -inst->speed * std::sin(rad);
            return true;
        }
        if (name == "gravity") { inst->gravity = val.as_real(); return true; }
        if (name == "gravity_direction") { inst->gravity_direction = val.as_real(); return true; }
        if (name == "friction") { inst->friction = val.as_real(); return true; }
        if (name == "depth") { inst->depth = val.as_real(); return true; }
        if (name == "sprite_index") { inst->sprite_index = val.as_int32(); return true; }
        if (name == "mask_index") { inst->mask_index = val.as_int32(); return true; }
        if (name == "image_index") { inst->image_index = val.as_real(); return true; }
        if (name == "image_speed") { inst->image_speed = val.as_real(); return true; }
        if (name == "image_xscale") { inst->image_xscale = val.as_real(); return true; }
        if (name == "image_yscale") { inst->image_yscale = val.as_real(); return true; }
        if (name == "image_angle") { inst->image_angle = val.as_real(); return true; }
        if (name == "image_alpha") { inst->image_alpha = val.as_real(); return true; }
        if (name == "image_blend") { inst->image_blend = static_cast<std::uint32_t>(val.as_int32()) & 0xFFFFFFu; return true; }
        if (name == "visible") { inst->visible = val.as_bool(); return true; }
        if (name == "solid") { inst->solid = val.as_bool(); return true; }
        if (name == "persistent") { inst->persistent = val.as_bool(); return true; }
        if (name == "alarm") {
            const std::size_t idx = (array_idx >= 0 && array_idx < 12) ? static_cast<std::size_t>(array_idx) : 0u;
            inst->alarm[idx] = val.as_real();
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
    std::string_view var_name,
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
        return container.v.arr->get(static_cast<std::size_t>(array_index));
    };

    // Arguments scope (-15)
    if (inst_type == kScopeArg) {
        RValue out;
        if (read_builtin_var(var_name, frame.self, has_array_index ? array_index : 0, out)) {
            return out;
        }
        return RValue::make_undefined();
    }

    // Local variable scope (-7)
    if (inst_type == kScopeLocal) {
        const auto it = frame.locals.find(std::string(var_name));
        if (it != frame.locals.end()) {
            return index_array_value(it->second);
        }
        return RValue::make_undefined();
    }

    // Static variable scope (-16)
    if (inst_type == kScopeStatic) {
        StaticObject* st = get_or_create_static_scope(frame.code_id);
        if (st != nullptr) {
            if (const RValue* v = st->find_var(var_name); v != nullptr) {
                return index_array_value(*v);
            }
        }
        return RValue::make_undefined();
    }

    // Global variable scope (-5)
    if (inst_type == kScopeGlobal) {
        if (const RValue* v = global_.find_own_var(var_name); v != nullptr) {
            return index_array_value(*v);
        }
        RValue out;
        if (read_builtin_var(var_name, &global_, has_array_index ? array_index : 0, out)) {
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
            target = instances_.empty() ? nullptr : instances_.front().get();
        }
    }

    // Check built-ins first for Builtin/Self/Other/Instance scopes
    RValue builtin_val;
    if (read_builtin_var(var_name, target, has_array_index ? array_index : 0, builtin_val)) {
        return builtin_val;
    }

    if (target != nullptr) {
        if (const RValue* v = target->find_var(var_name); v != nullptr) {
            return index_array_value(*v);
        }
    }

    // In GMS 2.3+, unqualified global functions / global variables may live on global_
    if (inst_type == kScopeBuiltin || inst_type == kScopeSelf) {
        if (const RValue* gv = global_.find_own_var(var_name); gv != nullptr) {
            return index_array_value(*gv);
        }
    }

    return RValue::make_undefined();
}

void Vm::write_to_target(
    std::int32_t inst_type,
    YYObjectBase* explicit_obj,
    std::string_view var_name,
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
            const std::size_t row = static_cast<std::size_t>(array_index / 32000);
            const std::size_t col = static_cast<std::size_t>(array_index % 32000);
            if (row >= arr->elements.size()) {
                arr->resize(row + 1u);
            }
            RefArray* inner = prepare_array_for_write(arr->elements[row]);
            inner->set(col, value);
            return;
        }
        arr->set(static_cast<std::size_t>(array_index), value);
    };

    if (inst_type == kScopeArg) {
        if (const int arg_i = parse_argument_index(var_name); arg_i >= 0) {
            if (static_cast<std::size_t>(arg_i) >= frame.args.size()) {
                frame.args.resize(static_cast<std::size_t>(arg_i) + 1u, RValue::make_undefined());
            }
            write_slot(frame.args[static_cast<std::size_t>(arg_i)]);
        } else if (var_name == "argument" && has_array_index && array_index >= 0) {
            if (static_cast<std::size_t>(array_index) >= frame.args.size()) {
                frame.args.resize(static_cast<std::size_t>(array_index) + 1u, RValue::make_undefined());
            }
            frame.args[static_cast<std::size_t>(array_index)] = std::move(value);
        }
        return;
    }

    if (inst_type == kScopeLocal) {
        write_slot(frame.locals[std::string(var_name)]);
        return;
    }

    if (inst_type == kScopeStatic) {
        StaticObject* st = get_or_create_static_scope(frame.code_id);
        if (st != nullptr) {
            write_slot(st->get_or_create_var(var_name));
        }
        return;
    }

    if (inst_type == kScopeGlobal) {
        if (write_builtin_var(var_name, &global_, has_array_index ? array_index : 0, value)) {
            return;
        }
        write_slot(global_.get_or_create_var(var_name));
        return;
    }

    // Multiple-target writes (e.g., obj_enemy.hp = 0 or all.visible = false)
    if (explicit_obj == nullptr && (inst_type == kScopeAll || (inst_type >= 0 && inst_type < 100000))) {
        std::vector<InstanceObject*> targets;
        if (inst_type == kScopeAll) {
            for (const auto& inst : instances_) {
                if (inst && inst->active && !inst->destroyed) {
                    targets.push_back(inst.get());
                }
            }
        } else {
            targets = find_all_instances_of(inst_type);
        }
        for (InstanceObject* t : targets) {
            if (write_builtin_var(var_name, t, has_array_index ? array_index : 0, value)) {
                continue;
            }
            write_slot(t->get_or_create_var(var_name));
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

    if (write_builtin_var(var_name, target, has_array_index ? array_index : 0, value)) {
        return;
    }

    if (target != nullptr) {
        write_slot(target->get_or_create_var(var_name));
    }
}

RValue Vm::read_var_op(const VmInstruction& insn, CallFrame& frame) {
    const std::uint32_t vid = insn.imm.u32;
    const std::string_view var_name = (vid < program_.var_symbols.size())
        ? std::string_view(program_.var_symbols[vid].name)
        : std::string_view{};

    if (insn.op == VmOp::PushLocal) {
        return read_from_target(kScopeLocal, nullptr, var_name, false, 0, frame);
    }
    if (insn.op == VmOp::PushGlobal) {
        return read_from_target(kScopeGlobal, nullptr, var_name, false, 0, frame);
    }
    if (insn.op == VmOp::PushBuiltin) {
        return read_from_target(kScopeBuiltin, nullptr, var_name, false, 0, frame);
    }

    const std::uint8_t ref_type = insn.extra;
    bool has_array_idx = false;
    std::int32_t array_idx = 0;
    std::int32_t inst_type = static_cast<std::int32_t>(insn.inst_type);
    RValue target;
    YYObjectBase* explicit_obj = nullptr;

    if (ref_type == kRefArray) {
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
                    throw_runtime_error(log_format("Variable <undefined>.%.*s cannot be resolved",
                                                   static_cast<int>(var_name.size()), var_name.data()));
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

    return read_from_target(inst_type, explicit_obj, var_name, has_array_idx, array_idx, frame);
}

void Vm::write_var_op(const VmInstruction& insn, CallFrame& frame) {
    const std::uint32_t vid = insn.imm.u32;
    const std::string_view var_name = (vid < program_.var_symbols.size())
        ? std::string_view(program_.var_symbols[vid].name)
        : std::string_view{};

    const std::uint8_t ref_type = insn.extra;
    bool has_array_idx = false;
    std::int32_t array_idx = 0;
    std::int32_t inst_type = static_cast<std::int32_t>(insn.inst_type);
    RValue target;
    YYObjectBase* explicit_obj = nullptr;

    if (ref_type == kRefArray) {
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

    RValue value = pop();
    write_to_target(inst_type, explicit_obj, var_name, has_array_idx, array_idx, std::move(value), frame);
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

    CallFrame frame{};
    frame.code_id = code_id;
    frame.blob_index = entry.blob_index;
    frame.ip = entry.entry_ip;
    frame.end_ip = entry.end_ip;
    frame.self = (self != nullptr) ? self : &global_;
    frame.other = (other != nullptr) ? other : frame.self;
    frame.stack_base = base_stack;
    frame.env_base = base_env;
    frame.is_constructor = is_constructor;
    frame.event_owner_obj = event_owner_obj;
    frame.event_type = event_type;
    frame.event_subtype = event_subtype;
    if (args != nullptr && argc > 0u) {
        frame.args.assign(args, args + argc);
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
            const std::size_t sbase = frame.stack_base;
            const std::size_t ebase = frame.env_base;
            const bool is_ctor = frame.is_constructor;
            YYObjectBase* self_obj = frame.self;
            frames_.pop_back();
            stack_.resize(sbase);
            env_stack_.resize(ebase);
            push(is_ctor ? RValue::make_object(self_obj) : RValue::make_real(0.0));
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
                        push(RValue::make_real(val.as_real()));
                        break;
                    case VmDataType::Int32:
                    case VmDataType::Int16:
                    case VmDataType::Uint32:
                        push(RValue::make_int32(val.as_int32()));
                        break;
                    case VmDataType::Int64:
                        push(RValue::make_int64(val.as_int64()));
                        break;
                    case VmDataType::Bool:
                        push(RValue::make_bool(val.as_bool()));
                        break;
                    case VmDataType::String:
                        push(RValue::make_string(val.to_gml_string()));
                        break;
                    case VmDataType::Variable:
                    default:
                        push(std::move(val));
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
                    push(RValue::make_string(std::move(s)));
                } else if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 + rhs.v.i64));
                } else {
                    push(RValue::make_real(lhs.as_real() + rhs.as_real()));
                }
                break;
            }

            case VmOp::Sub: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 - rhs.v.i64));
                } else if (insn.type1 == VmDataType::Int32 && insn.type2 == VmDataType::Int32) {
                    push(RValue::make_int32(lhs.as_int32() - rhs.as_int32()));
                } else {
                    push(RValue::make_real(lhs.as_real() - rhs.as_real()));
                }
                break;
            }

            case VmOp::Mul: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
                    push(RValue::make_int64(lhs.v.i64 * rhs.v.i64));
                } else {
                    push(RValue::make_real(lhs.as_real() * rhs.as_real()));
                }
                break;
            }

            case VmOp::Div: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                const double d = rhs.as_real();
                if (d == 0.0) {
                    throw_runtime_error("Division by zero");
                    break;
                }
                push(RValue::make_real(lhs.as_real() / d));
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
                push(RValue::make_real(std::trunc(lhs.as_real() / d)));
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
                push(RValue::make_real(std::fmod(lhs.as_real(), d)));
                break;
            }

            case VmOp::And: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() && rhs.as_bool()));
                } else {
                    push(RValue::make_int64(lhs.as_int64() & rhs.as_int64()));
                }
                break;
            }

            case VmOp::Or: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() || rhs.as_bool()));
                } else {
                    push(RValue::make_int64(lhs.as_int64() | rhs.as_int64()));
                }
                break;
            }

            case VmOp::Xor: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                if (insn.type1 == VmDataType::Bool && insn.type2 == VmDataType::Bool) {
                    push(RValue::make_bool(lhs.as_bool() != rhs.as_bool()));
                } else {
                    push(RValue::make_int64(lhs.as_int64() ^ rhs.as_int64()));
                }
                break;
            }

            case VmOp::Neg: {
                const RValue val = pop();
                if (val.kind == ValueKind::Int64) {
                    push(RValue::make_int64(-val.v.i64));
                } else {
                    push(RValue::make_real(-val.as_real()));
                }
                break;
            }

            case VmOp::Not: {
                const RValue val = pop();
                if (insn.type1 == VmDataType::Bool) {
                    push(RValue::make_bool(!val.as_bool()));
                } else {
                    push(RValue::make_int64(~val.as_int64()));
                }
                break;
            }

            case VmOp::Shl: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                push(RValue::make_int64(lhs.as_int64() << (rhs.as_int64() & 63)));
                break;
            }

            case VmOp::Shr: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                push(RValue::make_int64(lhs.as_int64() >> (rhs.as_int64() & 63)));
                break;
            }

            case VmOp::Cmp: {
                const RValue rhs = pop();
                const RValue lhs = pop();
                const bool res = rvalue_compare(lhs, rhs, static_cast<VmCmpOp>(insn.extra), math_epsilon_);
                push(RValue::make_bool(res));
                break;
            }

            case VmOp::PushImmInt16:
                push(RValue::make_int32(static_cast<std::int32_t>(insn.inst_type)));
                break;

            case VmOp::PushImmInt32:
                push(RValue::make_int32(insn.imm.i32));
                break;

            case VmOp::PushImmInt64:
                push(RValue::make_int64(insn.imm.i64));
                break;

            case VmOp::PushImmFloat:
                push(RValue::make_real(static_cast<double>(insn.imm.f32)));
                break;

            case VmOp::PushImmDouble:
                push(RValue::make_real(insn.imm.f64));
                break;

            case VmOp::PushImmBool:
                push(RValue::make_bool(insn.imm.u32 != 0u));
                break;

            case VmOp::PushImmString: {
                const std::uint32_t sid = insn.imm.u32;
                if (sid < interned_strings_.size() && interned_strings_[sid] != nullptr) {
                    push(RValue::make_string_ref(interned_strings_[sid]));
                } else {
                    push(RValue::make_string(std::string_view{}));
                }
                break;
            }

            case VmOp::PushFuncRef:
                push(RValue::make_ref(AssetRefType::Function, static_cast<std::int32_t>(insn.imm.u32)));
                break;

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
                if (stack_.size() >= below + 1u) {
                    std::rotate(
                        stack_.end() - static_cast<std::ptrdiff_t>(below + 1u),
                        stack_.end() - 1,
                        stack_.end());
                }
                break;
            }

            case VmOp::Dup: {
                const std::size_t count = static_cast<std::size_t>(insn.extra) + 1u;
                if (stack_.size() >= count) {
                    const std::size_t start = stack_.size() - count;
                    for (std::size_t i = 0; i < count; ++i) {
                        RValue copy = stack_[start + i];
                        stack_.push_back(std::move(copy));
                    }
                }
                break;
            }

            case VmOp::DupSwap: {
                const std::size_t top_n = static_cast<std::size_t>(insn.aux);
                const std::size_t below_n = static_cast<std::size_t>(insn.extra);
                const std::size_t total = top_n + below_n;
                if (top_n > 0u && below_n > 0u && stack_.size() >= total) {
                    if (insn.type1 == VmDataType::Int16) {
                        // Reverse rotation: move bottom top_n above top below_n
                        std::rotate(
                            stack_.end() - static_cast<std::ptrdiff_t>(total),
                            stack_.end() - static_cast<std::ptrdiff_t>(below_n),
                            stack_.end());
                    } else {
                        // Standard rotation: move bottom below_n above top top_n
                        std::rotate(
                            stack_.end() - static_cast<std::ptrdiff_t>(total),
                            stack_.end() - static_cast<std::ptrdiff_t>(top_n),
                            stack_.end());
                    }
                }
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
                        for (InstanceObject* inst : find_all_instances_of(idx)) {
                            targets.push_back(inst);
                        }
                    }
                } else {
                    const std::int32_t id = target_val.as_int32();
                    if (id == kScopeSelf) {
                        if (frame.self != nullptr) targets.push_back(frame.self);
                    } else if (id == kScopeOther) {
                        if (frame.other != nullptr) targets.push_back(frame.other);
                    } else if (id == kScopeGlobal) {
                        targets.push_back(&global_);
                    } else if (id == kScopeAll) {
                        for (const auto& inst : instances_) {
                            if (inst && inst->active && !inst->destroyed) {
                                targets.push_back(inst.get());
                            }
                        }
                    } else if (id == kScopeNoone) {
                        // empty
                    } else if (id >= 100000) {
                        if (InstanceObject* inst = find_instance_by_id(id)) {
                            targets.push_back(inst);
                        }
                    } else if (id >= 0) {
                        for (InstanceObject* inst : find_all_instances_of(id)) {
                            targets.push_back(inst);
                        }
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

                // Arguments were pushed in reverse order: arg[0] is on TOP of stack!
                std::vector<RValue> call_args;
                call_args.reserve(argc);
                for (std::size_t i = 0; i < argc; ++i) {
                    call_args.push_back(pop());
                }

                if (fid >= program_.func_symbols.size()) {
                    throw_runtime_error(log_format("Invalid function index %u", fid));
                    break;
                }

                const LinkedFuncSymbol& fsym = program_.func_symbols[fid];
                if (fsym.kind == FuncTargetKind::CodeEntry &&
                    fsym.code_id >= 0 &&
                    static_cast<std::size_t>(fsym.code_id) < program_.code_entries.size()) {
                    const LinkedCodeEntry& callee_entry = program_.code_entries[static_cast<std::size_t>(fsym.code_id)];
                    if (callee_entry.entry_ip >= callee_entry.end_ip) {
                        push(RValue::make_real(0.0));
                    } else {
                        CallFrame next{};
                        next.code_id = static_cast<std::uint32_t>(fsym.code_id);
                        next.blob_index = callee_entry.blob_index;
                        next.ip = callee_entry.entry_ip;
                        next.end_ip = callee_entry.end_ip;
                        next.self = frame.self;
                        next.other = frame.other;
                        next.stack_base = stack_.size();
                        next.env_base = env_stack_.size();
                        next.args = std::move(call_args);
                        frames_.push_back(std::move(next));
                    }
                    break;
                }

                if (fid < func_builtins_.size() && func_builtins_[fid] != nullptr) {
                    RValue ret = func_builtins_[fid](
                        *this,
                        frame.self,
                        frame.other,
                        call_args.empty() ? nullptr : call_args.data(),
                        call_args.size());
                    if (!exception_pending_dispatch_ && !unhandled_exception_) {
                        push(std::move(ret));
                    }
                    break;
                }

                // Fallback: look up user function stored on self or global (GMS 2.3+)
                const RValue* dyn_fn = (frame.self != nullptr) ? frame.self->find_var(fsym.name) : nullptr;
                if (dyn_fn == nullptr) {
                    dyn_fn = global_.find_own_var(fsym.name);
                }
                if (dyn_fn != nullptr && (dyn_fn->is_method() || dyn_fn->is_ref())) {
                    RValue fn_copy = *dyn_fn;
                    const auto res = call_value(
                        fn_copy,
                        frame.self,
                        frame.self,
                        call_args.empty() ? nullptr : call_args.data(),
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
                std::vector<RValue> call_args;
                call_args.reserve(argc);
                for (std::size_t i = 0; i < argc; ++i) {
                    call_args.push_back(pop());
                }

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
                            push(RValue::make_real(0.0));
                        } else {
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
                            next.args = std::move(call_args);
                            frames_.push_back(std::move(next));
                        }
                        break;
                    }
                }

                const auto res = call_value(
                    callee,
                    receiver_obj,
                    frame.self,
                    call_args.empty() ? nullptr : call_args.data(),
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
                RValue ret_val = pop();
                const std::size_t sbase = frame.stack_base;
                const std::size_t ebase = frame.env_base;
                const bool is_ctor = frame.is_constructor;
                YYObjectBase* self_obj = frame.self;
                frames_.pop_back();
                stack_.resize(sbase);
                env_stack_.resize(ebase);
                push(is_ctor ? RValue::make_object(self_obj) : std::move(ret_val));
                break;
            }

            case VmOp::Exit: {
                const std::size_t sbase = frame.stack_base;
                const std::size_t ebase = frame.env_base;
                const bool is_ctor = frame.is_constructor;
                YYObjectBase* self_obj = frame.self;
                frames_.pop_back();
                stack_.resize(sbase);
                env_stack_.resize(ebase);
                push(is_ctor ? RValue::make_object(self_obj) : RValue::make_real(0.0));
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
                if (!arr->elements[static_cast<std::size_t>(idx)].is_array()) {
                    RefArray* sub = heap_.alloc_array(0u, current_array_owner_);
                    arr->elements[static_cast<std::size_t>(idx)] = RValue::make_array(sub);
                }
                current_array_container_ = arr;
                push(arr->elements[static_cast<std::size_t>(idx)]);
                break;
            }

            case VmOp::SetOwner:
                current_array_owner_ = pop().as_int64();
                break;

            case VmOp::IsStaticOK: {
                StaticObject* st = get_or_create_static_scope(frame.code_id);
                push(RValue::make_bool(st != nullptr && st->initialized));
                break;
            }

            case VmOp::SetStatic: {
                StaticObject* st = get_or_create_static_scope(frame.code_id);
                if (st != nullptr) {
                    st->initialized = true;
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
                push(RValue::make_bool(peek().is_nullish()));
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
