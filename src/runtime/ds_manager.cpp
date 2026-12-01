#include "runtime/ds_manager.h"

#include <miniz.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <numeric>

namespace gms {

namespace {

// Preserve integer precision at the edge of double's mantissa, including values
// whose conversion to double rounds up to 2^63.
int compare_integer_real(std::int64_t i, double d) noexcept {
    const double rounded = static_cast<double>(i);
    if (std::isnan(d) || rounded < d) return -1;
    if (rounded > d) return 1;
    if (d >= 0x1p63) return -1;
    const auto other = static_cast<std::int64_t>(d);
    return (i > other) - (i < other);
}

// CDS_Map hashes the key's bytes with the uncomplemented CRC-32 accumulator.
std::uint32_t map_bucket(const RValue& key, std::uint32_t count) {
    if (key.is_undefined()) return 0;
    const auto bits = key.is_numeric() ? std::bit_cast<std::uint64_t>(key.as_real())
                                       : std::bit_cast<std::uint64_t>(key.v);
    auto bytes = key.is_string() ? key.as_string_view()
        : std::string_view(reinterpret_cast<const char*>(&bits), sizeof(bits));
    if (key.is_string()) bytes = bytes.substr(0, bytes.find('\0'));
    return ~static_cast<std::uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size())) &
           (count - 1);
}

} // namespace

bool DsKeyLess::operator()(const RValue& a, const RValue& b) const noexcept {
    if (a.is_numeric() && b.is_numeric()) {
        if (a.kind != ValueKind::Real && b.kind != ValueKind::Real) return a.as_int64() < b.as_int64();
        if (a.kind != ValueKind::Real) return compare_integer_real(a.as_int64(), b.v.f64) < 0;
        if (b.kind != ValueKind::Real) return compare_integer_real(b.as_int64(), a.v.f64) > 0;
        return a.v.f64 < b.v.f64 || (!std::isnan(a.v.f64) && std::isnan(b.v.f64));
    }
    if (a.is_numeric() != b.is_numeric()) return a.is_numeric();
    if (a.kind != b.kind) return a.kind < b.kind;
    switch (a.kind) {
        case ValueKind::String: return a.as_string_view() < b.as_string_view();
        case ValueKind::Array: return std::less<RefArray*>{}(a.v.arr, b.v.arr);
        case ValueKind::Method:
        case ValueKind::Object: return std::less<YYObjectBase*>{}(a.v.obj, b.v.obj);
        case ValueKind::Ptr: return std::less<void*>{}(a.v.ptr, b.v.ptr);
        case ValueKind::Ref: return a.v.u64 < b.v.u64;
        default: return false;
    }
}

void DsManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    const auto visit = [&](const RValue& value) {
        if (value.is_array() || value.is_object() || value.is_method()) {
            roots.values.push_back(&value);
        }
    };
    for (const auto& [id, list] : lists_) {
        for (const RValue& value : list.items) visit(value);
    }
    for (const auto& [id, map] : maps_) {
        for (const auto& [key, value] : map.entries) {
            visit(key);
            visit(value);
        }
    }
    for (const auto& [id, grid] : grids_) {
        for (const RValue& value : grid.cells) visit(value);
    }
    for (const auto& [id, stack] : stacks_) {
        for (const RValue& value : stack.items) visit(value);
    }
    for (const auto& [id, queue] : queues_) {
        for (const auto& value : queue.items) visit(value);
    }
    for (const auto& [id, priority] : priorities_) {
        for (const auto& entry : priority.items) {
            visit(entry.value);
            visit(entry.priority);
        }
    }
}

void DsManager::clear_all() {
    lists_.clear();
    maps_.clear();
    grids_.clear();
    stacks_.clear();
    queues_.clear();
    priorities_.clear();
    next_list_id_ = next_map_id_ = next_grid_id_ = 0;
    next_stack_id_ = next_queue_id_ = next_priority_id_ = 0;
    precision_ = native_wad16_ ? 1e-8 : 0.00001;
}

bool DsManager::exists(std::int32_t id, DsType type) const noexcept {
    switch (type) {
        case DsType::Map:      return maps_.find(id) != maps_.end();
        case DsType::List:     return lists_.find(id) != lists_.end();
        case DsType::Stack:    return stacks_.find(id) != stacks_.end();
        case DsType::Queue:    return queues_.find(id) != queues_.end();
        case DsType::Grid:     return grids_.find(id) != grids_.end();
        case DsType::Priority: return priorities_.find(id) != priorities_.end();
        default:               return false;
    }
}

int DsManager::compare_native(const RValue& a, const RValue& b) const noexcept {
    if (a.is_numeric() && b.is_numeric()) {
        if (a.kind == ValueKind::Int64 || b.kind == ValueKind::Int64) {
            const auto x = a.as_int64(), y = b.as_int64();
            return (x > y) - (x < y);
        }
        if (a.kind == ValueKind::Int32 || b.kind == ValueKind::Int32) {
            if (a.kind != ValueKind::Real && b.kind != ValueKind::Real) {
                return (a.as_int32() > b.as_int32()) - (a.as_int32() < b.as_int32());
            }
            const double diff = static_cast<float>(a.as_real()) - static_cast<float>(b.as_real());
            return (diff > precision_) - (diff < -precision_);
        }
        const double diff = a.as_real() - b.as_real();
        return (diff > precision_) - (diff < -precision_);
    }
    if (a.is_string() && b.is_string()) return a.as_string_view().compare(b.as_string_view());
    if (a.is_array() && b.is_array()) return a.v.arr && a.v.arr == b.v.arr ? 0 : 1;
    if (a.is_undefined() && b.is_undefined()) return 0;
    if (a.kind == ValueKind::Ptr && b.kind == ValueKind::Ptr) {
        if (a.v.ptr == b.v.ptr) return 0;
        return std::less<void*>{}(a.v.ptr, b.v.ptr) ? 1 : -1;
    }
    return a.kind == ValueKind::Real ? -1 : 1;
}

bool DsManager::values_equal(const RValue& a, const RValue& b) const noexcept {
    if (native_wad16_) return compare_native(a, b) == 0;
    if (a.is_string() || b.is_string()) {
        if (a.is_string() != b.is_string()) return false;
        return a.as_string_view() == b.as_string_view();
    }
    return std::fabs(a.as_real() - b.as_real()) <= precision_;
}

bool DsManager::value_less(const RValue& a, const RValue& b) const noexcept {
    if (a.is_string() && b.is_string()) return a.as_string_view() < b.as_string_view();
    if (a.is_string() != b.is_string()) return !a.is_string();
    return a.as_real() < b.as_real();
}

