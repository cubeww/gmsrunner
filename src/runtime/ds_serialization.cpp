#include "runtime/ds_manager.h"

#include "vm/vm.h"

#include <bit>
#include <span>
#include <utility>

namespace gms {

namespace {

constexpr char kHex[] = "0123456789ABCDEF";
constexpr unsigned kMaxArrayDepth = 256;

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void append_byte(std::string& hex, std::uint8_t byte) {
    hex.push_back(kHex[byte >> 4u]);
    hex.push_back(kHex[byte & 15u]);
}

struct DsWriter {
    unsigned version;
    bool fixed_values;
    std::string hex;
    bool valid = true;

    void word(std::uint32_t n) {
        for (unsigned i = 0; i < 4; ++i) append_byte(hex, static_cast<std::uint8_t>(n >> (8u * i)));
    }

    void wide(std::uint64_t n) {
        word(static_cast<std::uint32_t>(n));
        word(static_cast<std::uint32_t>(n >> 32u));
    }

    void string(std::string_view s) {
        word(static_cast<std::uint32_t>(s.size()));
        for (unsigned char c : s) append_byte(hex, c);
    }

    void values(std::span<const RValue> items, unsigned depth = 0) {
        for (const auto& item : items) {
            value(item, depth);
            if (!valid) return;
        }
    }

    void value(const RValue& v, unsigned depth = 0) {
        if (depth > kMaxArrayDepth) { valid = false; return; }
        ValueKind kind = v.kind;
        if (fixed_values) {
            // WAD 8–13 stores both payloads for every real/string record.
            word(v.is_string() ? 1u : 0u);
            wide(std::bit_cast<std::uint64_t>(v.is_string() ? 0.0 : v.as_real()));
            string(v.is_string() ? v.as_string_view() : std::string_view{});
            return;
        }
        // Early runners implement numeric payloads only for VALUE_REAL.
        if (version == 1 && v.is_numeric()) kind = ValueKind::Real;
        if (kind == ValueKind::Unset || kind == ValueKind::Object || kind == ValueKind::Method ||
            (version == 1 && kind == ValueKind::Ptr) || (version != 3 && kind == ValueKind::Ref)) {
            kind = ValueKind::Undefined;
        }
        word(static_cast<std::uint32_t>(kind));
        switch (kind) {
            case ValueKind::Real:
            case ValueKind::Bool: wide(std::bit_cast<std::uint64_t>(v.as_real())); break;
            case ValueKind::Int32: word(static_cast<std::uint32_t>(v.v.i32)); break;
            case ValueKind::Int64: wide(static_cast<std::uint64_t>(v.v.i64)); break;
            case ValueKind::Ref: wide(v.v.u64); break;
            case ValueKind::Ptr: wide(reinterpret_cast<std::uintptr_t>(v.v.ptr)); break;
            case ValueKind::String: string(v.as_string_view()); break;
            case ValueKind::Array: {
                const RefArray* arr = v.v.arr;
                if (!arr) { word(0); break; }
                if (version < 3 && arr->is_legacy_2d) {
                    word(static_cast<std::uint32_t>(arr->elements.size()));
                    for (const auto& row : arr->elements) {
                        if (!row.is_array()) { word(0); continue; }
                        word(static_cast<std::uint32_t>(row.v.arr->length()));
                        values(row.v.arr->elements, depth + 1);
                        if (!valid) break;
                    }
                } else {
                    if (version < 3) word(1);
                    word(static_cast<std::uint32_t>(arr->length()));
                    values(arr->elements, depth + 1);
                }
                break;
            }
            default: break;
        }
    }

    void marked_value(const RValue& v, DsNestedTag tag) {
        if (tag == DsNestedTag::None) {
            value(v);
        } else {
            // WriteValue emits the full type word and has no payload case for DS ownership flags.
            const auto flag = tag == DsNestedTag::Map ? 0x80000000u : 0x40000000u;
            word(flag | static_cast<std::uint32_t>(v.kind));
        }
    }

