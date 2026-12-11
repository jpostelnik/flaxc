// sema.cpp -- semantic analysis (spec 4.3-4.9)
//
// Two passes over every expression: a bottom-up pass that infers widths
// (literals and constants stay "unsized", width 0, until something sized
// is next to them), and a top-down sizeTo() that pushes the context width
// into whatever is still unsized. Constant subtrees are folded along the
// way (isConst/constVal). Statement rules, par races, select rules and
// top-level binding follow.
#include "sema.h"

#include <map>
#include <set>
#include <string>
#include <vector>

#include "consteval.h"
#include "lexer.h"

namespace flax {

namespace {

bool isCmpOp(const std::string& op) {
    return op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
}
bool isArithOp(const std::string& op) {
    return op == "+" || op == "-" || op == "*" || op == "&" || op == "|" || op == "^";
}

struct ProcCtx {
    ProcessDecl* proc = nullptr;
    std::map<std::string, VarDecl*> vars;
    std::map<std::string, const Port*> ports;
};

// Per-branch usage sets for the par race check.
struct Usage {
    std::set<std::string> reads, writes, chans;
};

class Sema {
public:
    Sema(File& f, const SemaOptions& o, DiagSink& d) : file_(f), opts_(o), diag_(d) {}

    bool run() {
        declareGlobals();
        for (auto& c : file_.consts) analyzeConst(c);
        for (auto& p : file_.procs) analyzeProcess(p);
        analyzeTops();
        return !diag_.hasErrors();
    }

private:
    File& file_;
    const SemaOptions& opts_;
    DiagSink& diag_;
    std::map<std::string, uint64_t> consts_;     // declared so far (ordered declaration)
    std::map<std::string, Loc> globals_;
    ProcCtx* ctx_ = nullptr;

    void err(Loc l, const char* code, const std::string& m) { diag_.error(l, code, m); }
    void warn(Loc l, const char* code, const std::string& m) { diag_.warning(l, code, m); }

    void checkReserved(Loc l, const std::string& name) {
        if (isReservedVerilogWord(name))
            err(l, "E024", "'" + name + "' is a reserved Verilog word and cannot be used as a name");
    }

    void declareGlobal(Loc l, const std::string& name, const char* what) {
        checkReserved(l, name);
        auto it = globals_.find(name);
        if (it != globals_.end()) {
            err(l, "E004", std::string("duplicate ") + what + " name '" + name + "'");
            return;
        }
        globals_[name] = l;
    }

    void declareGlobals() {
        for (auto& c : file_.consts) declareGlobal(c.loc, c.name, "constant");
        for (auto& p : file_.procs) declareGlobal(p.loc, p.name, "process");
        for (auto& t : file_.tops) declareGlobal(t.loc, t.name, "top");
    }

    // Local names: must not clash with each other or with globals.
    bool declareLocal(std::set<std::string>& locals, Loc l, const std::string& name, const char* what) {
        checkReserved(l, name);
        if (globals_.count(name)) {
            err(l, "E004", std::string(what) + " name '" + name + "' clashes with a global name");
            return false;
        }
        if (!locals.insert(name).second) {
            err(l, "E004", std::string("duplicate ") + what + " name '" + name + "'");
            return false;
        }
        return true;
    }

    // ---- constants ----
    bool lookupConst(const std::string& n, uint64_t& v) const {
        auto it = consts_.find(n);
        if (it == consts_.end()) return false;
        v = it->second;
        return true;
    }

    void analyzeConst(ConstDecl& c) {
        auto lk = [&](const std::string& n, uint64_t& v) { return lookupConst(n, v); };
        ConstResult r = evalConst(*c.expr, lk, diag_);
        if (r.ok) { c.value = r.value; consts_[c.name] = r.value; }
        else consts_[c.name] = 0;  // keep the name defined to avoid cascades
    }

    // ---- expressions ----

    // Folds an all-constant subtree. Returns false on an evaluation error
    // (already reported).
    bool foldConst(Expr& e) {
        auto lk = [&](const std::string& n, uint64_t& v) { return lookupConst(n, v); };
        ConstResult r = evalConst(e, lk, diag_);
        if (!r.ok) return false;
        e.isConst = true;
        e.constVal = r.value;
        e.width = 0;
        return true;
    }

