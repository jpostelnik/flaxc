// railmap.cpp -- dual-rail technology mapping (spec 8.3)
//
// Two steps:
//
//   1. Cover. Every AND node gets a list of candidate gates: itself as an
//      And2, or, when it is the root of an XOR or a multiplexer, one Xor2 or
//      Mux2 that swallows its two operand nodes. Candidates are chosen by
//      area flow first, then refined by exact local area.
//   2. Polarity and read ports. A gate inverts: active-high inputs give
//      active-low outputs and the other way round. Every signal needed in the
//      polarity it does not have costs an inverter per rail, as much as a
//      gate. A register bit costs a read port only if some gate needs it
//      gated (RailGate::ungated). A deterministic local search picks each
//      gate's polarity, and which operand to gate when both are registers.
//
// Mux2 exists only with active-high inputs: the active-low AOI22 form also
// fires when both data inputs agree before the select is known, so it can
// pulse twice in one handshake. All the other forms cannot (docs/05).
#include "railmap.h"

#include <algorithm>
#include <functional>
#include <random>

#include "diag.h"

namespace flax {

namespace {

// Areas in G3SC_T5 units (see scripts/area_report.py). An inverter pair is
// 480, so inverters matter as much as gates.
int gateArea(RailGate::Kind k, bool dims) {
    if (dims) return k == RailGate::Kind::And2 ? 4 * 1040 + 560 : 4 * 1040 + 2 * 480;
    return k == RailGate::Kind::And2 ? 240 + 320 : 2 * 320;
}

class Mapper {
public:
    Mapper(const Aig& g, const RailMapOptions& o) : g_(g), o_(o) {}

    std::vector<RailGate> run() {
        findCandidates();
        cover();
        std::vector<RailGate> gates;
        for (int n = 1; n < g_.nodeCount(); ++n)
            if (refs_[n] > 0 && !g_.node(n).isInput) gates.push_back(cands_[n][best_[n]]);
        if (!o_.dims) choosePolarity(gates);
        return gates;
    }

private:
    const Aig& g_;
    const RailMapOptions& o_;
    std::vector<std::vector<RailGate>> cands_;
    std::vector<int> best_, refs_, level_;

    bool isAnd(int n) const { return n != 0 && !g_.node(n).isInput; }

    // ---- 1. cover ----

    void findCandidates() {
        cands_.resize(g_.nodeCount());
        level_.assign(g_.nodeCount(), 0);
        for (int n = 1; n < g_.nodeCount(); ++n) {
            if (!isAnd(n) || !g_.isLive(n)) continue;
            const Aig::NodeData& nd = g_.node(n);
            level_[n] = 1 + std::max(level_[nd.a.node], level_[nd.b.node]);
            RailGate g;
            g.root = n;
            // Wait for the deeper operand; the other has normally settled by
            // then, so it is rarely still switching when the site resets.
            bool aFirst = level_[nd.a.node] >= level_[nd.b.node];
            g.in[0] = aFirst ? nd.a : nd.b;
            g.in[1] = aFirst ? nd.b : nd.a;
            cands_[n].push_back(g);
            // n = ~(s & p) & ~(~s & q) = s ? ~p : ~q, an XOR when q == ~p
            if (!nd.a.neg || !nd.b.neg || !isAnd(nd.a.node) || !isAnd(nd.b.node)) continue;
            const Aig::NodeData &A = g_.node(nd.a.node), &B = g_.node(nd.b.node);
            const Edge as[2] = {A.a, A.b}, bs[2] = {B.a, B.b};
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) {
                    if (!(as[i] == Aig::negate(bs[j]))) continue;
                    Edge s = as[i], p = as[1 - i], q = bs[1 - j];
                    RailGate m;
                    m.root = n;
                    if (p == Aig::negate(q)) {
                        m.kind = RailGate::Kind::Xor2;
                        bool sFirst = level_[s.node] >= level_[p.node];
                        m.in[0] = sFirst ? s : p; m.in[1] = sFirst ? p : s;
                    } else {
                        if (o_.dims) continue;
                        m.kind = RailGate::Kind::Mux2;
                        m.in[0] = s; m.in[1] = Aig::negate(p); m.in[2] = Aig::negate(q);
                    }
                    cands_[n].push_back(m);
                }
        }
    }

