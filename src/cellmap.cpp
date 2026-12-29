// cellmap.cpp -- cell mapping (spec 15.1) and built-in decompositions of
// the C-elements and the latches (spec 15.2)
//
// Order: decomposition first (when requested), then mapping, so that the
// simple gates a decomposition produces are mapped as well. The inverter
// pairs in the control templates are never touched (spec 9.0).
#include "cellmap.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace flax {

namespace {

struct PinMap { std::string target; bool inv = false; };
struct CellEntry { std::string target; std::map<std::string, PinMap> pins; };

int findRst(const Module& m) {
    for (const auto& p : m.ports) if (p.name == "rst") return p.nets[0];
    throw InternalError{"cellmap: module " + m.name + " has no rst port"};
}

// Next free index for "u<N>" / "n<N>" names: one past the largest in use,
// so names stay unique after cells have been removed or added.
int nextIndex(const std::vector<std::string>& names, char prefix) {
    int mx = -1;
    for (const auto& n : names)
        if (!n.empty() && n[0] == prefix && n.find_first_not_of("0123456789", 1) == std::string::npos)
            mx = std::max(mx, std::atoi(n.c_str() + 1));
    return mx + 1;
}

// Small helper to append cells with fresh names/nets to a module.
struct Appender {
    Module& m;
    int netCount, cellCount;
    explicit Appender(Module& mod) : m(mod), netCount(0), cellCount(0) {
        std::vector<std::string> nn, cn;
        for (const auto& n : m.nets) nn.push_back(n.name);
        for (const auto& c : m.cells) cn.push_back(c.inst);
        netCount = nextIndex(nn, 'n');
        cellCount = nextIndex(cn, 'u');
    }
    int net() { return m.newNet("n" + std::to_string(netCount++)); }
    int gate(CellType t, std::vector<std::pair<std::string, int>> pins, const std::string& origin) {
        Cell c; c.type = t; c.inst = "u" + std::to_string(cellCount++);
        c.pins = std::move(pins); c.outputPins = {c.pins.back().first}; c.origin = origin;
        m.cells.push_back(c);
        return c.pins.back().second;
    }
    int inv(int a, const std::string& o) { return gate(CellType::INV, {{"A", a}, {"Y", net()}}, o); }
    int and2(int a, int b, const std::string& o, int out = -1) { return gate(CellType::AND2, {{"A", a}, {"B", b}, {"Y", out < 0 ? net() : out}}, o); }
    int or2(int a, int b, const std::string& o, int out = -1) { return gate(CellType::OR2, {{"A", a}, {"B", b}, {"Y", out < 0 ? net() : out}}, o); }
    int nor2(int a, int b, const std::string& o, int out = -1) { return gate(CellType::NOR2, {{"A", a}, {"B", b}, {"Y", out < 0 ? net() : out}}, o); }
    int nand2(int a, int b, const std::string& o, int out) { return gate(CellType::NAND2, {{"A", a}, {"B", b}, {"Y", out}}, o); }
    int nand3(int a, int b, int c, const std::string& o, int out) { return gate(CellType::NAND3, {{"A", a}, {"B", b}, {"C", c}, {"Y", out}}, o); }
    int aoi22(int a1, int a2, int b1, int b2, const std::string& o, int out = -1) {
        return gate(CellType::AOI22, {{"A1", a1}, {"A2", a2}, {"B1", b1}, {"B2", b2}, {"Y", out < 0 ? net() : out}}, o);
    }
};

int pin(const Cell& c, const char* name) {
    for (const auto& p : c.pins) if (p.first == name) return p.second;
    throw InternalError{std::string("cellmap: cell ") + c.inst + " has no pin " + name};
}

void decompose(Module& m) {
    std::vector<Cell> keep;
    std::vector<Cell> state;
    for (const auto& c : m.cells) (isStateCell(c.type) && c.type != CellType::MUTEX2 ? state : keep).push_back(c);
    if (state.empty()) return;
    Appender ap(m);  // indices continue past every original name
    m.cells = keep;
    int rst = findRst(m);
    for (const auto& c : state) {
        std::string o = "decomp " + c.inst;
        if (c.type == CellType::C2) {
            int A = pin(c, "A"), B = pin(c, "B"), Y = pin(c, "Y");
            ap.nor2(ap.aoi22(ap.or2(A, B, o), Y, A, B, o), rst, o, Y);
        } else if (c.type == CellType::C3) {
            int A = pin(c, "A"), B = pin(c, "B"), Cc = pin(c, "C"), Y = pin(c, "Y");
            ap.nor2(ap.aoi22(ap.or2(ap.or2(A, B, o), Cc, o), Y, ap.and2(A, B, o), Cc, o), rst, o, Y);
        } else if (c.type == CellType::AC2) {
            int A = pin(c, "A"), B = pin(c, "B"), Y = pin(c, "Y"), YN = pin(c, "YN");
            ap.aoi22(B, Y, B, A, o, YN);
            ap.gate(CellType::INV, {{"A", YN}, {"Y", Y}}, o);
        } else if (c.type == CellType::SRN) {
            int SN = pin(c, "SN"), RN = pin(c, "RN"), RSTN = pin(c, "RSTN"), Q = pin(c, "Q"), QN = pin(c, "QN");
            if (c.param == 0) { ap.nand2(SN, QN, o, Q); ap.nand3(RN, Q, RSTN, o, QN); }
            else { ap.nand3(SN, QN, RSTN, o, Q); ap.nand2(RN, Q, o, QN); }
        } else {
            int S = pin(c, "S"), R = pin(c, "R"), Q = pin(c, "Q"), QN = pin(c, "QN");
            int u = ap.or2(S, Q, o);
            if (c.param == 0) {
                int nr = ap.nor2(R, rst, o);
                ap.and2(u, nr, o, Q);
            } else {
                int a = ap.and2(u, ap.inv(R, o), o);
                ap.or2(rst, a, o, Q);
            }
            ap.gate(CellType::INV, {{"A", Q}, {"Y", QN}}, o);
        }
    }
}

bool parseMap(const std::string& path, std::map<std::string, CellEntry>& out, DiagSink& diag) {
    std::ifstream f(path);
    if (!f) { diag.error(Loc{0, 0}, "E030", "cannot open cell map '" + path + "'"); return false; }
    std::string line;
    int ln = 0;
    while (std::getline(f, line)) {
        ++ln;
        size_t h = line.find('#');
        if (h != std::string::npos) line = line.substr(0, h);
        std::istringstream ss(line);
        std::string al, eq, target;
        if (!(ss >> al)) continue;
        if (!(ss >> eq >> target) || eq != "=") {
            diag.error(Loc{ln, 1}, "E030", "malformed cell map line " + std::to_string(ln) + " in '" + path + "'");
            return false;
        }
        CellEntry e;
        e.target = target;
        std::string pm;
        while (ss >> pm) {
            size_t p = pm.find('=');
            if (p == std::string::npos) { diag.error(Loc{ln, 1}, "E030", "malformed pin map '" + pm + "' on line " + std::to_string(ln)); return false; }
            PinMap m;
            std::string t = pm.substr(p + 1);
            if (t.size() > 4 && t.compare(t.size() - 4, 4, ":inv") == 0) { m.inv = true; t = t.substr(0, t.size() - 4); }
            m.target = t;
            e.pins[pm.substr(0, p)] = m;
        }
        out[al] = e;
    }
    return true;
}

bool applyMap(Module& m, const std::map<std::string, CellEntry>& map, DiagSink& diag) {
    Appender ap(m);
    std::set<std::string> missing;
    // Pass 1: insert inverters for :inv pins (as AL_INV cells, mapped below).
    std::vector<Cell> cells = m.cells;
    m.cells.clear();
    std::vector<Cell> extra;
    for (auto& c : cells) {
        if (c.type == CellType::Mapped) { m.cells.push_back(c); continue; }
        auto it = map.find(cellTypeName(c.type));
        if (it == map.end()) { missing.insert(cellTypeName(c.type)); m.cells.push_back(c); continue; }
        const CellEntry& e = it->second;
        Cell nc = c;
        nc.type = CellType::Mapped;
        nc.mappedName = e.target;
        nc.pins.clear(); nc.outputPins.clear();
        for (const auto& p : c.pins) {
            auto pe = e.pins.find(p.first);
            if (pe == e.pins.end()) { diag.error(Loc{0, 0}, "E030", "cell map for " + std::string(cellTypeName(c.type)) + " lacks pin " + p.first); return false; }
            bool isOut = false;
            for (const auto& o : c.outputPins) if (o == p.first) isOut = true;
            int net = p.second;
            if (pe->second.inv) {
                int n = ap.net();
                if (isOut) { extra.push_back(Cell()); extra.back().type = CellType::INV; extra.back().inst = "u" + std::to_string(ap.cellCount++); extra.back().pins = {{"A", n}, {"Y", net}}; extra.back().outputPins = {"Y"}; extra.back().origin = "map inv " + c.inst; }
                else { extra.push_back(Cell()); extra.back().type = CellType::INV; extra.back().inst = "u" + std::to_string(ap.cellCount++); extra.back().pins = {{"A", net}, {"Y", n}}; extra.back().outputPins = {"Y"}; extra.back().origin = "map inv " + c.inst; }
                net = n;
            }
            nc.pins.push_back({pe->second.target, net});
            if (isOut) nc.outputPins.push_back(pe->second.target);
        }
        m.cells.push_back(nc);
    }
    // Pass 2: map the inserted inverters.
    for (auto& c : extra) {
        auto it = map.find("AL_INV");
        if (it == map.end()) { missing.insert("AL_INV"); m.cells.push_back(c); continue; }
        Cell nc = c; nc.type = CellType::Mapped; nc.mappedName = it->second.target; nc.pins.clear(); nc.outputPins.clear();
        for (const auto& p : c.pins) {
            auto pe = it->second.pins.find(p.first);
            if (pe == it->second.pins.end() || pe->second.inv) { diag.error(Loc{0, 0}, "E030", "cell map for AL_INV must map A and Y without :inv"); return false; }
            nc.pins.push_back({pe->second.target, p.second});
            if (p.first == "Y") nc.outputPins.push_back(pe->second.target);
        }
        m.cells.push_back(nc);
    }
    for (const auto& t : missing) diag.error(Loc{0, 0}, "E030", "no mapping for cell " + t + " (module " + m.name + ")");
    return missing.empty();
}

}  // namespace

bool applyCellMap(Netlist& nl, const CellMapOptions& opts, DiagSink& diag) {
    if (opts.mapFile.empty() && !opts.decompose) return true;
    std::map<std::string, CellEntry> map;
    if (!opts.mapFile.empty() && !parseMap(opts.mapFile, map, diag)) return false;
    bool ok = true;
    for (auto& m : nl.modules) {
        if (m.isTop) continue;
        if (opts.decompose) decompose(m);
        if (!opts.mapFile.empty() && !applyMap(m, map, diag)) ok = false;
    }
    return ok;
}

}  // namespace flax
