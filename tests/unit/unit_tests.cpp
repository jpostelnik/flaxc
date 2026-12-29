// unit_tests.cpp -- unit tests for flaxc (spec 18.1-18.3, 18.4 T-DET/T-CHECK)
//
// Minimal self-contained harness: each TEST registers itself; CHECK records
// a failure with file:line and continues; the process exits 1 if anything
// failed. Run through ctest or directly: build/tests/unit_tests.
#include <algorithm>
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
#include "opt.h"
#include "parser.h"
#include "railmap.h"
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

TEST(core_skip_elision) {
    // Skip children of Seq and Par are dropped (L1, L2); a Seq left with one
    // child is replaced by it.
    auto c = compile("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; loop {\n"
                     "  skip; A ? x; skip; par { skip; B ! x; } } }\n"
                     "top T(in A: chan<u4>, out B: chan<u4>){inst p=P(A,B);}");
    CHECK(c->lowered);
    if (!c->lowered) return;
    std::string d = core::dump(c->prog);
    CHECK(d.find("(skip)") == std::string::npos);
    CHECK(d.find("(par") == std::string::npos);
    CHECK(d.find("(seq\n      (recv A x)\n      (send B x))") != std::string::npos);
    if (d.find("(skip)") != std::string::npos || d.find("(par") != std::string::npos) std::printf("%s", d.c_str());
}

// ---- Core IR optimization (spec 5.6) ----------------------------------------

std::string optimizedDump(const std::string& src) {
    auto c = compile(src);
    if (!c->lowered) return "COMPILE FAILED: " + codes(c->diag);
    OptOptions oo; OptStats st;
    optimizeProgram(c->prog, oo, st);
    return core::dump(c->prog);
}

// No Assign may read its own target (spec 8.5); checked on optimized IR.
bool selfReadFree(const core::Node& n) {
    if (n.kind == core::Node::Kind::Assign) {
        std::function<bool(const core::Expr&)> reads = [&](const core::Expr& e) {
            if (e.kind == core::Expr::Kind::Var && e.name == n.var) return true;
            for (const auto& a : e.args) if (reads(*a)) return true;
            return false;
        };
        if (reads(*n.expr)) return false;
    }
    for (const auto& c : n.children) if (!selfReadFree(*c)) return false;
    return true;
}

TEST(opt_copy_propagation_and_dead_code) {
    // select payload copy: v disappears, the send reads the received temp
    std::string d = optimizedDump(
        "process M(in P: chan<u4>, in Q: chan<u4>, out R: chan<u5>) { var v: u4; loop { select {\n"
        "  case P ? v: { R ! {u1(0), v}; } case Q ? v: { R ! {u1(1), v}; } } } }\n"
        "top T(in P: chan<u4>, in Q: chan<u4>, out R: chan<u5>) { inst m = M(P, Q, R); }");
    CHECK(d.find("(assign v") == std::string::npos);
    CHECK(d.find("(v 4") == std::string::npos);
    CHECK(d.find("(send R (concat 0:1 (slice _k1 5 2)))") != std::string::npos);
    // receive into a never-read variable becomes a discarding receive
    d = optimizedDump("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; var y: u4; loop { A ? y; A ? x; B ! x; } }\n"
                      "top T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }");
    CHECK(d.find("(recv A)") != std::string::npos);
    CHECK(d.find("(recv A x)") != std::string::npos);
    // a loop-carried value is not dead: the accumulator keeps its copy-back
    d = optimizedDump("process Acc(in X: chan<u8>, out S: chan<u8>) { var a: u8; var x: u8; loop { X ? x; a = a + x; S ! a; } }\n"
                      "top T(in X: chan<u8>, out S: chan<u8>) { inst a = Acc(X, S); }");
    CHECK(d.find("(assign a _t0)") != std::string::npos);
    CHECK(d.find("(send S _t0)") != std::string::npos);
    CHECK(d.find("(par\n        (assign a _t0)\n        (send S _t0))") != std::string::npos);
}

