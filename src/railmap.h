// railmap.h -- technology mapping of an expression site's AIG onto
// dual-rail gates (spec 8.3)
//
// The AIG only has AND nodes. Built one by one, an XOR takes three of them
// and a full adder nine. This pass covers the AIG with three dual-rail gate
// shapes instead, and picks the rail polarity of each gate so that few
// inverters are needed. How a gate is built from cells is up to
// build_netlist.cpp; the areas below must match what it emits.
#pragma once
#include <vector>

#include "aig.h"

namespace flax {

struct RailGate {
    enum class Kind {
        And2,  // in[0] & in[1]; in[0] is the operand that is waited for
        Xor2,  // in[0] ^ in[1]
        Mux2,  // in[0] ? in[1] : in[2]
    };
    Kind kind = Kind::And2;
    int root = 0;       // AIG node whose (uncomplemented) value it computes
    Edge in[3];         // operands; And2 and Xor2 use two
    bool low = false;   // its input rails are active-low, its outputs active-high
    bool steady = false;  // its result must not change until it has reset
    int arity() const { return kind == Kind::Mux2 ? 3 : 2; }
    // True if operand i may be a register's q/qn directly, without a read
    // port: the gate stays idle while in[0] is idle, whatever operand i does.
    //
    // The next statement may overwrite that register as soon as the site's
    // outputs have reset. If in[0] is slow to reset, the gate's result then
    // flips from 1 to 0 or back. That is harmless where every product term
    // also waits for some other operand, which has reset by then. It is not
    // where the result alone can fire a term: as in[0] of an And2 (x.f) or a
    // Mux2 (it selects the other, possibly still active, operand). Gates
    // whose result can get there are `steady` and keep their read ports.
    // (An active-low Xor2 would also need q and qn never to be 0 together,
    // which wire skew could break, so it does not qualify either.)
    bool ungated(int i) const { return i > 0 && !steady && !(kind == Kind::Xor2 && low); }
};

struct RailMapOptions {
    bool dims = false;     // DIMS gates: And2 and Xor2 only, active-high everywhere
    bool wantLow = false;  // polarity the site's outputs are needed in
};

// Returns the gates in topological order (operands before users).
std::vector<RailGate> mapRails(const Aig& aig, const RailMapOptions& opts);

}  // namespace flax
