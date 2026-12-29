// opt.cpp -- Core IR optimizations (spec 5.6)
//
// Four passes, run per process after lowering:
//
//   0. Constants. A variable nobody writes is replaced by its reset value,
//      an expression whose logic folds to a constant becomes a literal, and
//      a Case whose selector is a known constant becomes the chosen branch.
//   1. Copy propagation. After `v = e` where e is pure wiring (a literal, a
//      variable, or slices / bits / extensions of one), later reads of v in
//      the same sequence read e instead, until a statement that writes v or
//      e's source variable. A use is never rewritten so that one action
//      reads and writes the same register (spec 8.5): such a statement
//      writes e's source, which ends the propagation first.
//   2. Dead code. A backward liveness analysis (loops iterate to a fixed
//      point; the process loop carries values around) deletes assignments
//      to variables nobody reads before they are written again, and turns
//      receives into dead variables into discarding receives. Channel
//      actions are never removed.
//   3. Parallelization. Consecutive statements of a sequence that share no
//      variable conflict (no read-write or write-write overlap) are grouped
//      into a par, with at most one channel action per group, so channel
//      actions keep their order. A channel action never shares a group with
//      a loop: the loop may not end, and then a later action must not
//      happen. Assignments are internal, so running them concurrently with
//      a neighbour is invisible from outside.
//
// Passes 0 to 2 repeat until nothing changes; pass 3 runs last.
#include "opt.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "aig.h"
#include "diag.h"

namespace flax {

namespace {

using core::Expr;
using core::ExprPtr;
using core::Node;
using core::NodePtr;
using VarSet = std::set<std::string>;

// ---- expression helpers ----

void exprReads(const Expr& e, VarSet& out) {
    if (e.kind == Expr::Kind::Var) out.insert(e.name);
    for (const auto& a : e.args) exprReads(*a, out);
}

// Pure wiring: no gates when used inside another expression.
bool isWiring(const Expr& e) {
    switch (e.kind) {
    case Expr::Kind::Lit:
    case Expr::Kind::Var:
        return true;
    case Expr::Kind::Slice:
    case Expr::Kind::Bit:
    case Expr::Kind::Zext:
    case Expr::Kind::Trunc:
        return isWiring(*e.args[0]);
    default:
        return false;
    }
}

// Replaces every Var(v) in *e by a copy of `rep`; returns how many.
int substituteExpr(ExprPtr& e, const std::string& v, const Expr& rep) {
    if (e->kind == Expr::Kind::Var && e->name == v) {
        if (e->width != rep.width) throw InternalError{"opt: width mismatch substituting " + v};
        e = rep.clone();
        return 1;
    }
    int n = 0;
    for (auto& a : e->args) n += substituteExpr(a, v, rep);
    return n;
}

// ---- node helpers ----

void nodeWrites(const Node& n, VarSet& out) {
    if (n.kind == Node::Kind::Assign) out.insert(n.var);
    if (n.kind == Node::Kind::Recv && !n.var.empty()) out.insert(n.var);
    for (const auto& c : n.children) nodeWrites(*c, out);
}

void nodeReads(const Node& n, VarSet& out) {
    if (n.expr) exprReads(*n.expr, out);
    if (n.kind == Node::Kind::Case || n.kind == Node::Kind::WhileC) out.insert(n.var);
    for (const auto& c : n.children) nodeReads(*c, out);
}

bool hasComm(const Node& n) {
    if (n.kind == Node::Kind::Send || n.kind == Node::Kind::Recv) return true;
    for (const auto& c : n.children) if (hasComm(*c)) return true;
    return false;
}

bool hasLoop(const Node& n) {
    if (n.kind == Node::Kind::WhileC) return true;
    for (const auto& c : n.children) if (hasLoop(*c)) return true;
    return false;
}

bool intersects(const VarSet& a, const VarSet& b) {
    for (const auto& x : a) if (b.count(x)) return true;
    return false;
}

NodePtr mkSkip() {
    auto n = std::make_unique<Node>();
    n->kind = Node::Kind::Skip;
    return n;
}

// Rebuilds a Seq or Par from children: Skips dropped, nested Seqs flattened
// into a Seq, 0 children -> Skip, 1 -> that child (spec L1, L2).
NodePtr compose(Node::Kind kind, std::vector<NodePtr> in) {
    std::vector<NodePtr> kids;
    for (auto& n : in) {
        if (n->kind == Node::Kind::Skip) continue;
        if (kind == Node::Kind::Seq && n->kind == Node::Kind::Seq) {
            for (auto& c : n->children) kids.push_back(std::move(c));
        } else {
            kids.push_back(std::move(n));
        }
    }
    if (kids.empty()) return mkSkip();
    if (kids.size() == 1) return std::move(kids[0]);
    auto node = std::make_unique<Node>();
    node->kind = kind;
    node->children = std::move(kids);
    return node;
}

class ProcOptimizer {
public:
    ProcOptimizer(core::Process& p, OptStats& st) : p_(p), st_(st) {}

