// parser.cpp -- recursive-descent parser for the grammar in spec 4.2
//
// One function per grammar production. The parser stops at the first
// syntax error (E002); a misplaced `loop` inside a nested block is E017 and
// parsing continues so that other errors in the file can still be found.
#include "parser.h"

#include <memory>

namespace flax {

namespace {

struct SyntaxError {};

class Parser {
public:
    Parser(const std::vector<Token>& toks, const std::string& filename, DiagSink& diag)
        : toks_(toks), filename_(filename), diag_(diag) {}

    File parseFile() {
        File f;
        f.filename = filename_;
        try {
            while (!at(Token::Kind::Eof)) {
                if (isKw("const")) f.consts.push_back(parseConst());
                else if (isKw("process")) f.procs.push_back(parseProcess());
                else if (isKw("top")) f.tops.push_back(parseTop());
                else fail("expected 'const', 'process' or 'top'");
            }
        } catch (const SyntaxError&) {
        }
        return f;
    }

private:
    const std::vector<Token>& toks_;
    std::string filename_;
    DiagSink& diag_;
    size_t pos_ = 0;

    // ---- token helpers ----
    const Token& cur() const { return toks_[pos_]; }
    const Token& peekTok(size_t k = 1) const {
        size_t i = pos_ + k;
        return i < toks_.size() ? toks_[i] : toks_.back();
    }
    bool at(Token::Kind k) const { return cur().kind == k; }
    bool isKw(const char* kw) const { return cur().kind == Token::Kind::Keyword && cur().text == kw; }
    bool isPunct(const char* p) const { return cur().kind == Token::Kind::Punct && cur().text == p; }
    bool isTypeStart() const { return at(Token::Kind::UType) || isKw("bool"); }

    [[noreturn]] void fail(const std::string& msg) {
        std::string got = at(Token::Kind::Eof) ? "end of file" : "'" + cur().text + "'";
        if (at(Token::Kind::Int)) got = "integer literal";
        diag_.error(cur().loc, "E002", msg + ", got " + got);
        throw SyntaxError{};
    }
    void expectPunct(const char* p) {
        if (!isPunct(p)) fail(std::string("expected '") + p + "'");
        ++pos_;
    }
    void expectKw(const char* k) {
        if (!isKw(k)) fail(std::string("expected '") + k + "'");
        ++pos_;
    }
    std::string expectIdent(const char* what) {
        if (!at(Token::Kind::Ident)) fail(std::string("expected ") + what);
        return toks_[pos_++].text;
    }
    bool acceptPunct(const char* p) {
        if (isPunct(p)) { ++pos_; return true; }
        return false;
    }

    // ---- declarations ----
    ConstDecl parseConst() {
        ConstDecl c;
        c.loc = cur().loc;
        expectKw("const");
        c.name = expectIdent("constant name");
        expectPunct("=");
        c.expr = parseExpr();
        expectPunct(";");
        return c;
    }

    int parseType() {
        if (at(Token::Kind::UType)) return (int)toks_[pos_++].intValue;
        if (isKw("bool")) { ++pos_; return 1; }
        fail("expected a type (uN or bool)");
    }

    // chan_type = "chan" [ "<" type ">" ]; returns width, 0 = dataless
    int parseChanType() {
        expectKw("chan");
        if (acceptPunct("<")) {
            int w = parseType();
            expectPunct(">");
            return w;
        }
        return 0;
    }

    Port parsePort() {
        Port p;
        p.loc = cur().loc;
        if (isKw("in")) p.isInput = true;
        else if (isKw("out")) p.isInput = false;
        else fail("expected 'in' or 'out'");
        ++pos_;
        p.name = expectIdent("port name");
        expectPunct(":");
        p.width = parseChanType();
        return p;
    }

    std::vector<Port> parsePortList() {
        std::vector<Port> ports;
        expectPunct("(");
        if (!isPunct(")")) {
            ports.push_back(parsePort());
            while (acceptPunct(",")) ports.push_back(parsePort());
        }
        expectPunct(")");
        return ports;
    }

