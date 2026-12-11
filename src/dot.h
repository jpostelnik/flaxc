// dot.h -- Graphviz diagrams of a design
//
// Two views:
//   * system view: one box per instance, one arrow per channel (labelled
//     with its name and width), environment ports as plain nodes.
//   * process view: the Core IR control tree of one process as a flowchart
//     (Seq as a vertical chain, Par as a fork/join, Case as a diamond with
//     labelled branches, WhileC as a loop-back edge, actions as boxes).
#pragma once
#include <string>

#include "core_ir.h"

namespace flax {

std::string emitSystemDot(const core::Program& prog);
std::string emitProcessDot(const core::Process& proc);

}  // namespace flax
