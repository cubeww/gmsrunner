#include "vm/bytecode_linker.h"

#include "core/binary_reader.h"
#include "core/log.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace gms {

namespace {

struct InsnLocation {
    std::uint32_t blob_index = 0;
    std::uint32_t ip = 0;
};

struct PendingBranch {
    std::uint32_t blob_index = 0;
    std::uint32_t ip = 0;
    std::int64_t target_byte_offset = 0;
};

// Decodes 23-bit signed word offset: ((word << 9) >> 7) in bytes (see VMBuffer.cs line 150).
inline std::int32_t decode_branch_bytes(std::uint32_t word) noexcept {
    const std::int32_t s = static_cast<std::int32_t>(word);
    return (s << 9) >> 7;
}

inline bool is_popenv_drop(std::uint32_t word) noexcept {
    // 0xBBF00000 (WAD 15+) / 0xBCF00000 (WAD <=14): bit 23 set with 0xF00000 sentinel.
    return (word & 0x00FFFFFFu) == 0x00F00000u;
}

inline std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) |
           (static_cast<std::uint32_t>(p[3]) << 24u);
}

inline std::uint64_t read_u64_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint64_t>(read_u32_le(p)) |
           (static_cast<std::uint64_t>(read_u32_le(p + 4u)) << 32u);
}