    void run() {
        for (int round = 0; round < 8; ++round) {
            int before = changes();
            constants();
            if (p_.init) copyProp(*p_.init);
            copyProp(*p_.body);
            deadCode();
            if (changes() == before) break;
        }
        if (p_.init) p_.init = parallelize(std::move(p_.init));
        p_.body = parallelize(std::move(p_.body));
        pruneVars();
    }

private:
    core::Process& p_;
    OptStats& st_;

    int changes() const {
        return st_.constantsFolded + st_.copiesPropagated + st_.assignsRemoved + st_.recvsDiscarded;
    }

    // ---- 0. constants ----

    // The branch a Case takes when its selector register holds `value`.
    static size_t branchFor(const Node& n, uint64_t value) {
        if (n.mode == Node::CaseMode::Bit) return (value & 1) ? 0 : 1;
        for (size_t k = 0; k < n.children.size(); ++k)
            if ((value >> k) & 1) return k;
        throw InternalError{"opt: constant one-hot selector " + n.var + " has no bit set"};
    }

    void foldExprs(Node& n) {
        if (n.expr && n.expr->kind != Expr::Kind::Lit && n.expr->width <= 64) {
            Aig g = buildAig(*n.expr, p_);
            uint64_t value = 0;
            bool constant = true;
            for (size_t b = 0; b < g.outputs().size(); ++b) {
                if (g.outputs()[b].node != 0) { constant = false; break; }
                if (g.outputs()[b].neg) value |= uint64_t(1) << b;
            }
            if (constant) {
                auto lit = std::make_unique<Expr>();
                lit->kind = Expr::Kind::Lit;
                lit->width = n.expr->width;
                lit->value = value;
                n.expr = std::move(lit);
                ++st_.constantsFolded;
            }
        }
        for (auto& c : n.children) foldExprs(*c);
    }

    // Never-written variables have no register (spec 4.7), so nothing, a Case
    // selector in particular, may be left referring to one.
    void constants() {
        VarSet written, read;
        if (p_.init) { nodeWrites(*p_.init, written); nodeReads(*p_.init, read); }
        nodeWrites(*p_.body, written);
        nodeReads(*p_.body, read);
        for (const auto& v : p_.vars) {
            if (written.count(v.name) || !read.count(v.name) || v.width > 64) continue;
            Expr lit;
            lit.kind = Expr::Kind::Lit;
            lit.width = v.width;
            lit.value = v.reset;
            if (p_.init) st_.constantsFolded += substituteNode(*p_.init, v.name, lit);
            st_.constantsFolded += substituteNode(*p_.body, v.name, lit);
        }
        if (p_.init) foldExprs(*p_.init);
        foldExprs(*p_.body);
    }

    // ---- 1. copy propagation ----