    std::string finish() { return valid ? std::move(hex) : std::string{}; }
};

// Decode directly from the hex string. A failed read leaves the live container intact.
struct DsReader {
    std::string_view hex;
    Vm* vm;
    unsigned runner_version = 0;
    unsigned version = 0;
    bool fixed_values = false;

    bool byte(std::uint8_t& result) {
        if (hex.size() < 2) return false;
        const int hi = hex_digit(hex[0]), lo = hex_digit(hex[1]);
        if (hi < 0 || lo < 0) return false;
        result = static_cast<std::uint8_t>(hi * 16 + lo);
        hex.remove_prefix(2);
        return true;
    }

    bool word(std::uint32_t& n) {
        n = 0;
        for (unsigned i = 0; i < 4; ++i) {
            std::uint8_t b;
            if (!byte(b)) return false;
            n |= static_cast<std::uint32_t>(b) << (8u * i);
        }
        return true;
    }

    bool wide(std::uint64_t& n) {
        std::uint32_t lo, hi;
        if (!word(lo) || !word(hi)) return false;
        n = (static_cast<std::uint64_t>(hi) << 32u) | lo;
        return true;
    }

    bool string(RValue& v) {
        std::uint32_t len;
        if (!word(len) || len > hex.size() / 2u) return false;
        std::string str(len, '\0');
        for (char& c : str) {
            std::uint8_t b;
            if (!byte(b)) return false;
            c = static_cast<char>(b);
        }
        v = RValue::make_string(std::move(str));
        return true;
    }

    bool header(unsigned base, bool legacy) {
        std::uint32_t id;
        if (!word(id)) return false;
        if (id <= base || id > base + runner_version) return false;
        version = id - base;
        fixed_values = legacy;
        return true;
    }

    bool count(std::uint32_t& n) {
        return word(n) && n <= hex.size() / 8u;
    }

    RValue array() const {
        return RValue::make_array(vm ? vm->heap().alloc_array() : new RefArray());
    }

    bool values(std::vector<RValue>& target, std::uint32_t n, unsigned depth = 0) {
        if (n > hex.size() / 8u) return false;
        target.resize(n);
        for (RValue& item : target) if (!value(item, depth)) return false;
        return true;
    }

