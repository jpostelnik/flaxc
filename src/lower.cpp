// lower.cpp -- AST to Core IR (spec 5.2-5.4, rules L1-L9) and E018
//
// Lowering is a pre-order walk: a rule allocates its temporaries before it
// lowers its children, so temp numbers follow source order. Constant
// guards are folded using the isConst annotations sema produced.
#include "lower.h"

#include <map>

#include "consteval.h"

namespace flax {

namespace {

using core::Expr;
using core::ExprPtr;
using core::Node;
using core::NodePtr;

NodePtr mkNode(Node::Kind k) {
    auto n = std::make_unique<Node>();
    n->kind = k;
    return n;
}
NodePtr mkSkip() { return mkNode(Node::Kind::Skip); }

ExprPtr mkVar(const std::string& name, int w) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Var; e->name = name; e->width = w;
    return e;
}
ExprPtr mkLit(uint64_t v, int w) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Lit; e->value = v; e->width = w;
    return e;
}
ExprPtr mkBinary(const std::string& op, ExprPtr a, ExprPtr b, int w) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Binary; e->op = op; e->width = w;
    e->args.push_back(std::move(a)); e->args.push_back(std::move(b));
    return e;
}
ExprPtr mkUnary(const std::string& op, ExprPtr a, int w) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Unary; e->op = op; e->width = w;
    e->args.push_back(std::move(a));
    return e;
}
// Zero-extends or truncates `a` to `w`; no node if the width already matches.
ExprPtr resize(ExprPtr a, int w) {
    if (a->width == w) return a;
    auto e = std::make_unique<Expr>();
    e->kind = a->width < w ? Expr::Kind::Zext : Expr::Kind::Trunc;
    e->width = w;
    e->args.push_back(std::move(a));
    return e;
}

bool readsVar(const flax::Expr& e, const std::string& v) {
    if (e.kind == flax::Expr::Kind::Ident && e.ref == flax::Expr::Ref::Var && e.name == v) return true;
    for (const auto& a : e.args) if (readsVar(*a, v)) return true;
    return false;
}

// `x = x` possibly wrapped in width-preserving casts (L3).
bool isSelfAssign(const flax::Expr& e, const std::string& v, int w) {
    const flax::Expr* p = &e;
    while (p->kind == flax::Expr::Kind::Cast && p->width == w) p = p->args[0].get();
    return p->kind == flax::Expr::Kind::Ident && p->ref == flax::Expr::Ref::Var && p->name == v && p->width == w;
}

class ProcLowerer {
public:
    ProcLowerer(const ProcessDecl& p, core::Process& out, DiagSink& d) : p_(p), out_(out), diag_(d) {}

    bool run() {
        out_.name = p_.name;
        for (const auto& pt : p_.ports) out_.ports.push_back({pt.isInput, pt.name, pt.width});
        for (const auto& v : p_.vars) out_.vars.push_back({v.name, v.width, v.resetValue});
        // L9
        NodePtr init = lowerList(p_.init);
        out_.init = init->kind == Node::Kind::Skip ? nullptr : std::move(init);
        out_.body = lowerStmt(*p_.loopBody);
        if (!hasComm(*out_.body)) {
            diag_.error(p_.loopBody->loc, "E018", "loop body of process '" + p_.name + "' performs no communication");
            return false;
        }
        return true;
    }

private:
    const ProcessDecl& p_;
    core::Process& out_;
    DiagSink& diag_;
    int counter_ = 0;

    std::string temp(const char* prefix, int width) {
        std::string name = std::string(prefix) + std::to_string(counter_++);
        out_.vars.push_back({name, width, 0});
        return name;
    }
    std::string tempChan(int width) {
        std::string name = "_K" + std::to_string(counter_++);
        out_.chans.push_back({name, width});
        return name;
    }

    static bool hasComm(const Node& n) {
        if (n.kind == Node::Kind::Send || n.kind == Node::Kind::Recv) return true;
        for (const auto& c : n.children) if (hasComm(*c)) return true;
        return false;
    }

    // ---- expressions ----

