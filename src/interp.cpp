// interp.cpp -- reference interpreter (spec 16.1)
//
// Executes the analyzed AST directly. Each process instance is a task with
// an explicit frame stack; `par` spawns child tasks. Channels are rendezvous
// points: a send and the matching receive complete in the same step. The
// scheduler is round-robin and stops at quiescence (no task can progress)
// or at the step limit. `select` picks uniformly among arms whose sender is
// already waiting, seeded by --seed.
#include "interp.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <vector>

#include "consteval.h"
#include "diag.h"

namespace flax {

namespace {

struct Task;

struct Channel {
    std::string name;
    int width = 0;
    // environment side
    bool envSender = false;
    std::vector<uint64_t> tokens;   // remaining input tokens
    size_t next = 0;
    int consumed = 0;
    bool envReceiver = false;
    std::FILE* out = nullptr;
    // process side
    Task* waitingSender = nullptr;
    uint64_t pendingValue = 0;
    Task* waitingReceiver = nullptr;  // a task blocked in Recv or Select
};

struct Instance {
    std::string name;
    const ProcessDecl* proc = nullptr;
    std::map<std::string, uint64_t> vars;
    std::map<std::string, Channel*> chans;  // port name -> channel
};

struct Frame {
    const Stmt* stmt = nullptr;
    size_t pc = 0;      // Block/Par: next statement; If: chosen block pushed?
    int stage = 0;      // generic sub-state
};

struct Task {
    int id = 0;
    Instance* inst = nullptr;
    std::vector<Frame> stack;
    Task* parent = nullptr;
    int pendingChildren = 0;
    bool done = false;
    // blocking state
    enum class Wait { None, Send, Recv, Select } wait = Wait::None;
    const Stmt* waitStmt = nullptr;
    // process-level: init statements then loop
    bool inInit = true;
    size_t initPc = 0;
};

uint64_t evalExpr(const Expr& e, const std::map<std::string, uint64_t>& vars) {
    if (e.isConst) return maskToWidth(e.constVal, e.width);
    switch (e.kind) {
    case Expr::Kind::Lit: return maskToWidth(e.litValue, e.width);
    case Expr::Kind::Ident: {
        auto it = vars.find(e.name);
        if (it == vars.end()) throw InternalError{"interp: unknown variable " + e.name};
        return maskToWidth(it->second, e.width);
    }
    case Expr::Kind::Unary: {
        uint64_t a = evalExpr(*e.args[0], vars);
        if (e.op == "~") return maskToWidth(~a, e.width);
        if (e.op == "-") return maskToWidth(0 - a, e.width);
        return a ? 0 : 1;
    }
    case Expr::Kind::Binary: {
        const std::string& op = e.op;
        uint64_t a = evalExpr(*e.args[0], vars);
        if (op == "<<" || op == ">>") {
            if (e.shiftAmt >= e.width) return 0;
            return maskToWidth(op == "<<" ? a << e.shiftAmt : a >> e.shiftAmt, e.width);
        }
        uint64_t b = evalExpr(*e.args[1], vars);
        uint64_t r;
        if (op == "+") r = a + b; else if (op == "-") r = a - b; else if (op == "*") r = a * b;
        else if (op == "&") r = a & b; else if (op == "|") r = a | b; else if (op == "^") r = a ^ b;
        else if (op == "==") r = a == b; else if (op == "!=") r = a != b; else if (op == "<") r = a < b;
        else if (op == "<=") r = a <= b; else if (op == ">") r = a > b; else if (op == ">=") r = a >= b;
        else if (op == "&&") r = a && b; else if (op == "||") r = a || b;
        else throw InternalError{"interp: operator " + op};
        return maskToWidth(r, e.width);
    }
    case Expr::Kind::Ternary:
        return maskToWidth(evalExpr(*e.args[0], vars) ? evalExpr(*e.args[1], vars) : evalExpr(*e.args[2], vars), e.width);
    case Expr::Kind::Index:
    case Expr::Kind::Slice:
        return maskToWidth(evalExpr(*e.args[0], vars) >> e.lo, e.width);
    case Expr::Kind::Concat: {
        uint64_t v = 0;
        for (const auto& a : e.args) {
            uint64_t x = evalExpr(*a, vars);
            v = a->width >= 64 ? x : ((v << a->width) | x);
        }
        return maskToWidth(v, e.width);
    }
    case Expr::Kind::Cast: return maskToWidth(evalExpr(*e.args[0], vars), e.width);
    case Expr::Kind::BoolCast: return evalExpr(*e.args[0], vars) != 0;
    }
    return 0;
}

class Interp {
public:
    Interp(const File& f, const InterpOptions& o) : file_(f), opts_(o), rng_(o.seed) {}

