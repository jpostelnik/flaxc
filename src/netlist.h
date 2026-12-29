// netlist.h -- cell/net graph (spec 7.4, 12, 17.5)
//
// A Module is either a process module (cells + nets) or the top module
// (instances + wires). Nets are identified by integer id within a module.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace flax {

// Abstract cell types (spec 7.4). Pin names are normative.
enum class CellType { INV, NAND2, NAND3, AND2, OR2, NOR2, NOR3, AOI21, AOI22, C2, C3, AC2, SRL, SRN, MUTEX2, TIELO, Mapped };

const char* cellTypeName(CellType t);  // "AL_INV", ...
bool isStateCell(CellType t);          // C2, C3, AC2, SRL, SRN, MUTEX2

struct Net {
    int id = 0;
    std::string name;    // "n12", "C_t[3]", "rst", ...
    bool isPortBit = false;
    bool isInputPort = false;
};

struct Cell {
    CellType type = CellType::INV;
    std::string mappedName;              // when type == Mapped
    std::string inst;                    // "u12"
    std::vector<std::pair<std::string, int>> pins;  // (pin name, net id); outputs listed too
    std::vector<std::string> outputPins; // which of `pins` are outputs
    int param = 0;                       // SRL, SRN: INIT
    std::string origin;                  // comment (deterministic)
};

struct ModulePort {
    std::string name;      // "A_t", "A_a", "rst", ...
    bool isInput = true;
    int width = 1;         // >= 1; vector even for width 1 channels
    bool isVector = false; // true for data rails ([W-1:0]); false for scalars
    std::vector<int> nets; // bit i -> net id (LSB first)
};

struct Instance {          // top module only
    std::string moduleName;   // "flx_Gcd"
    std::string instName;     // "i_g"
    std::vector<std::pair<std::string, std::string>> conns;  // (port, wire expr)
};

struct Module {
    std::string name;
    std::vector<ModulePort> ports;
    std::vector<Net> nets;
    std::vector<Cell> cells;
    std::vector<std::pair<int, int>> aliases;  // (dst net, src net): assign dst = src
    std::vector<Instance> insts;               // top only
    std::vector<std::string> wireDecls;        // top only: "ch_c_t", widths in wireWidths
    std::map<std::string, int> wireWidths;     // top only: 0 = scalar
    bool isTop = false;

    int newNet(const std::string& name);
    int instanceCount = 1;  // how many times this module is instantiated (stats)
};

struct Netlist {
    std::vector<Module> modules;  // process modules first, then top
    std::string topName;
    Module* findModule(const std::string& name);
    const Module* findModule(const std::string& name) const;
};

// Static checker (spec 17.5). Throws InternalError on a violation.
void checkNetlist(const Netlist& nl);

// Counts per cell type name for one module.
std::map<std::string, int> cellCounts(const Module& m);

}  // namespace flax
