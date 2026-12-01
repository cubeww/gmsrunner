#include "vm/disassembler.h"

#include "core/log.h"

namespace gms {

namespace {

std::string scope_name(std::int16_t inst_type) {
    switch (inst_type) {
        case -1:  return "self";
        case -2:  return "other";
        case -3:  return "all";
        case -4:  return "noone";
        case -5:  return "global";
        case -6:  return "builtin";
        case -7:  return "local";
        case -9:  return "stacktop";
        case -15: return "arg";
        case -16: return "static";
        default:
            return log_format("obj[%d]", static_cast<int>(inst_type));
    }
}

std::string escape_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2u);
    out.push_back('"');
    for (char c : s) {
        switch (c) {
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            default:   out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

std::string disassemble_instruction(
    const VmInstruction& insn,
    const LinkedProgram& program,
    const GameData& data) {
    std::string line = log_format("%04x: %-10s", insn.raw_offset, vm_op_name(insn.op));

    switch (insn.op) {
        case VmOp::Conv:
        case VmOp::Mul:
        case VmOp::Div:
        case VmOp::Rem:
        case VmOp::Mod:
        case VmOp::Add:
        case VmOp::Sub:
        case VmOp::And:
        case VmOp::Or:
        case VmOp::Xor:
        case VmOp::Shl:
        case VmOp::Shr:
            line += log_format(".%s.%s", vm_type_suffix(insn.type1), vm_type_suffix(insn.type2));
            break;
        case VmOp::Neg:
        case VmOp::Not:
        case VmOp::Ret:
        case VmOp::PopZ:
            line += log_format(".%s", vm_type_suffix(insn.type1));
            break;
        case VmOp::Cmp:
            line += log_format(
                ".%s.%s %s",
                vm_type_suffix(insn.type1),
                vm_type_suffix(insn.type2),
                vm_cmp_name(static_cast<VmCmpOp>(insn.extra)));
            break;
        case VmOp::PushImmInt16:
            line += log_format(" %d", static_cast<int>(insn.inst_type));
            break;
        case VmOp::PushImmInt32:
            line += log_format(" %d", insn.imm.i32);
            break;
        case VmOp::PushImmInt64:
            line += log_format(" %lld", static_cast<long long>(insn.imm.i64));
            break;
        case VmOp::PushImmFloat:
            line += log_format(" %g", static_cast<double>(insn.imm.f32));
            break;
        case VmOp::PushImmDouble:
            line += log_format(" %g", insn.imm.f64);
            break;
        case VmOp::PushImmBool:
            line += (insn.imm.u32 != 0u) ? " true" : " false";
            break;
        case VmOp::PushImmString: {
            const std::uint32_t sid = insn.imm.u32;
            if (sid < data.strings.size()) {
                line += " " + escape_str(data.strings[sid]);
            } else {
                line += log_format(" str#%u", sid);
            }
            break;
        }
        case VmOp::PushFuncRef: {
            const std::uint32_t fid = insn.imm.u32;
            const char* fname = (fid < program.func_symbols.size())
                ? program.func_symbols[fid].name.c_str()
                : "<invalid>";
            line += log_format(" fn:%s (#%u)", fname, fid);
            break;
        }
        case VmOp::PushVarHash: {
            const std::uint32_t vid = insn.imm.u32;
            const char* vname = (vid < program.var_symbols.size())
                ? program.var_symbols[vid].name.c_str()
                : "<invalid>";
            line += log_format(" varhash:%s (#%u)", vname, vid);
            break;
        }
        case VmOp::PushVar:
        case VmOp::PushLocal:
        case VmOp::PushGlobal:
        case VmOp::PushBuiltin:
        case VmOp::PopVar: {
            const std::uint32_t vid = insn.imm.u32;
            const char* vname = (vid < program.var_symbols.size())
                ? program.var_symbols[vid].name.c_str()
                : "<invalid>";
            line += log_format(
                " %s.%s (ref=0x%02x, #%u)",
                scope_name(insn.inst_type).c_str(),
                vname,
                static_cast<unsigned>(insn.extra),
                vid);
            break;
        }
        case VmOp::PopSwap:
            line += log_format(" size=%u", static_cast<unsigned>(insn.aux));
            break;
        case VmOp::Dup:
            line += log_format(".%s +%u", vm_type_suffix(insn.type1), static_cast<unsigned>(insn.aux));
            break;
        case VmOp::DupSwap:
            line += log_format(
                ".%s top=%u below=%u",
                vm_type_suffix(insn.type1),
                static_cast<unsigned>(insn.aux),
                static_cast<unsigned>(insn.extra));
            break;
        case VmOp::Branch:
        case VmOp::BranchTrue:
        case VmOp::BranchFalse:
        case VmOp::PushEnv:
        case VmOp::PopEnv:
            line += log_format(" -> ip[%u]", insn.imm.u32);
            break;
        case VmOp::Call: {
            const std::uint32_t fid = insn.imm.u32;
            const char* fname = (fid < program.func_symbols.size())
                ? program.func_symbols[fid].name.c_str()
                : "<invalid>";
            line += log_format(" %s(argc=%u)", fname, static_cast<unsigned>(insn.aux));
            break;
        }
        case VmOp::CallV:
            line += log_format(" argc=%u", static_cast<unsigned>(insn.aux));
            break;
        case VmOp::PushRef:
            line += log_format(" 0x%08x", insn.imm.u32);
            break;
        case VmOp::Break:
            line += log_format(" signal=0x%04x", static_cast<unsigned>(insn.aux));
            break;
        default:
            break;
    }

    return line;
}

std::string disassemble_code_entry(
    std::uint32_t code_id,
    const LinkedProgram& program,
    const GameData& data) {
    if (code_id >= program.code_entries.size()) {
        return "; invalid code entry id\n";
    }
    const LinkedCodeEntry& entry = program.code_entries[code_id];
    const LinkedBlob& blob = program.blobs[entry.blob_index];

    std::string out = log_format(
        "; [%u] %s (blob=%u, ip=%u..%u, locals=%u, args=%u, flags=%u)\n",
        code_id,
        entry.name.c_str(),
        entry.blob_index,
        entry.entry_ip,
        entry.end_ip,
        static_cast<unsigned>(entry.locals_count),
        static_cast<unsigned>(entry.args_count),
        static_cast<unsigned>(entry.flags));

    for (std::uint32_t ip = entry.entry_ip; ip < entry.end_ip; ++ip) {
        out += log_format("  [%4u] ", ip);
        out += disassemble_instruction(blob.instructions[ip], program, data);
        out.push_back('\n');
    }
    return out;
}

} // namespace gms