    InterpResult run() {
        InterpResult res;
        if (!setup(res)) return res;
        uint64_t steps = 0;
        for (;;) {
            bool progressed = false;
            for (size_t i = 0; i < tasks_.size(); ++i) {
                Task* t = tasks_[i].get();
                if (t->done) continue;
                while (!t->done && step(*t)) {
                    progressed = true;
                    ++steps;
                    if (steps >= opts_.maxSteps) {
                        std::printf("FLX-INTERP-LIMIT\n");
                        res.ok = false; res.steps = steps;
                        res.message = "step limit reached (" + std::to_string(opts_.maxSteps) + ")";
                        closeFiles();
                        return res;
                    }
                    break;  // one step per task per round keeps scheduling fair
                }
            }
            if (!progressed) break;
        }
        res.steps = steps;
        finish(res);
        return res;
    }

private:
    const File& file_;
    const InterpOptions& opts_;
    std::mt19937_64 rng_;
    std::vector<std::unique_ptr<Channel>> chans_;
    std::vector<std::unique_ptr<Instance>> insts_;
    std::vector<std::unique_ptr<Task>> tasks_;
    std::vector<std::string> inPorts_;
    int nextId_ = 0;

    Channel* chan(const std::string& name) {
        for (auto& c : chans_) if (c->name == name) return c.get();
        return nullptr;
    }

    bool setup(InterpResult& res) {
        const TopDecl& top = file_.tops[file_.selectedTop];
        for (const auto& p : top.ports) {
            auto c = std::make_unique<Channel>();
            c->name = p.name; c->width = p.width;
            if (p.isInput) {
                c->envSender = true;
                inPorts_.push_back(p.name);
                std::ifstream in(opts_.inDir + "/" + p.name + ".in");
                if (!in) { res.message = "cannot open " + opts_.inDir + "/" + p.name + ".in"; return false; }
                std::string line;
                while (std::getline(in, line)) {
                    size_t s = line.find_first_not_of(" \t\r");
                    if (s == std::string::npos || line[s] == '#') continue;
                    std::string tok = line.substr(s);
                    size_t e = tok.find_first_of(" \t\r");
                    if (e != std::string::npos) tok = tok.substr(0, e);
                    if (tok == "-") c->tokens.push_back(0);
                    else c->tokens.push_back(std::strtoull(tok.c_str(), nullptr, 16));
                }
            } else {
                c->envReceiver = true;
                std::string path = opts_.outDir + "/" + p.name + ".out";
                c->out = std::fopen(path.c_str(), "w");
                if (!c->out) { res.message = "cannot write " + path; return false; }
            }
            chans_.push_back(std::move(c));
        }
        for (const auto& cd : top.chans) {
            auto c = std::make_unique<Channel>();
            c->name = cd.name; c->width = cd.width;
            chans_.push_back(std::move(c));
        }
        for (const auto& in : top.insts) {
            auto inst = std::make_unique<Instance>();
            inst->name = in.name;
            inst->proc = findProcess(file_, in.process);
            for (const auto& v : inst->proc->vars) inst->vars[v.name] = v.resetValue;
            for (size_t k = 0; k < in.args.size(); ++k) inst->chans[inst->proc->ports[k].name] = chan(in.args[k]);
            auto t = std::make_unique<Task>();
            t->id = nextId_++;
            t->inst = inst.get();
            tasks_.push_back(std::move(t));
            insts_.push_back(std::move(inst));
        }
        return true;
    }

