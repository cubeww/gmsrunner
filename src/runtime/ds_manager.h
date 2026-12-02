#pragma once

#include "runtime/runner_random.h"
#include "vm/yy_object.h"
#include "wad/format_profile.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class VirtualFileSystem;
class Vm;

enum class DsType : std::int32_t {
    Map = 1,
    List = 2,
    Stack = 3,
    Queue = 4,
    Grid = 5,
    Priority = 6,
};

enum class DsNestedTag : std::uint8_t {
    None = 0,
    List = 1,
    Map = 2,
};

struct DsKeyLess {
    bool operator()(const RValue& a, const RValue& b) const noexcept;
};

struct DsList {
    std::vector<RValue> items;
    std::vector<DsNestedTag> tags;
    // Clear leaves formerly used slots undefined; fresh or deleted slots contain zero.
    std::vector<bool> cleared_slots;
};

struct DsMap {
    explicit DsMap(std::uint32_t buckets) : bucket_count(buckets) {}
    bool insert(const RValue& key, const RValue& value, bool replace);
    void erase(const RValue& key);

    using BucketIndex = std::multimap<std::uint32_t, RValue>;
    BucketIndex::const_iterator find_ordered_key(const RValue& key) const;

    template<typename Visitor>
    void for_each_entry(Visitor visit) const {
        for (const auto& [bucket, key] : key_order) visit(key, entries.at(key));
    }

    std::uint32_t bucket_count;
    BucketIndex key_order; // Equal bucket keys retain their insertion order.

    std::map<RValue, RValue, DsKeyLess> entries;
    std::map<RValue, DsNestedTag, DsKeyLess> tags;
};

struct DsGrid {
    int width = 0;
    int height = 0;
    std::vector<RValue> cells;
};

struct DsStack {
    std::vector<RValue> items;
};

struct DsQueue {
    std::vector<RValue> items;
    std::size_t head_idx = 0;
    std::size_t tail_idx = 0;
};

struct DsPriority {
    struct Entry {
        RValue value;
        RValue priority;
    };
    std::vector<Entry> items;
};

// Complete GMS 1.x Data Structures + JSON (yyjson) + serialization manager.
class DsManager {
public:
    void configure_serialization(Vm& vm);
    void clear_all();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;
    void set_precision(double prec) noexcept { precision_ = native_wad16_ ? std::fabs(prec) : std::max(0.0, prec); }
    [[nodiscard]] double precision() const noexcept { return precision_; }
    [[nodiscard]] bool exists(std::int32_t id, DsType type) const noexcept;

