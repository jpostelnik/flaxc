// consteval.cpp -- constant expression evaluation (spec 4.4 and the
// unsized-operand rules at the end of 4.5.1)
//
// Everything here is exact 64-bit unsigned arithmetic. Any overflow,
// underflow, division by zero or shift >= 64 is E006, because a constant
// that silently wraps would be a trap for the designer.
#include "consteval.h"

namespace flax {

uint64_t maskToWidth(uint64_t v, int width) {
    if (width >= 64) return v;
    if (width <= 0) return 0;
    return v & ((1ull << width) - 1ull);
}

int minWidthFor(uint64_t v) {
    int w = 0;
    while (v) { ++w; v >>= 1; }
    return w < 1 ? 1 : w;
}

namespace {

struct Evaluator {
    const std::function<bool(const std::string&, uint64_t&)>& lookup;
    DiagSink& diag;

    bool fail(const Expr& e, const char* code, const std::string& msg) {
        diag.error(e.loc, code, msg);
        return false;
    }

    bool eval(const Expr& e, uint64_t& out) {
        switch (e.kind) {
        case Expr::Kind::Lit:
            out = e.litValue;
            return true;
        case Expr::Kind::Ident:
            if (!lookup(e.name, out)) return fail(e, "E003", "undefined constant '" + e.name + "'");
            return true;
        case Expr::Kind::Unary: {
            if (e.op == "~" || e.op == "-")
                return fail(e, "E010", "operator '" + e.op + "' needs a sized operand");
            uint64_t a;
            if (!eval(*e.args[0], a)) return false;
            if (a > 1) return fail(*e.args[0], "E009", "operand of '!' must be 0 or 1");
            out = a ? 0 : 1;
            return true;
        }
        case Expr::Kind::Binary: {
            uint64_t a, b;
            if (!eval(*e.args[0], a) || !eval(*e.args[1], b)) return false;
            const std::string& op = e.op;
            if (op == "+") {
                if (__builtin_add_overflow(a, b, &out)) return fail(e, "E006", "constant overflow in '+'");
            } else if (op == "-") {
                if (b > a) return fail(e, "E006", "negative constant result in '-'");
                out = a - b;
            } else if (op == "*") {
                if (__builtin_mul_overflow(a, b, &out)) return fail(e, "E006", "constant overflow in '*'");
            } else if (op == "/") {
                if (b == 0) return fail(e, "E006", "division by zero");
                out = a / b;
            } else if (op == "%") {
                if (b == 0) return fail(e, "E006", "modulo by zero");
                out = a % b;
            } else if (op == "<<") {
                if (b >= 64) return fail(e, "E006", "shift amount >= 64");
                if (b && (a >> (64 - b)) != 0) return fail(e, "E006", "constant overflow in '<<'");
                out = a << b;
            } else if (op == ">>") {
                if (b >= 64) return fail(e, "E006", "shift amount >= 64");
                out = a >> b;
            } else if (op == "&") out = a & b;
            else if (op == "|") out = a | b;
            else if (op == "^") out = a ^ b;
            else if (op == "==") out = a == b;
            else if (op == "!=") out = a != b;
            else if (op == "<") out = a < b;
            else if (op == "<=") out = a <= b;
            else if (op == ">") out = a > b;
            else if (op == ">=") out = a >= b;
            else if (op == "&&" || op == "||") {
                if (a > 1) return fail(*e.args[0], "E009", "operand of '" + op + "' must be 0 or 1");
                if (b > 1) return fail(*e.args[1], "E009", "operand of '" + op + "' must be 0 or 1");
                out = op == "&&" ? (a && b) : (a || b);
            } else {
                return fail(e, "E010", "operator '" + op + "' is not allowed in a constant expression");
            }
            return true;
        }
        case Expr::Kind::Ternary: {
            uint64_t c;
            if (!eval(*e.args[0], c)) return false;
            if (c > 1) return fail(*e.args[0], "E009", "condition must be 0 or 1");
            return eval(*e.args[c ? 1 : 2], out);
        }
        case Expr::Kind::Cast: {
            uint64_t a;
            if (!eval(*e.args[0], a)) return false;
            out = maskToWidth(a, e.castWidth);
            return true;
        }
        case Expr::Kind::BoolCast: {
            uint64_t a;
            if (!eval(*e.args[0], a)) return false;
            out = a != 0;
            return true;
        }
        case Expr::Kind::Index:
        case Expr::Kind::Slice:
        case Expr::Kind::Concat:
            return fail(e, "E010", "bit select, slice and concat need sized operands");
        }
        return fail(e, "E010", "invalid constant expression");
    }
};

}  // namespace

ConstResult evalConst(const Expr& e,
                      const std::function<bool(const std::string&, uint64_t&)>& lookupConst,
                      DiagSink& diag) {
    Evaluator ev{lookupConst, diag};
    ConstResult r;
    r.ok = ev.eval(e, r.value);
    return r;
}

}  // namespace flax
