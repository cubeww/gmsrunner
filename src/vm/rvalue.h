#pragma once

#include "vm/instruction.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gms {

class GcHeap;
class YYObjectBase;
class MethodObject;

// Typed asset reference kinds matching GameMaker 2023+ PushRef high-byte tags.
enum class AssetRefType : std::uint8_t {
    Object = 0,
    Sprite = 1,
    Sound = 2,
    Room = 3,
    Tileset = 4,
    Path = 5,
    Script = 6,
    Font = 7,
    Timeline = 8,
    Shader = 10,
    Sequence = 11,
    AnimCurve = 12,
    ParticleSystem = 13,
    Instance = 14,
    RoomInstance = 15,
    Function = 16,
};

enum class ValueKind : std::uint8_t {
    Real = 0,
    String = 1,
    Array = 2,
    Ptr = 3,
    Undefined = 5,
    Object = 6,
    Int32 = 7,
    Int64 = 10,
    Bool = 13,
    Ref = 15,
    Method = 16,
    Unset = 0xFF,
};

struct RefString {
    std::uint32_t ref_count = 0;
    std::string text;

    static RefString* create(std::string_view sv);
    static RefString* create(std::string s);
    void add_ref() noexcept { ++ref_count; }
    void release() noexcept;
};

struct RValue;

struct RefArray {
    static constexpr std::size_t kNotInWorklist = static_cast<std::size_t>(-1);

    GcHeap* heap = nullptr;
    std::size_t gc_index = 0;
    std::size_t gc_worklist_idx = kNotInWorklist;
    std::uint32_t ref_count = 0;
    std::uint32_t gc_mark_epoch = 0;
    std::uint8_t gc_gen = 0;
    bool gc_releasing = false;
    bool is_legacy_2d = false;
    std::int64_t owner_id = 0;
    std::vector<RValue> elements;

    void add_ref() noexcept { ++ref_count; }
    void release() noexcept;

    std::size_t length() const noexcept;
    const RValue& get(std::size_t index) const noexcept;
    void set(std::size_t index, RValue value);
    void resize(std::size_t new_size);
};

// Portable 16-byte GameMaker runtime value (identical layout on 32-bit WASM and 64-bit native).
struct RValue {
    union Payload {
        double f64;
        std::int32_t i32;
        std::int64_t i64;
        std::uint64_t u64;
        RefString* str;
        RefArray* arr;
        YYObjectBase* obj;
        void* ptr;

        constexpr Payload() noexcept : u64(0) {}
    } v{};

    std::uint32_t flags = 0;
    ValueKind kind = ValueKind::Undefined;
    std::uint8_t pad[3]{};

    RValue() noexcept = default;
    RValue(const RValue& other) noexcept;
    RValue(RValue&& other) noexcept;
    RValue& operator=(const RValue& other) noexcept;
    RValue& operator=(RValue&& other) noexcept;
    ~RValue() noexcept;

    // Factories
    static RValue make_undefined() noexcept;
    static RValue make_unset() noexcept;
    static RValue make_real(double val) noexcept;
    static RValue make_int32(std::int32_t val) noexcept;
    static RValue make_int64(std::int64_t val) noexcept;
    static RValue make_bool(bool val) noexcept;
    static RValue make_ptr(void* p) noexcept;
    static RValue make_string(std::string_view sv);
    static RValue make_string(const char* s) { return make_string(std::string_view(s != nullptr ? s : "")); }
    static RValue make_string(std::string&& s);
    static RValue make_string_ref(RefString* s) noexcept;
    static RValue make_array(RefArray* arr) noexcept;
    static RValue make_object(YYObjectBase* obj) noexcept;
    static RValue make_method(MethodObject* method) noexcept;
    static RValue make_ref(AssetRefType type, std::int32_t index) noexcept;

    // Queries
    bool is_undefined() const noexcept { return kind == ValueKind::Undefined || kind == ValueKind::Unset; }
    bool is_nullish() const noexcept { return is_undefined() || (kind == ValueKind::Ptr && v.ptr == nullptr); }
    bool is_numeric() const noexcept {
        return kind == ValueKind::Real || kind == ValueKind::Int32 ||
               kind == ValueKind::Int64 || kind == ValueKind::Bool;
    }
    bool is_string() const noexcept { return kind == ValueKind::String && v.str != nullptr; }
    bool is_array() const noexcept { return kind == ValueKind::Array && v.arr != nullptr; }
    bool is_object() const noexcept { return kind == ValueKind::Object && v.obj != nullptr; }
    bool is_method() const noexcept { return kind == ValueKind::Method && v.obj != nullptr; }
    bool is_ref() const noexcept { return kind == ValueKind::Ref; }

    AssetRefType ref_type() const noexcept {
        return static_cast<AssetRefType>((v.u64 >> 32u) & 0xFFu);
    }
    std::int32_t ref_index() const noexcept {
        return static_cast<std::int32_t>(v.u64 & 0xFFFFFFFFu);
    }

    // GameMaker semantic conversions
    bool as_bool() const noexcept;
    double as_real() const noexcept;
    std::int32_t as_int32() const noexcept;
    std::int64_t as_int64() const noexcept;
    std::string_view as_string_view() const noexcept;
    std::string to_gml_string() const;
    const char* gml_typeof() const noexcept;

private:
    void retain() noexcept;
    void reset() noexcept;
};

static_assert(sizeof(RValue) == 16, "RValue must remain exactly 16 bytes on all targets");

inline std::size_t RefArray::length() const noexcept {
    return elements.size();
}

// GameMaker comparison with configurable epsilon (default 1e-5).
inline constexpr double kDefaultMathEpsilon = 1e-5;

bool rvalue_compare(const RValue& lhs, const RValue& rhs, VmCmpOp op, double epsilon = kDefaultMathEpsilon) noexcept;

} // namespace gms
