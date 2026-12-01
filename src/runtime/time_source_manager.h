#pragma once

#include "vm/rvalue.h"
#include "vm/yy_object.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gms {

class Vm;

// GM time_source_* constants
inline constexpr std::int32_t kTimeSourceGlobal = 0;
inline constexpr std::int32_t kTimeSourceGame   = 1;

inline constexpr std::int32_t kTimeSourceUnitsSeconds = 0;
inline constexpr std::int32_t kTimeSourceUnitsFrames  = 1;

inline constexpr std::int32_t kTimeSourceStateInitial = 0;
inline constexpr std::int32_t kTimeSourceStateActive  = 1;
inline constexpr std::int32_t kTimeSourceStatePaused  = 2;
inline constexpr std::int32_t kTimeSourceStateStopped = 3;

inline constexpr std::int32_t kTimeSourceExpireNearest = 0;
inline constexpr std::int32_t kTimeSourceExpireAfter   = 1;

struct TimeSourceObj {
    std::int32_t id = -1;
    std::int32_t parent_id = kTimeSourceGame;
    double period = 1.0;
    double remaining = 1.0;
    std::int32_t units = kTimeSourceUnitsSeconds;
    std::int32_t reps_total = 1;     // -1 = infinite
    std::int32_t reps_completed = 0;
    std::int32_t reps_remaining = 1;
    std::int32_t expiry_type = kTimeSourceExpireAfter;
    std::int32_t state = kTimeSourceStateInitial;
    bool auto_destroy = false;       // true for call_later()
    bool alive = true;
    RValue callback;
    std::vector<RValue> args;
    std::vector<std::int32_t> children;
};

// Manages GMS 2022+ hierarchical Time Sources (time_source_*) and call_later / call_cancel.
class TimeSourceManager {
public:
    void clear_all();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    std::int32_t create(
        std::int32_t parent_id,
        double period,
        std::int32_t units,
        RValue callback,
        std::vector<RValue> args = {},
        std::int32_t reps = 1,
        std::int32_t expiry_type = kTimeSourceExpireAfter,
        bool auto_destroy = false);
    void destroy(std::int32_t id, bool destroy_tree = false);
    void destroy_all();

    void start(std::int32_t id);
    void stop(std::int32_t id);
    void pause(std::int32_t id);
    void resume(std::int32_t id);
    void reset(std::int32_t id);
    void reconfigure(
        std::int32_t id, double period, std::int32_t units, RValue callback,
        std::vector<RValue> args = {}, std::int32_t reps = 1, std::int32_t expiry_type = kTimeSourceExpireAfter);

    [[nodiscard]] bool exists(std::int32_t id) const noexcept;
    [[nodiscard]] const TimeSourceObj* get(std::int32_t id) const noexcept;
    [[nodiscard]] TimeSourceObj* get_mut(std::int32_t id) noexcept;

    [[nodiscard]] std::int32_t get_state(std::int32_t id) const noexcept;
    [[nodiscard]] double get_period(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t get_units(std::int32_t id) const noexcept;
    [[nodiscard]] double get_time_remaining(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t get_reps_completed(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t get_reps_remaining(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t get_parent(std::int32_t id) const noexcept;
    [[nodiscard]] std::vector<std::int32_t> get_children(std::int32_t id) const;

    // Advances all active time sources and invokes expired callbacks synchronously.
    void step(Vm& vm, double dt_seconds, double target_fps);

    // Converts period between seconds (0) and frames (1).
    static double convert_period(double period, std::int32_t from_units, std::int32_t to_units, double target_fps) noexcept;

private:
    void propagate_state(std::int32_t id, std::int32_t state);
    std::int32_t game_state_ = kTimeSourceStateActive;

    std::unordered_map<std::int32_t, TimeSourceObj> sources_;
    std::vector<std::int32_t> order_;
    std::int32_t next_id_ = 3; // 0 and 1 are public roots, 2 owns call_later timers
};

} // namespace gms
