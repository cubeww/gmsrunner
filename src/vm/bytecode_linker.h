#pragma once

#include "core/result.h"
#include "vm/instruction.h"
#include "wad/game_data.h"

namespace gms {

// Decodes WAD 8-14 or WAD 15-17 CODE/VARI/FUNC bytecode into a unified LinkedProgram
// with all branch targets resolved to instruction indices and all VARI/FUNC patch chains linked.
Result<LinkedProgram> link_bytecode(const GameData& data);

} // namespace gms
