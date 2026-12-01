#include "vm/instruction.h"

namespace gms {

const char* vm_op_name(VmOp op) noexcept {
    switch (op) {
        case VmOp::Nop:           return "nop";
        case VmOp::Conv:          return "conv";
        case VmOp::Mul:           return "mul";
        case VmOp::Div:           return "div";
        case VmOp::Rem:           return "rem";
        case VmOp::Mod:           return "mod";
        case VmOp::Add:           return "add";
        case VmOp::Sub:           return "sub";
        case VmOp::And:           return "and";
        case VmOp::Or:            return "or";
        case VmOp::Xor:           return "xor";
        case VmOp::Neg:           return "neg";
        case VmOp::Not:           return "not";
        case VmOp::Shl:           return "shl";
        case VmOp::Shr:           return "shr";
        case VmOp::Cmp:           return "cmp";
        case VmOp::PushImmInt16:  return "pushi";
        case VmOp::PushImmInt32:  return "push.i";
        case VmOp::PushImmInt64:  return "push.l";
        case VmOp::PushImmFloat:  return "push.f";
        case VmOp::PushImmDouble: return "push.d";
        case VmOp::PushImmBool:   return "push.b";
        case VmOp::PushImmString: return "push.s";
        case VmOp::PushFuncRef:   return "pushfn";
        case VmOp::PushVarHash:   return "pushvhash";
        case VmOp::PushVar:       return "push.v";
        case VmOp::PushLocal:     return "pushloc";
        case VmOp::PushGlobal:    return "pushglb";
        case VmOp::PushBuiltin:   return "pushbltn";
        case VmOp::PopVar:        return "pop.v";
        case VmOp::PopSwap:       return "popswap";
        case VmOp::Dup:           return "dup";
        case VmOp::DupSwap:       return "dupswap";
        case VmOp::PopZ:          return "popz";
        case VmOp::Branch:        return "b";
        case VmOp::BranchTrue:    return "bt";
        case VmOp::BranchFalse:   return "bf";
        case VmOp::PushEnv:       return "pushenv";
        case VmOp::PopEnv:        return "popenv";
        case VmOp::PopEnvDrop:    return "popenv.d";
        case VmOp::Call:          return "call";
        case VmOp::CallV:         return "callv";
        case VmOp::Ret:           return "ret";
        case VmOp::Exit:          return "exit";
        case VmOp::Break:         return "break";
        case VmOp::ChkIndex:      return "chkindex";
        case VmOp::PushAF:        return "pushaf";
        case VmOp::PopAF:         return "popaf";
        case VmOp::PushAC:        return "pushac";
        case VmOp::SetOwner:      return "setowner";
        case VmOp::IsStaticOK:    return "isstaticok";
        case VmOp::SetStatic:     return "setstatic";
        case VmOp::SaveARef:      return "savearef";
        case VmOp::RestoreARef:   return "restorearef";
        case VmOp::IsNullish:     return "isnullish";
        case VmOp::PushRef:       return "pushref";
    }
    return "???";
}

const char* vm_type_suffix(VmDataType t) noexcept {
    switch (t) {
        case VmDataType::Double:    return "d";
        case VmDataType::Float:     return "f";
        case VmDataType::Int32:     return "i";
        case VmDataType::Int64:     return "l";
        case VmDataType::Bool:      return "b";
        case VmDataType::Variable:  return "v";
        case VmDataType::String:    return "s";
        case VmDataType::Instance:  return "inst";
        case VmDataType::Delete:    return "del";
        case VmDataType::Undefined: return "undef";
        case VmDataType::Uint32:    return "u";
        case VmDataType::Int16:     return "e";
    }
    return "?";
}

const char* vm_cmp_name(VmCmpOp c) noexcept {
    switch (c) {
        case VmCmpOp::None: return "NONE";
        case VmCmpOp::Lt:   return "LT";
        case VmCmpOp::Le:   return "LE";
        case VmCmpOp::Eq:   return "EQ";
        case VmCmpOp::Ne:   return "NE";
        case VmCmpOp::Ge:   return "GE";
        case VmCmpOp::Gt:   return "GT";
    }
    return "?";
}

} // namespace gms