// ---------------------------------------------------------------------------
// ds_list
// ---------------------------------------------------------------------------

std::int32_t DsManager::list_create() {
    while (lists_.contains(next_list_id_)) ++next_list_id_;
    const std::int32_t id = next_list_id_++;
    lists_[id] = DsList{};
    return id;
}

void DsManager::list_destroy(std::int32_t id) {
    auto it = lists_.find(id);
    if (it == lists_.end()) return;
    // Copy nested children before erasing to avoid iterator invalidation
    DsList dead = std::move(it->second);
    lists_.erase(it);
    if (native_wad16_) next_list_id_ = std::min(next_list_id_, id);
    for (std::size_t i = 0; i < dead.items.size() && i < dead.tags.size(); ++i) {
        if (dead.tags[i] == DsNestedTag::List) {
            list_destroy(dead.items[i].as_int32());
        } else if (dead.tags[i] == DsNestedTag::Map) {
            map_destroy(dead.items[i].as_int32());
        }
    }
}

void DsManager::list_clear(std::int32_t id) {
    const auto it = lists_.find(id);
    if (it == lists_.end()) return;
    auto cleared = std::move(it->second.cleared_slots);
    if (native_wad16_) {
        const auto count = it->second.items.size();
        cleared.resize(std::max(count, cleared.size()));
        std::fill_n(cleared.begin(), count, true);
    }
    list_destroy(id);
    lists_[id].cleared_slots = std::move(cleared);
}

bool DsManager::list_empty(std::int32_t id) const noexcept {
    const auto it = lists_.find(id);
    return (it == lists_.end()) || it->second.items.empty();
}

std::int32_t DsManager::list_size(std::int32_t id) const noexcept {
    const auto it = lists_.find(id);
    return (it != lists_.end()) ? static_cast<std::int32_t>(it->second.items.size()) : 0;
}

void DsManager::list_add(std::int32_t id, const RValue& val) {
    auto it = lists_.find(id);
    if (it == lists_.end()) return;
    it->second.items.push_back(val);
    it->second.tags.push_back(DsNestedTag::None);
}

void DsManager::list_set(std::int32_t id, std::int32_t pos, const RValue& val, RValue* previous) {
    auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0) return;
    const std::size_t idx = static_cast<std::size_t>(pos);
    const auto old_size = it->second.items.size();
    if (idx >= old_size) {
        it->second.items.resize(idx + 1u, RValue::make_real(0.0));
        it->second.tags.resize(idx + 1u, DsNestedTag::None);
        const auto end = std::min(idx + 1, it->second.cleared_slots.size());
        for (auto i = old_size; i < end; ++i) {
            if (it->second.cleared_slots[i]) it->second.items[i] = RValue::make_undefined();
        }
    }
    if (previous && (native_wad16_ || idx < old_size)) *previous = it->second.items[idx];
    it->second.items[idx] = val;
    it->second.tags[idx] = DsNestedTag::None;
}

void DsManager::list_insert(std::int32_t id, std::int32_t pos, const RValue& val) {
    auto it = lists_.find(id);
    if (it == lists_.end()) return;
    if (native_wad16_ && (pos < 0 || static_cast<std::size_t>(pos) > it->second.items.size())) return;
    const std::size_t idx = static_cast<std::size_t>(std::clamp<std::int32_t>(pos, 0, static_cast<std::int32_t>(it->second.items.size())));
    it->second.items.insert(it->second.items.begin() + static_cast<std::ptrdiff_t>(idx), val);
    it->second.tags.insert(it->second.tags.begin() + static_cast<std::ptrdiff_t>(idx), DsNestedTag::None);
}

void DsManager::list_replace(std::int32_t id, std::int32_t pos, const RValue& val) {
    auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0 || static_cast<std::size_t>(pos) >= it->second.items.size()) return;
    it->second.items[static_cast<std::size_t>(pos)] = val;
    it->second.tags[static_cast<std::size_t>(pos)] = DsNestedTag::None;
}

void DsManager::list_delete(std::int32_t id, std::int32_t pos) {
    auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0 || static_cast<std::size_t>(pos) >= it->second.items.size()) return;
    it->second.items.erase(it->second.items.begin() + pos);
    it->second.tags.erase(it->second.tags.begin() + pos);
    const auto tail = it->second.items.size();
    if (tail < it->second.cleared_slots.size()) it->second.cleared_slots[tail] = false;
}

std::int32_t DsManager::list_find_index(std::int32_t id, const RValue& val) const {
    const auto it = lists_.find(id);
    if (it == lists_.end()) return -1;
    for (std::size_t i = 0; i < it->second.items.size(); ++i) {
        if (values_equal(it->second.items[i], val)) return static_cast<std::int32_t>(i);
    }
    return -1;
}

RValue DsManager::list_find_value(std::int32_t id, std::int32_t pos) const {
    const auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0 || static_cast<std::size_t>(pos) >= it->second.items.size()) {
        return RValue::make_undefined();
    }
    return it->second.items[static_cast<std::size_t>(pos)];
}

void DsManager::list_sort(std::int32_t id, bool ascending) {
    auto it = lists_.find(id);
    if (it == lists_.end()) return;
    const std::size_t n = it->second.items.size();
    if (native_wad16_) {
        // A tolerance comparison is not a strict weak ordering. The runner sorts by adjacent swaps.
        for (std::size_t i = 1; i < n; ++i) {
            for (std::size_t j = i; j > 0; --j) {
                if ((compare_native(it->second.items[j - 1], it->second.items[j]) > 0) != ascending) break;
                std::swap(it->second.items[j - 1], it->second.items[j]);
                std::swap(it->second.tags[j - 1], it->second.tags[j]);
            }
        }
        return;
    }
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return ascending ? value_less(it->second.items[a], it->second.items[b])
                         : value_less(it->second.items[b], it->second.items[a]);
    });
    DsList sorted{};
    sorted.items.reserve(n);
    sorted.tags.reserve(n);
    for (std::size_t idx : order) {
        sorted.items.push_back(std::move(it->second.items[idx]));
        sorted.tags.push_back(it->second.tags[idx]);
    }
    it->second = std::move(sorted);
}

