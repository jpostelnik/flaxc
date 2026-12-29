// main.cpp -- flaxc command line (spec 17.3)
//
// Pipeline: lex -> parse -> sema -> lower -> AIG/netlist -> check ->
// optional cell map -> emit. Or --interp to run the reference interpreter.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "aig.h"
#include "build_netlist.h"
#include "cellmap.h"
#include "core_ir.h"
#include "diag.h"
#include "dot.h"
#include "interp.h"
#include "lexer.h"
#include "lower.h"
#include "netlist.h"
#include "opt.h"
#include "parser.h"
#include "sema.h"
#include "tbgen.h"
#include "verilog.h"

#ifndef FLAXC_VERSION
#define FLAXC_VERSION "0.1.0"
#endif

using namespace flax;

namespace {

struct Options {
    std::string input;
    std::string outDir = ".";
    std::string top;
    EvalStyle style = EvalStyle::DR;
    bool emitTb = false;
    bool emitDot = false;
    std::string cellMap;
    bool decompose = false;
    std::string dump;  // ast | core | aig | netlist
    bool interp = false;
    bool lint = false;  // diagnostics only, no output files
    int optLevel = 1;   // -O0 / -O1 (spec 5.6)
    InterpOptions interpOpts;
};

void usage(FILE* f) {
    std::fprintf(f,
        "usage: flaxc <input.flx> [options]\n"
        "  -o <dir>                 output directory (default \".\")\n"
        "  --top <name>             select top (spec 4.8)\n"
        "  --eval-style dr|dims     expression style (default dr)\n"
        "  -O0 | -O1                Core IR optimization level (default -O1, spec 5.6)\n"
        "  --emit-tb                write tb_<Top>.v\n"
        "  --emit-dot               write <Top>.system.dot and <Top>.<Proc>.dot diagrams\n"
        "  --cellmap <file>         apply cell mapping (spec 15.1)\n"
        "  --decompose              decompose unmapped C2/SRL (spec 15.2)\n"
        "  --dump=ast|core|aig|netlist   print a stage to stdout and stop\n"
        "  --lint                   check the file (parse, analyze, lower) and print\n"
        "                           diagnostics only; writes nothing (for editors)\n"
        "  --interp                 run the reference interpreter instead of compiling\n"
        "  --in-dir <dir> --out-dir <dir> --seed <n> --max-steps <n>   (interp)\n"
        "  --version, --help\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "flaxc: %s requires an argument\n", what);
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") { usage(stdout); std::exit(0); }
        if (a == "--version") { std::printf("flaxc %s\n", FLAXC_VERSION); std::exit(0); }
        if (a == "-o") o.outDir = need("-o");
        else if (a == "--top") o.top = need("--top");
        else if (a == "--eval-style") {
            std::string s = need("--eval-style");
            if (s == "dr") o.style = EvalStyle::DR;
            else if (s == "dims") o.style = EvalStyle::DIMS;
            else { std::fprintf(stderr, "flaxc: unknown eval style '%s'\n", s.c_str()); return false; }
        }
        else if (a == "-O0") o.optLevel = 0;
        else if (a == "-O1") o.optLevel = 1;
        else if (a == "--emit-tb") o.emitTb = true;
        else if (a == "--emit-dot") o.emitDot = true;
        else if (a == "--cellmap") o.cellMap = need("--cellmap");
        else if (a == "--decompose") o.decompose = true;
        else if (a.rfind("--dump=", 0) == 0) o.dump = a.substr(7);
        else if (a == "--interp") o.interp = true;
        else if (a == "--lint") o.lint = true;
        else if (a == "--in-dir") o.interpOpts.inDir = need("--in-dir");
        else if (a == "--out-dir") o.interpOpts.outDir = need("--out-dir");
        else if (a == "--seed") o.interpOpts.seed = std::strtoull(need("--seed"), nullptr, 10);
        else if (a == "--max-steps") o.interpOpts.maxSteps = std::strtoull(need("--max-steps"), nullptr, 10);
        else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "flaxc: unknown option '%s'\n", a.c_str());
            return false;
        }
        else if (o.input.empty()) o.input = a;
        else { std::fprintf(stderr, "flaxc: more than one input file\n"); return false; }
    }
    if (o.input.empty()) { usage(stderr); return false; }
    if (!o.dump.empty() && o.dump != "ast" && o.dump != "core" && o.dump != "aig" && o.dump != "netlist") {
        std::fprintf(stderr, "flaxc: unknown dump stage '%s'\n", o.dump.c_str());
        return false;
    }
    return true;
}

std::string baseName(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

bool writeFile(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "flaxc: cannot write %s\n", path.c_str()); return false; }
    f << text;
    return true;
}

void ensureDir(const std::string& dir) {
    std::string cmd = "mkdir -p '" + dir + "'";
    int rc = std::system(cmd.c_str());
    (void)rc;
}