    // Requires `e` to be usable as a 1-bit logical operand / condition.
    bool requireBool(Expr& e, const char* what) {
        if (e.width == 0) {
            if (e.isConst) {
                if (e.constVal > 1) { err(e.loc, "E009", std::string(what) + " must be 0 or 1"); return false; }
                e.width = 1;
                return true;
            }
            return sizeTo(e, 1);
        }
        if (e.width != 1) { err(e.loc, "E009", std::string(what) + " must be 1 bit wide (got u" + std::to_string(e.width) + ")"); return false; }
        return true;
    }

    // Top-down: give an unsized expression the width `w` (rule 4.5.1(5)).
    bool sizeTo(Expr& e, int w) {
        if (e.width != 0) return true;
        if (e.isConst) {
            if (minWidthFor(e.constVal) > w) {
                err(e.loc, "E008", "constant " + std::to_string(e.constVal) + " does not fit in u" + std::to_string(w));
                return false;
            }
            e.width = w;
            e.constVal = maskToWidth(e.constVal, w);
            return true;
        }
        // Unsized non-constant: only a ternary with unsized branches (rule 4).
        if (e.kind == Expr::Kind::Ternary) {
            e.width = w;
            return sizeTo(*e.args[1], w) && sizeTo(*e.args[2], w);
        }
        throw InternalError{"sizeTo: unexpected unsized expression"};
    }

    // Makes two operands agree: sizes an unsized one to the other's width.
    bool unify(Expr& a, Expr& b) {
        if (a.width == 0 && b.width != 0) return sizeTo(a, b.width);
        if (b.width == 0 && a.width != 0) return sizeTo(b, a.width);
        return true;
    }