    // Converts an analyzed AST expression to Core IR at its own width.
    ExprPtr convert(const flax::Expr& e) {
        if (e.isConst) return mkLit(maskToWidth(e.constVal, e.width), e.width);
        switch (e.kind) {
        case flax::Expr::Kind::Lit: return mkLit(e.litValue, e.width);
        case flax::Expr::Kind::Ident: return mkVar(e.name, e.width);
        case flax::Expr::Kind::Unary: {
            ExprPtr a = convert(*e.args[0]);
            return mkUnary(e.op == "-" ? "neg" : e.op, std::move(a), e.width);
        }
        case flax::Expr::Kind::Binary: {
            const std::string& op = e.op;
            if (op == "<<" || op == ">>") {
                auto s = std::make_unique<Expr>();
                s->kind = Expr::Kind::Shift; s->op = op; s->width = e.width; s->amount = e.shiftAmt;
                s->args.push_back(convert(*e.args[0]));
                return s;
            }
            const flax::Expr& a = *e.args[0];
            const flax::Expr& b = *e.args[1];
            int w = a.width > b.width ? a.width : b.width;
            ExprPtr ca = resize(convert(a), w);
            ExprPtr cb = resize(convert(b), w);
            return mkBinary(op, std::move(ca), std::move(cb), e.width);
        }
        case flax::Expr::Kind::Ternary: {
            auto m = std::make_unique<Expr>();
            m->kind = Expr::Kind::Mux; m->width = e.width;
            m->args.push_back(convert(*e.args[0]));
            m->args.push_back(resize(convert(*e.args[1]), e.width));
            m->args.push_back(resize(convert(*e.args[2]), e.width));
            return m;
        }
        case flax::Expr::Kind::Index: {
            auto b = std::make_unique<Expr>();
            b->kind = Expr::Kind::Bit; b->width = 1; b->lo = e.lo; b->hi = e.lo;
            b->args.push_back(convert(*e.args[0]));
            return b;
        }
        case flax::Expr::Kind::Slice: {
            auto s = std::make_unique<Expr>();
            s->kind = Expr::Kind::Slice; s->width = e.width; s->hi = e.hi; s->lo = e.lo;
            s->args.push_back(convert(*e.args[0]));
            return s;
        }
        case flax::Expr::Kind::Concat: {
            auto c = std::make_unique<Expr>();
            c->kind = Expr::Kind::Concat; c->width = e.width;
            for (const auto& a : e.args) c->args.push_back(convert(*a));
            return c;
        }
        case flax::Expr::Kind::Cast: return resize(convert(*e.args[0]), e.castWidth);
        case flax::Expr::Kind::BoolCast: {
            ExprPtr a = convert(*e.args[0]);
            int w = a->width;
            return mkBinary("!=", std::move(a), mkLit(0, w), 1);
        }
        }
        throw InternalError{"lower: unknown expression kind"};
    }

    // Converts and resizes to the target width (Assign / Send).
    ExprPtr convertTo(const flax::Expr& e, int w) { return resize(convert(e), w); }

    // ---- statements ----