    ProcessDecl parseProcess() {
        ProcessDecl p;
        p.loc = cur().loc;
        expectKw("process");
        p.name = expectIdent("process name");
        p.ports = parsePortList();
        expectPunct("{");
        while (isKw("var")) {
            VarDecl v;
            v.loc = cur().loc;
            ++pos_;
            v.name = expectIdent("variable name");
            expectPunct(":");
            v.width = parseType();
            if (acceptPunct("=")) v.init = parseExpr();
            expectPunct(";");
            p.vars.push_back(std::move(v));
        }
        while (!isKw("loop")) {
            if (isPunct("}") || at(Token::Kind::Eof)) fail("expected 'loop' block before the end of the process");
            p.init.push_back(parseStmt());
        }
        Loc loopLoc = cur().loc;
        expectKw("loop");
        p.loopBody = parseBlock();
        p.loopBody->loc = loopLoc;
        if (!isPunct("}")) fail("loop must be the last statement of a process");
        ++pos_;
        return p;
    }

    TopDecl parseTop() {
        TopDecl t;
        t.loc = cur().loc;
        expectKw("top");
        t.name = expectIdent("top name");
        t.ports = parsePortList();
        expectPunct("{");
        while (!isPunct("}")) {
            if (isKw("chan")) {
                Loc loc = cur().loc;
                int w = parseChanType();
                do {
                    ChanDecl c;
                    c.loc = cur().loc;
                    c.name = expectIdent("channel name");
                    c.width = w;
                    t.chans.push_back(c);
                } while (acceptPunct(","));
                expectPunct(";");
                (void)loc;
            } else if (isKw("inst")) {
                InstDecl in;
                in.loc = cur().loc;
                ++pos_;
                in.name = expectIdent("instance name");
                expectPunct("=");
                in.process = expectIdent("process name");
                expectPunct("(");
                if (!isPunct(")")) {
                    do {
                        in.argLocs.push_back(cur().loc);
                        in.args.push_back(expectIdent("channel name"));
                    } while (acceptPunct(","));
                }
                expectPunct(")");
                expectPunct(";");
                t.insts.push_back(std::move(in));
            } else {
                fail("expected 'chan', 'inst' or '}'");
            }
        }
        ++pos_;
        return t;
    }

    // ---- statements ----
    StmtPtr makeStmt(Stmt::Kind k, Loc loc) {
        auto s = std::make_unique<Stmt>();
        s->kind = k;
        s->loc = loc;
        return s;
    }

    StmtPtr parseBlock() {
        auto b = makeStmt(Stmt::Kind::Block, cur().loc);
        expectPunct("{");
        while (!isPunct("}")) {
            if (at(Token::Kind::Eof)) fail("expected '}'");
            b->stmts.push_back(parseStmt());
        }
        ++pos_;
        return b;
    }