    // Bottom-up analysis. On success every node has width > 0 or is an
    // unsized constant / unsized ternary. Returns false after reporting.
    bool analyzeExpr(Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Lit:
            e.isConst = true;
            e.constVal = e.litValue;
            e.width = e.sizedLit ? 1 : 0;
            return true;
        case Expr::Kind::Ident: {
            auto v = ctx_->vars.find(e.name);
            if (v != ctx_->vars.end()) {
                e.ref = Expr::Ref::Var;
                e.width = v->second->width;
                v->second->isRead = true;
                return true;
            }
            uint64_t cv;
            if (lookupConst(e.name, cv)) {
                e.ref = Expr::Ref::Const;
                e.isConst = true;
                e.constVal = cv;
                e.width = 0;
                return true;
            }
            if (ctx_->ports.count(e.name)) {
                e.ref = Expr::Ref::Port;
                err(e.loc, "E010", "channel '" + e.name + "' cannot be used as a value");
                return false;
            }
            err(e.loc, "E003", "undefined name '" + e.name + "'");
            return false;
        }
        case Expr::Kind::Unary: {
            Expr& a = *e.args[0];
            if (!analyzeExpr(a)) return false;
            if (e.op == "!") {
                if (!requireBool(a, "operand of '!'")) return false;
                e.width = 1;
                if (a.isConst) { e.isConst = true; e.constVal = a.constVal ? 0 : 1; }
                return true;
            }
            if (a.width == 0) { err(e.loc, "E010", "operator '" + e.op + "' needs a sized operand (cast the constant)"); return false; }
            e.width = a.width;
            if (a.isConst) {
                e.isConst = true;
                e.constVal = maskToWidth(e.op == "~" ? ~a.constVal : (0 - a.constVal), e.width);
            }
            return true;
        }
        case Expr::Kind::Binary: {
            Expr& a = *e.args[0];
            Expr& b = *e.args[1];
            if (!analyzeExpr(a) || !analyzeExpr(b)) return false;
            const std::string& op = e.op;
            if (op == "/" || op == "%") {
                if (!(a.isConst && a.width == 0 && b.isConst && b.width == 0)) {
                    err(e.loc, "E010", "'" + op + "' is only allowed between constants");
                    return false;
                }
                return foldConst(e);
            }
            if (op == "<<" || op == ">>") {
                if (a.width == 0) { err(e.loc, "E010", "shift needs a sized left operand"); return false; }
                if (!b.isConst) { err(b.loc, "E010", "shift amount must be a constant"); return false; }
                e.shiftAmt = b.constVal > 1000 ? 1000 : (int)b.constVal;
                if (b.width == 0) b.width = minWidthFor(b.constVal);
                e.width = a.width;
                if (a.isConst) {
                    e.isConst = true;
                    e.constVal = e.shiftAmt >= e.width ? 0 : maskToWidth(op == "<<" ? a.constVal << e.shiftAmt : a.constVal >> e.shiftAmt, e.width);
                }
                return true;
            }
            if (op == "&&" || op == "||") {
                std::string what = "operand of '" + op + "'";
                if (!requireBool(a, what.c_str()) || !requireBool(b, what.c_str())) return false;
                e.width = 1;
                if (a.isConst && b.isConst) { e.isConst = true; e.constVal = op == "&&" ? (a.constVal && b.constVal) : (a.constVal || b.constVal); }
                return true;
            }
            // arithmetic, bitwise, comparisons
            if (a.width == 0 && b.width == 0) {
                if (a.isConst && b.isConst) return foldConst(e);
                // unsized non-const ternary next to a constant: push nothing yet
                err(e.loc, "E010", "cannot determine the width of this expression; cast an operand");
                return false;
            }
            if (!unify(a, b)) return false;
            int w = a.width > b.width ? a.width : b.width;
            e.width = isCmpOp(op) ? 1 : w;
            if (a.isConst && b.isConst) {
                uint64_t x = a.constVal, y = b.constVal, r = 0;
                if (op == "+") r = x + y; else if (op == "-") r = x - y; else if (op == "*") r = x * y;
                else if (op == "&") r = x & y; else if (op == "|") r = x | y; else if (op == "^") r = x ^ y;
                else if (op == "==") r = x == y; else if (op == "!=") r = x != y; else if (op == "<") r = x < y;
                else if (op == "<=") r = x <= y; else if (op == ">") r = x > y; else if (op == ">=") r = x >= y;
                e.isConst = true;
                e.constVal = maskToWidth(r, e.width);
            }
            (void)isArithOp;
            return true;
        }
        case Expr::Kind::Ternary: {
            Expr& c = *e.args[0];
            Expr& a = *e.args[1];
            Expr& b = *e.args[2];
            if (!analyzeExpr(c) || !analyzeExpr(a) || !analyzeExpr(b)) return false;
            if (!requireBool(c, "condition")) return false;
            if (a.width == 0 && b.width == 0) {
                if (c.isConst && a.isConst && b.isConst) return foldConst(e);
                e.width = 0;  // unsized, sized later by context (rule 4)
                e.isConst = false;
                return true;
            }
            if (!unify(a, b)) return false;
            e.width = a.width > b.width ? a.width : b.width;
            if (c.isConst && a.isConst && b.isConst) {
                e.isConst = true;
                e.constVal = c.constVal ? a.constVal : b.constVal;
            }
            return true;
        }
        case Expr::Kind::Index:
        case Expr::Kind::Slice: {
            Expr& a = *e.args[0];
            if (!analyzeExpr(a)) return false;
            if (a.width == 0) { err(e.loc, "E010", "bit select needs a sized operand"); return false; }
            uint64_t hi, lo;
            if (!constOperand(*e.args[1], hi)) return false;
            if (e.kind == Expr::Kind::Slice) { if (!constOperand(*e.args[2], lo)) return false; }
            else lo = hi;
            if (hi >= (uint64_t)a.width || lo > hi) {
                err(e.loc, "E010", "bit range [" + std::to_string(hi) + ":" + std::to_string(lo) + "] is invalid for u" + std::to_string(a.width));
                return false;
            }
            e.hi = (int)hi; e.lo = (int)lo;
            e.width = e.hi - e.lo + 1;
            if (a.isConst) { e.isConst = true; e.constVal = maskToWidth(a.constVal >> e.lo, e.width); }
            return true;
        }
        case Expr::Kind::Concat: {
            int total = 0;
            bool allConst = true;
            for (auto& ap : e.args) {
                if (!analyzeExpr(*ap)) return false;
                if (ap->width == 0) { err(ap->loc, "E010", "concat operands must be sized (cast the constant)"); return false; }
                total += ap->width;
                allConst = allConst && ap->isConst;
            }
            if (total > 64) { err(e.loc, "E010", "concat result is wider than 64 bits"); return false; }
            e.width = total;
            if (allConst) {
                uint64_t v = 0;
                for (auto& ap : e.args) v = (ap->width == 64) ? ap->constVal : ((v << ap->width) | ap->constVal);
                e.isConst = true; e.constVal = v;
            }
            return true;
        }
        case Expr::Kind::Cast: {
            Expr& a = *e.args[0];
            if (!analyzeExpr(a)) return false;
            e.width = e.castWidth;
            if (a.width == 0) {
                if (!a.isConst) { if (!sizeTo(a, e.castWidth)) return false; }
                else { a.width = minWidthFor(a.constVal) > e.castWidth ? 64 : e.castWidth; }
            }
            if (a.isConst) { e.isConst = true; e.constVal = maskToWidth(a.constVal, e.width); }
            return true;
        }
        case Expr::Kind::BoolCast: {
            Expr& a = *e.args[0];
            if (!analyzeExpr(a)) return false;
            if (a.width == 0) {
                if (!a.isConst) { if (!sizeTo(a, 1)) return false; }
                else a.width = minWidthFor(a.constVal);
            }
            e.width = 1;
            if (a.isConst) { e.isConst = true; e.constVal = a.constVal != 0; }
            return true;
        }
        }
        return false;
    }

