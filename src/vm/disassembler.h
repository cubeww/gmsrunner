#pragma once

#include "vm/instruction.h"
#include "wad/game_data.h"

#include <cstdint>
#include <string>

namespace gms {

std::string disassemble_instruction(
    const VmInstruction& insn,
    const LinkedProgram& program,
    const GameData& data);

std::string disassemble_code_entry(
    std::uint32_t code_id,
    const LinkedProgram& program,
    const GameData& data);

} // namespace gms
