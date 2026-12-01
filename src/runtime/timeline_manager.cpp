#include "runtime/timeline_manager.h"

#include "vm/vm.h"

#include <algorithm>
#include <cmath>

namespace gms {

void TimelineManager::init(const GameData& data) {
    timelines_.clear();
    timelines_.reserve(data.timelines.size());
    for (const TimelineAsset& src : data.timelines) {
        RuntimeTimeline tl{};
        tl.exists = true;
        tl.name = src.name;
        tl.moments.reserve(src.moments.size());
        for (const TimelineMoment& m : src.moments) {
            RuntimeTimelineMoment rm{};
            rm.step = static_cast<std::int32_t>(m.step);
            for (const EventAction& act : m.actions) {
                if (act.code_id >= 0) {
                    rm.code_ids.push_back(act.code_id);
                }
            }
            tl.moments.push_back(std::move(rm));
        }
        std::sort(tl.moments.begin(), tl.moments.end(), [](const auto& a, const auto& b) {
            return a.step < b.step;
        });
        timelines_.push_back(std::move(tl));
    }
}

void TimelineManager::clear() {
    timelines_.clear();
}

void TimelineManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    auto gather_moments = [&](const std::vector<RuntimeTimelineMoment>& moments) {
        for (const auto& moment : moments) {
            for (const RValue& fn : moment.callables) roots.values.push_back(&fn);
        }
    };
    for (const auto& tl : timelines_) gather_moments(tl.moments);
    for (const auto& snapshot : executing_moments_) gather_moments(snapshot);
}

RuntimeTimeline* TimelineManager::find_mut(std::int32_t id) noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= timelines_.size()) return nullptr;
    RuntimeTimeline& tl = timelines_[static_cast<std::size_t>(id)];
    return tl.exists ? &tl : nullptr;
}

const RuntimeTimeline* TimelineManager::find(std::int32_t id) const noexcept {
    if (id < 0 || static_cast<std::size_t>(id) >= timelines_.size()) return nullptr;
    const RuntimeTimeline& tl = timelines_[static_cast<std::size_t>(id)];
    return tl.exists ? &tl : nullptr;
}

bool TimelineManager::exists(std::int32_t id) const noexcept {
    return find(id) != nullptr;
}

std::string TimelineManager::get_name(std::int32_t id) const {
    const RuntimeTimeline* tl = find(id);
    return (tl != nullptr) ? tl->name : std::string{};
}

std::int32_t TimelineManager::size(std::int32_t id) const noexcept {
    const RuntimeTimeline* tl = find(id);
    return (tl != nullptr) ? static_cast<std::int32_t>(tl->moments.size()) : 0;
}

std::int32_t TimelineManager::max_moment(std::int32_t id) const noexcept {
    const RuntimeTimeline* tl = find(id);
    if (tl == nullptr || tl->moments.empty()) return 0;
    return tl->moments.back().step;
}

std::int32_t TimelineManager::add() {
    const std::int32_t id = static_cast<std::int32_t>(timelines_.size());
    RuntimeTimeline tl{};
    tl.exists = true;
    tl.name = "__newtimeline" + std::to_string(id);
    timelines_.push_back(std::move(tl));
    return id;
}

void TimelineManager::remove(std::int32_t id) {
    if (RuntimeTimeline* tl = find_mut(id)) {
        tl->exists = false;
        tl->moments.clear();
    }
}

void TimelineManager::clear_moments(std::int32_t id) {
    if (RuntimeTimeline* tl = find_mut(id)) {
        tl->moments.clear();
    }
}

void TimelineManager::moment_clear(std::int32_t id, std::int32_t step) {
    if (RuntimeTimeline* tl = find_mut(id)) {
        std::erase_if(tl->moments, [step](const RuntimeTimelineMoment& m) { return m.step == step; });
    }
}

void TimelineManager::moment_add_script(std::int32_t id, std::int32_t step, const RValue& callable) {
    RuntimeTimeline* tl = find_mut(id);
    if (tl == nullptr) return;
    auto it = std::lower_bound(tl->moments.begin(), tl->moments.end(), step,
                               [](const RuntimeTimelineMoment& m, std::int32_t s) { return m.step < s; });
    if (it != tl->moments.end() && it->step == step) {
        it->callables.push_back(callable);
    } else {
        RuntimeTimelineMoment m{};
        m.step = step;
        m.callables.push_back(callable);
        tl->moments.insert(it, std::move(m));
    }
}

Status TimelineManager::execute_moment(Vm& vm, InstanceObject& inst, const RuntimeTimelineMoment& moment) {
    for (std::int32_t cid : moment.code_ids) {
        if (inst.destroyed) return Status::ok_result();
        const auto res = vm.execute_code(static_cast<std::uint32_t>(cid), &inst, &inst);
        if (!res) return res.error();
    }
    for (const RValue& fn : moment.callables) {
        if (inst.destroyed) return Status::ok_result();
        const auto res = vm.call_value(fn, &inst, &inst, nullptr, 0u, false);
        if (!res) return res.error();
    }
    return Status::ok_result();
}

Status TimelineManager::step_instance(Vm& vm, InstanceObject& inst) {
    if (!inst.timeline_running) return Status::ok_result();
    const auto timeline_id = inst.timeline_index;
    const RuntimeTimeline* tl = find(timeline_id);
    if (tl == nullptr || tl->moments.empty()) return Status::ok_result();

    const double old_pos = inst.timeline_position;
    const double speed = inst.timeline_speed;
    const double new_pos = old_pos + speed;
    auto first_at_or_after = [&](double pos) {
        return std::lower_bound(tl->moments.begin(), tl->moments.end(), pos,
                                [](const auto& moment, double time) { return moment.step < time; });
    };

    // A callback may delete this timeline or run the GC before the next moment.
    auto& moments = executing_moments_.emplace_back();
    if (speed >= 0.0) {
        const double start = speed == 0.0 ? inst.timeline_prevposition : old_pos;
        if (start < new_pos) moments.assign(first_at_or_after(start), first_at_or_after(new_pos));
    } else {
        auto at = std::upper_bound(tl->moments.begin(), tl->moments.end(), old_pos,
                                   [](double time, const auto& moment) { return time < moment.step; });
        // The native reverse loop stops before the first moment at or above the new position.
        const auto stop = first_at_or_after(new_pos);
        while (at - stop > 1) {
            moments.push_back(*--at);
        }
    }

    Status status = Status::ok_result();
    for (const auto& moment : moments) {
        if (inst.destroyed) break;
        status = execute_moment(vm, inst, moment);
        if (!status) break;
    }
    executing_moments_.pop_back();
    if (!status || inst.destroyed) return status;

    if (inst.timeline_position == old_pos) inst.timeline_position = new_pos;
    inst.timeline_prevposition = old_pos;
    if (inst.timeline_loop && inst.timeline_index == timeline_id) {
        tl = find(timeline_id);
        if (tl != nullptr && !tl->moments.empty()) {
            const double last = tl->moments.back().step;
            if (speed < 0.0 && inst.timeline_position < 0.0) inst.timeline_position = last;
            if (speed >= 0.0 && inst.timeline_position > last) inst.timeline_position = 0.0;
        }
    }
    return status;
}

} // namespace gms