void DsManager::list_shuffle(std::int32_t id, RunnerRandom& rng) {
    auto it = lists_.find(id);
    if (it == lists_.end() || it->second.items.empty()) return;
    const std::size_t n = it->second.items.size();
    if (native_wad16_) {
        for (std::size_t i = 0; i < 8 * n; ++i) {
            const auto a = rng() % n;
            const auto b = rng() % n;
            std::swap(it->second.items[a], it->second.items[b]);
            std::swap(it->second.tags[a], it->second.tags[b]);
        }
        return;
    }
    for (std::size_t i = n - 1u; i > 0u; --i) {
        std::uniform_int_distribution<std::size_t> dist(0u, i);
        const std::size_t j = dist(rng);
        std::swap(it->second.items[i], it->second.items[j]);
        std::swap(it->second.tags[i], it->second.tags[j]);
    }
}

void DsManager::list_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = lists_.find(dst_id);
    const auto sit = lists_.find(src_id);
    if (dit == lists_.end() || sit == lists_.end() || dst_id == src_id) return;
    dit->second.items = sit->second.items;
    dit->second.cleared_slots = sit->second.cleared_slots;
    if (native_wad16_) dit->second.tags = sit->second.tags;
    else dit->second.tags.assign(sit->second.items.size(), DsNestedTag::None);
}

void DsManager::list_mark_as_list(std::int32_t id, std::int32_t pos) {
    auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0 || static_cast<std::size_t>(pos) >= it->second.tags.size()) return;
    it->second.tags[static_cast<std::size_t>(pos)] = DsNestedTag::List;
}

void DsManager::list_mark_as_map(std::int32_t id, std::int32_t pos) {
    auto it = lists_.find(id);
    if (it == lists_.end() || pos < 0 || static_cast<std::size_t>(pos) >= it->second.tags.size()) return;
    it->second.tags[static_cast<std::size_t>(pos)] = DsNestedTag::Map;
}

bool DsManager::list_is_list(std::int32_t id, std::int32_t pos) const noexcept {
    const auto it = lists_.find(id);
    return it != lists_.end() && pos >= 0 && static_cast<std::size_t>(pos) < it->second.tags.size() &&
           it->second.tags[static_cast<std::size_t>(pos)] == DsNestedTag::List;
}

bool DsManager::list_is_map(std::int32_t id, std::int32_t pos) const noexcept {
    const auto it = lists_.find(id);
    return it != lists_.end() && pos >= 0 && static_cast<std::size_t>(pos) < it->second.tags.size() &&
           it->second.tags[static_cast<std::size_t>(pos)] == DsNestedTag::Map;
}

// ---------------------------------------------------------------------------
// ds_map
// ---------------------------------------------------------------------------

bool DsMap::insert(const RValue& key, const RValue& value, bool replace) {
    auto [it, added] = entries.try_emplace(key, value);
    if (added && bucket_count != 0) key_order.emplace(map_bucket(key, bucket_count), key);
    if (!added && replace) it->second = value;
    return added;
}

DsMap::BucketIndex::const_iterator DsMap::find_ordered_key(const RValue& key) const {
    const auto entry = entries.find(key);
    if (entry == entries.end()) return key_order.end();
    const auto [first, last] = key_order.equal_range(map_bucket(entry->first, bucket_count));
    const DsKeyLess less;
    for (auto it = first; it != last; ++it) {
        if (!less(it->second, key) && !less(key, it->second)) return it;
    }
    return key_order.end();
}

void DsMap::erase(const RValue& key) {
    if (bucket_count != 0) {
        const auto it = find_ordered_key(key);
        if (it != key_order.end()) key_order.erase(it);
    }
    entries.erase(key);
    tags.erase(key);
}

std::int32_t DsManager::map_create(std::int32_t buckets) {
    while (maps_.contains(next_map_id_)) ++next_map_id_;
    const std::int32_t id = next_map_id_++;
    maps_.try_emplace(id, native_wad16_ ? static_cast<std::uint32_t>(std::max(1, buckets)) : 0u);
    return id;
}

void DsManager::map_destroy(std::int32_t id) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return;
    DsMap dead = std::move(it->second);
    maps_.erase(it);
    if (native_wad16_) next_map_id_ = std::min(next_map_id_, id);
    for (const auto& [k, tag] : dead.tags) {
        const auto vit = dead.entries.find(k);
        if (vit == dead.entries.end()) continue;
        if (tag == DsNestedTag::List) {
            list_destroy(vit->second.as_int32());
        } else if (tag == DsNestedTag::Map) {
            map_destroy(vit->second.as_int32());
        }
    }
}

void DsManager::map_clear(std::int32_t id) {
    if (const auto it = maps_.find(id); it != maps_.end()) {
        const auto buckets = it->second.bucket_count;
        map_destroy(id);
        maps_.try_emplace(id, buckets);
    }
}

bool DsManager::map_empty(std::int32_t id) const noexcept {
    const auto it = maps_.find(id);
    return (it == maps_.end()) || it->second.entries.empty();
}

std::int32_t DsManager::map_size(std::int32_t id) const noexcept {
    const auto it = maps_.find(id);
    return (it != maps_.end()) ? static_cast<std::int32_t>(it->second.entries.size()) : 0;
}

bool DsManager::map_add(std::int32_t id, const RValue& key, const RValue& val) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    return it->second.insert(key, val, false);
}

void DsManager::map_set(std::int32_t id, const RValue& key, const RValue& val) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return;
    it->second.insert(key, val, true);
    it->second.tags.erase(key);
}

bool DsManager::map_replace(std::int32_t id, const RValue& key, const RValue& val) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    it->second.insert(key, val, true);
    it->second.tags.erase(key);
    return true;
}

void DsManager::map_delete(std::int32_t id, const RValue& key) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return;
    it->second.erase(key);
}

bool DsManager::map_exists(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    return it->second.entries.find(key) != it->second.entries.end();
}

RValue DsManager::map_find_value(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return RValue::make_undefined();
    const auto vit = it->second.entries.find(key);
    return (vit != it->second.entries.end()) ? vit->second : RValue::make_undefined();
}

RValue DsManager::map_find_first(std::int32_t id) const {
    const auto it = maps_.find(id);
    if (it == maps_.end() || it->second.entries.empty()) return RValue::make_undefined();
    if (it->second.bucket_count != 0) return it->second.key_order.begin()->second;
    return it->second.entries.begin()->first;
}

RValue DsManager::map_find_last(std::int32_t id) const {
    const auto it = maps_.find(id);
    if (it == maps_.end() || it->second.entries.empty()) return RValue::make_undefined();
    if (it->second.bucket_count != 0) return it->second.key_order.rbegin()->second;
    return it->second.entries.rbegin()->first;
}