// --dump=ast: a compact, informative listing (format is not normative).
void dumpAst(const File& f) {
    for (const auto& c : f.consts) std::printf("const %s = %llu\n", c.name.c_str(), (unsigned long long)c.value);
    for (const auto& p : f.procs) {
        std::printf("process %s (", p.name.c_str());
        for (size_t i = 0; i < p.ports.size(); ++i)
            std::printf("%s%s %s:%d", i ? ", " : "", p.ports[i].isInput ? "in" : "out",
                        p.ports[i].name.c_str(), p.ports[i].width);
        std::printf(")\n");
        for (const auto& v : p.vars)
            std::printf("  var %s: u%d = %llu%s%s\n", v.name.c_str(), v.width, (unsigned long long)v.resetValue,
                        v.isWritten ? "" : " [never written]", v.isRead ? "" : " [never read]");
        std::printf("  init statements: %zu\n", p.init.size());
        std::printf("  loop body statements: %zu\n", p.loopBody ? p.loopBody->stmts.size() : 0);
    }
    for (size_t t = 0; t < f.tops.size(); ++t) {
        const auto& top = f.tops[t];
        std::printf("top %s%s\n", top.name.c_str(), (int)t == f.selectedTop ? " [selected]" : "");
        for (const auto& c : top.chans) std::printf("  chan %s:%d\n", c.name.c_str(), c.width);
        for (const auto& in : top.insts) {
            std::printf("  inst %s = %s(", in.name.c_str(), in.process.c_str());
            for (size_t i = 0; i < in.args.size(); ++i) std::printf("%s%s", i ? ", " : "", in.args[i].c_str());
            std::printf(")\n");
        }
    }
}

// --dump=aig: one line per expression site with its live AND-node count.
void dumpAigSites(const core::Program& prog) {
    for (const auto& proc : prog.procs) {
        std::printf("process %s\n", proc.name.c_str());
        std::vector<const core::Node*> stack;
        if (proc.init) stack.push_back(proc.init.get());
        if (proc.body) stack.push_back(proc.body.get());
        // pre-order walk, keeping source order
        std::vector<const core::Node*> order;
        std::vector<const core::Node*> work;
        auto walk = [&](const core::Node* n, auto& self) -> void {
            order.push_back(n);
            for (const auto& c : n->children) self(c.get(), self);
        };
        for (auto* n : stack) walk(n, walk);
        for (auto* n : order) {
            if ((n->kind == core::Node::Kind::Assign || n->kind == core::Node::Kind::Send) && n->expr) {
                Aig aig = buildAig(*n->expr, proc);
                std::printf("  %s %s <- %s : %d AND nodes\n",
                            n->kind == core::Node::Kind::Assign ? "assign" : "send",
                            n->kind == core::Node::Kind::Assign ? n->var.c_str() : n->chan.c_str(),
                            core::dumpExpr(*n->expr).c_str(), aig.andCount());
            }
        }
    }
}

int run(const Options& o) {
    std::ifstream in(o.input, std::ios::binary);
    if (!in) { std::fprintf(stderr, "flaxc: cannot open %s\n", o.input.c_str()); return 1; }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string src = ss.str();

    DiagSink diag(o.input);
    std::vector<Token> toks = lex(src, diag);
    File file;
    if (!diag.hasErrors()) file = parseFile(toks, o.input, diag);
    if (diag.hasErrors()) { diag.print(); return 1; }

    SemaOptions sopts;
    sopts.topName = o.top;
    analyze(file, sopts, diag);
    if (diag.hasErrors()) { diag.print(); return 1; }

    if (o.dump == "ast") { diag.print(); dumpAst(file); return 0; }

    if (o.interp) {
        diag.print();
        InterpResult r = runInterpreter(file, o.interpOpts);
        if (!r.ok) { std::fprintf(stderr, "flaxc: %s\n", r.message.c_str()); return 1; }
        return 0;
    }

    core::Program prog;
    bool ok = lowerProgram(file, prog, diag);
    diag.print();
    if (!ok || diag.hasErrors()) return 1;
    if (o.lint) return 0;

    OptOptions oopts;
    oopts.level = o.optLevel;
    OptStats ostats;
    optimizeProgram(prog, oopts, ostats);

    if (o.dump == "core") { std::fputs(core::dump(prog).c_str(), stdout); return 0; }
    if (o.dump == "aig") { dumpAigSites(prog); return 0; }

    BuildOptions bopts;
    bopts.style = o.style;
    BuildStats stats;
    Netlist nl = buildNetlist(prog, bopts, stats);
    checkNetlist(nl);

    CellMapOptions cm;
    cm.mapFile = o.cellMap;
    cm.decompose = o.decompose;
    if (!applyCellMap(nl, cm, diag)) { diag.print(); return 1; }

    std::string header = std::string("// Generated by flaxc ") + FLAXC_VERSION + " from " + baseName(o.input);
    std::string verilog = emitVerilog(nl, header);

    if (o.dump == "netlist") { std::fputs(verilog.c_str(), stdout); return 0; }

    ensureDir(o.outDir);
    const std::string top = nl.topName;
    if (!writeFile(o.outDir + "/" + top + ".v", verilog)) return 1;
    if (!writeFile(o.outDir + "/al_cells.v", alCellsVerilog())) return 1;
    if (!writeFile(o.outDir + "/" + top + ".stats.json",
                   emitStatsJson(nl, stats, o.style == EvalStyle::DR ? "dr" : "dims"))) return 1;
    if (o.emitTb && !writeFile(o.outDir + "/tb_" + top + ".v", emitTestbench(nl))) return 1;
    if (o.emitDot) {
        if (!writeFile(o.outDir + "/" + top + ".system.dot", emitSystemDot(prog))) return 1;
        for (const auto& p : prog.procs)
            if (!writeFile(o.outDir + "/" + top + "." + p.name + ".dot", emitProcessDot(p))) return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    if (!parseArgs(argc, argv, o)) return 1;
    try {
        return run(o);
    } catch (const InternalError& e) {
        std::fprintf(stderr, "flaxc: internal error: %s\n", e.message.c_str());
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "flaxc: internal error: %s\n", e.what());
        return 2;
    }
}