    // Adds a use of node n; returns the area that becomes needed.
    int ref(int n) {
        if (!isAnd(n) || refs_[n]++ > 0) return 0;
        return refGate(cands_[n][best_[n]]);
    }
    int refGate(const RailGate& c) {
        int area = gateArea(c.kind, o_.dims);
        for (int i = 0; i < c.arity(); ++i) area += ref(c.in[i].node);
        return area;
    }
    void deref(int n) {
        if (!isAnd(n) || --refs_[n] > 0) return;
        derefGate(cands_[n][best_[n]]);
    }
    void derefGate(const RailGate& c) {
        for (int i = 0; i < c.arity(); ++i) deref(c.in[i].node);
    }

    void cover() {
        const int N = g_.nodeCount();
        best_.assign(N, 0);
        refs_.assign(N, 0);
        std::vector<int> fanout(N, 0);
        for (int n = 1; n < N; ++n)
            if (isAnd(n) && g_.isLive(n)) { ++fanout[g_.node(n).a.node]; ++fanout[g_.node(n).b.node]; }
        for (const Edge& e : g_.outputs()) ++fanout[e.node];
        std::vector<double> flow(N, 0);
        for (int n = 1; n < N; ++n) {
            for (size_t c = 0; c < cands_[n].size(); ++c) {
                const RailGate& g = cands_[n][c];
                double f = gateArea(g.kind, o_.dims);
                for (int i = 0; i < g.arity(); ++i) f += flow[g.in[i].node];
                f /= std::max(1, fanout[n]);
                if (c == 0 || f < flow[n]) { flow[n] = f; best_[n] = (int)c; }
            }
        }
        for (const Edge& e : g_.outputs()) ref(e.node);
        for (int pass = 0; pass < 3; ++pass)
            for (int n = 1; n < N; ++n) {
                if (cands_[n].size() < 2 || refs_[n] == 0) continue;
                derefGate(cands_[n][best_[n]]);
                int bestArea = 0, pick = -1;
                for (size_t c = 0; c < cands_[n].size(); ++c) {
                    int area = refGate(cands_[n][c]);
                    derefGate(cands_[n][c]);
                    if (pick < 0 || area < bestArea) { bestArea = area; pick = (int)c; }
                }
                best_[n] = pick;
                refGate(cands_[n][pick]);
            }
    }

    // ---- 2. polarity ----

