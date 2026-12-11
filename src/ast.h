// ast.h -- abstract syntax tree for Flax (spec 4.2), plus the annotations
// semantic analysis adds (spec 4.3-4.8).
//
// Ownership: every node is owned by its parent through std::unique_ptr.
// The parser fills the syntactic fields; sema fills the fields marked
// "sema:". Lowering and the interpreter read both.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "diag.h"

namespace flax {

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
    enum class Kind {
        Lit,       // integer literal, or true/false (value 0/1, sizedLit=true, width 1)
        Ident,     // variable, constant or (illegally) a port name
        Unary,     // op in { "~", "!", "-" }; args[0]
        Binary,    // op in { + - * / % & | ^ << >> == != < <= > >= && || }; args[0], args[1]
        Ternary,   // args[0] ? args[1] : args[2]
        Index,     // args[0] [ args[1] ]
        Slice,     // args[0] [ args[1] : args[2] ]
        Concat,    // { args... }, args[0] is the MSB
        Cast,      // uN(args[0]); castWidth = N
        BoolCast,  // bool(args[0])
    };
    Kind kind;
    Loc loc;
    uint64_t litValue = 0;     // Lit
    bool sizedLit = false;     // Lit: true for `true`/`false` (width 1), false for integers
    std::string name;          // Ident
    std::string op;            // Unary / Binary
    int castWidth = 0;         // Cast
    std::vector<ExprPtr> args;

    // sema: ----------------------------------------------------------------
    // Final width after rules 4.5.1 (1-64). 0 only before sema runs.
    int width = 0;
    // True when the subtree consists only of literals/constants; constVal is
    // then its folded value (masked to `width` once sized).
    bool isConst = false;
    uint64_t constVal = 0;
    // For Index/Slice: the evaluated bounds. For shifts: amount in `shiftAmt`.
    int hi = 0, lo = 0;
    int shiftAmt = 0;
    // For Ident: what it resolved to.
    enum class Ref { None, Var, Const, Port } ref = Ref::None;
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct SelectArm {
    Loc loc;
    std::string chan;
    std::string var;    // empty = discard
    StmtPtr block;      // always a Block
};

struct Stmt {
    enum class Kind {
        Skip,
        Assign,   // target = expr
        Send,     // chan ! expr   (expr may be null: dataless)
        Recv,     // chan ? var    (var may be empty: discard)
        Block,    // { stmts }
        Par,      // par { stmts }
        If,       // conds[i] -> blocks[i]; elseBlock may be null
        While,    // conds[0], blocks[0]
        DoWhile,  // blocks[0], conds[0]
        Select,   // arms
    };
    Kind kind;
    Loc loc;
    std::string target;            // Assign: variable; Send/Recv: channel
    ExprPtr expr;                  // Assign/Send value
    std::string var;               // Recv target
    std::vector<StmtPtr> stmts;    // Block / Par
    std::vector<ExprPtr> conds;    // If / While / DoWhile
    std::vector<StmtPtr> blocks;   // If / While / DoWhile (each a Block)
    StmtPtr elseBlock;             // If
    std::vector<SelectArm> arms;   // Select
};

struct Port {
    Loc loc;
    bool isInput = true;  // `in` vs `out`
    std::string name;
    int width = 0;        // 0 = dataless `chan`
};

struct VarDecl {
    Loc loc;
    std::string name;
    int width = 0;
    ExprPtr init;             // may be null
    uint64_t resetValue = 0;  // sema: evaluated init (0 if none)
    bool isWritten = false;   // sema: has an Assign/Recv/select target (W002 if false)
    bool isRead = false;      // sema
};

struct ProcessDecl {
    Loc loc;
    std::string name;
    std::vector<Port> ports;
    std::vector<VarDecl> vars;
    std::vector<StmtPtr> init;   // statements before `loop`
    StmtPtr loopBody;            // a Block
    bool instantiated = false;   // sema: used by the selected top
};

struct ChanDecl {
    Loc loc;
    std::string name;
    int width = 0;  // 0 = dataless
};

struct InstDecl {
    Loc loc;
    std::string name;
    std::string process;
    std::vector<std::string> args;  // channel or top-port names, positional
    std::vector<Loc> argLocs;
};

struct TopDecl {
    Loc loc;
    std::string name;
    std::vector<Port> ports;
    std::vector<ChanDecl> chans;
    std::vector<InstDecl> insts;
};

struct ConstDecl {
    Loc loc;
    std::string name;
    ExprPtr expr;
    uint64_t value = 0;  // sema / consteval
};

struct File {
    std::string filename;
    std::vector<ConstDecl> consts;
    std::vector<ProcessDecl> procs;
    std::vector<TopDecl> tops;
    // sema: index into `tops` of the selected top, or -1.
    int selectedTop = -1;
};

// Convenience lookups (linear; the AST is small).
const ProcessDecl* findProcess(const File& f, const std::string& name);
const Port* findPort(const ProcessDecl& p, const std::string& name);
const VarDecl* findVar(const ProcessDecl& p, const std::string& name);

}  // namespace flax
