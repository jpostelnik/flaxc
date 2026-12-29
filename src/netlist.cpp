// netlist.cpp -- cell/net graph helpers and the static checker (spec 7.4,
// 14.4, 17.5)
//
// The checker guards the invariants the templates rely on: one driver per
// net, nothing floating, and no combinational loop. A loop that does not
// pass through a C-element, latch or mutex would be a ring oscillator in
// silicon, so it is an internal error here, never a warning.
#include "netlist.h"

#include <set>

#include "diag.h"

namespace flax {

const char* cellTypeName(CellType t) {
    switch (t) {
    case CellType::INV: return "AL_INV";
    case CellType::AND2: return "AL_AND2";
    case CellType::OR2: return "AL_OR2";
    case CellType::NOR2: return "AL_NOR2";
    case CellType::NAND2: return "AL_NAND2";
    case CellType::NAND3: return "AL_NAND3";
    case CellType::NOR3: return "AL_NOR3";
    case CellType::AOI21: return "AL_AOI21";
    case CellType::AOI22: return "AL_AOI22";
    case CellType::C2: return "AL_C2";
    case CellType::C3: return "AL_C3";
    case CellType::AC2: return "AL_AC2";
    case CellType::SRL: return "AL_SRL";
    case CellType::SRN: return "AL_SRN";
    case CellType::MUTEX2: return "AL_MUTEX2";
    case CellType::TIELO: return "AL_TIELO";
    case CellType::Mapped: return "MAPPED";
    }
    return "?";
}

bool isStateCell(CellType t) {
    return t == CellType::C2 || t == CellType::C3 || t == CellType::AC2 || t == CellType::SRL || t == CellType::SRN ||
           t == CellType::MUTEX2;
}

int Module::newNet(const std::string& name) {
    Net n;
    n.id = (int)nets.size();
    n.name = name;
    nets.push_back(n);
    return n.id;
}

Module* Netlist::findModule(const std::string& name) {
    for (auto& m : modules) if (m.name == name) return &m;
    return nullptr;
}
const Module* Netlist::findModule(const std::string& name) const {
    for (const auto& m : modules) if (m.name == name) return &m;
    return nullptr;
}

namespace {

bool cellIsState(const Cell& c) {
    if (c.type != CellType::Mapped) return isStateCell(c.type);
    return c.mappedName.find("C2") != std::string::npos || c.mappedName.find("C3") != std::string::npos || c.mappedName.find("SRL") != std::string::npos || c.mappedName.find("SRN") != std::string::npos ||
           c.mappedName.find("MUTEX") != std::string::npos || c.mappedName.find("CEL") != std::string::npos;
}

bool isOutputPin(const Cell& c, const std::string& pin) {
    for (const auto& o : c.outputPins) if (o == pin) return true;
    return false;
}

void checkModule(const Module& m) {
    const std::string where = "module " + m.name + ": ";
    std::vector<int> drivers(m.nets.size(), 0);
    for (const auto& n : m.nets) if (n.isPortBit && n.isInputPort) drivers[n.id]++;
    for (const auto& a : m.aliases) {
        if (a.first < 0 || a.first >= (int)m.nets.size() || a.second < 0 || a.second >= (int)m.nets.size())
            throw InternalError{where + "alias refers to an unknown net"};
        drivers[a.first]++;
    }
    for (const auto& c : m.cells) {
        for (const auto& p : c.pins) {
            if (p.second < 0 || p.second >= (int)m.nets.size())
                throw InternalError{where + "cell " + c.inst + " pin " + p.first + " is unconnected"};
            if (isOutputPin(c, p.first)) drivers[p.second]++;
        }
    }
    for (const auto& n : m.nets) {
        if (drivers[n.id] == 0) throw InternalError{where + "net " + n.name + " has no driver"};
        if (drivers[n.id] > 1) throw InternalError{where + "net " + n.name + " has " + std::to_string(drivers[n.id]) + " drivers"};
    }
    // (d) combinational cycles: graph over nets through combinational cells
    // and aliases. Edge: input net -> output net.
    std::vector<std::vector<int>> adj(m.nets.size());
    for (const auto& a : m.aliases) adj[a.second].push_back(a.first);
    for (const auto& c : m.cells) {
        if (cellIsState(c)) continue;
        for (const auto& in : c.pins) {
            if (isOutputPin(c, in.first)) continue;
            for (const auto& out : c.pins)
                if (isOutputPin(c, out.first)) adj[in.second].push_back(out.second);
        }
    }
    std::vector<int> state(m.nets.size(), 0);  // 0 new, 1 on stack, 2 done
    for (size_t s = 0; s < m.nets.size(); ++s) {
        if (state[s]) continue;
        std::vector<std::pair<int, size_t>> stack{{(int)s, 0}};
        state[s] = 1;
        while (!stack.empty()) {
            auto& top = stack.back();
            if (top.second < adj[top.first].size()) {
                int nx = adj[top.first][top.second++];
                if (state[nx] == 1) throw InternalError{where + "combinational cycle through net " + m.nets[nx].name};
                if (state[nx] == 0) { state[nx] = 1; stack.push_back({nx, 0}); }
            } else {
                state[top.first] = 2;
                stack.pop_back();
            }
        }
    }
}

void checkTop(const Netlist& nl, const Module& top) {
    const std::string where = "top " + top.name + ": ";
    std::map<std::string, int> drivers;
    std::set<std::string> known;
    for (const auto& p : top.ports) { known.insert(p.name); if (p.isInput) drivers[p.name]++; }
    for (const auto& w : top.wireDecls) known.insert(w);
    for (const auto& in : top.insts) {
        const Module* m = nl.findModule(in.moduleName);
        if (!m) throw InternalError{where + "instance " + in.instName + " of unknown module " + in.moduleName};
        for (const auto& c : in.conns) {
            if (!known.count(c.second)) throw InternalError{where + "instance " + in.instName + " connects to unknown wire " + c.second};
            bool found = false;
            for (const auto& p : m->ports)
                if (p.name == c.first) { found = true; if (!p.isInput) drivers[c.second]++; }
            if (!found) throw InternalError{where + "instance " + in.instName + " has no port " + c.first};
        }
    }
    for (const auto& k : known)
        if (drivers[k] != 1) throw InternalError{where + "wire " + k + " has " + std::to_string(drivers[k]) + " drivers"};
}

}  // namespace

void checkNetlist(const Netlist& nl) {
    for (const auto& m : nl.modules) {
        if (m.isTop) checkTop(nl, m);
        else checkModule(m);
    }
}

std::map<std::string, int> cellCounts(const Module& m) {
    std::map<std::string, int> c;
    for (CellType t : {CellType::INV, CellType::NAND2, CellType::NAND3, CellType::AND2, CellType::OR2, CellType::NOR2, CellType::NOR3,
                       CellType::AOI21, CellType::AOI22, CellType::C2, CellType::C3, CellType::AC2, CellType::SRL, CellType::SRN,
                       CellType::MUTEX2, CellType::TIELO})
        c[cellTypeName(t)] = 0;
    for (const auto& cell : m.cells)
        c[cell.type == CellType::Mapped ? cell.mappedName : cellTypeName(cell.type)]++;
    return c;
}

}  // namespace flax
