// unit_tests.cpp -- unit tests for flaxc (spec 18.1-18.3, 18.4 T-DET/T-CHECK)
//
// Minimal self-contained harness: each TEST registers itself; CHECK records
// a failure with file:line and continues; the process exits 1 if anything
// failed. Run through ctest or directly: build/tests/unit_tests.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "aig.h"
#include "ast.h"
#include "build_netlist.h"
#include "consteval.h"
#include "core_ir.h"
#include "diag.h"
#include "lexer.h"
#include "lower.h"
#include "netlist.h"
#include "parser.h"
#include "sema.h"
#include "verilog.h"

using namespace flax;

namespace {

int g_failures = 0;
int g_checks = 0;
struct Test { const char* name; std::function<void()> fn; };
std::vector<Test>& tests() { static std::vector<Test> t; return t; }
struct Reg { Reg(const char* n, std::function<void()> f) { tests().push_back({n, std::move(f)}); } };

#define TEST(name) \
    static void test_##name(); \
    static Reg reg_##name(#name, test_##name); \
    static void test_##name()

#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failures; \
    std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; auto va_ = (a); auto vb_ = (b); if (!(va_ == vb_)) { ++g_failures; \
    std::printf("  FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)

// ---- helpers --------------------------------------------------------------

struct Compiled {
    File file;
    DiagSink diag{"test.flx"};
    core::Program prog;
    bool parsed = false, analyzed = false, lowered = false;
};

// Runs lex+parse+sema(+lower) on `src`; never throws.
std::unique_ptr<Compiled> compile(const std::string& src, bool lower = true) {
    auto c = std::make_unique<Compiled>();
    auto toks = lex(src, c->diag);
    if (c->diag.hasErrors()) return c;
    c->file = parseFile(toks, "test.flx", c->diag);
    c->parsed = !c->diag.hasErrors();
    if (!c->parsed) return c;
    c->analyzed = analyze(c->file, SemaOptions{}, c->diag);
    if (!c->analyzed || !lower) return c;
    c->lowered = lowerProgram(c->file, c->prog, c->diag);
    return c;
}

bool hasCode(const DiagSink& d, const std::string& code) {
    for (const auto& x : d.all()) if (x.code == code) return true;
    return false;
}

std::string codes(const DiagSink& d) {
    std::string s;
    for (const auto& x : d.all()) s += x.code + " ";
    return s;
}

// Wraps an expression into a one-process program assigning it to `y: uW`.
std::string wrapExpr(const std::string& expr, int w, const std::string& decls = "") {
    return "process P(in A: chan<u8>, out B: chan<u8>) {\n  var a: u8; var b: u8; var c: u1; var y: u" +
           std::to_string(w) + ";\n" + decls + "  loop { A ? a; y = " + expr + "; B ! b; }\n}\n"
           "top T(in A: chan<u8>, out B: chan<u8>) { inst p = P(A, B); }\n";
}

// ---- lexer ----------------------------------------------------------------

TEST(lexer_tokens) {
    DiagSink d("t");
    auto t = lex("process u8 u64 u0 u65x x_1 0x1F 0b10_1 1_000 true <= << -> // c\n/* b */ ;", d);
    CHECK(!d.hasErrors());
    std::vector<std::string> kinds;
    for (auto& k : t) kinds.push_back(k.kind == Token::Kind::Keyword ? "K" : k.kind == Token::Kind::UType ? "U" :
                                      k.kind == Token::Kind::Ident ? "I" : k.kind == Token::Kind::Int ? "N" :
                                      k.kind == Token::Kind::Punct ? "P" : "E");
    std::string s; for (auto& k : kinds) s += k;
    CHECK_EQ(s, std::string("KUUIIINNNKPPPPE"));
    CHECK_EQ(t[1].intValue, 8u);
    CHECK_EQ(t[6].intValue, 31u);
    CHECK_EQ(t[7].intValue, 5u);
    CHECK_EQ(t[8].intValue, 1000u);
    CHECK_EQ(t[12].text, std::string("->"));
    CHECK_EQ(t[0].loc.line, 1); CHECK_EQ(t[0].loc.col, 1);
    CHECK_EQ(t[13].loc.line, 2);
}

TEST(lexer_errors) {
    DiagSink d1("t"); lex("u65", d1); CHECK(hasCode(d1, "E005"));
    DiagSink d2("t"); lex("_x", d2); CHECK(hasCode(d2, "E001"));
    DiagSink d3("t"); lex("/* open", d3); CHECK(hasCode(d3, "E001"));
    DiagSink d4("t"); lex("x \xC3\xA9", d4); CHECK(hasCode(d4, "E001"));
    DiagSink d5("t"); lex("18446744073709551616", d5); CHECK(hasCode(d5, "E001"));
    DiagSink d6("t"); lex("18446744073709551615", d6); CHECK(!d6.hasErrors());
    CHECK(isReservedVerilogWord("buf")); CHECK(isReservedVerilogWord("rst")); CHECK(!isReservedVerilogWord("foo"));
}

// ---- parser ---------------------------------------------------------------

TEST(parser_errors) {
    CHECK(hasCode(compile("process P(in A: chan) { loop { A ?; } loop { A ?; } }\ntop T(in A: chan){inst p=P(A);}")->diag, "E002"));
    CHECK(hasCode(compile("process P(in A: chan) { var x: u2; loop { if (x < x < x) { A ?; } } }\ntop T(in A: chan){inst p=P(A);}")->diag, "E002"));
    CHECK(hasCode(compile("process P(in A: chan) { var x: u2; }\ntop T(in A: chan){inst p=P(A);}")->diag, "E002"));
    CHECK(hasCode(compile("process P(in A: chan) { loop { { loop { A ?; } } } }\ntop T(in A: chan){inst p=P(A);}")->diag, "E017"));
}

// ---- widths (T-WIDTH) -----------------------------------------------------

struct WidthCase { const char* expr; int target; int expectWidth; bool ok; const char* code; };

TEST(width_rules) {
    // a,b: u8; c: u1. Target y: uW. Expected: width of the root expr after sizing.
    const WidthCase cases[] = {
        {"a + b", 8, 8, true, ""},          {"a + 1", 8, 8, true, ""},
        {"1 + 2", 8, 8, true, ""},          {"a + 300", 8, 0, false, "E008"},
        {"300", 9, 9, true, ""},            {"300", 8, 0, false, "E008"},
        {"u9(a) + b", 9, 9, true, ""},      {"u9(a) + b", 8, 0, false, "E007"},
        {"a == b", 1, 1, true, ""},         {"a < 5", 1, 1, true, ""},
        {"c && (a != 0)", 1, 1, true, ""},  {"a && b", 1, 0, false, "E009"},
        {"~a", 8, 8, true, ""},             {"~5", 8, 0, false, "E010"},
        {"-a", 8, 8, true, ""},             {"a << 3", 8, 8, true, ""},
        {"a << 9", 8, 8, true, ""},         {"a << b", 8, 0, false, "E010"},
        {"a[7]", 1, 1, true, ""},           {"a[8]", 1, 0, false, "E010"},
        {"a[7:4]", 4, 4, true, ""},         {"a[3:4]", 4, 0, false, "E010"},
        {"{a, b}", 16, 16, true, ""},       {"{a, 1}", 9, 0, false, "E010"},
        {"{u1(1), a}", 9, 9, true, ""},     {"u4(a)", 4, 4, true, ""},
        {"u4(300)", 4, 4, true, ""},        {"bool(a)", 1, 1, true, ""},
        {"c ? a : b", 8, 8, true, ""},      {"c ? 1 : 0", 4, 4, true, ""},
        {"a ? 1 : 0", 4, 0, false, "E009"}, {"true", 1, 1, true, ""},
        {"a / 2", 8, 0, false, "E010"},     {"6 / 2", 8, 8, true, ""},
        {"0 - 1", 8, 0, false, "E006"},     {"A", 8, 0, false, "E010"},
        {"a * b", 8, 8, true, ""},          {"(a + b) * 2 - 1", 8, 8, true, ""},
    };
    for (const auto& k : cases) {
        auto c = compile(wrapExpr(k.expr, k.target), false);
        if (k.ok) {
            CHECK(c->analyzed);
            if (!c->analyzed) std::printf("    expr '%s' unexpectedly failed: %s\n", k.expr, codes(c->diag).c_str());
            else {
                // find the assignment to y in the loop body
                const Stmt* body = c->file.procs[0].loopBody.get();
                const Stmt* asg = body->stmts[1].get();
                CHECK_EQ(asg->expr->width, k.expectWidth);
                if (asg->expr->width != k.expectWidth) std::printf("    expr '%s'\n", k.expr);
            }
        } else {
            CHECK(!c->analyzed && hasCode(c->diag, k.code));
            if (c->analyzed || !hasCode(c->diag, k.code)) std::printf("    expr '%s' expected %s, got: %s\n", k.expr, k.code, codes(c->diag).c_str());
        }
    }
}

// ---- semantic error codes (T-SEM) ------------------------------------------

TEST(sema_error_codes) {
    struct Case { const char* code; const char* src; };
    const Case cases[] = {
        {"E003", "process P(in A: chan) { loop { A ?; B !; } }\ntop T(in A: chan){inst p=P(A);}"},
        {"E004", "process P(in A: chan) { var A: u2; loop { A ?; } }\ntop T(in A: chan){inst p=P(A);}"},
        {"E006", "const K = 1 / 0;\nprocess P(in A: chan) { loop { A ?; } }\ntop T(in A: chan){inst p=P(A);}"},
        {"E007", "process P(in A: chan<u8>, out B: chan<u4>) { var x: u8; loop { A ? x; B ! x; } }\ntop T(in A: chan<u8>, out B: chan<u4>){inst p=P(A,B);}"},
        {"E008", "process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; loop { A ? x; B ! 16; } }\ntop T(in A: chan<u4>, out B: chan<u4>){inst p=P(A,B);}"},
        {"E009", "process P(in A: chan<u4>) { var x: u4; loop { A ? x; if (x) { skip; } } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E010", "process P(in A: chan<u4>, out B: chan<u5>) { var x: u4; loop { A ? x; B ! {0, x}; } }\ntop T(in A: chan<u4>, out B: chan<u5>){inst p=P(A,B);}"},
        {"E011", "process P(in A: chan<u4>) { var x: u4; loop { A ! x; } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E012", "process P(in A: chan<u4>) { loop { A ?; A ? ; } }\ntop T(in A: chan<u4>){inst p=P(A);}"},  // placeholder: replaced below
        {"E013", "process P(in A: chan<u4>) { var x: u4; loop { A ? x; A = x; } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E014", "process P(in A: chan<u4>, in B: chan<u4>) { var x: u4; loop { par { A ? x; B ? x; } } }\ntop T(in A: chan<u4>, in B: chan<u4>){inst p=P(A,B);}"},
        {"E015", "process P(in A: chan<u4>) { var x: u4; var y: u4; loop { par { A ? x; A ? y; } } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E016", "process P(in A: chan<u4>, in B: chan<u4>) { var x: u4; loop { select { case A ? x: { skip; } case B ? x: { skip; } } A ? x; } }\ntop T(in A: chan<u4>, in B: chan<u4>){inst p=P(A,B);}"},
        {"E019", "process P(in A: chan<u4>) { var x: u4; loop { A ? x; } }\ntop T(in A: chan<u8>){inst p=P(A);}"},
        {"E020", "process P(in A: chan<u4>) { var x: u4; loop { A ? x; } }\n"},
        {"E022", "process P(in A: chan<u4>) { var x: u4 = 16; loop { A ? x; } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E023", "process P(in A: chan<u4>) { var x: u8; loop { A ? x; } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
        {"E024", "process buf(in A: chan<u4>) { var x: u4; loop { A ? x; } }\ntop T(in A: chan<u4>){inst p=buf(A);}"},
        {"E018", "process P(in A: chan<u4>) { var x: u4; A ? x; loop { if (false) { A ? x; } } }\ntop T(in A: chan<u4>){inst p=P(A);}"},
    };
    for (const auto& k : cases) {
        std::string src = k.src;
        if (std::string(k.code) == "E012")
            src = "process P(in A: chan<u4>) { loop { A ?; A !; } }\ntop T(in A: chan<u4>){inst p=P(A);}";
        // dataless receive on data channel is legal; `A !` on an in port is E011, so use a dedicated case:
        if (std::string(k.code) == "E012")
            src = "process P(in A: chan) { var x: u4; loop { A ? x; } }\ntop T(in A: chan){inst p=P(A);}";
        auto c = compile(src);
        CHECK(hasCode(c->diag, k.code));
        if (!hasCode(c->diag, k.code)) std::printf("    expected %s, got: %s\n", k.code, codes(c->diag).c_str());
    }
}

TEST(sema_warnings) {
    auto c = compile("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; var u: u4; var w: u4 = 3; loop { A ? x; x = x; B ! w; } }\n"
                     "process Q(in A: chan<u4>) { var x: u4; loop { A ? x; } }\n"
                     "top T(in A: chan<u4>, out B: chan<u4>){inst p=P(A,B);}");
    CHECK(c->lowered);
    CHECK(hasCode(c->diag, "W001"));  // u unused
    CHECK(hasCode(c->diag, "W002"));  // w never written
    CHECK(hasCode(c->diag, "W003"));  // x = x
    CHECK(hasCode(c->diag, "W006"));  // Q not instantiated
}

// ---- Core IR dump (T-CORE golden, spec 5.5) --------------------------------

TEST(core_dump_golden) {
    const char* src =
        "process Ex(in A: chan<u4>, in T: chan, in B: chan<u2>, in C: chan,\n"
        "           out O: chan<u4>) {\n"
        "  var x: u4;\n  var y: u2;\n  O ! 0;\n  loop {\n"
        "    par { A ? x; T ?; }\n"
        "    while (x != 0) {\n      if (x > 8) { x = x - 8; } else { O ! x; x = 0; }\n    }\n"
        "    select {\n      case B ? y: { O ! u4(y); }\n      case C ?: { skip; }\n    }\n  }\n}\n"
        "top Top(in A: chan<u4>, in T: chan, in B: chan<u2>, in C: chan, out O: chan<u4>) { inst e = Ex(A, T, B, C, O); }\n";
    const char* expect =
        "(process Ex\n"
        "  (ports (in A 4) (in T 0) (in B 2) (in C 0) (out O 4))\n"
        "  (vars (x 4 0) (y 2 0) (_c0 1 0) (_s1 1 0) (_t2 4 0) (_k4 4 0))\n"
        "  (chans (_K3 4))\n"
        "  (arbs (_K3 B C))\n"
        "  (init\n"
        "    (send O 0:4))\n"
        "  (body\n"
        "    (seq\n"
        "      (par\n"
        "        (recv A x)\n"
        "        (recv T))\n"
        "      (assign _c0 (!= x 0:4))\n"
        "      (whilec _c0\n"
        "        (seq\n"
        "          (assign _s1 (> x 8:4))\n"
        "          (case _s1 bit\n"
        "            (seq\n"
        "              (assign _t2 (- x 8:4))\n"
        "              (assign x _t2))\n"
        "            (seq\n"
        "              (send O x)\n"
        "              (assign x 0:4)))\n"
        "          (assign _c0 (!= x 0:4))))\n"
        "      (recv _K3 _k4)\n"
        "      (case _k4 onehot\n"
        "        (seq\n"
        "          (assign y (slice _k4 3 2))\n"
        "          (send O (zext y 4)))\n"
        "        (skip)))))\n";
    auto c = compile(src);
    CHECK(c->lowered);
    if (!c->lowered) { std::printf("    %s\n", codes(c->diag).c_str()); return; }
    std::string got = core::dump(c->prog);
    CHECK_EQ(got, std::string(expect));
    if (got != expect) std::printf("---- got ----\n%s---- expected ----\n%s", got.c_str(), expect);
}

TEST(core_lowering_rules) {
    // L5 n>=3 one-hot, L6 fold, L7
    auto c = compile("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; loop { A ? x;\n"
                     "  if (x == 1) { B ! 1; } elif (x == 2) { B ! 2; } else { B ! 3; }\n"
                     "  while (false) { B ! 9; }\n  do { B ! x; x = x - 1; } while (x != 0); } }\n"
                     "top T(in A: chan<u4>, out B: chan<u4>){inst p=P(A,B);}");
    CHECK(c->lowered);
    if (!c->lowered) return;
    std::string d = core::dump(c->prog);
    CHECK(d.find("(case _s0 onehot") != std::string::npos);
    CHECK(d.find("(_s0 3 0)") != std::string::npos);
    CHECK(d.find("9:4") == std::string::npos);                 // while(false) dropped
    CHECK(d.find("(assign _c1 1:1)") != std::string::npos);    // do-while initial
    CHECK(d.find("(whilec _c1") != std::string::npos);
}

// ---- AIG (T-AIG) ------------------------------------------------------------

uint64_t evalRef(const std::string& op, uint64_t a, uint64_t b, int w) {
    uint64_t r;
    if (op == "+") r = a + b; else if (op == "-") r = a - b; else if (op == "*") r = a * b;
    else if (op == "&") r = a & b; else if (op == "|") r = a | b; else if (op == "^") r = a ^ b;
    else if (op == "==") r = a == b; else if (op == "!=") r = a != b; else if (op == "<") r = a < b;
    else if (op == "<=") r = a <= b; else if (op == ">") r = a > b; else if (op == ">=") r = a >= b;
    else if (op == "&&") r = (a & 1) && (b & 1); else if (op == "||") r = (a & 1) || (b & 1);
    else r = 0;
    return maskToWidth(r, w);
}

TEST(aig_operators) {
    const char* ops[] = {"+", "-", "*", "&", "|", "^", "==", "!=", "<", "<=", ">", ">=", "&&", "||"};
    const int widths[] = {1, 2, 3, 8, 13};
    std::mt19937_64 rng(42);
    for (const char* op : ops) {
        bool logical = std::string(op) == "&&" || std::string(op) == "||";
        for (int w : widths) {
            if (logical && w != 1) continue;
            bool cmp = std::string(op).find_first_of("=<>") != std::string::npos && std::string(op) != "&&";
            int rw = (cmp || logical) ? 1 : w;
            core::Process proc;
            proc.name = "P";
            proc.vars.push_back({"a", w, 0});
            proc.vars.push_back({"b", w, 0});
            core::Expr e; e.kind = core::Expr::Kind::Binary; e.op = op; e.width = rw;
            auto va = std::make_unique<core::Expr>(); va->kind = core::Expr::Kind::Var; va->name = "a"; va->width = w;
            auto vb = std::make_unique<core::Expr>(); vb->kind = core::Expr::Kind::Var; vb->name = "b"; vb->width = w;
            e.args.push_back(std::move(va)); e.args.push_back(std::move(vb));
            Aig aig = buildAig(e, proc);
            CHECK_EQ((int)aig.outputs().size(), rw);
            int n = (2 * w <= 12) ? (1 << (2 * w)) : 1000;
            int bad = 0;
            for (int i = 0; i < n; ++i) {
                uint64_t a, b;
                if (2 * w <= 12) { a = i & ((1u << w) - 1); b = i >> w; }
                else { a = maskToWidth(rng(), w); b = maskToWidth(rng(), w); }
                std::map<std::pair<std::string, int>, int> in;
                for (int k = 0; k < w; ++k) { in[{"a", k}] = (a >> k) & 1; in[{"b", k}] = (b >> k) & 1; }
                auto out = aig.evaluate(in);
                uint64_t got = 0;
                for (size_t k = 0; k < out.size(); ++k) got |= (uint64_t)(out[k] & 1) << k;
                if (got != evalRef(op, a, b, rw)) ++bad;
            }
            CHECK_EQ(bad, 0);
            if (bad) std::printf("    op %s width %d: %d mismatches\n", op, w, bad);
        }
    }
}

TEST(aig_unary_and_wiring) {
    core::Process proc; proc.vars.push_back({"a", 8, 0});
    auto mk = [&](core::Expr::Kind k, const std::string& op, int w, int hi, int lo, int amt) {
        core::Expr e; e.kind = k; e.op = op; e.width = w; e.hi = hi; e.lo = lo; e.amount = amt;
        auto va = std::make_unique<core::Expr>(); va->kind = core::Expr::Kind::Var; va->name = "a"; va->width = 8;
        e.args.push_back(std::move(va));
        return buildAig(e, proc);
    };
    auto run = [&](const Aig& g, uint64_t a) {
        std::map<std::pair<std::string, int>, int> in;
        for (int k = 0; k < 8; ++k) in[{"a", k}] = (a >> k) & 1;
        auto out = g.evaluate(in); uint64_t got = 0;
        for (size_t k = 0; k < out.size(); ++k) got |= (uint64_t)(out[k] & 1) << k;
        return got;
    };
    Aig gnot = mk(core::Expr::Kind::Unary, "~", 8, 0, 0, 0);
    Aig gneg = mk(core::Expr::Kind::Unary, "neg", 8, 0, 0, 0);
    Aig gshl = mk(core::Expr::Kind::Shift, "<<", 8, 0, 0, 3);
    Aig gshr = mk(core::Expr::Kind::Shift, ">>", 8, 0, 0, 2);
    Aig gsl = mk(core::Expr::Kind::Slice, "", 4, 6, 3, 0);
    Aig gbit = mk(core::Expr::Kind::Bit, "", 1, 0, 5, 0);
    Aig gz = mk(core::Expr::Kind::Zext, "", 12, 0, 0, 0);
    Aig gt = mk(core::Expr::Kind::Trunc, "", 3, 0, 0, 0);
    for (uint64_t a : {0ull, 1ull, 0x5aull, 0xffull, 0x80ull, 0x37ull}) {
        CHECK_EQ(run(gnot, a), maskToWidth(~a, 8));
        CHECK_EQ(run(gneg, a), maskToWidth(0 - a, 8));
        CHECK_EQ(run(gshl, a), maskToWidth(a << 3, 8));
        CHECK_EQ(run(gshr, a), a >> 2);
        CHECK_EQ(run(gsl, a), (a >> 3) & 0xf);
        CHECK_EQ(run(gbit, a), (a >> 5) & 1);
        CHECK_EQ(run(gz, a), a);
        CHECK_EQ(run(gt, a), a & 7);
    }
}

// ---- netlist determinism and checker (T-DET, T-CHECK) ----------------------

TEST(netlist_deterministic_and_checked) {
    const char* src =
        "process Gcd(in A: chan<u8>, in B: chan<u8>, out O: chan<u8>) { var x: u8; var y: u8;\n"
        "  loop { par { A ? x; B ? y; } while (x != y) { if (x > y) { x = x - y; } else { y = y - x; } } O ! x; } }\n"
        "process M(in P: chan<u4>, in Q: chan<u4>, out R: chan<u5>) { var v: u4; loop { select { case P ? v: { R ! {u1(0), v}; } case Q ? v: { R ! {u1(1), v}; } } } }\n"
        "top T(in A: chan<u8>, in B: chan<u8>, out O: chan<u8>, in P: chan<u4>, in Q: chan<u4>, out R: chan<u5>) { inst g = Gcd(A, B, O); inst m = M(P, Q, R); }\n";
    std::string v1, v2;
    for (int i = 0; i < 2; ++i) {
        auto c = compile(src);
        CHECK(c->lowered);
        if (!c->lowered) { std::printf("    %s\n", codes(c->diag).c_str()); return; }
        for (EvalStyle st : {EvalStyle::DR, EvalStyle::DIMS}) {
            BuildOptions bo; bo.style = st; BuildStats stats;
            Netlist nl = buildNetlist(c->prog, bo, stats);
            bool checked = true;
            try { checkNetlist(nl); } catch (const InternalError& e) { checked = false; std::printf("    checker: %s\n", e.message.c_str()); }
            CHECK(checked);
            std::string v = emitVerilog(nl, "// hdr");
            CHECK(v.find("module flx_Gcd") != std::string::npos);
            CHECK(v.find("module T(") != std::string::npos);
            CHECK(v.find("AL_MUTEX2") != std::string::npos);
            if (st == EvalStyle::DR) (i == 0 ? v1 : v2) = v;
        }
    }
    CHECK(v1 == v2);
    CHECK(!v1.empty());
}

}  // namespace

int main() {
    for (auto& t : tests()) {
        std::printf("[ %s ]\n", t.name);
        int before = g_failures;
        try { t.fn(); } catch (const InternalError& e) { ++g_failures; std::printf("  INTERNAL ERROR: %s\n", e.message.c_str()); }
        catch (const std::exception& e) { ++g_failures; std::printf("  EXCEPTION: %s\n", e.what()); }
        if (g_failures == before) std::printf("  ok\n");
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