    // Read ports deliver active-low rails; a gate's outputs have the opposite
    // polarity of its inputs. A driver costs an inverter pair as soon as one
    // user wants the other polarity, and a register bit costs a read port (the
    // same area) as soon as one user needs it gated.
    void choosePolarity(std::vector<RailGate>& gates) {
        const int N = g_.nodeCount(), G = (int)gates.size();
        std::vector<int> gateOf(N, -1);
        for (int i = 0; i < G; ++i) gateOf[gates[i].root] = i;
        for (int i = G - 1; i >= 0; --i)  // users before operands
            for (int k = 0; k < gates[i].arity(); ++k) {
                int from = gateOf[gates[i].in[k].node];
                if (from >= 0 && (gates[i].steady || (k == 0 && gates[i].kind != RailGate::Kind::Xor2))) gates[from].steady = true;
            }
        std::vector<int> wantHigh(N, 0), wantLow(N, 0);
        auto nativeLow = [&](int node) { return gateOf[node] < 0 || !gates[gateOf[node]].low; };
        auto isInput = [&](int node) { return node != 0 && gateOf[node] < 0; };
        auto cost = [&](int node) {
            if (node == 0) return 0;
            int inverters = (nativeLow(node) ? wantHigh[node] : wantLow[node]) > 0 ? 1 : 0;
            return inverters + (isInput(node) && wantHigh[node] + wantLow[node] > 0 ? 1 : 0);
        };
        auto count = [&](const RailGate& g, int d) {
            for (int i = 0; i < g.arity(); ++i)
                if (!(isInput(g.in[i].node) && g.ungated(i))) (g.low ? wantLow : wantHigh)[g.in[i].node] += d;
        };
        // Two registers feed gate i: either can be the gated one.
        auto swappable = [&](int i) {
            const RailGate& g = gates[i];
            return g.kind != RailGate::Kind::Mux2 && isInput(g.in[0].node) && isInput(g.in[1].node);
        };
        // Flips gate i's polarity, or swaps its operands; returns the change
        // in cost. Doing the same move again undoes it.
        auto flip = [&](int i, bool swap) {
            RailGate& g = gates[i];
            int touched[4] = {g.root, g.in[0].node, g.in[1].node, g.arity() == 3 ? g.in[2].node : 0};
            std::sort(touched, touched + 4);
            int k = (int)(std::unique(touched, touched + 4) - touched), d = 0;
            for (int t = 0; t < k; ++t) d -= cost(touched[t]);
            count(g, -1);
            if (swap) std::swap(g.in[0], g.in[1]);
            else g.low = !g.low;
            count(g, +1);
            for (int t = 0; t < k; ++t) d += cost(touched[t]);
            return d;
        };
        for (const Edge& e : g_.outputs()) (o_.wantLow ? wantLow : wantHigh)[e.node]++;
        std::vector<int> free;
        for (int i = 0; i < G; ++i) {
            if (gates[i].kind != RailGate::Kind::Mux2) free.push_back(i);
            // start: follow the first operand's native polarity
            gates[i].low = gates[i].kind != RailGate::Kind::Mux2 && nativeLow(gates[i].in[0].node);
            count(gates[i], +1);
        }
        if (free.empty()) return;
        // Depth of the deepest output in gate delays, inverters included.
        auto depth = [&]() {
            std::vector<int> at(N, 1);  // a read port is one gate
            auto arrival = [&](int node, bool low) { return at[node] + (node != 0 && nativeLow(node) != low ? 1 : 0); };
            for (const RailGate& g : gates) {
                int d = 0;
                for (int i = 0; i < g.arity(); ++i)
                    if (!(isInput(g.in[i].node) && g.ungated(i))) d = std::max(d, arrival(g.in[i].node, g.low));
                at[g.root] = d + 1;
            }
            int d = 0;
            for (const Edge& e : g_.outputs()) d = std::max(d, arrival(e.node, o_.wantLow));
            return d;
        };
        // Simulated annealing followed by descent, from several fixed seeds
        // (mt19937's sequence is standardized, so the netlist is
        // reproducible). The smallest result wins; among equals, the fastest.
        const std::vector<RailGate> start = gates;
        const std::vector<int> startHigh = wantHigh, startLow = wantLow;
        const int F = (int)free.size(), steps = std::max(4000, std::min(100000, 200 * F)), runs = F < 100 ? 12 : 6;
        std::vector<RailGate> best;
        int bestCost = 0, bestDepth = 0;
        for (int seed = 1; seed <= runs; ++seed) {
            gates = start; wantHigh = startHigh; wantLow = startLow;
            std::mt19937 rng((unsigned)seed);
            int cur = 0;
            for (int s = 0; s < steps; ++s) {
                int i = free[rng() % free.size()];
                bool swap = swappable(i) && (rng() >> 8) % 2;
                int d = flip(i, swap);
                // Accept an uphill move of d with probability 2^(-d * k), k
                // rising from 1 to 12 over the run.
                int k = 1 + 11 * s / steps;
                if (d > 0 && (rng() >> 8) >= (1u << 24 >> std::min(24, d * k))) flip(i, swap);
                else cur += d;
            }
            for (bool again = true; again;) {
                again = false;
                for (int i : free)
                    for (int swap = 0; swap < (swappable(i) ? 2 : 1); ++swap) {
                        int d = flip(i, swap);
                        if (d < 0) { cur += d; again = true; }
                        else flip(i, swap);
                    }
            }
            int dep = depth();
            if (best.empty() || cur < bestCost || (cur == bestCost && dep < bestDepth)) { best = gates; bestCost = cur; bestDepth = dep; }
        }
        gates = best;
    }
};

}  // namespace

std::vector<RailGate> mapRails(const Aig& aig, const RailMapOptions& opts) {
    return Mapper(aig, opts).run();
}

}  // namespace flax
