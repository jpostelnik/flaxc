// aig.h -- AND-inverter graph per expression site (spec 6)
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core_ir.h"

namespace flax {

// An edge is (node id, complement). Node 0 is constant FALSE, so
// Edge{0,false} is 0 and Edge{0,true} is 1.
struct Edge {
    int node = 0;
    bool neg = false;
    bool operator==(const Edge& o) const { return node == o.node && neg == o.neg; }
    bool operator<(const Edge& o) const { return node != o.node ? node < o.node : neg < o.neg; }
};

class Aig {
public:
    struct NodeData {
        bool isInput = false;
        std::string var;  // input: variable name
        int bit = 0;      // input: bit index
        Edge a, b;        // AND operands (ordered)
    };

    Aig();

    static Edge zero() { return Edge{0, false}; }
    static Edge one() { return Edge{0, true}; }
    static Edge negate(Edge e) { return Edge{e.node, !e.neg}; }

    // Primary input for (var, bit); created on first use.
    Edge input(const std::string& var, int bit);
    // 2-input AND with normalization + structural hashing (6.1).
    Edge andGate(Edge a, Edge b);
    Edge orGate(Edge a, Edge b) { return negate(andGate(negate(a), negate(b))); }
    Edge xorGate(Edge a, Edge b);
    Edge mux(Edge c, Edge a, Edge b);

    // Vectors are LSB first. Templates from 6.2.
    std::vector<Edge> add(const std::vector<Edge>& a, const std::vector<Edge>& b, Edge carryIn, Edge* carryOut = nullptr);
    std::vector<Edge> constant(uint64_t v, int width);

    void setOutputs(std::vector<Edge> outs) { outputs_ = std::move(outs); }
    const std::vector<Edge>& outputs() const { return outputs_; }

    // Removes nodes (and inputs) unreachable from the outputs, renumbering
    // nothing: unreachable nodes are marked dead and skipped by callers via
    // isLive().
    void cleanup();
    bool isLive(int node) const { return node < (int)live_.size() ? live_[node] : true; }

    int nodeCount() const { return (int)nodes_.size(); }  // includes node 0
    const NodeData& node(int id) const { return nodes_[id]; }
    int andCount() const;  // live AND nodes

    // Evaluate the AIG on concrete inputs (for tests / the interpreter).
    // `inputs` maps (var,bit) -> 0/1. Returns outputs LSB first.
    std::vector<int> evaluate(const std::map<std::pair<std::string, int>, int>& inputs) const;

private:
    std::vector<NodeData> nodes_;
    std::map<std::pair<Edge, Edge>, int> hash_;
    std::map<std::pair<std::string, int>, int> inputs_;
    std::vector<Edge> outputs_;
    std::vector<bool> live_;
};

// Builds the AIG for a Core IR expression. `width` is the target width of the
// site (the Assign target or channel width); the expression already has that
// width by construction. Variable widths come from `proc`. Variables listed in
// `unwritten` have no register and read as their reset value.
Aig buildAig(const core::Expr& e, const core::Process& proc, const std::set<std::string>* unwritten = nullptr);

}  // namespace flax