RValue DsManager::map_find_next(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return RValue::make_undefined();
    if (it->second.bucket_count != 0) {
        const auto& order = it->second.key_order;
        auto pos = it->second.find_ordered_key(key);
        if (pos != order.end() && ++pos != order.end()) return pos->second;
        return RValue::make_undefined();
    }
    auto vit = it->second.entries.find(key);
    if (vit == it->second.entries.end()) return RValue::make_undefined();
    ++vit;
    return (vit != it->second.entries.end()) ? vit->first : RValue::make_undefined();
}

RValue DsManager::map_find_previous(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return RValue::make_undefined();
    if (it->second.bucket_count != 0) {
        const auto& order = it->second.key_order;
        auto pos = it->second.find_ordered_key(key);
        if (pos != order.end() && pos != order.begin()) return std::prev(pos)->second;
        return RValue::make_undefined();
    }
    auto vit = it->second.entries.find(key);
    if (vit == it->second.entries.end() || vit == it->second.entries.begin()) return RValue::make_undefined();
    --vit;
    return vit->first;
}

void DsManager::map_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = maps_.find(dst_id);
    const auto sit = maps_.find(src_id);
    if (dit == maps_.end() || sit == maps_.end() || dst_id == src_id) return;
    if (dit->second.bucket_count == sit->second.bucket_count) {
        dit->second.entries = sit->second.entries;
        dit->second.key_order = sit->second.key_order;
        dit->second.tags.clear();
        return;
    }
    DsMap copy(dit->second.bucket_count);
    sit->second.for_each_entry([&](const RValue& key, const RValue& value) {
        copy.insert(key, value, false);
    });
    dit->second = std::move(copy);
}

bool DsManager::map_add_list(std::int32_t id, const RValue& key, std::int32_t list_id) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    const bool ok = it->second.insert(key, RValue::make_real(static_cast<double>(list_id)), false);
    if (ok) it->second.tags[key] = DsNestedTag::List;
    return ok;
}

bool DsManager::map_add_map(std::int32_t id, const RValue& key, std::int32_t map_id) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    const bool ok = it->second.insert(key, RValue::make_real(static_cast<double>(map_id)), false);
    if (ok) it->second.tags[key] = DsNestedTag::Map;
    return ok;
}

void DsManager::map_replace_list(std::int32_t id, const RValue& key, std::int32_t list_id) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return;
    it->second.insert(key, RValue::make_real(static_cast<double>(list_id)), true);
    it->second.tags[key] = DsNestedTag::List;
}

void DsManager::map_replace_map(std::int32_t id, const RValue& key, std::int32_t map_id) {
    auto it = maps_.find(id);
    if (it == maps_.end()) return;
    it->second.insert(key, RValue::make_real(static_cast<double>(map_id)), true);
    it->second.tags[key] = DsNestedTag::Map;
}

bool DsManager::map_is_list(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    const auto tit = it->second.tags.find(key);
    return tit != it->second.tags.end() && tit->second == DsNestedTag::List;
}

bool DsManager::map_is_map(std::int32_t id, const RValue& key) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return false;
    const auto tit = it->second.tags.find(key);
    return tit != it->second.tags.end() && tit->second == DsNestedTag::Map;
}

// ---------------------------------------------------------------------------
// ds_grid
// ---------------------------------------------------------------------------

std::int32_t DsManager::grid_create(int w, int h) {
    DsGrid g{};
    g.width = std::max(0, w);
    g.height = std::max(0, h);
    g.cells.assign(static_cast<std::size_t>(g.width) * static_cast<std::size_t>(g.height), RValue::make_real(0.0));
    while (grids_.contains(next_grid_id_)) ++next_grid_id_;
    const std::int32_t id = next_grid_id_++;
    grids_[id] = std::move(g);
    return id;
}

void DsManager::grid_destroy(std::int32_t id) {
    if (grids_.erase(id) && native_wad16_) next_grid_id_ = std::min(next_grid_id_, id);
}

void DsManager::grid_clear(std::int32_t id, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end()) return;
    std::fill(it->second.cells.begin(), it->second.cells.end(), val);
}

void DsManager::grid_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = grids_.find(dst_id);
    const auto sit = grids_.find(src_id);
    if (dit == grids_.end() || sit == grids_.end() || dst_id == src_id) return;
    dit->second = sit->second;
}

void DsManager::grid_resize(std::int32_t id, int w, int h) {
    auto it = grids_.find(id);
    if (it == grids_.end()) return;
    const int nw = std::max(0, w);
    const int nh = std::max(0, h);
    std::vector<RValue> next(static_cast<std::size_t>(nw) * static_cast<std::size_t>(nh), RValue::make_real(0.0));
    const int cw = std::min(nw, it->second.width);
    const int ch = std::min(nh, it->second.height);
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            next[static_cast<std::size_t>(y) * static_cast<std::size_t>(nw) + static_cast<std::size_t>(x)] =
                it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)];
        }
    }
    it->second.width = nw;
    it->second.height = nh;
    it->second.cells = std::move(next);
}

int DsManager::grid_width(std::int32_t id) const noexcept {
    const auto it = grids_.find(id);
    return (it != grids_.end()) ? it->second.width : 0;
}

int DsManager::grid_height(std::int32_t id) const noexcept {
    const auto it = grids_.find(id);
    return (it != grids_.end()) ? it->second.height : 0;
}

RValue DsManager::grid_get(std::int32_t id, int x, int y) const {
    const auto it = grids_.find(id);
    if (it == grids_.end() || x < 0 || y < 0 || x >= it->second.width || y >= it->second.height) {
        return RValue::make_real(0.0);
    }
    return it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)];
}

void DsManager::grid_set(std::int32_t id, int x, int y, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end() || x < 0 || y < 0 || x >= it->second.width || y >= it->second.height) return;
    it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)] = val;
}

void DsManager::grid_add(std::int32_t id, int x, int y, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end() || x < 0 || y < 0 || x >= it->second.width || y >= it->second.height) return;
    RValue& c = it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)];
    if (native_wad16_ && c.is_string() != val.is_string()) {
        c = val;
    } else if (c.is_string() || val.is_string()) {
        std::string text = c.to_gml_string() + val.to_gml_string();
        if (native_wad16_ && text.size() > 1023) text.resize(1023);
        c = RValue::make_string(std::move(text));
    } else {
        c = RValue::make_real(c.as_real() + val.as_real());
    }
}

