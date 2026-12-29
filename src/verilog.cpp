// verilog.cpp -- structural Verilog emitter (spec 14.2) and stats JSON
// (spec 14.4)
//
// Only these constructs are emitted: module/port declarations, wire
// declarations, cell and module instances with named connections, and
// `assign dst = src;` aliases. Output is deterministic: no timestamps,
// everything in stored order.
#include "verilog.h"

#include <sstream>

namespace flax {

namespace {

void emitPortList(std::ostringstream& o, const Module& m) {
    o << "module " << m.name << "(";
    for (size_t i = 0; i < m.ports.size(); ++i) o << (i ? ", " : "") << m.ports[i].name;
    o << ");\n";
    for (const auto& p : m.ports) {
        o << "  " << (p.isInput ? "input " : "output ");
        if (p.isVector) o << "[" << (p.width - 1) << ":0] ";
        o << p.name << ";\n";
    }
}

void emitProcessModule(std::ostringstream& o, const Module& m) {
    emitPortList(o, m);
    for (const auto& n : m.nets)
        if (!n.isPortBit) o << "  wire " << n.name << ";\n";
    for (const auto& c : m.cells) {
        o << "  " << (c.type == CellType::Mapped ? c.mappedName : cellTypeName(c.type));
        if (c.type == CellType::SRL || c.type == CellType::SRN) o << " #(.INIT(" << c.param << "))";
        o << " " << c.inst << " (";
        for (size_t i = 0; i < c.pins.size(); ++i)
            o << (i ? ", " : "") << "." << c.pins[i].first << "(" << m.nets[c.pins[i].second].name << ")";
        o << ");";
        if (!c.origin.empty()) o << " // " << c.origin;
        o << "\n";
    }
    for (const auto& a : m.aliases)
        o << "  assign " << m.nets[a.first].name << " = " << m.nets[a.second].name << ";\n";
    o << "endmodule\n";
}

void emitTopModule(std::ostringstream& o, const Module& m) {
    emitPortList(o, m);
    for (const auto& w : m.wireDecls) {
        int width = m.wireWidths.at(w);
        o << "  wire ";
        if (width > 0) o << "[" << (width - 1) << ":0] ";
        o << w << ";\n";
    }
    for (const auto& in : m.insts) {
        o << "  " << in.moduleName << " " << in.instName << " (";
        for (size_t i = 0; i < in.conns.size(); ++i)
            o << (i ? ", " : "") << "." << in.conns[i].first << "(" << in.conns[i].second << ")";
        o << ");\n";
    }
    o << "endmodule\n";
}

}  // namespace

std::string emitVerilog(const Netlist& nl, const std::string& header) {
    std::ostringstream o;
    o << header << "\n";
    for (const auto& m : nl.modules) {
        o << "\n";
        if (m.isTop) emitTopModule(o, m);
        else emitProcessModule(o, m);
    }
    return o.str();
}

std::string emitStatsJson(const Netlist& nl, const BuildStats& stats, const std::string& evalStyle) {
    // std::map keeps keys in byte order, which is what the spec requires.
    std::map<std::string, std::map<std::string, int>> perModuleCells;
    std::map<std::string, int> instances;
    std::map<std::string, int> total;
    for (const auto& m : nl.modules) {
        if (m.isTop) continue;
        perModuleCells[m.name] = cellCounts(m);
        instances[m.name] = m.instanceCount;
        for (const auto& kv : perModuleCells[m.name]) total[kv.first] += kv.second * m.instanceCount;
    }
    long flat = 0;
    for (const auto& kv : total) flat += kv.second;

    std::ostringstream o;
    auto cells = [&](const std::map<std::string, int>& c, const std::string& pad) {
        o << "{\n";
        size_t i = 0;
        for (const auto& kv : c) o << pad << "  \"" << kv.first << "\": " << kv.second << (++i < c.size() ? "," : "") << "\n";
        o << pad << "}";
    };
    o << "{\n";
    o << "  \"eval_style\": \"" << evalStyle << "\",\n";
    o << "  \"modules\": {\n";
    size_t mi = 0;
    for (const auto& kv : perModuleCells) {
        const std::string& name = kv.first;
        auto it = stats.modules.find(name);
        BuildStats::PerModule pm = it == stats.modules.end() ? BuildStats::PerModule{} : it->second;
        o << "    \"" << name << "\": {\n";
        o << "      \"aig_and_nodes\": " << pm.aigAndNodes << ",\n";
        o << "      \"cells\": ";
        cells(kv.second, "      ");
        o << ",\n";
        o << "      \"expression_sites\": " << pm.expressionSites << ",\n";
        o << "      \"instances\": " << instances[name] << ",\n";
        o << "      \"register_bits\": " << pm.registerBits << "\n";
        o << "    }" << (++mi < perModuleCells.size() ? "," : "") << "\n";
    }
    o << "  },\n";
    o << "  \"top\": \"" << nl.topName << "\",\n";
    o << "  \"total_cells\": ";
    cells(total, "  ");
    o << ",\n";
    o << "  \"total_cells_flat\": " << flat << "\n";
    o << "}\n";
    return o.str();
}

}  // namespace flax