    void closeFiles() {
        for (auto& c : chans_) if (c->out) { std::fclose(c->out); c->out = nullptr; }
    }

    void finish(InterpResult& res) {
        closeFiles();
        std::ofstream cons(opts_.outDir + "/consumed.txt");
        for (const auto& n : inPorts_) cons << n << " " << chan(n)->consumed << "\n";
        for (const auto& t : tasks_) {
            if (t->done || t->wait == Task::Wait::None || !t->waitStmt) continue;
            std::fprintf(stderr, "interp: %s blocked at line %d (%s)\n", t->inst->name.c_str(), t->waitStmt->loc.line,
                         t->wait == Task::Wait::Send ? "send" : t->wait == Task::Wait::Recv ? "receive" : "select");
        }
        res.ok = true;
    }

    // ---- channel operations ----
    void envOutput(Channel& c, uint64_t v) {
        if (c.width == 0) std::fprintf(c.out, "-\n");
        else std::fprintf(c.out, "%llx\n", (unsigned long long)v);
    }

    // Try to complete a send of `v` on `c` by `t`. Returns true if done.
    bool trySend(Channel& c, uint64_t v) {
        if (c.envReceiver) { envOutput(c, v); return true; }
        if (c.waitingReceiver) {
            Task* r = c.waitingReceiver;
            deliver(*r, c, v);
            return true;
        }
        return false;
    }

    // The receiver `r` is blocked (Recv or Select) and `c` now has value v.
    void deliver(Task& r, Channel& c, uint64_t v) {
        const Stmt* s = r.waitStmt;
        if (r.wait == Task::Wait::Recv) {
            if (!s->var.empty()) r.inst->vars[s->var] = v;
            c.waitingReceiver = nullptr;
        } else {  // Select: find the arm for c
            for (const auto& arm : s->arms) {
                Channel* ac = r.inst->chans.at(arm.chan);
                ac->waitingReceiver = nullptr;
            }
            for (const auto& arm : s->arms) {
                if (r.inst->chans.at(arm.chan) == &c) {
                    if (!arm.var.empty()) r.inst->vars[arm.var] = v;
                    r.stack.push_back(Frame{arm.block.get(), 0, 0});
                    break;
                }
            }
        }
        r.wait = Task::Wait::None;
        r.waitStmt = nullptr;
        if (r.wait == Task::Wait::None && s->kind == Stmt::Kind::Recv) popStmt(r);
    }

    bool senderReady(Channel& c) { return (c.envSender && c.next < c.tokens.size()) || c.waitingSender; }

    // Take a value from a ready sender on c (env token or blocked task).
    uint64_t take(Channel& c) {
        if (c.envSender && c.next < c.tokens.size()) { ++c.consumed; return c.tokens[c.next++]; }
        Task* s = c.waitingSender;
        c.waitingSender = nullptr;
        uint64_t v = c.pendingValue;
        s->wait = Task::Wait::None; s->waitStmt = nullptr;
        popStmt(*s);  // the sender's Send statement completes
        return v;
    }

    // ---- execution ----

    // Pops the finished statement frame and advances the parent.
    void popStmt(Task& t) {
        if (t.stack.empty()) return;
        t.stack.pop_back();
    }

