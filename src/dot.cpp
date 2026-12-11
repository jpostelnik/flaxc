// dot.cpp -- Graphviz diagrams: system block diagram and per-process
// flowchart of the Core IR (see docs/08-visualization.md)
#include "dot.h"

#include <map>
#include <sstream>

namespace flax {

namespace {

std::string esc(const std::string& s) {
    std::string r;
    for (char c : s) { if (c == '"' || c == '\\') r += '\\'; r += c; }
    return r;
}

std::string chanLabel(const std::string& name, int w) {
    return name + " : " + (w == 0 ? "sync" : "u" + std::to_string(w));
}

}  // namespace

std::string emitSystemDot(const core::Program& prog) {
    std::ostringstream o;
    o << "digraph system {\n  rankdir=LR;\n  node [shape=box, fontname=Helvetica, style=\"rounded,filled\", fillcolor=\"#eef3fa\"];\n"
         "  edge [fontname=Helvetica, fontsize=10];\n";
    std::map<std::string, int> width;
    std::map<std::string, std::string> sender, receiver;  // channel -> node id
    for (const auto& p : prog.topPorts) {
        width[p.name] = p.width;
        std::string id = "env_" + p.name;
        o << "  " << id << " [shape=plaintext, fillcolor=white, label=\"env: " << esc(p.name) << "\"];\n";
        (p.isInput ? sender : receiver)[p.name] = id;
    }
    for (const auto& c : prog.topChans) width[c.name] = c.width;
    for (const auto& in : prog.insts) {
        const core::Process* p = prog.findProcess(in.process);
        std::string id = "inst_" + in.name;
        o << "  " << id << " [label=\"" << esc(in.name) << "\\n" << esc(in.process) << "\"];\n";
        for (size_t k = 0; k < p->ports.size() && k < in.args.size(); ++k)
            (p->ports[k].isInput ? receiver : sender)[in.args[k]] = id;
    }
    for (const auto& kv : width) {
        auto s = sender.find(kv.first), r = receiver.find(kv.first);
        if (s == sender.end() || r == receiver.end()) continue;
        o << "  " << s->second << " -> " << r->second << " [label=\"" << esc(chanLabel(kv.first, kv.second)) << "\"];\n";
    }
    o << "}\n";
    return o.str();
}

namespace {

class FlowBuilder {
public:
    explicit FlowBuilder(std::ostringstream& o) : o_(o) {}

    std::string node(const std::string& attrs) {
        std::string id = "n" + std::to_string(n_++);
        o_ << "  " << id << " [" << attrs << "];\n";
        return id;
    }
    void edge(const std::string& a, const std::string& b, const std::string& label = "") {
        o_ << "  " << a << " -> " << b;
        if (!label.empty()) o_ << " [label=\"" << esc(label) << "\"]";
        o_ << ";\n";
    }

    // Builds the subgraph for `n`; returns (entry, exit).
    std::pair<std::string, std::string> build(const core::Node& n) {
        using K = core::Node::Kind;
        switch (n.kind) {
        case K::Skip: { std::string id = node("shape=box, label=\"skip\""); return {id, id}; }
        case K::Assign: { std::string id = node("shape=box, label=\"" + esc(n.var + " = " + core::dumpExpr(*n.expr)) + "\""); return {id, id}; }
        case K::Send: {
            std::string l = n.expr ? n.chan + " ! " + core::dumpExpr(*n.expr) : n.chan + " !";
            std::string id = node("shape=box, style=\"filled\", fillcolor=\"#e8f5e9\", label=\"" + esc(l) + "\"");
            return {id, id};
        }
        case K::Recv: {
            std::string l = n.var.empty() ? n.chan + " ?" : n.chan + " ? " + n.var;
            std::string id = node("shape=box, style=\"filled\", fillcolor=\"#fff3e0\", label=\"" + esc(l) + "\"");
            return {id, id};
        }
        case K::Seq: {
            std::string entry, prev;
            for (const auto& c : n.children) {
                auto [e, x] = build(*c);
                if (entry.empty()) entry = e; else edge(prev, e);
                prev = x;
            }
            return {entry, prev};
        }
        case K::Par: {
            std::string fork = node("shape=point, width=0.15");
            std::string join = node("shape=point, width=0.15");
            for (const auto& c : n.children) {
                auto [e, x] = build(*c);
                edge(fork, e);
                edge(x, join);
            }
            return {fork, join};
        }
        case K::Case: {
            bool bit = n.mode == core::Node::CaseMode::Bit;
            std::string d = node("shape=diamond, label=\"" + esc(bit ? n.var + " ?" : "onehot " + n.var) + "\"");
            std::string merge = node("shape=point, width=0.15");
            for (size_t k = 0; k < n.children.size(); ++k) {
                auto [e, x] = build(*n.children[k]);
                std::string label = bit ? (k == 0 ? "1" : "0") : "bit " + std::to_string(k);
                edge(d, e, label);
                edge(x, merge);
            }
            return {d, merge};
        }
        case K::WhileC: {
            std::string d = node("shape=diamond, label=\"while " + esc(n.var) + "\"");
            auto [e, x] = build(*n.children[0]);
            edge(d, e, "1");
            edge(x, d);
            std::string out = node("shape=point, width=0.15");
            edge(d, out, "0");
            return {d, out};
        }
        }
        return {"", ""};
    }

private:
    std::ostringstream& o_;
    int n_ = 0;
};

}  // namespace

std::string emitProcessDot(const core::Process& proc) {
    std::ostringstream o;
    o << "digraph " << proc.name << " {\n  node [fontname=Helvetica];\n  edge [fontname=Helvetica, fontsize=10];\n"
         "  label=\"process " << esc(proc.name) << "\"; labelloc=t;\n";
    FlowBuilder fb(o);
    std::string start = fb.node("shape=circle, label=\"start\"");
    std::string loop = fb.node("shape=doublecircle, label=\"loop\"");
    if (proc.init) {
        auto [e, x] = fb.build(*proc.init);
        fb.edge(start, e);
        fb.edge(x, loop);
    } else {
        fb.edge(start, loop);
    }
    auto [e, x] = fb.build(*proc.body);
    fb.edge(loop, e);
    fb.edge(x, loop);
    o << "}\n";
    return o.str();
}

}  // namespace flax
