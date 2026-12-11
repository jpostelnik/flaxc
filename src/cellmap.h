// cellmap.h -- cell mapping to a target library (spec 15.1) and built-in
// decompositions of C2 / SRL (spec 15.2)
#pragma once
#include <string>

#include "diag.h"
#include "netlist.h"

namespace flax {

struct CellMapOptions {
    std::string mapFile;      // empty = no mapping
    bool decompose = false;   // --decompose
};

// Applies decomposition first (if requested), then the map. Reports E030 for
// an unmapped cell when a map file is given and the cell has no entry and no
// decomposition. Returns false on error.
bool applyCellMap(Netlist& nl, const CellMapOptions& opts, DiagSink& diag);

}  // namespace flax
