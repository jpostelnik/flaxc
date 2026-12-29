// aig.cpp -- AND-inverter graphs for expression sites (spec 6)
//
// Normalization (6.1): constants and duplicates are simplified on node
// creation, operands are ordered, and structural hashing merges identical
// ANDs. Operator templates (6.2) build adders, comparators and so on out
// of AND/XOR/OR; inversion is free (a complement flag on the edge).
#include "aig.h"

#include <algorithm>

#include "diag.h"

namespace flax {

Aig::Aig() {
    nodes_.push_back(NodeData{});  // node 0 = constant FALSE
}

Edge Aig::input(const std::string& var, int bit) {
    auto key = std::make_pair(var, bit);
    auto it = inputs_.find(key);
    if (it != inputs_.end()) return Edge{it->second, false};
    NodeData nd;
    nd.isInput = true; nd.var = var; nd.bit = bit;
    nodes_.push_back(nd);
    int id = (int)nodes_.size() - 1;
    inputs_[key] = id;
    return Edge{id, false};
}

Edge Aig::andGate(Edge a, Edge b) {
    if (a == zero() || b == zero()) return zero();
    if (a == one()) return b;
    if (b == one()) return a;
    if (a == b) return a;
    if (a.node == b.node) return zero();  // a & ~a
    // Rules that look one level down (6.1). Each returns an existing node or
    // an AND over older nodes, so they never add area and always terminate.
    auto isAnd = [&](Edge e) { return e.node != 0 && !nodes_[e.node].isInput; };
    for (int side = 0; side < 2; ++side) {
        const Edge x = side ? b : a, y = side ? a : b;
        if (!isAnd(y)) continue;
        const Edge p = nodes_[y.node].a, q = nodes_[y.node].b;
        if (!y.neg) {
            if (x == p || x == q) return y;                          // x & (x & q) = x & q
            if (x == negate(p) || x == negate(q)) return zero();     // x & (~x & q) = 0
        } else {
            if (x == negate(p) || x == negate(q)) return x;          // x & ~(~x & q) = x
            if (x == p) return andGate(x, negate(q));                // x & ~(x & q) = x & ~q
            if (x == q) return andGate(x, negate(p));
        }
    }
    if (a.neg && b.neg && isAnd(a) && isAnd(b)) {                    // ~(p & q) & ~(p & ~q) = ~p
        const NodeData &A = nodes_[a.node], &B = nodes_[b.node];
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
                if ((i ? A.b : A.a) == (j ? B.b : B.a) && (i ? A.a : A.b) == negate(j ? B.a : B.b))
                    return negate(i ? A.b : A.a);
    }
    if (b < a) std::swap(a, b);
    auto key = std::make_pair(a, b);
    auto it = hash_.find(key);
    if (it != hash_.end()) return Edge{it->second, false};
    NodeData nd;
    nd.a = a; nd.b = b;
    nodes_.push_back(nd);
    int id = (int)nodes_.size() - 1;
    hash_[key] = id;
    return Edge{id, false};
}

Edge Aig::xorGate(Edge a, Edge b) {
    return orGate(andGate(a, negate(b)), andGate(negate(a), b));
}

Edge Aig::mux(Edge c, Edge a, Edge b) {
    return orGate(andGate(c, a), andGate(negate(c), b));
}

std::vector<Edge> Aig::add(const std::vector<Edge>& a, const std::vector<Edge>& b, Edge carry, Edge* carryOut) {
    std::vector<Edge> s;
    size_t w = std::max(a.size(), b.size());
    for (size_t i = 0; i < w; ++i) {
        Edge ai = i < a.size() ? a[i] : zero();
        Edge bi = i < b.size() ? b[i] : zero();
        Edge x = xorGate(ai, bi);
        s.push_back(xorGate(x, carry));
        // Majority, written as a multiplexer on the propagate bit so that the
        // mapper can build it as one gate; with a constant carry in it is a
        // plain AND or OR.
        if (carry == zero()) carry = andGate(ai, bi);
        else if (carry == one()) carry = orGate(ai, bi);
        else carry = mux(x, carry, ai);
    }
    if (carryOut) *carryOut = carry;
    return s;
}

std::vector<Edge> Aig::constant(uint64_t v, int width) {
    std::vector<Edge> r;
    for (int i = 0; i < width; ++i) r.push_back(i < 64 && ((v >> i) & 1) ? one() : zero());
    return r;
}

void Aig::cleanup() {
    live_.assign(nodes_.size(), false);
    live_[0] = true;
    std::vector<int> stack;
    for (const Edge& e : outputs_) stack.push_back(e.node);
    while (!stack.empty()) {
        int n = stack.back(); stack.pop_back();
        if (live_[n]) continue;
        live_[n] = true;
        if (!nodes_[n].isInput && n != 0) { stack.push_back(nodes_[n].a.node); stack.push_back(nodes_[n].b.node); }
    }
}

int Aig::andCount() const {
    int c = 0;
    for (size_t i = 1; i < nodes_.size(); ++i) if (!nodes_[i].isInput && isLive((int)i)) ++c;
    return c;
}

std::vector<int> Aig::evaluate(const std::map<std::pair<std::string, int>, int>& inputs) const {
    std::vector<int> val(nodes_.size(), 0);
    for (size_t i = 1; i < nodes_.size(); ++i) {
        const NodeData& nd = nodes_[i];
        if (nd.isInput) {
            auto it = inputs.find(std::make_pair(nd.var, nd.bit));
            val[i] = it == inputs.end() ? 0 : (it->second & 1);
        } else {
            int a = val[nd.a.node] ^ (nd.a.neg ? 1 : 0);
            int b = val[nd.b.node] ^ (nd.b.neg ? 1 : 0);
            val[i] = a & b;  // operands always have smaller ids
        }
    }
    std::vector<int> out;
    for (const Edge& e : outputs_) out.push_back(val[e.node] ^ (e.neg ? 1 : 0));
    return out;
}

namespace {

using Vec = std::vector<Edge>;

// Balanced reduction, pairing left to right (spec 7.4 pairing rule).
Edge reduce(Aig& g, Vec xs, Edge (Aig::*op)(Edge, Edge)) {
    if (xs.empty()) throw InternalError{"aig: empty reduction"};
    while (xs.size() > 1) {
        Vec nx;
        for (size_t i = 0; i + 1 < xs.size(); i += 2) nx.push_back((g.*op)(xs[i], xs[i + 1]));
        if (xs.size() % 2) nx.push_back(xs.back());
        xs = nx;
    }
    return xs[0];
}

Vec resizeVec(Aig& g, Vec v, int w) {
    (void)g;
    v.resize((size_t)w, Aig::zero());
    return v;
}

Edge lessThan(Aig& g, const Vec& a, const Vec& b) {
    // a < b  <=>  no carry out of a + ~b + 1
    Vec nb;
    for (Edge e : b) nb.push_back(Aig::negate(e));
    Edge c;
    g.add(a, nb, Aig::one(), &c);
    return Aig::negate(c);
}

struct Context { const core::Process& proc; const std::set<std::string>* unwritten; };

Vec build(Aig& g, const Context& ctx, const core::Expr& e) {
    using K = core::Expr::Kind;
    switch (e.kind) {
    case K::Var: {
        const core::Var* v = ctx.proc.findVar(e.name);
        if (!v) throw InternalError{"aig: unknown variable " + e.name};
        if (ctx.unwritten && ctx.unwritten->count(e.name)) return g.constant(v->reset, e.width);
        Vec r;
        for (int i = 0; i < e.width; ++i) r.push_back(g.input(e.name, i));
        return r;
    }
    case K::Lit: return g.constant(e.value, e.width);
    case K::Binary: {
        const std::string& op = e.op;
        Vec a = build(g, ctx, *e.args[0]);
        Vec b = build(g, ctx, *e.args[1]);
        int w = (int)std::max(a.size(), b.size());
        a = resizeVec(g, a, w); b = resizeVec(g, b, w);
        if (op == "+") { Vec s = g.add(a, b, Aig::zero()); s.resize((size_t)e.width); return s; }
        if (op == "-") { Vec nb; for (Edge x : b) nb.push_back(Aig::negate(x)); Vec s = g.add(a, nb, Aig::one()); s.resize((size_t)e.width); return s; }
        if (op == "*") {
            Vec acc = g.constant(0, e.width);
            for (int j = 0; j < e.width; ++j) {
                if (j >= (int)b.size()) break;
                Vec pp(e.width, Aig::zero());
                for (int i = 0; i + j < e.width && i < (int)a.size(); ++i) pp[i + j] = g.andGate(a[i], b[j]);
                acc = g.add(acc, pp, Aig::zero());
                acc.resize((size_t)e.width);
            }
            return acc;
        }
        if (op == "&" || op == "|" || op == "^") {
            Vec r;
            for (int i = 0; i < e.width; ++i) {
                Edge x = i < (int)a.size() ? a[i] : Aig::zero();
                Edge y = i < (int)b.size() ? b[i] : Aig::zero();
                r.push_back(op == "&" ? g.andGate(x, y) : op == "|" ? g.orGate(x, y) : g.xorGate(x, y));
            }
            return r;
        }
        if (op == "==" || op == "!=") {
            Vec eqs;
            for (int i = 0; i < w; ++i) eqs.push_back(Aig::negate(g.xorGate(a[i], b[i])));
            Edge eq = reduce(g, eqs, &Aig::andGate);
            return Vec{op == "==" ? eq : Aig::negate(eq)};
        }
        if (op == "<") return Vec{lessThan(g, a, b)};
        if (op == "<=") return Vec{Aig::negate(lessThan(g, b, a))};
        if (op == ">") return Vec{lessThan(g, b, a)};
        if (op == ">=") return Vec{Aig::negate(lessThan(g, a, b))};
        if (op == "&&") return Vec{g.andGate(a[0], b[0])};
        if (op == "||") return Vec{g.orGate(a[0], b[0])};
        throw InternalError{"aig: unknown binary operator " + op};
    }
    case K::Unary: {
        Vec a = build(g, ctx, *e.args[0]);
        if (e.op == "~") { Vec r; for (Edge x : a) r.push_back(Aig::negate(x)); return r; }
        if (e.op == "!") return Vec{Aig::negate(a[0])};
        if (e.op == "neg") {
            Vec na; for (Edge x : a) na.push_back(Aig::negate(x));
            Vec s = g.add(g.constant(0, (int)a.size()), na, Aig::one());
            s.resize(a.size());
            return s;
        }
        throw InternalError{"aig: unknown unary operator " + e.op};
    }
    case K::Shift: {
        Vec a = build(g, ctx, *e.args[0]);
        int w = (int)a.size();
        Vec r(w, Aig::zero());
        for (int i = 0; i < w; ++i) {
            int src = e.op == "<<" ? i - e.amount : i + e.amount;
            if (src >= 0 && src < w) r[i] = a[src];
        }
        return r;
    }
    case K::Mux: {
        Vec c = build(g, ctx, *e.args[0]);
        Vec a = build(g, ctx, *e.args[1]);
        Vec b = build(g, ctx, *e.args[2]);
        Vec r;
        for (int i = 0; i < e.width; ++i)
            r.push_back(g.mux(c[0], i < (int)a.size() ? a[i] : Aig::zero(), i < (int)b.size() ? b[i] : Aig::zero()));
        return r;
    }
    case K::Bit: {
        Vec a = build(g, ctx, *e.args[0]);
        return Vec{a[(size_t)e.lo]};
    }
    case K::Slice: {
        Vec a = build(g, ctx, *e.args[0]);
        return Vec(a.begin() + e.lo, a.begin() + e.hi + 1);
    }
    case K::Concat: {
        Vec r;  // first arg is the MSB: build from the last arg up
        for (size_t k = e.args.size(); k-- > 0;) {
            Vec part = build(g, ctx, *e.args[k]);
            r.insert(r.end(), part.begin(), part.end());
        }
        return r;
    }
    case K::Zext: {
        Vec a = build(g, ctx, *e.args[0]);
        return resizeVec(g, a, e.width);
    }
    case K::Trunc: {
        Vec a = build(g, ctx, *e.args[0]);
        a.resize((size_t)e.width);
        return a;
    }
    }
    throw InternalError{"aig: unknown expression kind"};
}

}  // namespace

Aig buildAig(const core::Expr& e, const core::Process& proc, const std::set<std::string>* unwritten) {
    Aig g;
    Vec outs = build(g, Context{proc, unwritten}, e);
    if ((int)outs.size() != e.width) throw InternalError{"aig: width mismatch for expression " + core::dumpExpr(e)};
    g.setOutputs(outs);
    g.cleanup();
    return g;
}

}  // namespace flax
