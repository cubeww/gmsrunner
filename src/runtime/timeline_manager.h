#pragma once

#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace gms {

class Vm;
class InstanceObject;

struct RuntimeTimelineMoment {
    std::int32_t step = 0;
    std::vector<std::int32_t> code_ids;
    std::vector<RValue> callables; // Dynamic script/method entries from timeline_moment_add_script
};

struct RuntimeTimeline {
    bool exists = false;
    std::string name;
    std::vector<RuntimeTimelineMoment> moments; // Sorted ascending by step
};

// Manages both WAD-loaded and dynamically created timelines, plus per-instance timeline stepping.
class TimelineManager {
public:
    void init(const GameData& data);
    void clear();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    [[nodiscard]] bool exists(std::int32_t id) const noexcept;
    [[nodiscard]] std::string get_name(std::int32_t id) const;
    [[nodiscard]] std::int32_t size(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t max_moment(std::int32_t id) const noexcept;

    std::int32_t add();
    void remove(std::int32_t id);
    void clear_moments(std::int32_t id);
    void moment_clear(std::int32_t id, std::int32_t step);
    void moment_add_script(std::int32_t id, std::int32_t step, const RValue& callable);

    // Advances timeline_position for a single instance and runs all moments crossed this step.
    Status step_instance(Vm& vm, InstanceObject& inst);

private:
    RuntimeTimeline* find_mut(std::int32_t id) noexcept;
    const RuntimeTimeline* find(std::int32_t id) const noexcept;
    Status execute_moment(Vm& vm, InstanceObject& inst, const RuntimeTimelineMoment& moment);

    std::vector<RuntimeTimeline> timelines_;
    std::deque<std::vector<RuntimeTimelineMoment>> executing_moments_;
};

} // namespace gms