    // Rewrites uses of v as `rep` inside n (which must not write v or rep's
    // sources). A Case/WhileC selector can only be renamed, so it changes
    // only when rep is a plain variable of the same width; a Case on a
    // literal is replaced by the branch it takes.
    int substituteNode(Node& n, const std::string& v, const Expr& rep) {
        int k = 0;
        if (n.kind == Node::Kind::Case && n.var == v && rep.kind == Expr::Kind::Lit) {
            NodePtr taken = std::move(n.children[branchFor(n, rep.value)]);
            n = std::move(*taken);
            ++k;
        }
        if (n.expr) k += substituteExpr(n.expr, v, rep);
        if ((n.kind == Node::Kind::Case || n.kind == Node::Kind::WhileC) && n.var == v &&
            rep.kind == Expr::Kind::Var && rep.width == p_.findVar(v)->width) {
            n.var = rep.name;
            ++k;
        }
        for (auto& c : n.children) k += substituteNode(*c, v, rep);
        return k;
    }

    void copyProp(Node& n) {
        for (auto& c : n.children) copyProp(*c);
        if (n.kind != Node::Kind::Seq) return;
        for (size_t i = 0; i < n.children.size(); ++i) {
            const Node& cp = *n.children[i];
            if (cp.kind != Node::Kind::Assign || !isWiring(*cp.expr)) continue;
            const std::string v = cp.var;
            VarSet src;
            exprReads(*cp.expr, src);
            if (src.count(v)) continue;  // cannot happen after L3; be safe
            VarSet stop = src;
            stop.insert(v);
            for (size_t j = i + 1; j < n.children.size(); ++j) {
                Node& use = *n.children[j];
                VarSet w;
                nodeWrites(use, w);
                if (intersects(w, stop)) break;
                st_.copiesPropagated += substituteNode(use, v, *cp.expr);
            }
        }
    }

    // ---- 2. dead code ----

    // Live-in of n given live-out, without changing anything.
    VarSet liveIn(const Node& n, const VarSet& out) {
        switch (n.kind) {
        case Node::Kind::Skip: return out;
        case Node::Kind::Assign: {
            VarSet in = out;
            in.erase(n.var);
            exprReads(*n.expr, in);
            return in;
        }
        case Node::Kind::Send: {
            VarSet in = out;
            if (n.expr) exprReads(*n.expr, in);
            return in;
        }
        case Node::Kind::Recv: {
            VarSet in = out;
            if (!n.var.empty()) in.erase(n.var);
            return in;
        }
        case Node::Kind::Seq: {
            VarSet live = out;
            for (size_t i = n.children.size(); i-- > 0;) live = liveIn(*n.children[i], live);
            return live;
        }
        case Node::Kind::Par: {
            // Branches start together; a variable is live before the par if
            // any branch needs it (E014: branches never share a written var).
            VarSet in;
            for (const auto& c : n.children) {
                VarSet b = liveIn(*c, out);
                in.insert(b.begin(), b.end());
            }
            return in;
        }
        case Node::Kind::Case: {
            VarSet in;
            for (const auto& c : n.children) {
                VarSet b = liveIn(*c, out);
                in.insert(b.begin(), b.end());
            }
            in.insert(n.var);
            return in;
        }
        case Node::Kind::WhileC: return whileHead(n, out);
        }
        throw InternalError{"opt: unknown node kind"};
    }

    // Live set at a WhileC's test: exit liveness, the condition, and
    // whatever the body needs, iterated to a fixed point.
    VarSet whileHead(const Node& n, const VarSet& out) {
        VarSet head = out;
        head.insert(n.var);
        for (;;) {
            VarSet next = out;
            next.insert(n.var);
            VarSet b = liveIn(*n.children[0], head);
            next.insert(b.begin(), b.end());
            if (next == head) return head;
            head = next;
        }
    }