void DsManager::grid_multiply(std::int32_t id, int x, int y, const RValue& factor) {
    auto it = grids_.find(id);
    if (it == grids_.end() || x < 0 || y < 0 || x >= it->second.width || y >= it->second.height) return;
    RValue& c = it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)];
    if (native_wad16_ && (factor.is_string() || c.is_string())) return;
    c = RValue::make_real(c.as_real() * factor.as_real());
}

void DsManager::grid_set_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end()) return;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(0, x1); y1 = std::max(0, y1);
    x2 = std::min(it->second.width - 1, x2); y2 = std::min(it->second.height - 1, y2);
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) {
            it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)] = val;
        }
    }
}

void DsManager::grid_add_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) {
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(0, x1); y1 = std::max(0, y1);
    x2 = std::min(grid_width(id) - 1, x2); y2 = std::min(grid_height(id) - 1, y2);
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) grid_add(id, x, y, val);
    }
}

void DsManager::grid_multiply_region(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& factor) {
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(0, x1); y1 = std::max(0, y1);
    x2 = std::min(grid_width(id) - 1, x2); y2 = std::min(grid_height(id) - 1, y2);
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) grid_multiply(id, x, y, factor);
    }
}

void DsManager::grid_set_disk(std::int32_t id, double xm, double ym, double r, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end() || r < 0.0) return;
    const int x1 = std::max(0, static_cast<int>(std::floor(xm - r)));
    const int x2 = std::min(it->second.width - 1, static_cast<int>(std::ceil(xm + r)));
    const int y1 = std::max(0, static_cast<int>(std::floor(ym - r)));
    const int y2 = std::min(it->second.height - 1, static_cast<int>(std::ceil(ym + r)));
    const double r2 = r * r;
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) {
            const double dx = x - xm, dy = y - ym;
            if (dx * dx + dy * dy <= r2) grid_set(id, x, y, val);
        }
    }
}

void DsManager::grid_add_disk(std::int32_t id, double xm, double ym, double r, const RValue& val) {
    auto it = grids_.find(id);
    if (it == grids_.end() || r < 0.0) return;
    const int x1 = std::max(0, static_cast<int>(std::floor(xm - r)));
    const int x2 = std::min(it->second.width - 1, static_cast<int>(std::ceil(xm + r)));
    const int y1 = std::max(0, static_cast<int>(std::floor(ym - r)));
    const int y2 = std::min(it->second.height - 1, static_cast<int>(std::ceil(ym + r)));
    const double r2 = r * r;
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) {
            const double dx = x - xm, dy = y - ym;
            if (dx * dx + dy * dy <= r2) grid_add(id, x, y, val);
        }
    }
}

void DsManager::grid_multiply_disk(std::int32_t id, double xm, double ym, double r, const RValue& factor) {
    auto it = grids_.find(id);
    if (it == grids_.end() || r < 0.0) return;
    const int x1 = std::max(0, static_cast<int>(std::floor(xm - r)));
    const int x2 = std::min(it->second.width - 1, static_cast<int>(std::ceil(xm + r)));
    const int y1 = std::max(0, static_cast<int>(std::floor(ym - r)));
    const int y2 = std::min(it->second.height - 1, static_cast<int>(std::ceil(ym + r)));
    const double r2 = r * r;
    for (int y = y1; y <= y2; ++y) {
        for (int x = x1; x <= x2; ++x) {
            const double dx = x - xm, dy = y - ym;
            if (dx * dx + dy * dy <= r2) grid_multiply(id, x, y, factor);
        }
    }
}

void DsManager::grid_region_op(GridOp op, std::int32_t dst, std::int32_t src,
                               int x1, int y1, int x2, int y2, int xpos, int ypos) {
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    // The runner clips the source before placing its upper-left cell at the destination.
    x1 = std::max(x1, 0);
    y1 = std::max(y1, 0);
    x2 = std::min(x2, grid_width(src) - 1);
    y2 = std::min(y2, grid_height(src) - 1);
    const auto left = std::max<std::int64_t>(0, -static_cast<std::int64_t>(xpos));
    const auto top = std::max<std::int64_t>(0, -static_cast<std::int64_t>(ypos));
    const auto right = std::min<std::int64_t>(x2 - x1, static_cast<std::int64_t>(grid_width(dst)) - xpos - 1);
    const auto bottom = std::min<std::int64_t>(y2 - y1, static_cast<std::int64_t>(grid_height(dst)) - ypos - 1);
    if (left > right || top > bottom) return;
    // Choose a traversal direction that preserves source cells for overlapping self-copies.
    for (auto dx = left; dx <= right; ++dx) {
        const auto i = src == dst && xpos > x1 ? right - (dx - left) : dx;
        for (auto dy = top; dy <= bottom; ++dy) {
            const auto j = src == dst && ypos > y1 ? bottom - (dy - top) : dy;
            const RValue v = grid_get(src, static_cast<int>(x1 + i), static_cast<int>(y1 + j));
            const int x = static_cast<int>(xpos + i), y = static_cast<int>(ypos + j);
            switch (op) {
                case GridOp::Set: grid_set(dst, x, y, v); break;
                case GridOp::Add: grid_add(dst, x, y, v); break;
                case GridOp::Multiply: grid_multiply(dst, x, y, v); break;
            }
        }
    }
}

void DsManager::grid_set_grid_region(std::int32_t dst, std::int32_t src, int x1, int y1, int x2, int y2, int xpos, int ypos) {
    grid_region_op(GridOp::Set, dst, src, x1, y1, x2, y2, xpos, ypos);
}

void DsManager::grid_add_grid_region(std::int32_t dst, std::int32_t src, int x1, int y1, int x2, int y2, int xpos, int ypos) {
    grid_region_op(GridOp::Add, dst, src, x1, y1, x2, y2, xpos, ypos);
}

void DsManager::grid_multiply_grid_region(std::int32_t dst, std::int32_t src, int x1, int y1, int x2, int y2, int xpos, int ypos) {
    grid_region_op(GridOp::Multiply, dst, src, x1, y1, x2, y2, xpos, ypos);
}

struct DsManager::GridRange {
    double left, top, right, bottom;
    bool disk = false;
    double cx = 0, cy = 0, radius = 0;
    static GridRange rectangle(int x1, int y1, int x2, int y2) {
        return {double(std::min(x1, x2)), double(std::min(y1, y2)), double(std::max(x1, x2)), double(std::max(y1, y2))};
    }
    static GridRange circle(double x, double y, double r) {
        return {std::floor(x - r), std::floor(y - r), std::ceil(x + r), std::ceil(y + r), true, x, y, r};
    }
};