    // Shift amounts and slice bounds: constant expressions (rule 7).
    bool constOperand(Expr& x, uint64_t& v) {
        if (!analyzeExpr(x)) return false;
        if (!x.isConst) { err(x.loc, "E010", "expected a constant here"); return false; }
        v = x.constVal;
        if (x.width == 0) x.width = minWidthFor(v);
        return true;
    }

    // Analyzes `e` in a context of width `w` (assignment / send target).
    bool analyzeValue(Expr& e, int w, Loc stmtLoc, const char* what) {
        if (!analyzeExpr(e)) return false;
        if (e.width == 0) return sizeTo(e, w);
        if (e.width > w) {
            err(stmtLoc, "E007", std::string("u") + std::to_string(e.width) + " value is too wide for " + what +
                                  " u" + std::to_string(w) + " (cast explicitly)");
            return false;
        }
        return true;
    }

    bool analyzeCondition(Expr& e) {
        if (!analyzeExpr(e)) return false;
        return requireBool(e, "condition");
    }

    // ---- processes ----

    void analyzeProcess(ProcessDecl& p) {
        ProcCtx ctx;
        ctx.proc = &p;
        ctx_ = &ctx;
        std::set<std::string> locals;
        for (auto& port : p.ports) {
            if (declareLocal(locals, port.loc, port.name, "port")) ctx.ports[port.name] = &port;
        }
        for (auto& v : p.vars) {
            if (declareLocal(locals, v.loc, v.name, "variable")) ctx.vars[v.name] = &v;
            if (v.init) {
                if (!analyzeExpr(*v.init) || !v.init->isConst) {
                    if (!diag_.hasErrors() || v.init->width != 0 || !v.init->isConst)
                        err(v.loc, "E022", "initializer of '" + v.name + "' must be a constant");
                } else if (minWidthFor(v.init->constVal) > v.width) {
                    err(v.loc, "E022", "initializer of '" + v.name + "' does not fit in u" + std::to_string(v.width));
                } else {
                    v.resetValue = v.init->constVal;
                    v.init->width = v.width;
                }
            }
        }
        std::set<std::string> usedPorts;
        selectChans_.clear();
        otherChanUses_.clear();
        for (auto& s : p.init) analyzeStmt(*s, usedPorts);
        if (p.loopBody) analyzeStmt(*p.loopBody, usedPorts);
        // select exclusivity (4.6)
        for (const auto& kv : selectChans_) {
            if (kv.second > 1 || otherChanUses_.count(kv.first))
                err(selectLoc_[kv.first], "E016", "channel '" + kv.first + "' used in a select may not be used anywhere else");
        }
        for (auto& port : p.ports)
            if (!usedPorts.count(port.name)) warn(port.loc, "W001", "port '" + port.name + "' is never used");
        for (auto& v : p.vars) {
            if (!v.isRead && !v.isWritten) warn(v.loc, "W001", "variable '" + v.name + "' is never used");
            else if (!v.isWritten) warn(v.loc, "W002", "variable '" + v.name + "' is never written; it is constant " + std::to_string(v.resetValue));
        }
        ctx_ = nullptr;
    }