Status decode_blob(
    const GameData& data,
    std::uint32_t blob_index,
    std::size_t blob_file_offset,
    std::size_t blob_byte_len,
    LinkedBlob& out_blob,
    std::unordered_map<std::size_t, InsnLocation>& insn_by_file_off,
    std::unordered_map<std::size_t, InsnLocation>& operand_by_file_off,
    std::unordered_map<std::size_t, std::uint32_t>& byte_to_ip,
    std::vector<PendingBranch>& pending_branches) {
    if (blob_file_offset + blob_byte_len > data.file_bytes.size()) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format("Bytecode blob [0x%zx, +%zu) out of file bounds", blob_file_offset, blob_byte_len));
    }

    const bool legacy = (data.profile.bytecode_era == BytecodeEra::Legacy_8_14);
    const std::uint8_t* base = data.file_bytes.data() + blob_file_offset;

    out_blob.file_offset = blob_file_offset;
    out_blob.byte_length = blob_byte_len;
    out_blob.instructions.clear();
    out_blob.instructions.reserve(blob_byte_len / 4u);

    std::size_t off = 0;
    while (off + 4u <= blob_byte_len) {
        const std::uint32_t ip = static_cast<std::uint32_t>(out_blob.instructions.size());
        const std::size_t insn_file_off = blob_file_offset + off;
        byte_to_ip[off] = ip;
        insn_by_file_off[insn_file_off] = InsnLocation{blob_index, ip};

        const std::uint32_t word = read_u32_le(base + off);
        const std::uint8_t raw_op = static_cast<std::uint8_t>((word >> 24u) & 0xFFu);
        const std::uint8_t arg_byte = static_cast<std::uint8_t>((word >> 16u) & 0xFFu);
        const VmDataType t1 = static_cast<VmDataType>(arg_byte & 0x0Fu);
        const VmDataType t2 = static_cast<VmDataType>((arg_byte >> 4u) & 0x0Fu);
        const std::uint16_t low16 = static_cast<std::uint16_t>(word & 0xFFFFu);
        const std::int16_t low16_s = static_cast<std::int16_t>(low16);

        VmInstruction insn{};
        insn.raw_offset = static_cast<std::uint32_t>(off);
        insn.type1 = t1;
        insn.type2 = t2;

        off += 4u;

        auto need_bytes = [&](std::size_t n) -> Status {
            if (off + n > blob_byte_len) {
                return Error::make(
                    ErrorCode::OutOfBounds,
                    log_format(
                        "Truncated bytecode operand at file offset 0x%zx (op=0x%02x, need %zu bytes)",
                        insn_file_off,
                        static_cast<unsigned>(raw_op),
                        n));
            }
            return Status::ok_result();
        };

        auto decode_push_payload = [&](VmOp var_op) -> Status {
            if (t1 == VmDataType::Int16) {
                insn.op = VmOp::PushImmInt16;
                insn.inst_type = low16_s;
                insn.imm.i32 = low16_s;
                return Status::ok_result();
            }
            if (t1 == VmDataType::Double) {
                if (const Status s = need_bytes(8u); !s) return s;
                insn.op = VmOp::PushImmDouble;
                insn.imm.f64 = std::bit_cast<double>(read_u64_le(base + off));
                off += 8u;
                return Status::ok_result();
            }
            if (t1 == VmDataType::Int64) {
                if (const Status s = need_bytes(8u); !s) return s;
                insn.op = VmOp::PushImmInt64;
                insn.imm.i64 = static_cast<std::int64_t>(read_u64_le(base + off));
                off += 8u;
                return Status::ok_result();
            }
            if (const Status s = need_bytes(4u); !s) return s;
            const std::size_t op_file_off = blob_file_offset + off;
            const std::uint32_t v = read_u32_le(base + off);
            off += 4u;

            switch (t1) {
                case VmDataType::Float:
                    insn.op = VmOp::PushImmFloat;
                    insn.imm.f32 = std::bit_cast<float>(v);
                    break;
                case VmDataType::Int32:
                    insn.op = VmOp::PushImmInt32;
                    insn.imm.i32 = static_cast<std::int32_t>(v);
                    // GMS 2.3+ may patch PUSH.i with a FUNC reference directly at op_file_off!
                    operand_by_file_off[op_file_off] = InsnLocation{blob_index, ip};
                    break;
                case VmDataType::Bool:
                    insn.op = VmOp::PushImmBool;
                    insn.imm.u32 = (v != 0u) ? 1u : 0u;
                    break;
                case VmDataType::String:
                    insn.op = VmOp::PushImmString;
                    insn.imm.u32 = v;
                    break;
                case VmDataType::Variable:
                default:
                    insn.op = var_op;
                    insn.inst_type = low16_s;
                    insn.extra = static_cast<std::uint8_t>((v >> 24u) & 0xF8u);
                    insn.imm.u32 = v & 0x07FFFFFFu;
                    operand_by_file_off[op_file_off] = InsnLocation{blob_index, ip};
                    break;
            }
            return Status::ok_result();
        };

        auto decode_pop = [&]() -> Status {
            if (t1 == VmDataType::Int16) {
                insn.op = VmOp::PopSwap;
                insn.aux = low16;
                return Status::ok_result();
            }
            if (const Status s = need_bytes(4u); !s) return s;
            const std::size_t op_file_off = blob_file_offset + off;
            const std::uint32_t v = read_u32_le(base + off);
            off += 4u;
            insn.op = VmOp::PopVar;
            insn.inst_type = low16_s;
            insn.extra = static_cast<std::uint8_t>((v >> 24u) & 0xF8u);
            insn.imm.u32 = v & 0x07FFFFFFu;
            operand_by_file_off[op_file_off] = InsnLocation{blob_index, ip};
            return Status::ok_result();
        };

        auto decode_dup = [&]() -> Status {
            if (data.profile.wad_version == 15 && (low16 & 0xFF00u) != 0u) {
                // WAD 15 DoDup stores both swap counts in the low byte.
                insn.op = VmOp::DupSwap;
                insn.aux = (low16 >> 4u) & 0x0Fu;
                insn.extra = static_cast<std::uint8_t>(low16 & 0x0Fu);
            } else if (!legacy && (low16 & 0x8000u) != 0u) {
                insn.op = VmOp::DupSwap;
                insn.aux = static_cast<std::uint16_t>(low16 & 0x07FFu);         // _top (11 bits)
                insn.extra = static_cast<std::uint8_t>((low16 >> 11u) & 0x0Fu); // _below (4 bits)
            } else {
                insn.op = VmOp::Dup;
                insn.aux = low16 & 0x7FFFu;
            }
            return Status::ok_result();
        };

        auto decode_call = [&]() -> Status {
            if (const Status s = need_bytes(4u); !s) return s;
            const std::size_t op_file_off = blob_file_offset + off;
            const std::uint32_t v = read_u32_le(base + off);
            off += 4u;
            insn.op = VmOp::Call;
            insn.aux = low16; // argc
            insn.imm.u32 = v;
            operand_by_file_off[op_file_off] = InsnLocation{blob_index, ip};
            return Status::ok_result();
        };

        auto decode_branch = [&](VmOp branch_op) -> Status {
            if (branch_op == VmOp::PopEnv && is_popenv_drop(word)) {
                insn.op = VmOp::PopEnvDrop;
                return Status::ok_result();
            }
            insn.op = branch_op;
            const std::int32_t delta = decode_branch_bytes(word);
            const std::int64_t target = static_cast<std::int64_t>(insn.raw_offset) + static_cast<std::int64_t>(delta);
            pending_branches.push_back(PendingBranch{blob_index, ip, target});
            return Status::ok_result();
        };

        auto decode_break = [&]() -> Status {
            if (!legacy) {
                switch (low16) {
                    case 0xFFFFu: insn.op = VmOp::ChkIndex; return Status::ok_result();
                    case 0xFFFEu: insn.op = VmOp::PushAF; return Status::ok_result();
                    case 0xFFFDu: insn.op = VmOp::PopAF; return Status::ok_result();
                    case 0xFFFCu: insn.op = VmOp::PushAC; return Status::ok_result();
                    case 0xFFFBu: insn.op = VmOp::SetOwner; return Status::ok_result();
                    case 0xFFFAu: insn.op = VmOp::IsStaticOK; return Status::ok_result();
                    case 0xFFF9u: insn.op = VmOp::SetStatic; return Status::ok_result();
                    case 0xFFF8u: insn.op = VmOp::SaveARef; return Status::ok_result();
                    case 0xFFF7u: insn.op = VmOp::RestoreARef; return Status::ok_result();
                    case 0xFFF6u: insn.op = VmOp::IsNullish; return Status::ok_result();
                    case 0xFFF5u: {
                        if (const Status s = need_bytes(4u); !s) return s;
                        const std::size_t op_file_off = blob_file_offset + off;
                        const std::uint32_t ref_val = read_u32_le(base + off);
                        off += 4u;
                        insn.op = VmOp::PushRef;
                        insn.imm.u32 = ref_val;
                        // PushRef for function refs can also be patched by FUNC.
                        operand_by_file_off[op_file_off] = InsnLocation{blob_index, ip};
                        return Status::ok_result();
                    }
                    default:
                        break;
                }
            }
            insn.op = VmOp::Break;
            insn.aux = low16;
            return Status::ok_result();
        };

        Status st = Status::ok_result();
        if (legacy) {
            switch (raw_op) {
                case 0x03u: insn.op = VmOp::Conv; break;
                case 0x04u: insn.op = VmOp::Mul; break;
                case 0x05u: insn.op = VmOp::Div; break;
                case 0x06u: insn.op = VmOp::Rem; break;
                case 0x07u: insn.op = VmOp::Mod; break;
                case 0x08u: insn.op = VmOp::Add; break;
                case 0x09u: insn.op = VmOp::Sub; break;
                case 0x0Au: insn.op = VmOp::And; break;
                case 0x0Bu: insn.op = VmOp::Or; break;
                case 0x0Cu: insn.op = VmOp::Xor; break;
                case 0x0Du: insn.op = VmOp::Neg; break;
                case 0x0Eu: insn.op = VmOp::Not; break;
                case 0x0Fu: insn.op = VmOp::Shl; break;
                case 0x10u: insn.op = VmOp::Shr; break;
                case 0x11u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Lt); break;
                case 0x12u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Le); break;
                case 0x13u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Eq); break;
                case 0x14u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Ne); break;
                case 0x15u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Ge); break;
                case 0x16u: insn.op = VmOp::Cmp; insn.extra = static_cast<std::uint8_t>(VmCmpOp::Gt); break;
                case 0x41u: st = decode_pop(); break;
                case 0x82u: st = decode_dup(); break;
                case 0x9Au: insn.op = VmOp::CallV; insn.aux = low16; break;
                case 0x9Du: insn.op = VmOp::Ret; break;
                case 0x9Eu: insn.op = VmOp::Exit; break;
                case 0x9Fu: insn.op = VmOp::PopZ; break;
                case 0xB7u: st = decode_branch(VmOp::Branch); break;
                case 0xB8u: st = decode_branch(VmOp::BranchTrue); break;
                case 0xB9u: st = decode_branch(VmOp::BranchFalse); break;
                case 0xBBu: st = decode_branch(VmOp::PushEnv); break;
                case 0xBCu: st = decode_branch(VmOp::PopEnv); break;
                case 0xC0u: st = decode_push_payload(VmOp::PushVar); break;
                case 0xDAu: st = decode_call(); break;
                case 0xFFu: st = decode_break(); break;
                default:
                    return Error::make(
                        ErrorCode::InvalidFormat,
                        log_format("Unknown WAD <=14 opcode 0x%02x at file offset 0x%zx",
                                   static_cast<unsigned>(raw_op), insn_file_off));
            }
        } else {
            switch (raw_op) {
                case 0x07u: insn.op = VmOp::Conv; break;
                case 0x08u: insn.op = VmOp::Mul; break;
                case 0x09u: insn.op = VmOp::Div; break;
                case 0x0Au: insn.op = VmOp::Rem; break;
                case 0x0Bu: insn.op = VmOp::Mod; break;
                case 0x0Cu: insn.op = VmOp::Add; break;
                case 0x0Du: insn.op = VmOp::Sub; break;
                case 0x0Eu: insn.op = VmOp::And; break;
                case 0x0Fu: insn.op = VmOp::Or; break;
                case 0x10u: insn.op = VmOp::Xor; break;
                case 0x11u: insn.op = VmOp::Neg; break;
                case 0x12u: insn.op = VmOp::Not; break;
                case 0x13u: insn.op = VmOp::Shl; break;
                case 0x14u: insn.op = VmOp::Shr; break;
                case 0x15u:
                    insn.op = VmOp::Cmp;
                    insn.extra = static_cast<std::uint8_t>((word >> 8u) & 0xFFu);
                    break;
                case 0x45u: st = decode_pop(); break;
                case 0x84u:
                    insn.op = VmOp::PushImmInt16;
                    insn.inst_type = low16_s;
                    insn.imm.i32 = low16_s;
                    break;
                case 0x86u: st = decode_dup(); break;
                case 0x99u: insn.op = VmOp::CallV; insn.aux = low16; break;
                case 0x9Cu: insn.op = VmOp::Ret; break;
                case 0x9Du: insn.op = VmOp::Exit; break;
                case 0x9Eu: insn.op = VmOp::PopZ; break;
                case 0xB6u: st = decode_branch(VmOp::Branch); break;
                case 0xB7u: st = decode_branch(VmOp::BranchTrue); break;
                case 0xB8u: st = decode_branch(VmOp::BranchFalse); break;
                case 0xBAu: st = decode_branch(VmOp::PushEnv); break;
                case 0xBBu: st = decode_branch(VmOp::PopEnv); break;
                case 0xC0u: st = decode_push_payload(VmOp::PushVar); break;
                case 0xC1u: st = decode_push_payload(VmOp::PushLocal); break;
                case 0xC2u: st = decode_push_payload(VmOp::PushGlobal); break;
                case 0xC3u: st = decode_push_payload(VmOp::PushBuiltin); break;
                case 0xD9u: st = decode_call(); break;
                case 0xFFu: st = decode_break(); break;
                default:
                    return Error::make(
                        ErrorCode::InvalidFormat,
                        log_format("Unknown WAD 15+ opcode 0x%02x at file offset 0x%zx",
                                   static_cast<unsigned>(raw_op), insn_file_off));
            }
        }

        if (!st) return st;
        out_blob.instructions.push_back(insn);
    }

    if (off != blob_byte_len) {
        return Error::make(
            ErrorCode::InvalidFormat,
            log_format("Bytecode blob at 0x%zx ended at %zu != length %zu", blob_file_offset, off, blob_byte_len));
    }

    // Allow branches targeting one-past-the-end of the blob.
    byte_to_ip[blob_byte_len] = static_cast<std::uint32_t>(out_blob.instructions.size());
    return Status::ok_result();
}

} // namespace

