#include "runtime/time_source_manager.h"

#include "vm/vm.h"

#include <algorithm>
#include <cmath>

namespace gms {

namespace {
constexpr std::int32_t kCallLaterParent = 2;
} // namespace

void TimeSourceManager::clear_all() {
    sources_.clear();
    order_.clear();
    next_id_ = 3;
    game_state_ = kTimeSourceStateActive;
}

void TimeSourceManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    for (const auto& [id, ts] : sources_) {
        if (!ts.alive) continue;
        roots.values.push_back(&ts.callback);
        for (const RValue& a : ts.args) {
            roots.values.push_back(&a);
        }
    }
}

std::int32_t TimeSourceManager::create(
    std::int32_t parent_id,
    double period,
    std::int32_t units,
    RValue callback,
    std::vector<RValue> args,
    std::int32_t reps,
    std::int32_t expiry_type,
    bool auto_destroy) {
    if (parent_id != kTimeSourceGlobal && parent_id != kTimeSourceGame && !exists(parent_id)) {
        parent_id = kTimeSourceGame;
    }
    const std::int32_t id = next_id_++;
    TimeSourceObj ts{};
    ts.id = id;
    ts.parent_id = auto_destroy ? kCallLaterParent : parent_id;
    ts.period = std::max(0.0, period);
    ts.remaining = ts.period;
    ts.units = (units == kTimeSourceUnitsFrames) ? kTimeSourceUnitsFrames : kTimeSourceUnitsSeconds;
    ts.reps_total = (reps == 0) ? 1 : reps;
    ts.reps_remaining = ts.reps_total;
    ts.reps_completed = 0;
    ts.expiry_type = expiry_type;
    ts.state = kTimeSourceStateInitial;
    ts.auto_destroy = auto_destroy;
    ts.alive = true;
    ts.callback = std::move(callback);
    ts.args = std::move(args);

    if (TimeSourceObj* parent = get_mut(ts.parent_id)) {
        parent->children.push_back(id);
    }
    sources_.emplace(id, std::move(ts));
    order_.push_back(id);
    return id;
}

void TimeSourceManager::destroy(std::int32_t id, bool destroy_tree) {
    auto it = sources_.find(id);
    if (it == sources_.end() || !it->second.alive) return;

    const std::int32_t parent_id = it->second.parent_id;
    const std::vector<std::int32_t> kids = it->second.children;

    if (TimeSourceObj* parent = get_mut(parent_id)) {
        parent->children.erase(std::remove(parent->children.begin(), parent->children.end(), id), parent->children.end());
    }

    it->second.alive = false;
    it->second.callback = RValue::make_undefined();
    it->second.args.clear();
    it->second.children.clear();
    sources_.erase(it);
    order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end());

    for (std::int32_t cid : kids) {
        if (destroy_tree) {
            destroy(cid, true);
        } else if (TimeSourceObj* child = get_mut(cid)) {
            child->parent_id = parent_id;
            if (TimeSourceObj* new_parent = get_mut(parent_id)) {
                new_parent->children.push_back(cid);
            }
        }
    }
}

void TimeSourceManager::destroy_all() {
    clear_all();
}

void TimeSourceManager::propagate_state(std::int32_t id, std::int32_t state) {
    if (id == kTimeSourceGame) {
        game_state_ = state;
    } else if (auto* ts = get_mut(id)) {
        ts->state = state;
    } else {
        return;
    }
    for (auto child : get_children(id)) propagate_state(child, state);
}

void TimeSourceManager::start(std::int32_t id) {
    if (auto* ts = get_mut(id); ts && ts->reps_remaining == 0) {
        ts->remaining = ts->period;
        ts->reps_remaining = ts->reps_total;
    }
    propagate_state(id, kTimeSourceStateActive);
}

void TimeSourceManager::stop(std::int32_t id) {
    auto* ts = get_mut(id);
    if (!ts) return;
    if (ts->state != kTimeSourceStateInitial && ts->reps_remaining != 0) {
        ts->remaining = ts->period;
        ts->state = kTimeSourceStateStopped;
    }
    for (auto child : ts->children) stop(child);
}

void TimeSourceManager::pause(std::int32_t id) {
    if (id == kTimeSourceGame) game_state_ = kTimeSourceStatePaused;
    else if (auto* ts = get_mut(id)) {
        if (ts->state == kTimeSourceStateActive) ts->state = kTimeSourceStatePaused;
    } else return;
    for (auto child : get_children(id)) pause(child);
}

void TimeSourceManager::resume(std::int32_t id) {
    if (id == kTimeSourceGame) game_state_ = kTimeSourceStateActive;
    else if (auto* ts = get_mut(id)) {
        if (ts->state == kTimeSourceStatePaused) ts->state = kTimeSourceStateActive;
    } else return;
    for (auto child : get_children(id)) resume(child);
}

void TimeSourceManager::reset(std::int32_t id) {
    if (auto* ts = get_mut(id)) {
        ts->remaining = ts->period;
        ts->reps_completed = 0;
        ts->reps_remaining = ts->reps_total;
        propagate_state(id, kTimeSourceStateInitial);
    }
}