    // ds_list
    std::int32_t list_create();
    void list_destroy(std::int32_t id);
    void list_clear(std::int32_t id);
    [[nodiscard]] bool list_empty(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t list_size(std::int32_t id) const noexcept;
    void list_add(std::int32_t id, const RValue& val);
    void list_set(std::int32_t id, std::int32_t pos, const RValue& val, RValue* previous = nullptr);
    void list_insert(std::int32_t id, std::int32_t pos, const RValue& val);
    void list_replace(std::int32_t id, std::int32_t pos, const RValue& val);
    void list_delete(std::int32_t id, std::int32_t pos);
    [[nodiscard]] std::int32_t list_find_index(std::int32_t id, const RValue& val) const;
    [[nodiscard]] RValue list_find_value(std::int32_t id, std::int32_t pos) const;
    void list_sort(std::int32_t id, bool ascending);
    void list_shuffle(std::int32_t id, RunnerRandom& rng);
    void list_copy(std::int32_t dst_id, std::int32_t src_id);
    void list_mark_as_list(std::int32_t id, std::int32_t pos);
    void list_mark_as_map(std::int32_t id, std::int32_t pos);
    [[nodiscard]] bool list_is_list(std::int32_t id, std::int32_t pos) const noexcept;
    [[nodiscard]] bool list_is_map(std::int32_t id, std::int32_t pos) const noexcept;
    [[nodiscard]] std::string list_write(std::int32_t id) const;
    bool list_read(std::int32_t id, std::string_view hex, bool legacy = false);

    // ds_map
    std::int32_t map_create() { return map_create(stream_version_ == 1 ? 4096 : 256); }
    std::int32_t map_create(std::int32_t buckets);
    void map_destroy(std::int32_t id);
    void map_clear(std::int32_t id);
    [[nodiscard]] bool map_empty(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t map_size(std::int32_t id) const noexcept;
    bool map_add(std::int32_t id, const RValue& key, const RValue& val);
    void map_set(std::int32_t id, const RValue& key, const RValue& val);
    bool map_replace(std::int32_t id, const RValue& key, const RValue& val);
    void map_delete(std::int32_t id, const RValue& key);
    [[nodiscard]] bool map_exists(std::int32_t id, const RValue& key) const;
    [[nodiscard]] RValue map_find_value(std::int32_t id, const RValue& key) const;
    [[nodiscard]] RValue map_find_first(std::int32_t id) const;
    [[nodiscard]] RValue map_find_last(std::int32_t id) const;
    [[nodiscard]] RValue map_find_next(std::int32_t id, const RValue& key) const;
    [[nodiscard]] RValue map_find_previous(std::int32_t id, const RValue& key) const;
    void map_copy(std::int32_t dst_id, std::int32_t src_id);
    bool map_add_list(std::int32_t id, const RValue& key, std::int32_t list_id);
    bool map_add_map(std::int32_t id, const RValue& key, std::int32_t map_id);
    void map_replace_list(std::int32_t id, const RValue& key, std::int32_t list_id);
    void map_replace_map(std::int32_t id, const RValue& key, std::int32_t map_id);
    [[nodiscard]] bool map_is_list(std::int32_t id, const RValue& key) const;
    [[nodiscard]] bool map_is_map(std::int32_t id, const RValue& key) const;
    [[nodiscard]] std::string map_write(std::int32_t id) const;
    bool map_read(std::int32_t id, std::string_view hex, bool legacy = false);
    std::string encode_secure_map(std::int32_t id) const;
    std::int32_t decode_secure_map(std::string_view bytes, std::size_t* consumed = nullptr);
    bool map_secure_save(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const;
    std::int32_t map_secure_load(const VirtualFileSystem* vfs, std::string_view filename);

    // ds_grid
    std::int32_t grid_create(int w, int h);
    void grid_destroy(std::int32_t id);
    void grid_clear(std::int32_t id, const RValue& val);
    void grid_copy(std::int32_t dst_id, std::int32_t src_id);
    void grid_resize(std::int32_t id, int w, int h);
    [[nodiscard]] int grid_width(std::int32_t id) const noexcept;
    [[nodiscard]] int grid_height(std::int32_t id) const noexcept;
    [[nodiscard]] RValue grid_get(std::int32_t id, int x, int y) const;
    void grid_set(std::int32_t id, int x, int y, const RValue& val);
    void grid_add(std::int32_t id, int x, int y, const RValue& val);
    void grid_multiply(std::int32_t id, int x, int y, const RValue& factor);
    void grid_set_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val);
    void grid_add_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val);
    void grid_multiply_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& factor);
    void grid_set_disk(std::int32_t id, double xm, double ym, double r, const RValue& val);
    void grid_add_disk(std::int32_t id, double xm, double ym, double r, const RValue& val);
    void grid_multiply_disk(std::int32_t id, double xm, double ym, double r, const RValue& factor);
    void grid_set_grid_region(std::int32_t dst_id, std::int32_t src_id, int x1, int y1, int x2, int y2, int xpos, int ypos);
    void grid_add_grid_region(std::int32_t dst_id, std::int32_t src_id, int x1, int y1, int x2, int y2, int xpos, int ypos);
    void grid_multiply_grid_region(std::int32_t dst_id, std::int32_t src_id, int x1, int y1, int x2, int y2, int xpos, int ypos);
    [[nodiscard]] double grid_get_sum(std::int32_t id, int x1, int y1, int x2, int y2) const;
    [[nodiscard]] RValue grid_get_max(std::int32_t id, int x1, int y1, int x2, int y2) const;
    [[nodiscard]] RValue grid_get_min(std::int32_t id, int x1, int y1, int x2, int y2) const;
    [[nodiscard]] double grid_get_mean(std::int32_t id, int x1, int y1, int x2, int y2) const;
    [[nodiscard]] double grid_get_disk_sum(std::int32_t id, double xm, double ym, double r) const;
    [[nodiscard]] RValue grid_get_disk_max(std::int32_t id, double xm, double ym, double r) const;
    [[nodiscard]] RValue grid_get_disk_min(std::int32_t id, double xm, double ym, double r) const;
    [[nodiscard]] double grid_get_disk_mean(std::int32_t id, double xm, double ym, double r) const;
    [[nodiscard]] bool grid_value_exists(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const;
    [[nodiscard]] int grid_value_x(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const;
    [[nodiscard]] int grid_value_y(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const;
    [[nodiscard]] bool grid_value_disk_exists(std::int32_t id, double xm, double ym, double r, const RValue& val) const;
    [[nodiscard]] int grid_value_disk_x(std::int32_t id, double xm, double ym, double r, const RValue& val) const;
    [[nodiscard]] int grid_value_disk_y(std::int32_t id, double xm, double ym, double r, const RValue& val) const;
    void grid_shuffle(std::int32_t id, RunnerRandom& rng);
    void grid_sort(std::int32_t id, int column, bool ascending);
    [[nodiscard]] std::string grid_write(std::int32_t id) const;
    bool grid_read(std::int32_t id, std::string_view hex, bool legacy = false);

    // ds_stack
    std::int32_t stack_create();
    void stack_destroy(std::int32_t id);
    void stack_clear(std::int32_t id);
    [[nodiscard]] bool stack_empty(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t stack_size(std::int32_t id) const noexcept;
    void stack_push(std::int32_t id, const RValue& val);
    RValue stack_pop(std::int32_t id);
    [[nodiscard]] RValue stack_top(std::int32_t id) const;
    void stack_copy(std::int32_t dst_id, std::int32_t src_id);
    [[nodiscard]] std::string stack_write(std::int32_t id) const;
    bool stack_read(std::int32_t id, std::string_view hex, bool legacy = false);

    // ds_queue
    std::int32_t queue_create();
    void queue_destroy(std::int32_t id);
    void queue_clear(std::int32_t id);
    [[nodiscard]] bool queue_empty(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t queue_size(std::int32_t id) const noexcept;
    void queue_enqueue(std::int32_t id, const RValue& val);
    RValue queue_dequeue(std::int32_t id);
    [[nodiscard]] RValue queue_head(std::int32_t id) const;
    [[nodiscard]] RValue queue_tail(std::int32_t id) const;
    void queue_copy(std::int32_t dst_id, std::int32_t src_id);
    [[nodiscard]] std::string queue_write(std::int32_t id) const;
    bool queue_read(std::int32_t id, std::string_view hex, bool legacy = false);

    // ds_priority
    std::int32_t priority_create();
    void priority_destroy(std::int32_t id);
    void priority_clear(std::int32_t id);
    [[nodiscard]] bool priority_empty(std::int32_t id) const noexcept;
    [[nodiscard]] std::int32_t priority_size(std::int32_t id) const noexcept;
    void priority_add(std::int32_t id, const RValue& val, const RValue& prio);
    void priority_change_priority(std::int32_t id, const RValue& val, const RValue& prio);
    void priority_delete_value(std::int32_t id, const RValue& val);
    RValue priority_delete_min(std::int32_t id);
    [[nodiscard]] RValue priority_find_min(std::int32_t id) const;
    RValue priority_delete_max(std::int32_t id);
    [[nodiscard]] RValue priority_find_max(std::int32_t id) const;
    [[nodiscard]] RValue priority_find_priority(std::int32_t id, const RValue& val) const;
    void priority_copy(std::int32_t dst_id, std::int32_t src_id);
    [[nodiscard]] std::string priority_write(std::int32_t id) const;
    bool priority_read(std::int32_t id, std::string_view hex, bool legacy = false);

    // JSON (yyjson)
    [[nodiscard]] std::string json_encode(std::int32_t map_id, bool pretty = false) const;
    std::int32_t json_decode(std::string_view json_text);

private:
    std::string encode_map_json(std::int32_t map_id, bool pretty, bool secure) const;
    enum class GridOp { Set, Add, Multiply };
    void grid_region_op(GridOp op, std::int32_t dst, std::int32_t src,
                        int x1, int y1, int x2, int y2, int xpos, int ypos);
    enum class Aggregate { Sum, Mean, Min, Max };
    struct GridRange;
    RValue grid_aggregate(std::int32_t id, GridRange range, Aggregate op) const;
    template<class Items> auto priority_extreme(Items& items, bool maximum) const;
    [[nodiscard]] int compare_native(const RValue& a, const RValue& b) const noexcept;
    [[nodiscard]] bool values_equal(const RValue& a, const RValue& b) const noexcept;
    [[nodiscard]] bool value_less(const RValue& a, const RValue& b) const noexcept;

    Vm* vm_ = nullptr;
    AssetEra asset_era_ = AssetEra::GMS1;
    bool native_wad16_ = false;
    unsigned stream_version_ = 3;
    bool fixed_legacy_values_ = false;
    double precision_ = 0.00001;
    std::int32_t next_list_id_ = 0;
    std::int32_t next_map_id_ = 0;
    std::int32_t next_grid_id_ = 0;
    std::int32_t next_stack_id_ = 0;
    std::int32_t next_queue_id_ = 0;
    std::int32_t next_priority_id_ = 0;

    std::unordered_map<std::int32_t, DsList> lists_;
    std::unordered_map<std::int32_t, DsMap> maps_;
    std::unordered_map<std::int32_t, DsGrid> grids_;
    std::unordered_map<std::int32_t, DsStack> stacks_;
    std::unordered_map<std::int32_t, DsQueue> queues_;
    std::unordered_map<std::int32_t, DsPriority> priorities_;
};

} // namespace gms