RValue DsManager::grid_aggregate(std::int32_t id, GridRange range, Aggregate op) const {
    const auto it = grids_.find(id);
    if (it == grids_.end()) return RValue::make_real(0);
    const auto& grid = it->second;
    const double left = std::max(0.0, range.left), top = std::max(0.0, range.top);
    const double right = std::min(double(grid.width - 1), range.right);
    const double bottom = std::min(double(grid.height - 1), range.bottom);
    if (left > right || top > bottom || range.radius < 0) return RValue::make_real(0);
    double sum = 0;
    std::size_t count = 0;
    const RValue* best = nullptr;
    for (int x = static_cast<int>(left); x <= right; ++x) {
        for (int y = static_cast<int>(top); y <= bottom; ++y) {
            const double dx = x - range.cx, dy = y - range.cy;
            if (range.disk && dx * dx + dy * dy > range.radius * range.radius) continue;
            const auto& cell = grid.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x)];
            if (op == Aggregate::Min || op == Aggregate::Max) {
                if (best == nullptr) { best = &cell; continue; }
                const int cmp = native_wad16_ ? compare_native(*best, cell)
                    : (best->as_real() > cell.as_real()) - (best->as_real() < cell.as_real());
                if (op == Aggregate::Min ? cmp > 0 : cmp < 0) best = &cell;
            } else if (!native_wad16_ || cell.kind == ValueKind::Real || (!range.disk && op == Aggregate::Sum)) {
                sum += cell.as_real();
                ++count;
            }
        }
    }
    if (best) return native_wad16_ ? *best : RValue::make_real(best->as_real());
    return RValue::make_real(op == Aggregate::Mean && count ? sum / static_cast<double>(count) : sum);
}

double DsManager::grid_get_sum(std::int32_t id, int x1, int y1, int x2, int y2) const {
    return grid_aggregate(id, GridRange::rectangle(x1, y1, x2, y2), Aggregate::Sum).as_real();
}

RValue DsManager::grid_get_max(std::int32_t id, int x1, int y1, int x2, int y2) const {
    return grid_aggregate(id, GridRange::rectangle(x1, y1, x2, y2), Aggregate::Max);
}

RValue DsManager::grid_get_min(std::int32_t id, int x1, int y1, int x2, int y2) const {
    return grid_aggregate(id, GridRange::rectangle(x1, y1, x2, y2), Aggregate::Min);
}

double DsManager::grid_get_mean(std::int32_t id, int x1, int y1, int x2, int y2) const {
    return grid_aggregate(id, GridRange::rectangle(x1, y1, x2, y2), Aggregate::Mean).as_real();
}

double DsManager::grid_get_disk_sum(std::int32_t id, double xm, double ym, double r) const {
    return grid_aggregate(id, GridRange::circle(xm, ym, r), Aggregate::Sum).as_real();
}

RValue DsManager::grid_get_disk_max(std::int32_t id, double xm, double ym, double r) const {
    return grid_aggregate(id, GridRange::circle(xm, ym, r), Aggregate::Max);
}

RValue DsManager::grid_get_disk_min(std::int32_t id, double xm, double ym, double r) const {
    return grid_aggregate(id, GridRange::circle(xm, ym, r), Aggregate::Min);
}

double DsManager::grid_get_disk_mean(std::int32_t id, double xm, double ym, double r) const {
    return grid_aggregate(id, GridRange::circle(xm, ym, r), Aggregate::Mean).as_real();
}

bool DsManager::grid_value_exists(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const {
    return grid_value_x(id, x1, y1, x2, y2, val) >= 0;
}

int DsManager::grid_value_x(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const {
    const auto it = grids_.find(id);
    if (it == grids_.end()) return -1;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(0, x1); y1 = std::max(0, y1);
    x2 = std::min(it->second.width - 1, x2); y2 = std::min(it->second.height - 1, y2);
    for (int x = x1; x <= x2; ++x)
        for (int y = y1; y <= y2; ++y)
            if (values_equal(it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)], val))
                return x;
    return -1;
}

int DsManager::grid_value_y(std::int32_t id, int x1, int y1, int x2, int y2, const RValue& val) const {
    const auto it = grids_.find(id);
    if (it == grids_.end()) return -1;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(0, x1); y1 = std::max(0, y1);
    x2 = std::min(it->second.width - 1, x2); y2 = std::min(it->second.height - 1, y2);
    for (int x = x1; x <= x2; ++x)
        for (int y = y1; y <= y2; ++y)
            if (values_equal(it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)], val))
                return y;
    return -1;
}

bool DsManager::grid_value_disk_exists(std::int32_t id, double xm, double ym, double r, const RValue& val) const {
    return grid_value_disk_x(id, xm, ym, r, val) >= 0;
}

int DsManager::grid_value_disk_x(std::int32_t id, double xm, double ym, double r, const RValue& val) const {
    const auto it = grids_.find(id);
    if (it == grids_.end() || r < 0.0) return -1;
    const int x1 = std::max(0, static_cast<int>(std::floor(xm - r)));
    const int x2 = std::min(it->second.width - 1, static_cast<int>(std::ceil(xm + r)));
    const int y1 = std::max(0, static_cast<int>(std::floor(ym - r)));
    const int y2 = std::min(it->second.height - 1, static_cast<int>(std::ceil(ym + r)));
    const double r2 = r * r;
    for (int x = x1; x <= x2; ++x)
        for (int y = y1; y <= y2; ++y)
            if ((x - xm) * (x - xm) + (y - ym) * (y - ym) <= r2 &&
                values_equal(it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)], val))
                return x;
    return -1;
}

int DsManager::grid_value_disk_y(std::int32_t id, double xm, double ym, double r, const RValue& val) const {
    const auto it = grids_.find(id);
    if (it == grids_.end() || r < 0.0) return -1;
    const int x1 = std::max(0, static_cast<int>(std::floor(xm - r)));
    const int x2 = std::min(it->second.width - 1, static_cast<int>(std::ceil(xm + r)));
    const int y1 = std::max(0, static_cast<int>(std::floor(ym - r)));
    const int y2 = std::min(it->second.height - 1, static_cast<int>(std::ceil(ym + r)));
    const double r2 = r * r;
    for (int x = x1; x <= x2; ++x)
        for (int y = y1; y <= y2; ++y)
            if ((x - xm) * (x - xm) + (y - ym) * (y - ym) <= r2 &&
                values_equal(it->second.cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(it->second.width) + static_cast<std::size_t>(x)], val))
                return y;
    return -1;
}