    // Removes dead assignments in n given live-out; returns the new node.
    NodePtr dce(NodePtr n, const VarSet& out) {
        switch (n->kind) {
        case Node::Kind::Assign:
            if (!out.count(n->var)) { ++st_.assignsRemoved; return mkSkip(); }
            return n;
        case Node::Kind::Recv:
            if (!n->var.empty() && !out.count(n->var)) { ++st_.recvsDiscarded; n->var.clear(); }
            return n;
        case Node::Kind::Seq: {
            std::vector<NodePtr> kids(n->children.size());
            VarSet live = out;
            for (size_t i = n->children.size(); i-- > 0;) {
                VarSet in = liveIn(*n->children[i], live);
                kids[i] = dce(std::move(n->children[i]), live);
                live = in;
            }
            return compose(Node::Kind::Seq, std::move(kids));
        }
        case Node::Kind::Par: {
            std::vector<NodePtr> kids;
            for (auto& c : n->children) kids.push_back(dce(std::move(c), out));
            return compose(Node::Kind::Par, std::move(kids));
        }
        case Node::Kind::Case:
            // Children keep their slots: a Case's arity is fixed by its selector.
            for (auto& c : n->children) c = dce(std::move(c), out);
            return n;
        case Node::Kind::WhileC: {
            VarSet head = whileHead(*n, out);
            n->children[0] = dce(std::move(n->children[0]), head);
            return n;
        }
        default:
            return n;
        }
    }

    void deadCode() {
        // The process loop runs forever: its live-out is its own live-in.
        VarSet loop;
        for (;;) {
            VarSet next = liveIn(*p_.body, loop);
            if (next == loop) break;
            loop = next;
        }
        p_.body = dce(std::move(p_.body), loop);
        if (p_.init) {
            p_.init = dce(std::move(p_.init), loop);
            if (p_.init->kind == Node::Kind::Skip) p_.init.reset();
        }
    }

    // ---- 3. parallelization ----

    struct Item {
        NodePtr node;
        VarSet reads, writes;
        bool comm, loop;
    };

    NodePtr parallelize(NodePtr n) {
        for (auto& c : n->children) c = parallelize(std::move(c));
        if (n->kind != Node::Kind::Seq) return n;
        std::vector<NodePtr> out;
        std::vector<Item> group;
        auto flush = [&]() {
            if (group.empty()) return;
            if (group.size() == 1) {
                out.push_back(std::move(group[0].node));
            } else {
                std::vector<NodePtr> kids;
                for (auto& it : group) kids.push_back(std::move(it.node));
                out.push_back(compose(Node::Kind::Par, std::move(kids)));
                ++st_.parsCreated;
            }
            group.clear();
        };
        for (auto& c : n->children) {
            Item it;
            nodeReads(*c, it.reads);
            nodeWrites(*c, it.writes);
            it.comm = hasComm(*c);
            it.loop = hasLoop(*c);
            it.node = std::move(c);
            bool fits = !group.empty();
            for (const auto& g : group) {
                if (intersects(it.writes, g.reads) || intersects(it.writes, g.writes) ||
                    intersects(g.writes, it.reads) || (it.comm && g.comm) ||
                    (it.comm && g.loop) || (it.loop && g.comm)) {
                    fits = false;
                    break;
                }
            }
            if (!fits) flush();
            group.push_back(std::move(it));
        }
        flush();
        return compose(Node::Kind::Seq, std::move(out));
    }

    // ---- cleanup ----

    void pruneVars() {
        VarSet used;
        if (p_.init) { nodeReads(*p_.init, used); nodeWrites(*p_.init, used); }
        nodeReads(*p_.body, used);
        nodeWrites(*p_.body, used);
        std::vector<core::Var> keep;
        for (auto& v : p_.vars) {
            if (used.count(v.name)) keep.push_back(v);
            else ++st_.varsRemoved;
        }
        p_.vars = std::move(keep);
    }
};

}  // namespace

void optimizeProgram(core::Program& prog, const OptOptions& opts, OptStats& stats) {
    if (opts.level <= 0) return;
    for (auto& p : prog.procs) {
        ProcOptimizer po(p, stats);
        po.run();
    }
}

}  // namespace flax