    std::map<std::string, int> selectChans_;
    std::map<std::string, Loc> selectLoc_;
    std::set<std::string> otherChanUses_;

    const Port* channelFor(Loc l, const std::string& name) {
        auto it = ctx_->ports.find(name);
        if (it == ctx_->ports.end()) {
            if (ctx_->vars.count(name)) err(l, "E011", "'" + name + "' is a variable, not a channel");
            else err(l, "E003", "undefined channel '" + name + "'");
            return nullptr;
        }
        return it->second;
    }

    VarDecl* variableFor(Loc l, const std::string& name) {
        auto it = ctx_->vars.find(name);
        if (it == ctx_->vars.end()) {
            if (ctx_->ports.count(name) || consts_.count(name)) err(l, "E013", "'" + name + "' is not a variable");
            else err(l, "E003", "undefined variable '" + name + "'");
            return nullptr;
        }
        return it->second;
    }

    // Collects reads/writes/channels of a statement (for E014/E015).
    void collectUsage(const Stmt& s, Usage& u) {
        auto reads = [&](const Expr& e, auto& self) -> void {
            if (e.kind == Expr::Kind::Ident && e.ref == Expr::Ref::Var) u.reads.insert(e.name);
            for (const auto& a : e.args) self(*a, self);
        };
        switch (s.kind) {
        case Stmt::Kind::Assign: u.writes.insert(s.target); if (s.expr) reads(*s.expr, reads); break;
        case Stmt::Kind::Send: u.chans.insert(s.target); if (s.expr) reads(*s.expr, reads); break;
        case Stmt::Kind::Recv: u.chans.insert(s.target); if (!s.var.empty()) u.writes.insert(s.var); break;
        case Stmt::Kind::Select:
            for (const auto& arm : s.arms) { u.chans.insert(arm.chan); if (!arm.var.empty()) u.writes.insert(arm.var); collectUsage(*arm.block, u); }
            break;
        default: break;
        }
        for (const auto& c : s.conds) reads(*c, reads);
        for (const auto& b : s.blocks) collectUsage(*b, u);
        for (const auto& b : s.stmts) collectUsage(*b, u);
        if (s.elseBlock) collectUsage(*s.elseBlock, u);
    }