void TimeSourceManager::reconfigure(
    std::int32_t id, double period, std::int32_t units, RValue callback,
    std::vector<RValue> args, std::int32_t reps, std::int32_t expiry_type) {
    if (TimeSourceObj* ts = get_mut(id)) {
        ts->period = std::max(0.0, period);
        ts->remaining = ts->period;
        ts->units = (units == kTimeSourceUnitsFrames) ? kTimeSourceUnitsFrames : kTimeSourceUnitsSeconds;
        ts->callback = std::move(callback);
        ts->args = std::move(args);
        ts->reps_total = (reps == 0) ? 1 : reps;
        ts->reps_completed = 0;
        ts->expiry_type = expiry_type;
        reset(id);
    }
}

bool TimeSourceManager::exists(std::int32_t id) const noexcept {
    return id == kTimeSourceGlobal || id == kTimeSourceGame || get(id) != nullptr;
}

const TimeSourceObj* TimeSourceManager::get(std::int32_t id) const noexcept {
    const auto it = sources_.find(id);
    return (it != sources_.end() && it->second.alive) ? &it->second : nullptr;
}

TimeSourceObj* TimeSourceManager::get_mut(std::int32_t id) noexcept {
    const auto it = sources_.find(id);
    return (it != sources_.end() && it->second.alive) ? &it->second : nullptr;
}

std::int32_t TimeSourceManager::get_state(std::int32_t id) const noexcept {
    if (id == kTimeSourceGlobal) return kTimeSourceStateActive;
    if (id == kTimeSourceGame) return game_state_;
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->state : kTimeSourceStateStopped;
}

double TimeSourceManager::get_period(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->period : 0.0;
}

std::int32_t TimeSourceManager::get_units(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->units : kTimeSourceUnitsSeconds;
}

double TimeSourceManager::get_time_remaining(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? std::max(0.0, ts->remaining) : 0.0;
}

std::int32_t TimeSourceManager::get_reps_completed(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->reps_completed : 0;
}

std::int32_t TimeSourceManager::get_reps_remaining(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    if (ts == nullptr) return 0;
    return ts->reps_remaining;
}

std::int32_t TimeSourceManager::get_parent(std::int32_t id) const noexcept {
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->parent_id : -1;
}

std::vector<std::int32_t> TimeSourceManager::get_children(std::int32_t id) const {
    if (id == kTimeSourceGlobal || id == kTimeSourceGame) {
        std::vector<std::int32_t> out;
        for (std::int32_t cid : order_) {
            if (const TimeSourceObj* ts = get(cid); ts && ts->parent_id == id) {
                out.push_back(cid);
            }
        }
        return out;
    }
    const TimeSourceObj* ts = get(id);
    return (ts != nullptr) ? ts->children : std::vector<std::int32_t>{};
}

double TimeSourceManager::convert_period(double period, std::int32_t from_units, std::int32_t to_units, double target_fps) noexcept {
    if (from_units == to_units) return period;
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    if (from_units == kTimeSourceUnitsSeconds && to_units == kTimeSourceUnitsFrames) {
        return period * fps;
    }
    return period / fps;
}

void TimeSourceManager::step(Vm& vm, double dt_seconds, double target_fps) {
    (void)target_fps;
    const std::vector<std::int32_t> snapshot = order_;
    for (std::int32_t id : snapshot) {
        TimeSourceObj* ts = get_mut(id);
        if (ts == nullptr || ts->state != kTimeSourceStateActive) continue;

        const double delta = (ts->units == kTimeSourceUnitsFrames) ? 1.0 : dt_seconds;
        ts->remaining -= delta;
    }
    // Tick every timer before any callback can start or restart a sibling.
    for (std::int32_t id : snapshot) {
        TimeSourceObj* ts = get_mut(id);
        if (!ts || ts->state != kTimeSourceStateActive) continue;
        const bool early = ts->units == kTimeSourceUnitsSeconds && ts->expiry_type == kTimeSourceExpireNearest &&
                           ts->remaining < dt_seconds * 0.5;
        const bool expired = early || ts->remaining <= 0.0;
        if (!expired) continue;

        // Copy callback + args before invoking (callback may destroy or reconfigure this time source)
        RValue cb = ts->callback;
        std::vector<RValue> args = ts->args;
        const bool auto_dest = ts->auto_destroy;
        ++ts->reps_completed;
        if (ts->reps_remaining > 0) --ts->reps_remaining;
        const bool finished = ts->reps_remaining == 0;
        if (finished) {
            ts->remaining = 0.0;
            ts->state = kTimeSourceStateStopped;
        } else {
            ts->remaining += ts->period;
            if (ts->remaining < 0.0) ts->remaining = 0.0;
        }

        if (!cb.is_undefined()) {
            (void)vm.call_value(cb, &vm.global_scope(), &vm.global_scope(), args.data(), args.size());
        }

        if (finished && auto_dest) {
            destroy(id, false);
        }
    }
}

} // namespace gms
