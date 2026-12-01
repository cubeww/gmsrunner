#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gms {

enum class VmDataType : std::uint8_t {
    Double = 0,
    Float = 1,
    Int32 = 2,
    Int64 = 3,
    Bool = 4,
    Variable = 5,
    String = 6,
    Instance = 7,
    Delete = 8,
    Undefined = 9,
    Uint32 = 10,
    Int16 = 15,
};

enum class VmCmpOp : std::uint8_t {
    None = 0,
    Lt = 1,
    Le = 2,
    Eq = 3,
    Ne = 4,
    Ge = 5,
    Gt = 6,
};

// High-byte reference flags stored in variable reference words (top 5 bits of u32 operand).
enum class VmVarRefType : std::uint8_t {
    Array = 0x00,
    ArrayPushAF = 0x10, // GMS 2.3+ multi-dim array read before PushAF
    StackTop = 0x80,
    ArrayPopAF = 0x90,  // GMS 2.3+ multi-dim array write before PopAF / PushAC
    Normal = 0xA0,
    RoomInstance = 0xE0,
};

enum class VmOp : std::uint8_t {
    Nop = 0,

    // Conversions & arithmetic / bitwise / unary
    Conv,
    Mul,
    Div,
    Rem,
    Mod,
    Add,
    Sub,
    And,
    Or,
    Xor,
    Neg,
    Not,
    Shl,
    Shr,
    Cmp,

    // Stack & variable access
    PushImmInt16,
    PushImmInt32,
    PushImmInt64,
    PushImmFloat,
    PushImmDouble,
    PushImmBool,
    PushImmString,
    PushFuncRef,    // GMS 2.3+ PUSH.i patched by FUNC (pushes function/script reference)
    PushVarHash,    // GMS 2.3+ PUSH.i patched by VARI (compile-time variable_get_hash)
    PushVar,        // Generic PUSH.v (self/other/global/object/stacktop/array)
    PushLocal,      // WAD 15+ PUSHLOC
    PushGlobal,     // WAD 15+ PUSHGLB
    PushBuiltin,    // WAD 15+ PUSHBLTN
    PopVar,         // POP into variable/array/stacktop
    PopSwap,        // POP.e swap mode
    Dup,            // Duplicate (aux + 1) units of type1 from the top of the stack
    DupSwap,        // WAD 15+ DUP swap mode
    PopZ,           // Discard top of stack

    // Control flow & environment
    Branch,
    BranchTrue,
    BranchFalse,
    PushEnv,
    PopEnv,
    PopEnvDrop,     // break out of `with` loop (0xF00000 sentinel)
    Call,           // Direct call to linked FuncId
    CallV,          // Dynamic call via function/method value on stack
    Ret,
    Exit,

    // Extended BREAK sub-opcodes (WAD 17 / GMS 2.3+)
    Break,          // Generic debug break / unknown signal
    ChkIndex,       // 0xFFFF (-1)
    PushAF,         // 0xFFFE (-2)
    PopAF,          // 0xFFFD (-3)
    PushAC,         // 0xFFFC (-4)
    SetOwner,       // 0xFFFB (-5)
    IsStaticOK,     // 0xFFFA (-6)
    SetStatic,      // 0xFFF9 (-7)
    SaveARef,       // 0xFFF8 (-8)
    RestoreARef,    // 0xFFF7 (-9)
    IsNullish,      // 0xFFF6 (-10)
    PushRef,        // 0xFFF5 (-11) — 32-bit typed asset reference
};

struct VmInstruction {
    VmOp op = VmOp::Nop;
    VmDataType type1 = VmDataType::Variable;
    VmDataType type2 = VmDataType::Variable;
    std::uint8_t extra = 0;         // CmpOp for Cmp, ref_type high byte for Var ops, below count for DupSwap
    std::int16_t inst_type = 0;     // Instance scope (-1 self, -2 other, -3 all, -4 noone, -5 global, -6 builtin, -7 local, -9 stacktop, -15 arg, -16 static, >=0 obj_id) or int16 imm / argc
    std::uint16_t aux = 0;          // Dup count minus one, top count for DupSwap, size for PopSwap, argc for Call/CallV
    std::uint32_t raw_offset = 0;   // Byte offset within parent bytecode blob (for disassembly/debug)

    union {
        std::int32_t i32;
        std::uint32_t u32;          // Target IP for branches, FuncId for Call/PushFuncRef, VarId for Var ops, StringId for PushImmString
        std::int64_t i64;
        float f32;
        double f64;
    } imm{};
};

struct LinkedBlob {
    std::size_t file_offset = 0;
    std::size_t byte_length = 0;
    std::vector<VmInstruction> instructions;
};

constexpr std::uint16_t kInvalidLocalSlot = 0xFFFFu;
constexpr std::uint32_t kInvalidVarNameId = 0xFFFFFFFFu;

struct LinkedCodeEntry {
    std::string name;
    std::uint32_t blob_index = 0;
    std::uint32_t entry_ip = 0;     // Start instruction index within LinkedBlob
    std::uint32_t end_ip = 0;       // End instruction index within LinkedBlob
    std::uint16_t locals_count = 0;
    std::uint16_t args_count = 0;
    std::uint8_t flags = 0;
    std::vector<std::string> local_names;      // From LOCL chunk (reflection/disassembly)
    std::uint16_t local_slot_count = 0;        // Compact per-code-entry numeric local slots
    std::vector<std::string> local_slot_names; // Slot index -> variable name (diagnostics/reflection)
};

struct LinkedVarSymbol {
    std::string name;
    std::int32_t instance_type = 0;
    std::int32_t var_id = -1;
    std::uint32_t occurrences = 0;
    std::int32_t builtin_var_id = -1;            // Bound by VM/Runtime to builtin_vars_ table
    std::uint32_t name_id = kInvalidVarNameId;   // Interned numeric ID in GcHeap::var_names()
    std::int8_t arg_index = -1;                  // 0..15 for argument0..15, -2 for argument, -3 for argument_count
};

enum class FuncTargetKind : std::uint8_t {
    Unresolved = 0,
    CodeEntry = 1,
    Builtin = 2,
    Intrinsic = 3,
};

struct LinkedFuncSymbol {
    std::string name;
    std::uint32_t occurrences = 0;
    FuncTargetKind kind = FuncTargetKind::Unresolved;
    std::int32_t code_id = -1;      // Valid when kind == CodeEntry
    std::int32_t builtin_id = -1;   // Bound by VM/Runtime when kind == Builtin/Intrinsic
    std::uint32_t name_id = kInvalidVarNameId; // Interned numeric ID for dynamic GMS 2.3 lookup
};

struct LinkedProgram {
    std::vector<LinkedBlob> blobs;
    std::vector<LinkedCodeEntry> code_entries;
    std::vector<LinkedVarSymbol> var_symbols;
    std::vector<LinkedFuncSymbol> func_symbols;

    std::unordered_map<std::string, std::uint32_t> code_name_to_id;
    std::unordered_map<std::string, std::uint32_t> func_name_to_id;

    std::size_t total_instructions = 0;
    std::size_t vari_patches_applied = 0;
    std::size_t func_patches_applied = 0;
};

const char* vm_op_name(VmOp op) noexcept;
const char* vm_type_suffix(VmDataType t) noexcept;
const char* vm_cmp_name(VmCmpOp c) noexcept;

} // namespace gms