    // Executes at most one elementary step. Returns true if a step happened.
    bool step(Task& t) {
        if (t.wait != Task::Wait::None) return false;  // blocked; partners wake it
        if (t.stack.empty()) {
            if (t.parent) {  // a par branch finished
                t.done = true;
                if (--t.parent->pendingChildren == 0) popStmt(*t.parent);
                return true;
            }
            const ProcessDecl& p = *t.inst->proc;
            if (t.inInit) {
                if (t.initPc < p.init.size()) { t.stack.push_back(Frame{p.init[t.initPc++].get(), 0, 0}); return step(t); }
                t.inInit = false;
            }
            t.stack.push_back(Frame{p.loopBody.get(), 0, 0});
            return step(t);
        }
        Frame& f = t.stack.back();
        const Stmt& s = *f.stmt;
        auto& vars = t.inst->vars;
        switch (s.kind) {
        case Stmt::Kind::Skip: popStmt(t); return true;
        case Stmt::Kind::Block:
            if (f.pc < s.stmts.size()) { const Stmt* n = s.stmts[f.pc++].get(); t.stack.push_back(Frame{n, 0, 0}); return step(t); }
            popStmt(t);
            return step(t);
        case Stmt::Kind::Par:
            if (f.stage == 0) {
                f.stage = 1;
                t.pendingChildren = (int)s.stmts.size();
                if (t.pendingChildren == 0) { popStmt(t); return true; }
                for (const auto& c : s.stmts) {
                    auto ct = std::make_unique<Task>();
                    ct->id = nextId_++; ct->inst = t.inst; ct->parent = &t; ct->inInit = false;
                    ct->stack.push_back(Frame{c.get(), 0, 0});
                    tasks_.push_back(std::move(ct));
                }
                return true;
            }
            return false;  // waiting for children (they pop this frame)
        case Stmt::Kind::Assign:
            vars[s.target] = maskToWidth(evalExpr(*s.expr, vars), findVar(*t.inst->proc, s.target)->width);
            popStmt(t);
            return true;
        case Stmt::Kind::Send: {
            Channel& c = *t.inst->chans.at(s.target);
            uint64_t v = s.expr ? evalExpr(*s.expr, vars) : 0;
            if (trySend(c, v)) { popStmt(t); return true; }
            t.wait = Task::Wait::Send; t.waitStmt = &s;
            c.waitingSender = &t; c.pendingValue = v;
            return false;
        }
        case Stmt::Kind::Recv: {
            Channel& c = *t.inst->chans.at(s.target);
            if (senderReady(c)) {
                uint64_t v = take(c);
                if (!s.var.empty()) vars[s.var] = v;
                popStmt(t);
                return true;
            }
            t.wait = Task::Wait::Recv; t.waitStmt = &s;
            c.waitingReceiver = &t;
            return false;
        }
        case Stmt::Kind::Select: {
            std::vector<size_t> ready;
            for (size_t i = 0; i < s.arms.size(); ++i)
                if (senderReady(*t.inst->chans.at(s.arms[i].chan))) ready.push_back(i);
            if (!ready.empty()) {
                size_t pick = ready[std::uniform_int_distribution<size_t>(0, ready.size() - 1)(rng_)];
                const SelectArm& arm = s.arms[pick];
                uint64_t v = take(*t.inst->chans.at(arm.chan));
                if (!arm.var.empty()) vars[arm.var] = v;
                popStmt(t);
                t.stack.push_back(Frame{arm.block.get(), 0, 0});
                return true;
            }
            t.wait = Task::Wait::Select; t.waitStmt = &s;
            for (const auto& arm : s.arms) t.inst->chans.at(arm.chan)->waitingReceiver = &t;
            // the select frame stays; deliver() pushes the arm and the frame is popped below
            popStmt(t);
            return false;
        }
        case Stmt::Kind::If: {
            for (size_t i = 0; i < s.conds.size(); ++i)
                if (evalExpr(*s.conds[i], vars)) { popStmt(t); t.stack.push_back(Frame{s.blocks[i].get(), 0, 0}); return true; }
            popStmt(t);
            if (s.elseBlock) t.stack.push_back(Frame{s.elseBlock.get(), 0, 0});
            return true;
        }
        case Stmt::Kind::While:
            if (evalExpr(*s.conds[0], vars)) { t.stack.push_back(Frame{s.blocks[0].get(), 0, 0}); return true; }
            popStmt(t);
            return true;
        case Stmt::Kind::DoWhile:
            if (f.stage == 0) { f.stage = 1; t.stack.push_back(Frame{s.blocks[0].get(), 0, 0}); return true; }
            if (evalExpr(*s.conds[0], vars)) { t.stack.push_back(Frame{s.blocks[0].get(), 0, 0}); return true; }
            popStmt(t);
            return true;
        }
        return false;
    }
};

}  // namespace

InterpResult runInterpreter(const File& file, const InterpOptions& opts) {
    Interp i(file, opts);
    return i.run();
}

}  // namespace flax