    // Builds a Seq (or Par) from lowered children (L1, L2): nested Seqs are
    // flattened into a Seq, and Skip children are dropped, since each would
    // cost a sequencer stage (or a join input) and do nothing. No children
    // left -> Skip; one -> that child.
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
        NodePtr node = mkNode(kind);
        node->children = std::move(kids);
        return node;
    }

    NodePtr lowerList(const std::vector<StmtPtr>& stmts) {
        std::vector<NodePtr> kids;
        for (const auto& s : stmts) kids.push_back(lowerStmt(*s));
        return compose(Node::Kind::Seq, std::move(kids));
    }

    NodePtr seqOf(NodePtr a, NodePtr b) {
        std::vector<NodePtr> kids;
        kids.push_back(std::move(a));
        kids.push_back(std::move(b));
        return compose(Node::Kind::Seq, std::move(kids));
    }

    NodePtr lowerStmt(const Stmt& s) {
        switch (s.kind) {
        case Stmt::Kind::Skip: return mkSkip();
        case Stmt::Kind::Block: return lowerList(s.stmts);        // L1
        case Stmt::Kind::Par: {                                   // L2
            std::vector<NodePtr> kids;
            for (const auto& c : s.stmts) kids.push_back(lowerStmt(*c));
            return compose(Node::Kind::Par, std::move(kids));
        }
        case Stmt::Kind::Assign: {                                // L3
            const VarDecl* v = findVar(p_, s.target);
            int w = v->width;
            if (isSelfAssign(*s.expr, s.target, w)) {
                diag_.warning(s.loc, "W003", "assignment '" + s.target + " = " + s.target + "' has no effect");
                return mkSkip();
            }
            if (readsVar(*s.expr, s.target)) {
                std::string t = temp("_t", w);
                NodePtr a1 = mkNode(Node::Kind::Assign); a1->var = t; a1->expr = convertTo(*s.expr, w);
                NodePtr a2 = mkNode(Node::Kind::Assign); a2->var = s.target; a2->expr = mkVar(t, w);
                return seqOf(std::move(a1), std::move(a2));
            }
            NodePtr a = mkNode(Node::Kind::Assign);
            a->var = s.target;
            a->expr = convertTo(*s.expr, w);
            return a;
        }
        case Stmt::Kind::Send: {                                  // L4
            NodePtr n = mkNode(Node::Kind::Send);
            n->chan = s.target;
            if (s.expr) n->expr = convertTo(*s.expr, findPort(p_, s.target)->width);
            return n;
        }
        case Stmt::Kind::Recv: {
            NodePtr n = mkNode(Node::Kind::Recv);
            n->chan = s.target;
            n->var = s.var;
            return n;
        }
        case Stmt::Kind::If: return lowerIf(s);                   // L5
        case Stmt::Kind::While: {                                 // L6
            const flax::Expr& g = *s.conds[0];
            if (g.isConst && g.constVal == 0) return mkSkip();
            std::string c = temp("_c", 1);
            bool forever = g.isConst && g.constVal == 1;
            if (forever) diag_.warning(s.loc, "W004", "'while (true)' never exits; code after it is unreachable");
            auto guard = [&]() { NodePtr a = mkNode(Node::Kind::Assign); a->var = c; a->expr = forever ? mkLit(1, 1) : convertTo(g, 1); return a; };
            NodePtr first = guard();
            NodePtr body = lowerStmt(*s.blocks[0]);
            NodePtr w = mkNode(Node::Kind::WhileC);
            w->var = c;
            w->children.push_back(seqOf(std::move(body), guard()));
            return seqOf(std::move(first), std::move(w));
        }
        case Stmt::Kind::DoWhile: {                               // L7
            const flax::Expr& g = *s.conds[0];
            if (g.isConst && g.constVal == 0) return lowerStmt(*s.blocks[0]);
            std::string c = temp("_c", 1);
            bool forever = g.isConst && g.constVal == 1;
            if (forever) diag_.warning(s.loc, "W004", "'do ... while (true)' never exits; code after it is unreachable");
            NodePtr first = mkNode(Node::Kind::Assign); first->var = c; first->expr = mkLit(1, 1);
            NodePtr body = lowerStmt(*s.blocks[0]);
            NodePtr again = mkNode(Node::Kind::Assign); again->var = c; again->expr = forever ? mkLit(1, 1) : convertTo(g, 1);
            NodePtr w = mkNode(Node::Kind::WhileC);
            w->var = c;
            w->children.push_back(seqOf(std::move(body), std::move(again)));
            return seqOf(std::move(first), std::move(w));
        }
        case Stmt::Kind::Select: return lowerSelect(s);           // L8
        }
        throw InternalError{"lower: unknown statement kind"};
    }

    NodePtr lowerIf(const Stmt& s) {
        // constant folding of guards
        std::vector<const flax::Expr*> guards;
        std::vector<const Stmt*> blocks;
        for (size_t i = 0; i < s.conds.size(); ++i) {
            const flax::Expr& g = *s.conds[i];
            if (g.isConst && g.constVal == 0) continue;
            if (g.isConst && g.constVal == 1) {
                if (guards.empty()) return lowerStmt(*s.blocks[i]);
                // a true guard after non-constant ones acts as the else
                NodePtr r = buildCase(guards, blocks, s.blocks[i].get());
                return r;
            }
            guards.push_back(&g);
            blocks.push_back(s.blocks[i].get());
        }
        if (guards.empty()) return s.elseBlock ? lowerStmt(*s.elseBlock) : mkSkip();
        return buildCase(guards, blocks, s.elseBlock.get());
    }

    NodePtr buildCase(const std::vector<const flax::Expr*>& guards, const std::vector<const Stmt*>& blocks,
                      const Stmt* elseBlock) {
        size_t m = guards.size();
        size_t n = m + 1;
        if (n == 2) {
            std::string sv = temp("_s", 1);
            NodePtr a = mkNode(Node::Kind::Assign); a->var = sv; a->expr = convertTo(*guards[0], 1);
            NodePtr c = mkNode(Node::Kind::Case); c->var = sv; c->mode = Node::CaseMode::Bit;
            c->children.push_back(lowerStmt(*blocks[0]));
            c->children.push_back(elseBlock ? lowerStmt(*elseBlock) : mkSkip());
            return seqOf(std::move(a), std::move(c));
        }
        std::string sv = temp("_s", (int)n);
        // bit k-1 = Gk && !G1 && ... && !G(k-1); bit n-1 = !G1 && ... && !Gm
        std::vector<ExprPtr> bits;  // LSB first
        for (size_t k = 0; k < m; ++k) {
            ExprPtr acc = convertTo(*guards[k], 1);
            for (size_t j = 0; j < k; ++j)
                acc = mkBinary("&&", std::move(acc), mkUnary("!", convertTo(*guards[j], 1), 1), 1);
            bits.push_back(std::move(acc));
        }
        ExprPtr last = mkUnary("!", convertTo(*guards[0], 1), 1);
        for (size_t j = 1; j < m; ++j) last = mkBinary("&&", std::move(last), mkUnary("!", convertTo(*guards[j], 1), 1), 1);
        bits.push_back(std::move(last));
        auto concat = std::make_unique<Expr>();
        concat->kind = Expr::Kind::Concat; concat->width = (int)n;
        for (size_t k = bits.size(); k-- > 0;) concat->args.push_back(std::move(bits[k]));  // MSB first
        NodePtr a = mkNode(Node::Kind::Assign); a->var = sv; a->expr = std::move(concat);
        NodePtr c = mkNode(Node::Kind::Case); c->var = sv; c->mode = Node::CaseMode::OneHot;
        for (size_t k = 0; k < m; ++k) c->children.push_back(lowerStmt(*blocks[k]));
        c->children.push_back(elseBlock ? lowerStmt(*elseBlock) : mkSkip());
        return seqOf(std::move(a), std::move(c));
    }

    NodePtr lowerSelect(const Stmt& s) {
        size_t n = s.arms.size();
        if (n == 1) {
            const SelectArm& arm = s.arms[0];
            NodePtr r = mkNode(Node::Kind::Recv); r->chan = arm.chan; r->var = arm.var;
            return seqOf(std::move(r), lowerStmt(*arm.block));
        }
        int wp = 0;
        for (const auto& arm : s.arms) { int w = findPort(p_, arm.chan)->width; if (w > wp) wp = w; }
        int kw = (int)n + wp;
        std::string kch = tempChan(kw);
        std::string kv = temp("_k", kw);
        core::ArbMerge am;
        am.chan = kch; am.nArms = (int)n; am.payloadWidth = wp;
        for (const auto& arm : s.arms) am.arms.push_back(arm.chan);
        out_.arbs.push_back(am);
        NodePtr recv = mkNode(Node::Kind::Recv); recv->chan = kch; recv->var = kv;
        NodePtr c = mkNode(Node::Kind::Case); c->var = kv; c->mode = Node::CaseMode::OneHot;
        for (const auto& arm : s.arms) {
            int w = findPort(p_, arm.chan)->width;
            if (!arm.var.empty() && w >= 1) {
                auto sl = std::make_unique<Expr>();
                sl->kind = Expr::Kind::Slice; sl->width = w; sl->hi = (int)n + w - 1; sl->lo = (int)n;
                sl->args.push_back(mkVar(kv, kw));
                NodePtr a = mkNode(Node::Kind::Assign); a->var = arm.var; a->expr = std::move(sl);
                c->children.push_back(seqOf(std::move(a), lowerStmt(*arm.block)));
            } else {
                c->children.push_back(lowerStmt(*arm.block));
            }
        }
        return seqOf(std::move(recv), std::move(c));
    }
};

}  // namespace

bool lowerProgram(const File& file, core::Program& out, DiagSink& diag) {
    if (file.selectedTop < 0) throw InternalError{"lower: no top selected"};
    const TopDecl& top = file.tops[file.selectedTop];
    out.topName = top.name;
    for (const auto& p : top.ports) out.topPorts.push_back({p.isInput, p.name, p.width});
    for (const auto& c : top.chans) out.topChans.push_back({c.name, c.width});
    bool ok = true;
    std::map<std::string, bool> done;
    for (const auto& in : top.insts) {
        out.insts.push_back({in.name, in.process, in.args});
        if (done.count(in.process)) continue;
        done[in.process] = true;
        const ProcessDecl* p = findProcess(file, in.process);
        if (!p) throw InternalError{"lower: process not found after sema"};
        core::Process cp;
        ProcLowerer pl(*p, cp, diag);
        if (!pl.run()) ok = false;
        out.procs.push_back(std::move(cp));
    }
    return ok;
}

}  // namespace flax
