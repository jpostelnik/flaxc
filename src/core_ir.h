// core_ir.h -- Core IR (spec 5.1) and its normative dump format (spec 5.5)
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace flax {
namespace core {

// Fully typed expression. Every node has an explicit width (1..64).
struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
    enum class Kind {
        Var,     // name
        Lit,     // value, width
        Binary,  // op in + - * & | ^ == != < <= > >= && ||; args[0], args[1]
        Unary,   // op in "~" "neg" "!"; args[0]
        Shift,   // op in "<<" ">>"; args[0], amount
        Mux,     // args[0] ? args[1] : args[2]
        Bit,     // (bit args[0] index)   index in `lo`
        Slice,   // (slice args[0] hi lo)
        Concat,  // args..., MSB first
        Zext,    // (zext args[0] width)
        Trunc,   // (trunc args[0] width)
    };
    Kind kind;
    int width = 0;
    std::string name;    // Var
    uint64_t value = 0;  // Lit
    std::string op;      // Binary / Unary / Shift
    int amount = 0;      // Shift
    int hi = 0, lo = 0;  // Slice / Bit (Bit uses lo)
    std::vector<ExprPtr> args;

    ExprPtr clone() const;
};

struct Node;
using NodePtr = std::unique_ptr<Node>;

struct Node {
    enum class Kind { Skip, Assign, Send, Recv, Seq, Par, Case, WhileC };
    enum class CaseMode { Bit, OneHot };
    Kind kind;
    std::string var;        // Assign target; Recv target (empty = discard);
                            // Case selector; WhileC condition var
    std::string chan;       // Send / Recv
    ExprPtr expr;           // Assign; Send (null = dataless)
    CaseMode mode = CaseMode::Bit;
    std::vector<NodePtr> children;  // Seq / Par / Case / WhileC (1 child)
};

struct Var {
    std::string name;
    int width = 0;      // may exceed 64 for select temps (_k)
    uint64_t reset = 0; // reset value (fits in 64 bits by construction)
};

struct PortInfo {
    bool isInput = true;
    std::string name;
    int width = 0;      // 0 = dataless
};

struct Chan {            // process-internal channel (_K)
    std::string name;
    int width = 0;
};

struct ArbMerge {        // spec 11: one per select with >= 2 arms
    std::string chan;                  // the _K channel it produces
    std::vector<std::string> arms;     // arm channels in arm order
    int nArms = 0;
    int payloadWidth = 0;              // Wp
};

struct Process {
    std::string name;
    std::vector<PortInfo> ports;
    std::vector<Var> vars;        // user vars then temps, in allocation order
    std::vector<Chan> chans;
    std::vector<ArbMerge> arbs;
    NodePtr init;                 // null = none
    NodePtr body;

    const Var* findVar(const std::string& n) const;
    const PortInfo* findPort(const std::string& n) const;
    const Chan* findChan(const std::string& n) const;
};

// The whole lowered program.
struct Program {
    std::string topName;
    struct TopPort { bool isInput; std::string name; int width; };
    std::vector<TopPort> topPorts;
    struct TopChan { std::string name; int width; };
    std::vector<TopChan> topChans;
    struct Inst { std::string name; std::string process; std::vector<std::string> args; };
    std::vector<Inst> insts;
    // Emitted processes, in order of first instantiation in the top.
    std::vector<Process> procs;

    const Process* findProcess(const std::string& n) const;
};

// Normative dump (spec 5.5). Processes separated by one blank line.
std::string dump(const Program& p);
std::string dumpProcess(const Process& p);
std::string dumpExpr(const Expr& e);

}  // namespace core
}  // namespace flax