TEST(opt_constants) {
    // c is never written, so it has no register: the branch must be decided at
    // compile time. (Copy propagation used to leave a Case reading c itself,
    // which crashed the netlist builder.)
    const char* head = "process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; var c: u1 = 1; var k: u3 = 2; loop { A ? x; ";
    const char* tail = " } }\ntop T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }";
    std::string d = optimizedDump(std::string(head) + "if (c) { B ! x; } else { B ! 0; }" + tail);
    CHECK(d.find("(case") == std::string::npos);
    CHECK(d.find("(send B x)") != std::string::npos);
    CHECK(d.find("(send B 0:4)") == std::string::npos);
    CHECK(d.find("(vars (x 4 0))") != std::string::npos);
    // a one-hot chain, and an expression that folds to a constant
    d = optimizedDump(std::string(head) + "if (k == 1) { B ! 1; } elif (k == 2) { B ! x + (u4(k) - 2); } else { B ! 3; }" + tail);
    CHECK(d.find("(case") == std::string::npos);
    CHECK(d.find("(send B 1:4)") == std::string::npos);
    CHECK(d.find("(send B 3:4)") == std::string::npos);
    auto c = compile(std::string(head) + "if (c) { B ! x; } elif (k == x[2:0]) { B ! 0; }" + tail);
    CHECK(c->lowered);
    if (!c->lowered) return;
    OptOptions oo; OptStats st;
    optimizeProgram(c->prog, oo, st);
    BuildOptions bo; BuildStats bs;
    checkNetlist(buildNetlist(c->prog, bo, bs));
}

TEST(opt_keeps_channel_order) {
    // two channel actions are never put in one par
    std::string d = optimizedDump("process P(in A: chan<u4>, in B: chan<u4>, out C: chan<u4>) { var x: u4; var y: u4;\n"
                                  "  loop { A ? x; B ? y; C ! x + y; } }\n"
                                  "top T(in A: chan<u4>, in B: chan<u4>, out C: chan<u4>) { inst p = P(A, B, C); }");
    CHECK(d.find("(par") == std::string::npos);
}

// True if some par holds a loop in one branch and a channel action in another.
bool parMixesLoopAndComm(const core::Node& n) {
    using K = core::Node::Kind;
    std::function<bool(const core::Node&, bool)> has = [&](const core::Node& m, bool loop) {
        if (loop ? m.kind == K::WhileC : (m.kind == K::Send || m.kind == K::Recv)) return true;
        for (const auto& c : m.children) if (has(*c, loop)) return true;
        return false;
    };
    if (n.kind == K::Par)
        for (const auto& a : n.children)
            for (const auto& b : n.children)
                if (a != b && has(*a, true) && has(*b, false)) return true;
    for (const auto& c : n.children) if (parMixesLoopAndComm(*c)) return true;
    return false;
}

TEST(opt_keeps_channel_actions_behind_loops) {
    // A loop may never end, so a channel action after it must not start early.
    const char* bodies[] = {
        "A ? x; while (x == 3) { skip; } B ! x;",              // send after a loop
        "A ? x; if (x == 3) { while (true) { skip; } } B ! x;",  // loop inside an if (error trap)
        "A ? x; while (x == 3) { skip; } y = x + 1; B ! x; B ! y;",  // assignment in between
        "A ? x; while (x == 3) { skip; } A ? y; B ! y;",       // receive after a loop
        "A ? x; B ! x; while (x == 3) { skip; }",              // send before a loop
    };
    for (const char* body : bodies) {
        auto c = compile(std::string("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; var y: u4; loop { ") + body +
                         " } }\ntop T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }");
        CHECK(c->lowered);
        if (!c->lowered) { std::printf("    %s: %s\n", body, codes(c->diag).c_str()); continue; }
        OptOptions oo; OptStats st;
        optimizeProgram(c->prog, oo, st);
        for (const auto& p : c->prog.procs) {
            bool mixed = parMixesLoopAndComm(*p.body);
            CHECK(!mixed);
            if (mixed) std::printf("    %s\n%s", body, core::dump(c->prog).c_str());
        }
    }
    // Assignments may still run beside a loop.
    std::string d = optimizedDump(
        "process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; var y: u4; loop { A ? x; A ? y; while (x != 0) { x = x - 1; } y = y + 1; B ! y; } }\n"
        "top T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }");
    CHECK(d.find("(par\n        (whilec") != std::string::npos);
}