    StmtPtr parseStmt() {
        Loc loc = cur().loc;
        if (isKw("skip")) { ++pos_; expectPunct(";"); return makeStmt(Stmt::Kind::Skip, loc); }
        if (isPunct("{")) return parseBlock();
        if (isKw("par")) {
            ++pos_;
            auto s = makeStmt(Stmt::Kind::Par, loc);
            expectPunct("{");
            while (!isPunct("}")) {
                if (at(Token::Kind::Eof)) fail("expected '}'");
                s->stmts.push_back(parseStmt());
            }
            ++pos_;
            return s;
        }
        if (isKw("if")) {
            ++pos_;
            auto s = makeStmt(Stmt::Kind::If, loc);
            expectPunct("(");
            s->conds.push_back(parseExpr());
            expectPunct(")");
            s->blocks.push_back(parseBlock());
            while (isKw("elif")) {
                ++pos_;
                expectPunct("(");
                s->conds.push_back(parseExpr());
                expectPunct(")");
                s->blocks.push_back(parseBlock());
            }
            if (isKw("else")) { ++pos_; s->elseBlock = parseBlock(); }
            return s;
        }
        if (isKw("while")) {
            ++pos_;
            auto s = makeStmt(Stmt::Kind::While, loc);
            expectPunct("(");
            s->conds.push_back(parseExpr());
            expectPunct(")");
            s->blocks.push_back(parseBlock());
            return s;
        }
        if (isKw("do")) {
            ++pos_;
            auto s = makeStmt(Stmt::Kind::DoWhile, loc);
            s->blocks.push_back(parseBlock());
            expectKw("while");
            expectPunct("(");
            s->conds.push_back(parseExpr());
            expectPunct(")");
            expectPunct(";");
            return s;
        }
        if (isKw("select")) {
            ++pos_;
            auto s = makeStmt(Stmt::Kind::Select, loc);
            expectPunct("{");
            while (isKw("case")) {
                SelectArm arm;
                arm.loc = cur().loc;
                ++pos_;
                arm.chan = expectIdent("channel name");
                expectPunct("?");
                if (at(Token::Kind::Ident)) arm.var = toks_[pos_++].text;
                expectPunct(":");
                arm.block = parseBlock();
                s->arms.push_back(std::move(arm));
            }
            if (s->arms.empty()) fail("expected at least one 'case' arm");
            expectPunct("}");
            return s;
        }
        if (isKw("loop")) {
            diag_.error(loc, "E017", "'loop' is only allowed at process level");
            ++pos_;
            parseBlock();  // parse and discard
            return makeStmt(Stmt::Kind::Skip, loc);
        }
        if (at(Token::Kind::Ident)) {
            std::string name = toks_[pos_++].text;
            if (acceptPunct("=")) {
                auto s = makeStmt(Stmt::Kind::Assign, loc);
                s->target = name;
                s->expr = parseExpr();
                expectPunct(";");
                return s;
            }
            if (acceptPunct("!")) {
                auto s = makeStmt(Stmt::Kind::Send, loc);
                s->target = name;
                if (!isPunct(";")) s->expr = parseExpr();
                expectPunct(";");
                return s;
            }
            if (acceptPunct("?")) {
                auto s = makeStmt(Stmt::Kind::Recv, loc);
                s->target = name;
                if (at(Token::Kind::Ident)) s->var = toks_[pos_++].text;
                expectPunct(";");
                return s;
            }
            fail("expected '=', '!' or '?' after identifier");
        }
        fail("expected a statement");
    }

    // ---- expressions ----
    ExprPtr makeExpr(Expr::Kind k, Loc loc) {
        auto e = std::make_unique<Expr>();
        e->kind = k;
        e->loc = loc;
        return e;
    }
    ExprPtr makeBinary(const std::string& op, ExprPtr a, ExprPtr b, Loc loc) {
        auto e = makeExpr(Expr::Kind::Binary, loc);
        e->op = op;
        e->args.push_back(std::move(a));
        e->args.push_back(std::move(b));
        return e;
    }
    bool atAnyPunct(std::initializer_list<const char*> ops) const {
        if (!at(Token::Kind::Punct)) return false;
        for (const char* o : ops) if (cur().text == o) return true;
        return false;
    }

    ExprPtr parseExpr() { return parseTernary(); }

    ExprPtr parseTernary() {
        ExprPtr c = parseLor();
        if (isPunct("?")) {
            Loc loc = cur().loc;
            ++pos_;
            ExprPtr a = parseExpr();
            expectPunct(":");
            ExprPtr b = parseTernary();
            auto e = makeExpr(Expr::Kind::Ternary, loc);
            e->args.push_back(std::move(c));
            e->args.push_back(std::move(a));
            e->args.push_back(std::move(b));
            return e;
        }
        return c;
    }

    // Generic left-associative binary level.
    template <typename Next>
    ExprPtr parseLeft(std::initializer_list<const char*> ops, Next next) {
        ExprPtr a = (this->*next)();
        while (atAnyPunct(ops)) {
            Loc loc = cur().loc;
            std::string op = toks_[pos_++].text;
            ExprPtr b = (this->*next)();
            a = makeBinary(op, std::move(a), std::move(b), loc);
        }
        return a;
    }