Result<LinkedProgram> link_bytecode(const GameData& data) {
    if (data.profile.is_yyc) {
        return Error::make(
            ErrorCode::UnsupportedYYC,
            "Package is a YYC native build and contains no VM bytecode");
    }

    LinkedProgram prog{};

    // 1. Pre-compute maximum non-empty parent blob length for each unique blob_base_offset.
    //    Empty code entries (length == 0) in pooled WAD 15+ layouts share the exact file offset
    //    of the immediately following non-empty blob, so they must not poison the blob cache
    //    or execute the following script's instructions.
    std::unordered_map<std::size_t, std::size_t> max_blob_len_by_offset;
    for (const RawCodeEntry& raw : data.code_entries) {
        const std::size_t parent_len = raw.bytecode.size + raw.sub_offset;
        if (parent_len > 0u) {
            auto& cur = max_blob_len_by_offset[raw.blob_base_offset];
            if (parent_len > cur) {
                cur = parent_len;
            }
        }
    }

    // Reserve blob 0 as a shared empty blob for zero-length code entries.
    prog.blobs.emplace_back();
    std::vector<std::unordered_map<std::size_t, std::uint32_t>> blob_byte_to_ip;
    blob_byte_to_ip.emplace_back();
    blob_byte_to_ip[0][0] = 0u;

    std::unordered_map<std::size_t, std::uint32_t> blob_offset_to_index;
    std::unordered_map<std::size_t, InsnLocation> insn_by_file_off;
    std::unordered_map<std::size_t, InsnLocation> operand_by_file_off;
    std::vector<PendingBranch> pending_branches;

    // Pre-build CodeLocals lookup by code entry name.
    std::unordered_map<std::string, const RawCodeLocals*> locals_by_name;
    locals_by_name.reserve(data.code_locals.size());
    for (const RawCodeLocals& cl : data.code_locals) {
        locals_by_name[cl.code_name] = &cl;
    }

    prog.code_entries.reserve(data.code_entries.size());

    for (std::size_t i = 0; i < data.code_entries.size(); ++i) {
        const RawCodeEntry& raw = data.code_entries[i];

        LinkedCodeEntry entry{};
        entry.name = raw.name;
        entry.locals_count = raw.locals_count;
        entry.args_count = raw.args_count;
        entry.flags = raw.flags;

        if (raw.bytecode.size == 0u) {
            entry.blob_index = 0u;
            entry.entry_ip = 0u;
            entry.end_ip = 0u;
        } else {
            const std::size_t parent_len = max_blob_len_by_offset[raw.blob_base_offset];
            std::uint32_t blob_idx = 0;
            const auto it = blob_offset_to_index.find(raw.blob_base_offset);
            if (it == blob_offset_to_index.end()) {
                blob_idx = static_cast<std::uint32_t>(prog.blobs.size());
                blob_offset_to_index[raw.blob_base_offset] = blob_idx;
                prog.blobs.emplace_back();
                blob_byte_to_ip.emplace_back();

                if (const Status s = decode_blob(
                        data,
                        blob_idx,
                        raw.blob_base_offset,
                        parent_len,
                        prog.blobs.back(),
                        insn_by_file_off,
                        operand_by_file_off,
                        blob_byte_to_ip.back(),
                        pending_branches);
                    !s) {
                    return s.error();
                }
                prog.total_instructions += prog.blobs.back().instructions.size();
            } else {
                blob_idx = it->second;
            }

            const auto& b2ip = blob_byte_to_ip[blob_idx];
            const auto entry_it = b2ip.find(raw.sub_offset);
            if (entry_it == b2ip.end()) {
                return Error::make(
                    ErrorCode::InvalidFormat,
                    log_format(
                        "CODE[%zu] '%s' sub_offset %u does not align to a decoded instruction",
                        i,
                        raw.name.c_str(),
                        raw.sub_offset));
            }
            const auto end_it = b2ip.find(raw.sub_offset + raw.bytecode.size);
            entry.blob_index = blob_idx;
            entry.entry_ip = entry_it->second;
            entry.end_ip = (end_it != b2ip.end())
                ? end_it->second
                : static_cast<std::uint32_t>(prog.blobs[blob_idx].instructions.size());
        }

        if (const auto lit = locals_by_name.find(raw.name); lit != locals_by_name.end()) {
            const RawCodeLocals* cl = lit->second;
            for (const RawLocalVarDef& ldef : cl->locals) {
                if (ldef.index >= entry.local_names.size()) {
                    entry.local_names.resize(ldef.index + 1u);
                }
                entry.local_names[ldef.index] = ldef.name;
            }
        }

        prog.code_name_to_id[entry.name] = static_cast<std::uint32_t>(i);
        prog.code_entries.push_back(std::move(entry));
    }

    // 2. Resolve all branch targets from byte offsets to exact instruction indices.
    for (const PendingBranch& pb : pending_branches) {
        if (pb.target_byte_offset < 0) {
            return Error::make(
                ErrorCode::InvalidFormat,
                log_format("Negative branch target %lld in blob %u",
                           static_cast<long long>(pb.target_byte_offset), pb.blob_index));
        }
        const auto& b2ip = blob_byte_to_ip[pb.blob_index];
        const auto it = b2ip.find(static_cast<std::size_t>(pb.target_byte_offset));
        if (it == b2ip.end()) {
            return Error::make(
                ErrorCode::InvalidFormat,
                log_format(
                    "Branch at blob %u ip %u targets non-instruction byte offset 0x%llx",
                    pb.blob_index,
                    pb.ip,
                    static_cast<unsigned long long>(pb.target_byte_offset)));
        }
        prog.blobs[pb.blob_index].instructions[pb.ip].imm.u32 = it->second;
    }

    // 3. Walk VARI intrusive patch chains and stamp VarSymbol IDs onto Push/Pop instructions.
    prog.var_symbols.reserve(data.variables.size());
    for (std::size_t vi = 0; vi < data.variables.size(); ++vi) {
        const RawVariableEntry& rv = data.variables[vi];
        LinkedVarSymbol sym{};
        sym.name = rv.name;
        sym.instance_type = rv.instance_type;
        sym.var_id = rv.var_id;
        sym.occurrences = rv.occurrences;
        prog.var_symbols.push_back(std::move(sym));

        if (rv.occurrences == 0u) {
            continue;
        }

        std::size_t addr = rv.first_address;
        for (std::uint32_t occ = 0; occ < rv.occurrences; ++occ) {
            const auto it = insn_by_file_off.find(addr);
            if (it == insn_by_file_off.end()) {
                return Error::make(
                    ErrorCode::InvalidFormat,
                    log_format(
                        "VARI[%zu] '%s' patch #%u at 0x%zx does not match any decoded instruction",
                        vi,
                        rv.name.c_str(),
                        occ,
                        addr));
            }
            const InsnLocation loc = it->second;
            VmInstruction& insn = prog.blobs[loc.blob_index].instructions[loc.ip];
            if (addr + 8u > data.file_bytes.size()) {
                return Error::make(ErrorCode::OutOfBounds, "VARI patch operand out of bounds");
            }
            const std::uint32_t raw_ref = read_u32_le(data.file_bytes.data() + addr + 4u);
            const std::uint32_t next_delta = raw_ref & 0x07FFFFFFu;
            insn.extra = static_cast<std::uint8_t>((raw_ref >> 24u) & 0xF8u);
            if (insn.op == VmOp::PushImmInt32) {
                // GMS 2.3+ / 2024+ compile-time variable_get_hash("field") emits a VARI-patched PUSH.i.
                insn.op = VmOp::PushVarHash;
            }
            insn.imm.u32 = static_cast<std::uint32_t>(vi);
            ++prog.vari_patches_applied;

            if (occ + 1u < rv.occurrences) {
                if (next_delta == 0u) {
                    break;
                }
                addr += next_delta;
            }
        }
    }

    // 4. Walk FUNC intrusive patch chains (supports both WAD 8-16 instruction-word pointers
    //    and WAD 17 GMS 2.3+ operand-word pointers for CALL, PUSH.i, and PushRef).
    prog.func_symbols.reserve(data.functions.size());
    for (std::size_t fi = 0; fi < data.functions.size(); ++fi) {
        const RawFunctionEntry& rf = data.functions[fi];
        LinkedFuncSymbol sym{};
        sym.name = rf.name;
        sym.occurrences = rf.occurrences;

        // Match against CODE entries directly or via gml_Script_<name> / SCPT table.
        if (const auto cit = prog.code_name_to_id.find(rf.name); cit != prog.code_name_to_id.end()) {
            sym.kind = FuncTargetKind::CodeEntry;
            sym.code_id = static_cast<std::int32_t>(cit->second);
        } else if (const auto sit = prog.code_name_to_id.find("gml_Script_" + rf.name);
                   sit != prog.code_name_to_id.end()) {
            sym.kind = FuncTargetKind::CodeEntry;
            sym.code_id = static_cast<std::int32_t>(sit->second);
        } else if (rf.name.starts_with("@@") && rf.name.ends_with("@@")) {
            sym.kind = FuncTargetKind::Intrinsic;
        } else {
            sym.kind = FuncTargetKind::Builtin;
        }

        prog.func_name_to_id[sym.name] = static_cast<std::uint32_t>(fi);
        prog.func_symbols.push_back(std::move(sym));

        if (rf.occurrences == 0u) {
            continue;
        }

        std::size_t addr = rf.first_address;
        for (std::uint32_t occ = 0; occ < rf.occurrences; ++occ) {
            std::size_t delta_word_off = 0;
            InsnLocation loc{};

            // In GMS 2.3+, FUNC points directly to the operand word (addr == insn_off + 4).
            // In WAD 8-16 / pre-2.3, FUNC points to the instruction word (addr == insn_off).
            if (const auto op_it = operand_by_file_off.find(addr); op_it != operand_by_file_off.end()) {
                loc = op_it->second;
                delta_word_off = addr;
            } else if (const auto in_it = insn_by_file_off.find(addr); in_it != insn_by_file_off.end()) {
                loc = in_it->second;
                delta_word_off = addr + 4u;
            } else {
                return Error::make(
                    ErrorCode::InvalidFormat,
                    log_format(
                        "FUNC[%zu] '%s' patch #%u at 0x%zx does not match any Call/Push instruction",
                        fi,
                        rf.name.c_str(),
                        occ,
                        addr));
            }

            if (delta_word_off + 4u > data.file_bytes.size()) {
                return Error::make(ErrorCode::OutOfBounds, "FUNC patch operand out of bounds");
            }
            const std::uint32_t raw_word = read_u32_le(data.file_bytes.data() + delta_word_off);
            const std::uint32_t next_delta = raw_word & 0x07FFFFFFu;

            VmInstruction& insn = prog.blobs[loc.blob_index].instructions[loc.ip];
            if (insn.op == VmOp::PushImmInt32 || insn.op == VmOp::PushRef) {
                // GMS 2.3+ / 2024+ pushes a function reference via patched PUSH.i or PushRef!
                if (insn.op == VmOp::PushRef) insn.type1 = VmDataType::Variable;
                insn.op = VmOp::PushFuncRef;
            }
            if (insn.op == VmOp::Call || insn.op == VmOp::PushFuncRef) {
                insn.imm.u32 = static_cast<std::uint32_t>(fi);
            }
            ++prog.func_patches_applied;

            if (occ + 1u < rf.occurrences) {
                if (next_delta == 0u) {
                    break;
                }
                addr += next_delta;
            }
        }
    }

    // Also link SCPT entries so older GMS1 script names resolve to their exact code_id.
    for (const ScriptAsset& scpt : data.scripts) {
        if (scpt.code_id >= 0 && static_cast<std::size_t>(scpt.code_id) < prog.code_entries.size()) {
            if (const auto fit = prog.func_name_to_id.find(scpt.name); fit != prog.func_name_to_id.end()) {
                auto& fsym = prog.func_symbols[fit->second];
                if (fsym.kind != FuncTargetKind::CodeEntry) {
                    fsym.kind = FuncTargetKind::CodeEntry;
                    fsym.code_id = scpt.code_id;
                }
            }
        }
    }

    // 5. Pre-parse argument variable indices (argument0..15, argument, argument_count) on LinkedVarSymbol.
    for (LinkedVarSymbol& sym : prog.var_symbols) {
        if (sym.name == "argument") {
            sym.arg_index = -2;
        } else if (sym.name == "argument_count") {
            sym.arg_index = -3;
        } else if (sym.name.starts_with("argument") && sym.name.size() > 8u) {
            const std::string_view suffix = std::string_view(sym.name).substr(8u);
            bool all_digits = !suffix.empty();
            int val = 0;
            for (char c : suffix) {
                if (c < '0' || c > '9') {
                    all_digits = false;
                    break;
                }
                val = val * 10 + (c - '0');
            }
            if (all_digits && val >= 0 && val <= 15) {
                sym.arg_index = static_cast<std::int8_t>(val);
            }
        }
    }

    // 6. Bind compact per-code-entry numeric local variable slots into insn.aux
    //    (safe for both standalone WAD 8-14 entries and nested GMS 2.3+ pooled blobs).
    {
        std::vector<std::vector<std::uint32_t>> blob_entries(prog.blobs.size());
        for (std::uint32_t ci = 0; ci < static_cast<std::uint32_t>(prog.code_entries.size()); ++ci) {
            const LinkedCodeEntry& ce = prog.code_entries[ci];
            if (ce.blob_index < prog.blobs.size() && ce.entry_ip < ce.end_ip) {
                blob_entries[ce.blob_index].push_back(ci);
            }
        }

        constexpr std::uint32_t kNoOwner = 0xFFFFFFFFu;
        for (std::size_t bi = 0; bi < prog.blobs.size(); ++bi) {
            auto& insns = prog.blobs[bi].instructions;
            const std::size_t n_insns = insns.size();
            if (n_insns == 0u) continue;

            // Default all variable ops to kInvalidLocalSlot so unbound dynamic local refs fall back safely.
            for (VmInstruction& insn : insns) {
                if (insn.op == VmOp::PushLocal || insn.op == VmOp::PushVar || insn.op == VmOp::PopVar) {
                    insn.aux = kInvalidLocalSlot;
                }
            }

            // Compute innermost owning LinkedCodeEntry for each instruction in this blob.
            std::vector<std::uint32_t> owner(n_insns, kNoOwner);
            std::vector<std::uint32_t> owner_span(n_insns, 0xFFFFFFFFu);
            for (std::uint32_t ci : blob_entries[bi]) {
                const LinkedCodeEntry& ce = prog.code_entries[ci];
                const std::uint32_t end_ip = std::min<std::uint32_t>(ce.end_ip, static_cast<std::uint32_t>(n_insns));
                const std::uint32_t span = (end_ip > ce.entry_ip) ? (end_ip - ce.entry_ip) : 0xFFFFFFFFu;
                for (std::uint32_t ip = ce.entry_ip; ip < end_ip; ++ip) {
                    if (owner[ip] == kNoOwner || span < owner_span[ip] ||
                        (span == owner_span[ip] && ce.entry_ip >= prog.code_entries[owner[ip]].entry_ip)) {
                        owner[ip] = ci;
                        owner_span[ip] = span;
                    }
                }
            }

            // Safety check: if any branch crosses between two distinct owners, disable fast local slots
            // for those owners so execution falls back cleanly to extra_locals.
            std::unordered_set<std::uint32_t> cross_owner_entries;
            for (std::uint32_t ip = 0; ip < static_cast<std::uint32_t>(n_insns); ++ip) {
                const VmInstruction& insn = insns[ip];
                if (insn.op == VmOp::Branch || insn.op == VmOp::BranchTrue ||
                    insn.op == VmOp::BranchFalse || insn.op == VmOp::PushEnv || insn.op == VmOp::PopEnv) {
                    const std::uint32_t dst = insn.imm.u32;
                    if (dst < n_insns && owner[ip] != kNoOwner && owner[dst] != kNoOwner && owner[ip] != owner[dst]) {
                        cross_owner_entries.insert(owner[ip]);
                        cross_owner_entries.insert(owner[dst]);
                    }
                }
            }

            // Assign compact 0-based numeric local slots per code entry (retaining names for diagnostics).
            std::unordered_map<std::uint32_t, std::unordered_map<std::string, std::uint16_t>> entry_slot_maps;
            for (std::uint32_t ip = 0; ip < static_cast<std::uint32_t>(n_insns); ++ip) {
                const std::uint32_t ci = owner[ip];
                if (ci == kNoOwner || cross_owner_entries.find(ci) != cross_owner_entries.end()) {
                    continue;
                }
                VmInstruction& insn = insns[ip];
                if (insn.op != VmOp::PushLocal && insn.op != VmOp::PushVar && insn.op != VmOp::PopVar) {
                    continue;
                }
                const std::uint32_t vid = insn.imm.u32;
                if (vid >= prog.var_symbols.size()) {
                    continue;
                }
                const LinkedVarSymbol& sym = prog.var_symbols[vid];
                const bool is_local_op =
                    (insn.op == VmOp::PushLocal) ||
                    (insn.inst_type == -7) ||
                    (sym.instance_type == -7);
                if (!is_local_op) {
                    continue;
                }

                auto& smap = entry_slot_maps[ci];
                auto it = smap.find(sym.name);
                std::uint16_t slot = kInvalidLocalSlot;
                if (it != smap.end()) {
                    slot = it->second;
                } else if (smap.size() < static_cast<std::size_t>(kInvalidLocalSlot)) {
                    slot = static_cast<std::uint16_t>(smap.size());
                    smap.emplace(sym.name, slot);
                    prog.code_entries[ci].local_slot_names.push_back(sym.name);
                }
                insn.aux = slot;
            }

            if (!entry_slot_maps.empty()) {
                // Indexed references (including GMS 2.3+ ArrayPushAF/ArrayPopAF with inst_type=0)
                // get their scope from the stack, even when another instruction accesses the same local directly.
                for (std::size_t ip = 0; ip < n_insns; ++ip) {
                    VmInstruction& insn = insns[ip];
                    if ((insn.op != VmOp::PushVar && insn.op != VmOp::PopVar) ||
                        insn.aux != kInvalidLocalSlot || insn.imm.u32 >= prog.var_symbols.size()) {
                        continue;
                    }
                    const auto entry = entry_slot_maps.find(owner[ip]);
                    if (entry == entry_slot_maps.end()) continue;
                    const auto slot = entry->second.find(prog.var_symbols[insn.imm.u32].name);
                    if (slot != entry->second.end()) {
                        // The VM uses this slot only if the resolved scope is local.
                        insn.aux = slot->second;
                    }
                }
            }

            for (std::uint32_t ci : blob_entries[bi]) {
                prog.code_entries[ci].local_slot_count =
                    static_cast<std::uint16_t>(prog.code_entries[ci].local_slot_names.size());
            }
        }
    }

    return prog;
}

} // namespace gms
