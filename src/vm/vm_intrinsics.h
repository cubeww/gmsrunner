#pragma once

namespace gms {

class Vm;

// Registers all @@...@@ compiler intrinsics and core non-graphical GML built-in functions.
void register_core_builtins(Vm& vm);

} // namespace gms