    ExprPtr parseLor() { return parseLeft({"||"}, &Parser::parseLand); }
    ExprPtr parseLand() { return parseLeft({"&&"}, &Parser::parseCmp); }
    ExprPtr parseCmp() {
        ExprPtr a = parseBor();
        if (atAnyPunct({"==", "!=", "<", "<=", ">", ">="})) {
            Loc loc = cur().loc;
            std::string op = toks_[pos_++].text;
            ExprPtr b = parseBor();
            a = makeBinary(op, std::move(a), std::move(b), loc);
            if (atAnyPunct({"==", "!=", "<", "<=", ">", ">="})) fail("comparisons do not chain; parenthesize");
        }
        return a;
    }
    ExprPtr parseBor() { return parseLeft({"|"}, &Parser::parseBxor); }
    ExprPtr parseBxor() { return parseLeft({"^"}, &Parser::parseBand); }
    ExprPtr parseBand() { return parseLeft({"&"}, &Parser::parseShift); }
    ExprPtr parseShift() { return parseLeft({"<<", ">>"}, &Parser::parseAdd); }
    ExprPtr parseAdd() { return parseLeft({"+", "-"}, &Parser::parseMul); }
    ExprPtr parseMul() { return parseLeft({"*", "/", "%"}, &Parser::parseUnary); }

    ExprPtr parseUnary() {
        if (atAnyPunct({"~", "!", "-"})) {
            Loc loc = cur().loc;
            std::string op = toks_[pos_++].text;
            auto e = makeExpr(Expr::Kind::Unary, loc);
            e->op = op;
            e->args.push_back(parseUnary());
            return e;
        }
        return parsePostfix();
    }

    ExprPtr parsePostfix() {
        ExprPtr a = parsePrimary();
        while (isPunct("[")) {
            Loc loc = cur().loc;
            ++pos_;
            ExprPtr i = parseExpr();
            if (acceptPunct(":")) {
                ExprPtr l = parseExpr();
                expectPunct("]");
                auto e = makeExpr(Expr::Kind::Slice, loc);
                e->args.push_back(std::move(a));
                e->args.push_back(std::move(i));
                e->args.push_back(std::move(l));
                a = std::move(e);
            } else {
                expectPunct("]");
                auto e = makeExpr(Expr::Kind::Index, loc);
                e->args.push_back(std::move(a));
                e->args.push_back(std::move(i));
                a = std::move(e);
            }
        }
        return a;
    }

    ExprPtr parsePrimary() {
        Loc loc = cur().loc;
        if (at(Token::Kind::Int)) {
            auto e = makeExpr(Expr::Kind::Lit, loc);
            e->litValue = toks_[pos_++].intValue;
            return e;
        }
        if (isKw("true") || isKw("false")) {
            auto e = makeExpr(Expr::Kind::Lit, loc);
            e->litValue = isKw("true") ? 1 : 0;
            e->sizedLit = true;
            ++pos_;
            return e;
        }
        if (at(Token::Kind::Ident)) {
            auto e = makeExpr(Expr::Kind::Ident, loc);
            e->name = toks_[pos_++].text;
            return e;
        }
        if (isPunct("(")) {
            ++pos_;
            ExprPtr e = parseExpr();
            expectPunct(")");
            return e;
        }
        if (isPunct("{")) {
            ++pos_;
            auto e = makeExpr(Expr::Kind::Concat, loc);
            e->args.push_back(parseExpr());
            while (acceptPunct(",")) e->args.push_back(parseExpr());
            expectPunct("}");
            return e;
        }
        if (at(Token::Kind::UType)) {
            int w = (int)toks_[pos_++].intValue;
            expectPunct("(");
            auto e = makeExpr(Expr::Kind::Cast, loc);
            e->castWidth = w;
            e->args.push_back(parseExpr());
            expectPunct(")");
            return e;
        }
        if (isKw("bool")) {
            ++pos_;
            expectPunct("(");
            auto e = makeExpr(Expr::Kind::BoolCast, loc);
            e->args.push_back(parseExpr());
            expectPunct(")");
            return e;
        }
        fail("expected an expression");
    }
};

}  // namespace

File parseFile(const std::vector<Token>& tokens, const std::string& filename, DiagSink& diag) {
    Parser p(tokens, filename, diag);
    return p.parseFile();
}

const ProcessDecl* findProcess(const File& f, const std::string& name) {
    for (const auto& p : f.procs) if (p.name == name) return &p;
    return nullptr;
}
const Port* findPort(const ProcessDecl& p, const std::string& name) {
    for (const auto& x : p.ports) if (x.name == name) return &x;
    return nullptr;
}
const VarDecl* findVar(const ProcessDecl& p, const std::string& name) {
    for (const auto& x : p.vars) if (x.name == name) return &x;
    return nullptr;
}

}  // namespace flax
