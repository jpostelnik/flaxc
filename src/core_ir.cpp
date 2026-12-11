// core_ir.cpp -- Core IR helpers and the normative dump (spec 5.1, 5.5)
//
// The dump format is compared byte for byte by the golden tests, so the
// layout rules here follow spec 5.5 exactly: one node per line, two-space
// indentation per level, closing parentheses appended to the last child.
#include "core_ir.h"

#include <sstream>

namespace flax {
namespace core {

ExprPtr Expr::clone() const {
    auto e = std::make_unique<Expr>();
    e->kind = kind; e->width = width; e->name = name; e->value = value;
    e->op = op; e->amount = amount; e->hi = hi; e->lo = lo;
    for (const auto& a : args) e->args.push_back(a->clone());
    return e;
}

const Var* Process::findVar(const std::string& n) const {
    for (const auto& v : vars) if (v.name == n) return &v;
    return nullptr;
}
const PortInfo* Process::findPort(const std::string& n) const {
    for (const auto& p : ports) if (p.name == n) return &p;
    return nullptr;
}
const Chan* Process::findChan(const std::string& n) const {
    for (const auto& c : chans) if (c.name == n) return &c;
    return nullptr;
}
const Process* Program::findProcess(const std::string& n) const {
    for (const auto& p : procs) if (p.name == n) return &p;
    return nullptr;
}

std::string dumpExpr(const Expr& e) {
    switch (e.kind) {
    case Expr::Kind::Var: return e.name;
    case Expr::Kind::Lit: return std::to_string(e.value) + ":" + std::to_string(e.width);
    case Expr::Kind::Binary: return "(" + e.op + " " + dumpExpr(*e.args[0]) + " " + dumpExpr(*e.args[1]) + ")";
    case Expr::Kind::Unary: return "(" + e.op + " " + dumpExpr(*e.args[0]) + ")";
    case Expr::Kind::Shift: return "(" + e.op + " " + dumpExpr(*e.args[0]) + " " + std::to_string(e.amount) + ")";
    case Expr::Kind::Mux: return "(?: " + dumpExpr(*e.args[0]) + " " + dumpExpr(*e.args[1]) + " " + dumpExpr(*e.args[2]) + ")";
    case Expr::Kind::Bit: return "(bit " + dumpExpr(*e.args[0]) + " " + std::to_string(e.lo) + ")";
    case Expr::Kind::Slice: return "(slice " + dumpExpr(*e.args[0]) + " " + std::to_string(e.hi) + " " + std::to_string(e.lo) + ")";
    case Expr::Kind::Concat: {
        std::string s = "(concat";
        for (const auto& a : e.args) s += " " + dumpExpr(*a);
        return s + ")";
    }
    case Expr::Kind::Zext: return "(zext " + dumpExpr(*e.args[0]) + " " + std::to_string(e.width) + ")";
    case Expr::Kind::Trunc: return "(trunc " + dumpExpr(*e.args[0]) + " " + std::to_string(e.width) + ")";
    }
    return "?";
}

namespace {

// Appends the node at `indent`; the caller adds the closing parens that
// belong to enclosing nodes via `suffix`.
void dumpNode(std::ostringstream& out, const Node& n, int indent, const std::string& suffix) {
    std::string pad(indent, ' ');
    auto leaf = [&](const std::string& s) { out << pad << s << suffix << "\n"; };
    switch (n.kind) {
    case Node::Kind::Skip: leaf("(skip)"); return;
    case Node::Kind::Assign: leaf("(assign " + n.var + " " + dumpExpr(*n.expr) + ")"); return;
    case Node::Kind::Send: leaf(n.expr ? "(send " + n.chan + " " + dumpExpr(*n.expr) + ")" : "(send " + n.chan + ")"); return;
    case Node::Kind::Recv: leaf(n.var.empty() ? "(recv " + n.chan + ")" : "(recv " + n.chan + " " + n.var + ")"); return;
    default: break;
    }
    std::string head;
    switch (n.kind) {
    case Node::Kind::Seq: head = "(seq"; break;
    case Node::Kind::Par: head = "(par"; break;
    case Node::Kind::Case: head = "(case " + n.var + (n.mode == Node::CaseMode::Bit ? " bit" : " onehot"); break;
    case Node::Kind::WhileC: head = "(whilec " + n.var; break;
    default: break;
    }
    out << pad << head << "\n";
    for (size_t i = 0; i < n.children.size(); ++i) {
        bool last = i + 1 == n.children.size();
        dumpNode(out, *n.children[i], indent + 2, last ? ")" + suffix : "");
    }
}

}  // namespace

std::string dumpProcess(const Process& p) {
    std::ostringstream out;
    out << "(process " << p.name << "\n";
    out << "  (ports";
    for (const auto& pt : p.ports) out << " (" << (pt.isInput ? "in " : "out ") << pt.name << " " << pt.width << ")";
    out << ")\n";
    out << "  (vars";
    for (const auto& v : p.vars) out << " (" << v.name << " " << v.width << " " << v.reset << ")";
    out << ")\n";
    out << "  (chans";
    for (const auto& c : p.chans) out << " (" << c.name << " " << c.width << ")";
    out << ")\n";
    out << "  (arbs";
    for (const auto& a : p.arbs) {
        out << " (" << a.chan;
        for (const auto& arm : a.arms) out << " " << arm;
        out << ")";
    }
    out << ")\n";
    if (p.init) {
        out << "  (init\n";
        dumpNode(out, *p.init, 4, ")");
    } else {
        out << "  (init none)\n";
    }
    out << "  (body\n";
    dumpNode(out, *p.body, 4, "))");
    return out.str();
}

std::string dump(const Program& prog) {
    std::string s;
    for (size_t i = 0; i < prog.procs.size(); ++i) {
        if (i) s += "\n";
        s += dumpProcess(prog.procs[i]);
    }
    return s;
}

}  // namespace core
}  // namespace flax
