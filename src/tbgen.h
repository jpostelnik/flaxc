// tbgen.h -- testbench generator (spec 16.2)
#pragma once
#include <string>

#include "netlist.h"

namespace flax {

// tb_<Top>.v: drivers for top inputs, receivers for top outputs, protocol
// monitors on all top ports and internal channels, reset, termination.
std::string emitTestbench(const Netlist& nl);

}  // namespace flax