    bool value(RValue& v, unsigned depth = 0, DsNestedTag* nested = nullptr) {
        std::uint32_t tag;
        if (depth > kMaxArrayDepth || !word(tag)) return false;
        std::uint64_t bits = 0;
        if (fixed_values) {
            RValue str;
            if (!wide(bits) || !string(str)) return false;
            const auto wad = vm ? vm->game_data().profile.wad_version : 0;
            if (tag == 1u || wad >= 15) {
                // WAD 15+ legacy import assigns the string last, even for a real.
                v = std::move(str);
            } else {
                // The WAD 14 x86 reader writes the empty string's null pointer
                // over the low word of the real, retaining the numeric type.
                if (wad == 14) bits &= 0xffffffff00000000ULL;
                v = RValue::make_real(std::bit_cast<double>(bits));
            }
            return true;
        }
        if (version == 1 && nested && (tag == 0x40000000u || tag == 0x80000000u)) {
            // These records contain only the flagged real type. The legacy
            // reader leaves the handle at zero and retains its ownership flag.
            *nested = tag == 0x40000000u ? DsNestedTag::List : DsNestedTag::Map;
            v = RValue::make_real(0);
            return true;
        }
        if (version == 2 && (tag & 0xc0000000u) != 0) {
            // The reader consumes the unsupported marked type as undefined.
            v = RValue::make_undefined();
            return true;
        }
        switch (tag) {
            case 0:
                if (!wide(bits)) return false;
                v = RValue::make_real(std::bit_cast<double>(bits));
                return true;
            case 1: return string(v);
            case 2: {
                std::uint32_t n;
                if (!count(n)) return false;
                v = array();
                if (version == 3) return values(v.v.arr->elements, n, depth + 1);
                // Older versions store rows, even for a one-dimensional GML array.
                if (n == 1 && (version == 2 || runner_version < 3)) {
                    std::uint32_t len;
                    return count(len) && values(v.v.arr->elements, len, depth + 1);
                }
                v.v.arr->is_legacy_2d = runner_version < 3 && n > 1;
                for (std::uint32_t i = 0; i < n; ++i) {
                    std::uint32_t len;
                    auto row = array();
                    if (!count(len) || !values(row.v.arr->elements, len, depth + 1)) return false;
                    v.v.arr->elements.push_back(std::move(row));
                }
                return true;
            }
            case 3:
                if (version >= 2 && !wide(bits)) return false;
                v = RValue::make_ptr(reinterpret_cast<void*>(static_cast<std::uintptr_t>(bits)));
                return true;
            case 5: v = RValue::make_undefined(); return true;
            case 7: {
                std::uint32_t n = 0;
                if (version >= 2 && !word(n)) return false;
                v = RValue::make_int32(std::bit_cast<std::int32_t>(n));
                return true;
            }
            case 10:
                if (version >= 2 && !wide(bits)) return false;
                v = RValue::make_int64(std::bit_cast<std::int64_t>(bits));
                return true;
            case 13:
                if (version >= 2 && !wide(bits)) return false;
                v = RValue::make_bool(std::bit_cast<double>(bits) != 0.0);
                return true;
            case 15:
                if (version != 3 || !wide(bits)) return false;
                v = RValue::make_ref(static_cast<AssetRefType>(bits >> 32u), static_cast<std::int32_t>(bits));
                return true;
            default: return false;
        }
    }
};

// Before WAD 16 maps used flags:key:value records. Numbers are IEEE doubles
// in big-endian hex, with trailing zero bytes elided (zero is an empty field).
void append_map_field(std::string& out, const RValue& v) {
    if (v.is_string()) {
        for (unsigned char c : v.as_string_view()) append_byte(out, c);
    } else {
        auto bits = std::bit_cast<std::uint64_t>(v.as_real());
        while (bits) {
            append_byte(out, static_cast<std::uint8_t>(bits >> 56u));
            bits <<= 8u;
        }
    }
}

bool read_map_field(std::string_view field, bool is_string, RValue& result) {
    DsReader r{field, nullptr};
    if (is_string) {
        std::string text;
        while (!r.hex.empty()) {
            std::uint8_t b;
            if (!r.byte(b)) return false;
            text.push_back(static_cast<char>(b));
        }
        result = RValue::make_string(std::move(text));
        return true;
    }
    if (field.size() > 16) return false;
    std::uint64_t bits = 0;
    unsigned shift = 56;
    while (!r.hex.empty()) {
        std::uint8_t b;
        if (!r.byte(b)) return false;
        bits |= static_cast<std::uint64_t>(b) << shift;
        shift -= 8;
    }
    result = RValue::make_real(std::bit_cast<double>(bits));
    return true;
}

bool read_old_map(std::string_view text, DsMap& map) {
    while (!text.empty()) {
        if (text.size() < 3 || text[0] < '0' || text[0] > '3' || text[1] != ':') return false;
        const unsigned flags = static_cast<unsigned>(text[0] - '0');
        text.remove_prefix(2);
        const auto colon = text.find(':');
        if (colon == text.npos) return false;
        RValue key, value;
        if (!read_map_field(text.substr(0, colon), (flags & 1u) != 0, key)) return false;
        text.remove_prefix(colon + 1);
        const auto comma = text.find(',');
        if (!read_map_field(text.substr(0, comma), (flags & 2u) != 0, value)) return false;
        map.insert(key, value, false);
        if (comma == text.npos) break;
        text.remove_prefix(comma + 1);
    }
    return true;
}

} // namespace

void DsManager::configure_serialization(Vm& vm) {
    vm_ = &vm;
    const FormatProfile& profile = vm.game_data().profile;
    asset_era_ = profile.asset_era;
    native_wad16_ = profile.wad_version == 16 && !profile.is_gms2;
    precision_ = native_wad16_ ? 1e-8 : 0.00001;
    stream_version_ = profile.wad_version <= 15 ? 1u : profile.asset_era < AssetEra::GMS2_3 ? 2u : 3u;
    fixed_legacy_values_ = profile.wad_version <= 13;
}

std::string DsManager::list_write(std::int32_t id) const {
    const auto it = lists_.find(id);
    if (it == lists_.end()) return {};
    DsWriter w{stream_version_, fixed_legacy_values_, {}};
    w.word(300 + stream_version_);
    w.word(static_cast<std::uint32_t>(it->second.items.size()));
    if (native_wad16_ || (stream_version_ == 1 && !fixed_legacy_values_)) {
        for (std::size_t i = 0; i < it->second.items.size(); ++i) {
            w.marked_value(it->second.items[i], it->second.tags[i]);
        }
    } else {
        w.values(it->second.items);
    }
    return w.finish();
}

bool DsManager::list_read(std::int32_t id, std::string_view hex, bool legacy) {
    DsReader r{hex, vm_, stream_version_};
    std::uint32_t n;
    DsList list;
    if (!lists_.contains(id) || !r.header(300, legacy || fixed_legacy_values_) || !r.count(n)) return false;
    list.items.resize(n);
    list.tags.resize(n, DsNestedTag::None);
    for (std::size_t i = 0; i < n; ++i) {
        if (!r.value(list.items[i], 0, &list.tags[i])) return false;
    }
    if (!r.hex.empty()) return false;
    list_clear(id);
    lists_.at(id) = std::move(list);
    return true;
}

std::string DsManager::map_write(std::int32_t id) const {
    const auto it = maps_.find(id);
    if (it == maps_.end()) return {};
    if (stream_version_ == 1) {
        std::string text;
        it->second.for_each_entry([&](const RValue& k, const RValue& value) {
            if (!text.empty()) text.push_back(',');
            text.push_back(static_cast<char>('0' + k.is_string() + 2 * value.is_string()));
            text.push_back(':');
            append_map_field(text, k);
            text.push_back(':');
            append_map_field(text, value);
        });
        return text;
    }
    DsWriter w{stream_version_, false, {}};
    w.word(400 + stream_version_);
    w.word(static_cast<std::uint32_t>(it->second.entries.size()));
    it->second.for_each_entry([&](const RValue& k, const RValue& v) {
        w.value(k);
        const auto tag = it->second.tags.find(k);
        w.marked_value(v, native_wad16_ && tag != it->second.tags.end() ? tag->second : DsNestedTag::None);
    });
    return w.finish();
}

bool DsManager::map_read(std::int32_t id, std::string_view hex, bool legacy) {
    if (!maps_.contains(id)) return false;
    DsMap map(maps_.at(id).bucket_count);
    if (hex.empty() || (hex.size() > 1 && hex[1] == ':')) {
        if (!read_old_map(hex, map)) return false;
    } else {
        if (stream_version_ == 1) return false;
        DsReader r{hex, vm_, stream_version_};
        std::uint32_t n;
        if (!r.header(400, legacy) || !r.count(n)) return false;
        for (std::uint32_t i = 0; i < n; ++i) {
            RValue key, value;
            if (!r.value(key) || !r.value(value)) return false;
            map.insert(key, value, false);
        }
        if (!r.hex.empty()) return false;
    }
    map_clear(id);
    maps_.at(id) = std::move(map);
    return true;
}

std::string DsManager::grid_write(std::int32_t id) const {
    const auto it = grids_.find(id);
    if (it == grids_.end()) return {};
    const auto& grid = it->second;
    DsWriter w{stream_version_, fixed_legacy_values_, {}};
    w.word(600 + stream_version_);
    w.word(static_cast<std::uint32_t>(grid.width));
    w.word(static_cast<std::uint32_t>(grid.height));
    if (grid.cells.empty()) return w.finish();
    for (int x = 0; x < grid.width; ++x) {
        for (int y = 0; y < grid.height; ++y) {
            w.value(grid.cells[static_cast<std::size_t>(y) * grid.width + x]);
        }
    }
    return w.finish();
}

bool DsManager::grid_read(std::int32_t id, std::string_view hex, bool legacy) {
    auto it = grids_.find(id);
    DsReader r{hex, vm_, stream_version_};
    std::uint32_t w, h;
    if (it == grids_.end() || !r.header(600, legacy || fixed_legacy_values_) || !r.word(w) || !r.word(h) ||
        w > INT32_MAX || h > INT32_MAX || static_cast<std::uint64_t>(w) * h > r.hex.size() / 8u) return false;
    DsGrid grid{static_cast<int>(w), static_cast<int>(h), {}};
    grid.cells.resize(static_cast<std::size_t>(w) * h);
    if (h != 0) {
        for (unsigned x = 0; x < w; ++x) {
            for (unsigned y = 0; y < h; ++y) {
                if (!r.value(grid.cells[static_cast<std::size_t>(y) * w + x])) return false;
            }
        }
    }
    if (!r.hex.empty()) return false;
    it->second = std::move(grid);
    return true;
}

std::string DsManager::stack_write(std::int32_t id) const {
    const auto it = stacks_.find(id);
    if (it == stacks_.end()) return {};
    DsWriter w{stream_version_, fixed_legacy_values_, {}};
    w.word(100 + stream_version_);
    w.word(static_cast<std::uint32_t>(it->second.items.size()));
    w.values(it->second.items);
    return w.finish();
}

bool DsManager::stack_read(std::int32_t id, std::string_view hex, bool legacy) {
    auto it = stacks_.find(id);
    DsReader r{hex, vm_, stream_version_};
    std::uint32_t n;
    DsStack stack;
    if (it == stacks_.end() || !r.header(100, legacy || fixed_legacy_values_) || !r.count(n) ||
        !r.values(stack.items, n) || !r.hex.empty()) return false;
    it->second = std::move(stack);
    return true;
}

std::string DsManager::queue_write(std::int32_t id) const {
    const auto it = queues_.find(id);
    if (it == queues_.end()) return {};
    const auto& queue = it->second;
    DsWriter w{stream_version_, fixed_legacy_values_, {}};
    w.word(200 + stream_version_);
    w.word(static_cast<std::uint32_t>(queue.tail_idx));
    w.word(static_cast<std::uint32_t>(queue.head_idx));
    w.word(static_cast<std::uint32_t>(queue.items.size()));
    w.values(queue.items);
    return w.finish();
}

bool DsManager::queue_read(std::int32_t id, std::string_view hex, bool legacy) {
    auto it = queues_.find(id);
    DsReader r{hex, vm_, stream_version_};
    std::uint32_t end, begin = 0, capacity;
    if (it == queues_.end() || !r.header(200, legacy || fixed_legacy_values_) || !r.word(end)) return false;
    if (!r.word(begin) || !r.word(capacity)) return false;
    if (begin > end || end > capacity || capacity > r.hex.size() / 8u) return false;
    DsQueue queue;
    if (!r.values(queue.items, capacity) || !r.hex.empty()) return false;
    queue.head_idx = begin;
    queue.tail_idx = end;
    it->second = std::move(queue);
    return true;
}

std::string DsManager::priority_write(std::int32_t id) const {
    const auto it = priorities_.find(id);
    if (it == priorities_.end()) return {};
    DsWriter w{stream_version_, fixed_legacy_values_, {}};
    w.word(500 + stream_version_);
    w.word(static_cast<std::uint32_t>(it->second.items.size()));
    for (const auto& item : it->second.items) w.value(item.priority);
    for (const auto& item : it->second.items) w.value(item.value);
    return w.finish();
}

bool DsManager::priority_read(std::int32_t id, std::string_view hex, bool legacy) {
    auto it = priorities_.find(id);
    DsReader r{hex, vm_, stream_version_};
    std::uint32_t n;
    if (it == priorities_.end() || !r.header(500, legacy || fixed_legacy_values_) || !r.count(n) ||
        n > r.hex.size() / 16u) return false;
    DsPriority priority;
    priority.items.resize(n);
    for (auto& item : priority.items) if (!r.value(item.priority)) return false;
    for (auto& item : priority.items) if (!r.value(item.value)) return false;
    if (!r.hex.empty()) return false;
    it->second = std::move(priority);
    return true;
}

} // namespace gms