TEST(opt_never_reads_and_writes_one_register) {
    const char* progs[] = {
        "process P(in A: chan<u8>, out B: chan<u8>) { var x: u8; var y: u8; loop { A ? x; y = x; x = y + 1; y = x; B ! y; } }\n"
        "top T(in A: chan<u8>, out B: chan<u8>) { inst p = P(A, B); }",
        "process P(in A: chan<u8>, out B: chan<u8>) { var x: u8; var t: u8; loop { A ? x; t = x; x = t + x; B ! x; t = x; } }\n"
        "top T(in A: chan<u8>, out B: chan<u8>) { inst p = P(A, B); }",
        "process P(in A: chan<u8>, out B: chan<u8>) { var x: u8; var y: u8; loop { A ? x; while (x != 0) { y = x; x = y - 1; B ! y; } } }\n"
        "top T(in A: chan<u8>, out B: chan<u8>) { inst p = P(A, B); }",
    };
    for (const char* src : progs) {
        auto c = compile(src);
        CHECK(c->lowered);
        if (!c->lowered) continue;
        OptOptions oo; OptStats st;
        optimizeProgram(c->prog, oo, st);
        for (const auto& p : c->prog.procs) {
            CHECK(selfReadFree(*p.body));
            if (!selfReadFree(*p.body)) std::printf("%s", core::dump(c->prog).c_str());
        }
        BuildOptions bo; BuildStats bs;
        bool built = true;
        try { Netlist nl = buildNetlist(c->prog, bo, bs); checkNetlist(nl); } catch (const InternalError& e) { built = false; std::printf("    %s\n", e.message.c_str()); }
        CHECK(built);
    }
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

// ---- dual-rail mapping (spec 8.3) -------------------------------------------

// Evaluates mapped gates on concrete inputs and compares every gate with the
// AIG node it stands for. Also checks the rules that keep a site glitch-free.
void checkRailMap(const Aig& aig, bool wantLow, std::mt19937_64& rng) {
    RailMapOptions mo; mo.wantLow = wantLow;
    std::vector<RailGate> gates = mapRails(aig, mo);
    std::vector<bool> built(aig.nodeCount(), false);
    bool ordered = true, muxHigh = true, gatedFirst = true, steady = true;
    // Nodes that change when a register does, even after the outputs reset:
    // they must not be the deciding operand of an And2 or Mux2.
    std::vector<bool> flips(aig.nodeCount(), false);
    for (int n = 0; n < aig.nodeCount(); ++n) built[n] = n == 0 || aig.node(n).isInput;
    for (const RailGate& g : gates) {
        for (int i = 0; i < g.arity(); ++i) ordered = ordered && g.in[i].node != 0 && built[g.in[i].node];
        built[g.root] = true;
        for (int i = 0; i < g.arity(); ++i)
            if (flips[g.in[i].node] || (aig.node(g.in[i].node).isInput && g.ungated(i))) flips[g.root] = true;
        if (g.kind != RailGate::Kind::Xor2 && flips[g.in[0].node]) steady = false;
        if (g.kind == RailGate::Kind::Mux2 && g.low) muxHigh = false;
        if (g.ungated(0) || (g.kind == RailGate::Kind::Xor2 && g.low && g.ungated(1))) gatedFirst = false;
    }
    CHECK(ordered);
    CHECK(muxHigh);
    CHECK(gatedFirst);
    CHECK(steady);
    for (const Edge& e : aig.outputs()) CHECK(built[e.node]);
    int bad = 0;
    for (int round = 0; round < 200; ++round) {
        std::vector<int> want(aig.nodeCount(), 0), got(aig.nodeCount(), 0);
        for (int n = 1; n < aig.nodeCount(); ++n) {
            const auto& nd = aig.node(n);
            want[n] = nd.isInput ? (int)(rng() & 1) : ((want[nd.a.node] ^ nd.a.neg) & (want[nd.b.node] ^ nd.b.neg));
            if (nd.isInput) got[n] = want[n];
        }
        for (const RailGate& g : gates) {
            auto v = [&](int i) { return got[g.in[i].node] ^ (int)g.in[i].neg; };
            switch (g.kind) {
            case RailGate::Kind::And2: got[g.root] = v(0) & v(1); break;
            case RailGate::Kind::Xor2: got[g.root] = v(0) ^ v(1); break;
            case RailGate::Kind::Mux2: got[g.root] = v(0) ? v(1) : v(2); break;
            }
            if (got[g.root] != want[g.root]) ++bad;
        }
    }
    CHECK_EQ(bad, 0);
}

TEST(rail_map) {
    std::mt19937_64 rng(7);
    for (const char* op : {"+", "-", "*", "&", "^", "==", "<", ">="}) {
        core::Process proc;
        proc.vars.push_back({"a", 8, 0});
        proc.vars.push_back({"b", 8, 0});
        core::Expr e; e.kind = core::Expr::Kind::Binary; e.op = op;
        e.width = std::string(op).find_first_of("=<>") != std::string::npos ? 1 : 8;
        for (const char* n : {"a", "b"}) {
            auto v = std::make_unique<core::Expr>(); v->kind = core::Expr::Kind::Var; v->name = n; v->width = 8;
            e.args.push_back(std::move(v));
        }
        Aig aig = buildAig(e, proc);
        for (bool low : {false, true}) checkRailMap(aig, low, rng);
        if (std::string(op) == "+") {
            // 8-bit adder: 15 XORs, 6 carry multiplexers and one AND, not 60-odd ANDs
            int kinds[3] = {0, 0, 0};
            for (const RailGate& g : mapRails(aig, RailMapOptions{})) ++kinds[(int)g.kind];
            CHECK_EQ(kinds[(int)RailGate::Kind::Xor2], 15);
            CHECK_EQ(kinds[(int)RailGate::Kind::Mux2], 6);
            CHECK_EQ(kinds[(int)RailGate::Kind::And2], 1);
        }
    }
}

// ---- netlist determinism and checker (T-DET, T-CHECK) ----------------------

TEST(netlist_shares_sites_and_sequencers) {
    auto build = [](const std::string& body) {
        auto c = compile("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; loop { " + body + " } }\n"
                         "top T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }");
        BuildOptions bo; BuildStats st;
        if (!c->lowered) { CHECK(c->lowered); return std::make_pair(0, 0); }
        Netlist nl = buildNetlist(c->prog, bo, st);
        checkNetlist(nl);
        int sequencers = 0;
        for (const Cell& k : nl.modules[0].cells)
            if (k.type == CellType::C2 && k.origin.find(" seq") == k.origin.rfind(" seq") &&
                k.origin.find("body seq") == 0 && k.origin.find(' ', 5) == std::string::npos) ++sequencers;
        return std::make_pair(st.modules["flx_P"].expressionSites, sequencers);
    };
    // n statements need n - 1 sequencer elements
    CHECK_EQ(build("A ? x; B ! x;").second, 1);
    CHECK_EQ(build("A ? x; B ! x; B ! ~x;").second, 2);
    // every gate has a reader (a == b == 0 needs only one rail of some bits)
    {
        auto c = compile("process P(in A: chan<u8>, out B: chan<u1>) { var x: u8; loop { A ? x; while (x != 0) { x = x - 3; } B ! x == 7; } }\n"
                         "top T(in A: chan<u8>, out B: chan<u1>) { inst p = P(A, B); }");
        CHECK(c->lowered);
        BuildOptions bo; BuildStats st;
        Netlist nl = buildNetlist(c->prog, bo, st);
        const Module& m = nl.modules[0];
        std::vector<bool> read(m.nets.size(), false);
        for (const Net& n : m.nets) if (n.isPortBit) read[n.id] = true;
        for (const auto& a : m.aliases) read[a.second] = true;
        auto isOut = [](const Cell& k, const std::string& pin) { return std::find(k.outputPins.begin(), k.outputPins.end(), pin) != k.outputPins.end(); };
        for (const Cell& k : m.cells) for (const auto& p : k.pins) if (!isOut(k, p.first)) read[p.second] = true;
        int dead = 0;
        for (const Cell& k : m.cells) {
            bool used = false;
            for (const auto& p : k.pins) if (isOut(k, p.first) && read[p.second]) used = true;
            if (!used) ++dead;
        }
        CHECK_EQ(dead, 0);
    }
    // A receive gate stays up after its request falls, so its request input
    // must itself be acknowledged: it has to feed a C-element as well. (With
    // two receives sharing the gate, that input is the OR of their requests.)
    for (const char* body : {"A ? x; B ! x;", "A ? x; B ! x; A ? x; B ! ~x;"}) {
        auto c = compile("process P(in A: chan<u4>, out B: chan<u4>) { var x: u4; loop { " + std::string(body) + " } }\n"
                         "top T(in A: chan<u4>, out B: chan<u4>) { inst p = P(A, B); }");
        CHECK(c->lowered);
        BuildOptions bo; BuildStats st;
        Netlist nl = buildNetlist(c->prog, bo, st);
        int gates = 0, unacknowledged = 0;
        for (const Cell& k : nl.modules[0].cells) {
            if (k.type != CellType::AC2) continue;
            ++gates;
            bool seen = false;
            for (const Cell& e : nl.modules[0].cells)
                if (e.type == CellType::C2 || e.type == CellType::C3)
                    for (const auto& p : e.pins) if (p.first != "Y" && p.second == k.pins[0].second) seen = true;
            if (!seen) ++unacknowledged;
        }
        CHECK_EQ(gates, 8);  // shared: 4 bits x 2 rails, once
        CHECK_EQ(unacknowledged, 0);
    }
    // the same send twice is built once; a different one is not
    CHECK_EQ(build("A ? x; B ! x + 1; A ? x; B ! x + 1;").first, 1);
    CHECK_EQ(build("A ? x; B ! x + 1; A ? x; B ! x + 2;").first, 2);
}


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