    void analyzeStmt(Stmt& s, std::set<std::string>& usedPorts) {
        switch (s.kind) {
        case Stmt::Kind::Skip: break;
        case Stmt::Kind::Assign: {
            VarDecl* v = variableFor(s.loc, s.target);
            if (!v) break;
            v->isWritten = true;
            analyzeValue(*s.expr, v->width, s.loc, ("variable '" + s.target + "':").c_str());
            break;
        }
        case Stmt::Kind::Send: {
            const Port* c = channelFor(s.loc, s.target);
            if (!c) break;
            usedPorts.insert(c->name);
            otherChanUses_.insert(c->name);
            if (c->isInput) { err(s.loc, "E011", "cannot send on input port '" + c->name + "'"); break; }
            if (c->width == 0 && s.expr) { err(s.loc, "E012", "channel '" + c->name + "' is dataless; use '" + c->name + " !;'"); break; }
            if (c->width != 0 && !s.expr) { err(s.loc, "E012", "channel '" + c->name + "' carries u" + std::to_string(c->width) + "; a value is required"); break; }
            if (s.expr) analyzeValue(*s.expr, c->width, s.loc, ("channel '" + c->name + "'").c_str());
            break;
        }
        case Stmt::Kind::Recv: {
            const Port* c = channelFor(s.loc, s.target);
            if (!c) break;
            usedPorts.insert(c->name);
            otherChanUses_.insert(c->name);
            if (!c->isInput) { err(s.loc, "E011", "cannot receive on output port '" + c->name + "'"); break; }
            if (!s.var.empty()) {
                if (c->width == 0) { err(s.loc, "E012", "channel '" + c->name + "' is dataless; use '" + c->name + " ?;'"); break; }
                VarDecl* v = variableFor(s.loc, s.var);
                if (!v) break;
                v->isWritten = true;
                if (v->width != c->width)
                    err(s.loc, "E023", "receive target '" + s.var + "' is u" + std::to_string(v->width) +
                                           " but channel '" + c->name + "' is u" + std::to_string(c->width));
            }
            break;
        }
        case Stmt::Kind::Block:
            for (auto& x : s.stmts) analyzeStmt(*x, usedPorts);
            break;
        case Stmt::Kind::Par: {
            for (auto& x : s.stmts) analyzeStmt(*x, usedPorts);
            std::vector<Usage> us;
            for (auto& x : s.stmts) { Usage u; collectUsage(*x, u); us.push_back(u); }
            for (size_t i = 0; i < us.size(); ++i)
                for (size_t j = 0; j < us.size(); ++j) {
                    if (i == j) continue;
                    for (const auto& w : us[i].writes)
                        if (us[j].reads.count(w) || (j > i && us[j].writes.count(w)))
                            err(s.stmts[j]->loc, "E014", "par race: branch writes variable '" + w + "' used by another branch");
                    if (j > i)
                        for (const auto& c : us[i].chans)
                            if (us[j].chans.count(c))
                                err(s.stmts[j]->loc, "E015", "par race: channel '" + c + "' used by two branches");
                }
            break;
        }
        case Stmt::Kind::If:
            for (auto& c : s.conds) analyzeCondition(*c);
            for (auto& b : s.blocks) analyzeStmt(*b, usedPorts);
            if (s.elseBlock) analyzeStmt(*s.elseBlock, usedPorts);
            break;
        case Stmt::Kind::While:
        case Stmt::Kind::DoWhile:
            analyzeCondition(*s.conds[0]);
            analyzeStmt(*s.blocks[0], usedPorts);
            break;
        case Stmt::Kind::Select: {
            std::set<std::string> seen;
            for (auto& arm : s.arms) {
                const Port* c = channelFor(arm.loc, arm.chan);
                if (!c) continue;
                usedPorts.insert(c->name);
                if (!c->isInput) { err(arm.loc, "E016", "select arm on output port '" + c->name + "'"); continue; }
                if (!seen.insert(c->name).second) { err(arm.loc, "E016", "channel '" + c->name + "' appears twice in one select"); continue; }
                selectChans_[c->name] += 1;
                selectLoc_[c->name] = arm.loc;
                if (!arm.var.empty()) {
                    if (c->width == 0) { err(arm.loc, "E012", "channel '" + c->name + "' is dataless; use 'case " + c->name + " ?:'"); continue; }
                    VarDecl* v = variableFor(arm.loc, arm.var);
                    if (!v) continue;
                    v->isWritten = true;
                    if (v->width != c->width)
                        err(arm.loc, "E023", "select target '" + arm.var + "' is u" + std::to_string(v->width) +
                                             " but channel '" + c->name + "' is u" + std::to_string(c->width));
                }
                analyzeStmt(*arm.block, usedPorts);
            }
            break;
        }
        }
    }

    // ---- top level ----

    void analyzeTops() {
        int sel = -1;
        if (!opts_.topName.empty()) {
            for (size_t i = 0; i < file_.tops.size(); ++i) if (file_.tops[i].name == opts_.topName) sel = (int)i;
            if (sel < 0) { err(Loc{1, 1}, "E020", "no top named '" + opts_.topName + "'"); return; }
        } else if (file_.tops.size() == 1) sel = 0;
        else if (file_.tops.empty()) { err(Loc{1, 1}, "E020", "the file declares no top"); return; }
        else { err(file_.tops[1].loc, "E020", "several tops declared; select one with --top"); return; }
        file_.selectedTop = sel;
        for (size_t i = 0; i < file_.tops.size(); ++i) {
            TopDecl& t = file_.tops[i];
            analyzeTop(t, (int)i == sel);
        }
        for (auto& p : file_.procs)
            if (!p.instantiated) warn(p.loc, "W006", "process '" + p.name + "' is not instantiated by the selected top");
    }