void DsManager::grid_shuffle(std::int32_t id, RunnerRandom& rng) {
    auto it = grids_.find(id);
    if (it == grids_.end()) return;
    auto& grid = it->second;
    if (native_wad16_) {
        for (std::size_t i = 0; i < 8 * grid.cells.size(); ++i) {
            const auto x1 = rng() % static_cast<unsigned>(grid.width);
            const auto x2 = rng() % static_cast<unsigned>(grid.width);
            const auto y1 = rng() % static_cast<unsigned>(grid.height);
            const auto y2 = rng() % static_cast<unsigned>(grid.height);
            std::swap(grid.cells[x1 + static_cast<std::size_t>(y1) * static_cast<unsigned>(grid.width)],
                      grid.cells[x2 + static_cast<std::size_t>(y2) * static_cast<unsigned>(grid.width)]);
        }
    } else {
        std::shuffle(grid.cells.begin(), grid.cells.end(), rng);
    }
}

void DsManager::grid_sort(std::int32_t id, int column, bool ascending) {
    auto it = grids_.find(id);
    if (it == grids_.end() || column < 0 || column >= it->second.width || it->second.height <= 1) return;
    const int w = it->second.width;
    const int h = it->second.height;
    std::vector<int> rows(static_cast<std::size_t>(h));
    std::iota(rows.begin(), rows.end(), 0);
    if (native_wad16_) {
        struct SortRow { int index; const RValue* key; const DsManager* ds; int direction; };
        std::vector<SortRow> keys;
        keys.reserve(rows.size());
        for (const int row : rows) {
            keys.push_back({row, &it->second.cells[static_cast<std::size_t>(row) * static_cast<unsigned>(w) + static_cast<unsigned>(column)], this, ascending ? 1 : -1});
        }
        std::qsort(keys.data(), keys.size(), sizeof(SortRow), [](const void* lhs, const void* rhs) {
            const auto& a = *static_cast<const SortRow*>(lhs);
            const auto& b = *static_cast<const SortRow*>(rhs);
            const int cmp = a.ds->compare_native(*a.key, *b.key);
            return ((cmp > 0) - (cmp < 0)) * a.direction;
        });
        for (std::size_t i = 0; i < rows.size(); ++i) rows[i] = keys[i].index;
    } else {
        std::stable_sort(rows.begin(), rows.end(), [&](int ra, int rb) {
            const RValue& a = it->second.cells[static_cast<std::size_t>(ra) * static_cast<std::size_t>(w) + static_cast<std::size_t>(column)];
            const RValue& b = it->second.cells[static_cast<std::size_t>(rb) * static_cast<std::size_t>(w) + static_cast<std::size_t>(column)];
            return ascending ? value_less(a, b) : value_less(b, a);
        });
    }
    std::vector<RValue> next(it->second.cells.size());
    for (int ny = 0; ny < h; ++ny) {
        const int oy = rows[static_cast<std::size_t>(ny)];
        for (int x = 0; x < w; ++x) {
            next[static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                it->second.cells[static_cast<std::size_t>(oy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
        }
    }
    it->second.cells = std::move(next);
}

// ---------------------------------------------------------------------------
// ds_stack, ds_queue, ds_priority
// ---------------------------------------------------------------------------

std::int32_t DsManager::stack_create() {
    while (stacks_.contains(next_stack_id_)) ++next_stack_id_;
    const std::int32_t id = next_stack_id_++;
    stacks_[id] = DsStack{};
    return id;
}
void DsManager::stack_destroy(std::int32_t id) {
    if (stacks_.erase(id) && native_wad16_) next_stack_id_ = std::min(next_stack_id_, id);
}
void DsManager::stack_clear(std::int32_t id) { if (auto it = stacks_.find(id); it != stacks_.end()) it->second.items.clear(); }
bool DsManager::stack_empty(std::int32_t id) const noexcept { const auto it = stacks_.find(id); return it == stacks_.end() || it->second.items.empty(); }
std::int32_t DsManager::stack_size(std::int32_t id) const noexcept { const auto it = stacks_.find(id); return it != stacks_.end() ? static_cast<std::int32_t>(it->second.items.size()) : 0; }
void DsManager::stack_push(std::int32_t id, const RValue& val) { if (auto it = stacks_.find(id); it != stacks_.end()) it->second.items.push_back(val); }
RValue DsManager::stack_pop(std::int32_t id) {
    auto it = stacks_.find(id);
    if (it == stacks_.end() || it->second.items.empty()) return RValue::make_undefined();
    RValue v = std::move(it->second.items.back());
    it->second.items.pop_back();
    return v;
}
RValue DsManager::stack_top(std::int32_t id) const {
    const auto it = stacks_.find(id);
    return (it != stacks_.end() && !it->second.items.empty()) ? it->second.items.back() : RValue::make_undefined();
}
void DsManager::stack_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = stacks_.find(dst_id); const auto sit = stacks_.find(src_id);
    if (dit != stacks_.end() && sit != stacks_.end() && dst_id != src_id) dit->second = sit->second;
}

std::int32_t DsManager::queue_create() {
    while (queues_.contains(next_queue_id_)) ++next_queue_id_;
    const std::int32_t id = next_queue_id_++;
    queues_[id] = DsQueue{};
    return id;
}
void DsManager::queue_destroy(std::int32_t id) {
    if (queues_.erase(id) && native_wad16_) next_queue_id_ = std::min(next_queue_id_, id);
}
void DsManager::queue_clear(std::int32_t id) {
    if (auto it = queues_.find(id); it != queues_.end()) it->second = {};
}
bool DsManager::queue_empty(std::int32_t id) const noexcept {
    return queue_size(id) == 0;
}
std::int32_t DsManager::queue_size(std::int32_t id) const noexcept {
    const auto it = queues_.find(id);
    return it == queues_.end() ? 0 : static_cast<std::int32_t>(it->second.tail_idx - it->second.head_idx);
}
void DsManager::queue_enqueue(std::int32_t id, const RValue& val) {
    auto it = queues_.find(id);
    if (it == queues_.end()) return;
    auto& q = it->second;
    if (q.tail_idx == q.items.size()) {
        if (!native_wad16_) {
            q.items.push_back(val);
            ++q.tail_idx;
            return;
        }
        q.items.resize(q.tail_idx + 16, RValue::make_real(0));
    }
    q.items[q.tail_idx++] = val;
}
RValue DsManager::queue_dequeue(std::int32_t id) {
    auto it = queues_.find(id);
    if (it == queues_.end()) return RValue::make_undefined();
    auto& q = it->second;
    if (q.head_idx == q.tail_idx) return RValue::make_undefined();
    const auto head = q.head_idx++;
    if (native_wad16_) {
        // WAD 16 serializes the whole allocation, including consumed and unused slots.
        RValue result = q.items[head];
        if (head >= 16 && head >= q.tail_idx / 2) {
            q.tail_idx -= q.head_idx;
            for (std::size_t i = 0; i < q.tail_idx; ++i) q.items[i] = q.items[q.head_idx + i];
            q.head_idx = 0;
        }
        return result;
    }
    RValue result = std::move(q.items[head]);
    if (q.head_idx >= 64 && q.head_idx * 2 >= q.tail_idx) {
        q.items.erase(q.items.begin(), q.items.begin() + static_cast<std::ptrdiff_t>(q.head_idx));
        q.tail_idx -= q.head_idx;
        q.head_idx = 0;
    }
    return result;
}
RValue DsManager::queue_head(std::int32_t id) const {
    const auto it = queues_.find(id);
    return it != queues_.end() && it->second.head_idx < it->second.tail_idx
        ? it->second.items[it->second.head_idx] : RValue::make_undefined();
}
RValue DsManager::queue_tail(std::int32_t id) const {
    const auto it = queues_.find(id);
    return it != queues_.end() && it->second.head_idx < it->second.tail_idx
        ? it->second.items[it->second.tail_idx - 1] : RValue::make_undefined();
}
void DsManager::queue_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = queues_.find(dst_id); const auto sit = queues_.find(src_id);
    if (dit != queues_.end() && sit != queues_.end() && dst_id != src_id) dit->second = sit->second;
}

std::int32_t DsManager::priority_create() {
    while (priorities_.contains(next_priority_id_)) ++next_priority_id_;
    const std::int32_t id = next_priority_id_++;
    priorities_[id] = DsPriority{};
    return id;
}
void DsManager::priority_destroy(std::int32_t id) {
    if (priorities_.erase(id) && native_wad16_) next_priority_id_ = std::min(next_priority_id_, id);
}
void DsManager::priority_clear(std::int32_t id) { if (auto it = priorities_.find(id); it != priorities_.end()) it->second.items.clear(); }
bool DsManager::priority_empty(std::int32_t id) const noexcept { const auto it = priorities_.find(id); return it == priorities_.end() || it->second.items.empty(); }
std::int32_t DsManager::priority_size(std::int32_t id) const noexcept { const auto it = priorities_.find(id); return it != priorities_.end() ? static_cast<std::int32_t>(it->second.items.size()) : 0; }
void DsManager::priority_add(std::int32_t id, const RValue& val, const RValue& prio) {
    if (auto it = priorities_.find(id); it != priorities_.end()) it->second.items.push_back({val, prio});
}
void DsManager::priority_change_priority(std::int32_t id, const RValue& val, const RValue& prio) {
    auto it = priorities_.find(id);
    if (it == priorities_.end()) return;
    for (auto& e : it->second.items) {
        if (values_equal(e.value, val)) { e.priority = prio; return; }
    }
}
void DsManager::priority_delete_value(std::int32_t id, const RValue& val) {
    auto it = priorities_.find(id);
    if (it == priorities_.end()) return;
    for (auto vit = it->second.items.begin(); vit != it->second.items.end(); ++vit) {
        if (values_equal(vit->value, val)) {
            if (native_wad16_) std::iter_swap(vit, std::prev(it->second.items.end()));
            it->second.items.erase(native_wad16_ ? std::prev(it->second.items.end()) : vit);
            return;
        }
    }
}
template<class Items>
auto DsManager::priority_extreme(Items& items, bool maximum) const {
    auto best = items.begin();
    for (auto next = std::next(best); next != items.end(); ++next) {
        const auto& a = next->priority;
        const auto& b = best->priority;
        const bool better = native_wad16_
            ? (maximum ? compare_native(a, b) > 0 : compare_native(a, b) < 0)
            : (maximum ? value_less(b, a) : value_less(a, b));
        if (better) best = next;
    }
    return best;
}
RValue DsManager::priority_find_min(std::int32_t id) const {
    const auto it = priorities_.find(id);
    if (it == priorities_.end() || it->second.items.empty()) return RValue::make_undefined();
    const auto best = priority_extreme(it->second.items, false);
    return best->value;
}
RValue DsManager::priority_delete_min(std::int32_t id) {
    auto it = priorities_.find(id);
    if (it == priorities_.end()) return RValue::make_undefined();
    if (it->second.items.empty()) return native_wad16_ ? RValue::make_real(0) : RValue::make_undefined();
    auto best = priority_extreme(it->second.items, false);
    if (native_wad16_) {
        std::iter_swap(best, std::prev(it->second.items.end()));
        best = std::prev(it->second.items.end());
    }
    RValue out = std::move(best->value);
    it->second.items.erase(best);
    return out;
}
RValue DsManager::priority_find_max(std::int32_t id) const {
    const auto it = priorities_.find(id);
    if (it == priorities_.end() || it->second.items.empty()) return RValue::make_undefined();
    const auto best = priority_extreme(it->second.items, true);
    return best->value;
}
RValue DsManager::priority_delete_max(std::int32_t id) {
    auto it = priorities_.find(id);
    if (it == priorities_.end()) return RValue::make_undefined();
    if (it->second.items.empty()) return native_wad16_ ? RValue::make_real(0) : RValue::make_undefined();
    auto best = priority_extreme(it->second.items, true);
    if (native_wad16_) {
        std::iter_swap(best, std::prev(it->second.items.end()));
        best = std::prev(it->second.items.end());
    }
    RValue out = std::move(best->value);
    it->second.items.erase(best);
    return out;
}
RValue DsManager::priority_find_priority(std::int32_t id, const RValue& val) const {
    const auto it = priorities_.find(id);
    if (it == priorities_.end()) return RValue::make_undefined();
    for (const auto& e : it->second.items) {
        if (values_equal(e.value, val)) return e.priority;
    }
    return RValue::make_undefined();
}
void DsManager::priority_copy(std::int32_t dst_id, std::int32_t src_id) {
    auto dit = priorities_.find(dst_id); const auto sit = priorities_.find(src_id);
    if (dit != priorities_.end() && sit != priorities_.end() && dst_id != src_id) dit->second = sit->second;
}

} // namespace gms