    void analyzeTop(TopDecl& t, bool selected) {
        std::set<std::string> locals;
        std::map<std::string, int> widths;      // channel/port name -> width
        std::map<std::string, const Port*> topPorts;
        for (auto& port : t.ports) {
            if (declareLocal(locals, port.loc, port.name, "port")) { widths[port.name] = port.width; topPorts[port.name] = &port; }
        }
        for (auto& c : t.chans)
            if (declareLocal(locals, c.loc, c.name, "channel")) widths[c.name] = c.width;
        for (auto& in : t.insts) declareLocal(locals, in.loc, in.name, "instance");

        std::map<std::string, int> senders, receivers;
        for (auto& in : t.insts) {
            auto* proc = const_cast<ProcessDecl*>(findProcess(file_, in.process));
            if (!proc) { err(in.loc, "E003", "undefined process '" + in.process + "'"); continue; }
            if (selected) proc->instantiated = true;
            if (in.args.size() != proc->ports.size()) {
                err(in.loc, "E019", "process '" + proc->name + "' has " + std::to_string(proc->ports.size()) +
                                   " ports but " + std::to_string(in.args.size()) + " were given");
                continue;
            }
            std::map<std::string, int> dirs;  // W005 check: chan -> bitmask (1 in, 2 out)
            for (size_t k = 0; k < in.args.size(); ++k) {
                const std::string& a = in.args[k];
                const Port& pp = proc->ports[k];
                Loc al = k < in.argLocs.size() ? in.argLocs[k] : in.loc;
                auto w = widths.find(a);
                if (w == widths.end()) { err(al, "E003", "undefined channel '" + a + "'"); continue; }
                if (w->second != pp.width) {
                    err(al, "E019", "channel '" + a + "' (" + typeName(w->second) + ") does not match port '" +
                                    pp.name + "' (" + typeName(pp.width) + ")");
                    continue;
                }
                auto tp = topPorts.find(a);
                if (tp != topPorts.end()) {
                    if (tp->second->isInput && !pp.isInput)
                        err(al, "E019", "top input '" + a + "' is sent by the environment and cannot be bound to output port '" + pp.name + "'");
                    if (!tp->second->isInput && pp.isInput)
                        err(al, "E019", "top output '" + a + "' is received by the environment and cannot be bound to input port '" + pp.name + "'");
                }
                if (pp.isInput) receivers[a]++; else senders[a]++;
                dirs[a] |= pp.isInput ? 1 : 2;
            }
            for (const auto& kv : dirs)
                if (kv.second == 3) warn(in.loc, "W005", "channel '" + kv.first + "' is bound to both an input and an output of instance '" + in.name + "'");
        }
        for (auto& port : t.ports) {
            int s = senders[port.name], r = receivers[port.name];
            if (port.isInput && r != 1)
                err(port.loc, "E019", "top input '" + port.name + "' must be received by exactly one instance (found " + std::to_string(r) + ")");
            if (!port.isInput && s != 1)
                err(port.loc, "E019", "top output '" + port.name + "' must be sent by exactly one instance (found " + std::to_string(s) + ")");
        }
        for (auto& c : t.chans) {
            int s = senders[c.name], r = receivers[c.name];
            if (s != 1 || r != 1)
                err(c.loc, "E019", "channel '" + c.name + "' needs exactly one sender and one receiver (found " +
                                   std::to_string(s) + " and " + std::to_string(r) + ")");
        }
    }

    static std::string typeName(int w) { return w == 0 ? "dataless" : "u" + std::to_string(w); }
};

}  // namespace

bool analyze(File& file, const SemaOptions& opts, DiagSink& diag) {
    Sema s(file, opts, diag);
    return s.run();
}

}  // namespace flax
