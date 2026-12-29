// build_netlist.cpp -- Core IR to abstract-cell netlist (spec 7-12)
//
// The control and arbiter templates are a port of spec/validation/qdisim.py,
// the Python reference that passed 600 random-delay simulations, with the
// hazard fixes of spec 9.0 (inverter pairs in the S-element, START and
// ARBMERGE2) included. The datapath has since been rebuilt around the cheap
// FlexIC gates (NAND, NOR, AOI); docs/05-datapath.md explains it.
//
// Conventions inside the builder:
//   * nets are ints; the special value ZERO (-1) is "constant 0, no net".
//     Gates simplify constant-0 inputs per spec 8.7; a tie-low cell is only
//     materialised when a 0 must reach a cell pin or an output port.
//   * a dual-rail bit is a Rail {t, f}, active-high (0 when idle), or a
//     PRail, which also records whether it is active-low (1 when idle). In
//     both, ZERO means a rail that is never asserted.
//   * every control component is built by ctl(node, r, a): it reads the
//     request net r and must drive the pre-allocated acknowledge net a.
#include "build_netlist.h"

#include <functional>
#include <map>
#include <set>

#include "diag.h"
#include "railmap.h"

namespace flax {

namespace {

using core::Node;

const int ZERO = -1;

struct Rail { int t = ZERO, f = ZERO; };
struct PRail { int t = ZERO, f = ZERO; bool low = false; };
struct Sig { int net = ZERO; bool low = false; };

// One action, or several identical ones (same target, same expression) that
// share a circuit. They never run at the same time (spec 8.5, E015), so the
// circuit is started by the OR of their requests, and each one takes its own
// acknowledge.
struct Site {
    const Node* node = nullptr;
    std::string origin;                       // path of the first use
    std::vector<std::pair<int, int>> uses;    // (request, acknowledge) nets
};

struct ChanInfo {
    std::string name;
    bool isInput = true;
    bool internal = false;   // _K channel
    int width = 0;
    std::vector<int> t, f;   // data rails (port nets or arbiter outputs)
    int r = ZERO;            // dataless request
    int a = ZERO;            // acknowledge net
    int valid = -2;          // validity detector net; -2 = not built
    std::vector<int> sends;                 // data send sites (indices into sites_)
    std::vector<std::pair<int, int>> uses;  // (request, acknowledge) of every send
    std::vector<int> recvDone;
    bool inSelect = false;
};

struct Reg {
    int width = 0;
    uint64_t reset = 0;
    bool written = false;
    int nports = 0;                   // distinct write sites (pre-pass)
    std::vector<int> q, qn;
    std::vector<std::vector<PRail>> wports;
    int done = ZERO;                  // shared write completion (spec 8.4)
};

struct Bundle {              // spec 11.1
    std::vector<Rail> rails; // payload, Wp bits
    std::vector<int> tag;    // n rails
    int v = ZERO;            // validity
};

class Builder {
public:
    Builder(Module& m, const core::Process& p, EvalStyle style, BuildStats::PerModule& st)
        : m_(m), proc_(p), style_(style), st_(st) {}

    void build() {
        m_.name = "flx_" + proc_.name;
        prePass();
        buildPorts();              // 12.1 step 0: ports and rst
        allocRegisters();          // step 1
        buildArbiters();           // step 2
        buildStartLoop();          // step 3 (+4: the control tree is built inside)
        finishSites();             // step 5: expression sites and receives
        finishRegisters();
        finishChannels();          // step 6
        removeDead();
    }

private:
    Module& m_;
    const core::Process& proc_;
    EvalStyle style_;
    BuildStats::PerModule& st_;
    int netCounter_ = 0, cellCounter_ = 0;
    int rst_ = ZERO;
    int tielo_ = ZERO;
    std::map<std::string, Reg> regs_;
    std::map<std::string, ChanInfo> chans_;
    std::vector<std::string> chanOrder_;
    std::vector<Site> sites_;              // in control-tree order
    std::map<std::string, int> siteIndex_;  // key (see siteKey) -> index into sites_
    std::map<std::string, int> writeSites_;  // variable -> distinct write sites
    std::set<std::string> unwritten_;       // variables without a register
    std::map<int, int> inverse_;            // datapath nets known to be complements
    int rstn_ = ZERO, tiehi_ = ZERO;

    // Keeps only what can reach an output port: a gate pair is built for both
    // rails, for example, even when just one of them has a reader. Nets and
    // cells keep their names, so the numbering has gaps.
    void removeDead() {
        std::vector<std::vector<int>> feeds(m_.nets.size());  // net -> nets that drive it
        for (const auto& a : m_.aliases) feeds[a.first].push_back(a.second);
        auto isOut = [](const Cell& c, const std::string& pin) {
            for (const auto& o : c.outputPins) if (o == pin) return true;
            return false;
        };
        for (const Cell& c : m_.cells)
            for (const auto& out : c.pins)
                if (isOut(c, out.first))
                    for (const auto& pin : c.pins) feeds[out.second].push_back(pin.second);  // other outputs too: they stay connected
        std::vector<bool> live(m_.nets.size(), false);
        std::vector<int> todo;
        auto mark = [&](int n) { if (!live[n]) { live[n] = true; todo.push_back(n); } };
        for (const Net& n : m_.nets) if (n.isPortBit) mark(n.id);
        while (!todo.empty()) {
            int n = todo.back();
            todo.pop_back();
            for (int f : feeds[n]) mark(f);
        }

        std::vector<int> id(m_.nets.size(), -1);
        std::vector<Net> nets;
        for (Net n : m_.nets) {
            if (!live[n.id]) continue;
            id[n.id] = (int)nets.size();
            n.id = id[n.id];
            nets.push_back(n);
        }
        std::vector<Cell> cells;
        for (Cell& c : m_.cells) {
            bool keep = false;
            for (auto& pin : c.pins) if (isOut(c, pin.first) && live[pin.second]) keep = true;
            if (!keep) continue;
            for (auto& pin : c.pins) pin.second = id[pin.second];
            cells.push_back(c);
        }
        std::vector<std::pair<int, int>> aliases;
        for (const auto& a : m_.aliases) if (live[a.first]) aliases.push_back({id[a.first], id[a.second]});
        for (auto& p : m_.ports) for (int& n : p.nets) n = id[n];
        m_.nets = nets;
        m_.cells = cells;
        m_.aliases = aliases;
    }

    // ---- nets and cells ----
    int newNet() { return m_.newNet("n" + std::to_string(netCounter_++)); }

    int materialize(int n) {
        if (n != ZERO) return n;
        if (tielo_ == ZERO) {
            tielo_ = newNet();
            Cell c; c.type = CellType::TIELO; c.inst = "u" + std::to_string(cellCounter_++);
            c.pins = {{"Y", tielo_}}; c.outputPins = {"Y"}; c.origin = "tielo";
            m_.cells.push_back(c);
        }
        return tielo_;
    }

    int cell(CellType t, std::vector<std::pair<std::string, int>> pins, std::vector<std::string> outs,
             const std::string& origin, int param = 0) {
        Cell c; c.type = t; c.inst = "u" + std::to_string(cellCounter_++);
        for (auto& p : pins) p.second = materialize(p.second);
        c.pins = std::move(pins); c.outputPins = std::move(outs); c.param = param; c.origin = origin;
        m_.cells.push_back(c);
        return c.pins.back().second;  // convention: the single output is the last pin
    }

    void alias(int dst, int src, const std::string& = "") { m_.aliases.push_back({dst, materialize(src)}); }

    int inv(int a, const std::string& o = "") {
        if (a == ZERO) throw InternalError{"netlist builder: INV of constant 0"};
        return cell(CellType::INV, {{"A", a}, {"Y", newNet()}}, {"Y"}, o);
    }
    int and2(int a, int b, const std::string& o = "", int out = ZERO) {
        if (a == ZERO || b == ZERO) { if (out != ZERO) alias(out, ZERO); return out != ZERO ? out : ZERO; }
        return cell(CellType::AND2, {{"A", a}, {"B", b}, {"Y", out != ZERO ? out : newNet()}}, {"Y"}, o);
    }
    // Datapath inverter: one per net, and inverting twice gives the net back.
    // Control and arbiter code uses inv(), whose pairs must stay (spec 9.0).
    int dinv(int a, const std::string& o) {
        if (a == ZERO) return ZERO;
        auto it = inverse_.find(a);
        if (it != inverse_.end()) return it->second;
        int y = inv(a, o);
        inverse_[a] = y;
        inverse_[y] = a;
        return y;
    }
    // The gates below are not used with constant inputs: a constant 1, which
    // some would produce, cannot be expressed (there is no tie-high).
    int gate(CellType t, std::vector<std::pair<std::string, int>> pins, const std::string& o) {
        for (const auto& p : pins) if (p.second == ZERO) throw InternalError{std::string("netlist builder: ") + cellTypeName(t) + " with constant input"};
        pins.push_back({"Y", newNet()});
        return cell(t, std::move(pins), {"Y"}, o);
    }
    int nand2(int a, int b, const std::string& o) { return gate(CellType::NAND2, {{"A", a}, {"B", b}}, o); }
    int nand3(int a, int b, int c, const std::string& o) { return gate(CellType::NAND3, {{"A", a}, {"B", b}, {"C", c}}, o); }
    int nor3(int a, int b, int c, const std::string& o) { return gate(CellType::NOR3, {{"A", a}, {"B", b}, {"C", c}}, o); }
    // Y = ~((A1 & A2) | B)
    int aoi21(int a1, int a2, int b, const std::string& o) { return gate(CellType::AOI21, {{"A1", a1}, {"A2", a2}, {"B", b}}, o); }
    int or2(int a, int b, const std::string& o = "", int out = ZERO) {
        if (a == ZERO && b == ZERO) { if (out != ZERO) alias(out, ZERO); return out != ZERO ? out : ZERO; }
        if (a == ZERO || b == ZERO) { int s = a == ZERO ? b : a; if (out != ZERO) { alias(out, s); return out; } return s; }
        return cell(CellType::OR2, {{"A", a}, {"B", b}, {"Y", out != ZERO ? out : newNet()}}, {"Y"}, o);
    }
    int nor2(int a, int b, const std::string& o = "", int out = ZERO) {
        if (a == ZERO && b == ZERO) throw InternalError{"netlist builder: NOR of two constants"};
        if (a == ZERO || b == ZERO) {
            int s = a == ZERO ? b : a;
            if (out != ZERO) { alias(out, inv(s, o)); return out; }
            return inv(s, o);
        }
        return cell(CellType::NOR2, {{"A", a}, {"B", b}, {"Y", out != ZERO ? out : newNet()}}, {"Y"}, o);
    }
    // Y = ~((A1 & A2) | (B1 & B2))
    int aoi22(int a1, int a2, int b1, int b2, const std::string& o) {
        return gate(CellType::AOI22, {{"A1", a1}, {"A2", a2}, {"B1", b1}, {"B2", b2}}, o);
    }
    // A C-element with a permanently-0 input never leaves 0 (its output
    // resets to 0 and both inputs are never 1), so it is constant 0.
    int c2(int a, int b, const std::string& o = "", int out = ZERO) {
        if (a == ZERO || b == ZERO) { if (out != ZERO) alias(out, ZERO); return out != ZERO ? out : ZERO; }
        return cell(CellType::C2, {{"A", a}, {"B", b}, {"RST", rst_}, {"Y", out != ZERO ? out : newNet()}}, {"Y"}, o);
    }
    int c3(int a, int b, int c, const std::string& o = "") {
        if (a == ZERO || b == ZERO || c == ZERO) return ZERO;
        return cell(CellType::C3, {{"A", a}, {"B", b}, {"C", c}, {"RST", rst_}, {"Y", newNet()}}, {"Y"}, o);
    }
    // SRL drives Q (and QN when qn != ZERO is requested).
    void srl(int S, int R, int init, int q, int qn, const std::string& o) {
        Cell c; c.type = CellType::SRL; c.inst = "u" + std::to_string(cellCounter_++);
        c.pins = {{"S", materialize(S)}, {"R", materialize(R)}, {"RST", rst_}, {"Q", q}, {"QN", qn == ZERO ? newNet() : qn}};
        c.outputPins = {"Q", "QN"}; c.param = init; c.origin = o;
        m_.cells.push_back(c);
    }
    // Constant 1, for tying off an active-low latch input.
    int tieHigh() {
        if (tiehi_ == ZERO) tiehi_ = inv(materialize(ZERO), "tiehi");
        return tiehi_;
    }
    // Latch with active-low inputs (cross-coupled NANDs).
    void srn(int SN, int RN, int init, int q, int qn, const std::string& o) {
        if (rstn_ == ZERO) rstn_ = inv(rst_, "rstn");
        Cell c; c.type = CellType::SRN; c.inst = "u" + std::to_string(cellCounter_++);
        c.pins = {{"SN", SN}, {"RN", RN}, {"RSTN", rstn_}, {"Q", q}, {"QN", qn}};
        c.outputPins = {"Q", "QN"}; c.param = init; c.origin = o;
        m_.cells.push_back(c);
    }
    // Receive gate: rises when a and b are 1, falls when b falls. Both output
    // polarities are free, since the cell needs them internally.
    int ac2(int a, int b, bool low, const std::string& o) {
        if (b == ZERO) return ZERO;
        Cell c; c.type = CellType::AC2; c.inst = "u" + std::to_string(cellCounter_++);
        int y = newNet(), yn = newNet();
        c.pins = {{"A", a}, {"B", b}, {"Y", y}, {"YN", yn}};
        c.outputPins = {"Y", "YN"}; c.origin = o;
        m_.cells.push_back(c);
        inverse_[y] = yn;
        inverse_[yn] = y;
        return low ? yn : y;
    }
    std::pair<int, int> mutex2(int r1, int r2, int g1, int g2, const std::string& o) {
        Cell c; c.type = CellType::MUTEX2; c.inst = "u" + std::to_string(cellCounter_++);
        c.pins = {{"R1", materialize(r1)}, {"R2", materialize(r2)}, {"G1", g1}, {"G2", g2}};
        c.outputPins = {"G1", "G2"}; c.origin = o;
        m_.cells.push_back(c);
        return {g1, g2};
    }

    // Balanced trees (spec 7.4 pairing).
    template <typename F>
    int tree(std::vector<int> xs, F f) {
        if (xs.empty()) throw InternalError{"netlist builder: empty tree"};
        while (xs.size() > 1) {
            std::vector<int> nx;
            for (size_t i = 0; i + 1 < xs.size(); i += 2) nx.push_back(f(xs[i], xs[i + 1]));
            if (xs.size() % 2) nx.push_back(xs.back());
            xs = nx;
        }
        return xs[0];
    }
    int orTree(std::vector<int> xs, const std::string& o = "") { return tree(xs, [&](int a, int b) { return or2(a, b, o); }); }

    // OR of signals that may each be active-high or active-low, delivered in
    // the wanted polarity. NOR of active-high inputs gives active-low and NAND
    // of active-low inputs gives active-high, so levels alternate and need no
    // inverters in between. Inputs of ZERO are dropped; none left gives ZERO.
    int orMerge(const std::vector<Sig>& in, bool wantLow, const std::string& o) {
        std::vector<int> part[2];  // [0] active-high, [1] active-low
        for (const Sig& s : in) if (s.net != ZERO) part[s.low].push_back(s.net);
        while (part[0].size() + part[1].size() > 1) {
            if (part[0].size() == 1 && part[1].size() == 1)
                return wantLow ? nor2(part[0][0], dinv(part[1][0], o), o) : nand2(dinv(part[0][0], o), part[1][0], o);
            if (part[wantLow].size() == 2 && part[!wantLow].empty())
                return wantLow ? and2(part[1][0], part[1][1], o) : or2(part[0][0], part[0][1], o);
            std::vector<int> next[2];
            for (int low = 0; low < 2; ++low) {
                const std::vector<int>& xs = part[low];
                size_t groups = (xs.size() + 2) / 3, at = 0;
                for (size_t g = 0; g < groups; ++g) {
                    size_t n = (xs.size() - at + (groups - g) - 1) / (groups - g);
                    const int* x = &xs[at];
                    at += n;
                    if (n == 1) next[low].push_back(x[0]);
                    else if (low) next[0].push_back(n == 2 ? nand2(x[0], x[1], o) : nand3(x[0], x[1], x[2], o));
                    else next[1].push_back(n == 2 ? nor2(x[0], x[1], o) : nor3(x[0], x[1], x[2], o));
                }
            }
            part[0] = next[0];
            part[1] = next[1];
        }
        if (!part[wantLow].empty()) return part[wantLow][0];
        return part[!wantLow].empty() ? ZERO : dinv(part[!wantLow][0], o);
    }
    // The input polarity that lets orMerge of n signals end in `wantLow`
    // without an inverter: one gate level for 2 or 3, two for 4 to 9.
    static bool mergePolarity(int n, bool wantLow) { return n == 1 || n > 3 ? wantLow : !wantLow; }

    // C-element tree (spec 7.4): at each level, groups of three left to
    // right become an AL_C3, a final pair an AL_C2, and a final single
    // element passes up. One C3 costs about half of the two C2s it replaces.
    int cTree(std::vector<int> xs, const std::string& o = "") {
        if (xs.empty()) throw InternalError{"netlist builder: empty C-tree"};
        for (int x : xs) if (x == ZERO) throw InternalError{"netlist builder: C-tree with constant input"};
        while (xs.size() > 1) {
            std::vector<int> nx;
            size_t i = 0;
            for (; i + 2 < xs.size(); i += 3) nx.push_back(c3(xs[i], xs[i + 1], xs[i + 2], o));
            if (xs.size() - i == 2) nx.push_back(c2(xs[i], xs[i + 1], o));
            else if (xs.size() - i == 1) nx.push_back(xs[i]);
            xs = nx;
        }
        return xs[0];
    }

    // ---- pre-pass: counts ----
    // Actions with equal keys do the same thing to the same target.
    static std::string siteKey(const Node& n) {
        if (n.kind == Node::Kind::Recv) return "recv " + n.chan + " " + n.var;
        return (n.kind == Node::Kind::Send ? "send " + n.chan : "assign " + n.var) + " " + core::dumpExpr(*n.expr);
    }

    void prePass() {
        std::function<void(const Node&)> walk = [&](const Node& n) {
            bool write = n.kind == Node::Kind::Assign || (n.kind == Node::Kind::Recv && !n.var.empty());
            if (write || (n.kind == Node::Kind::Send && n.expr)) {
                if (siteIndex_.emplace(siteKey(n), (int)sites_.size()).second) {
                    if (write) writeSites_[n.var]++;
                    else chans_[n.chan].sends.push_back((int)sites_.size());
                    sites_.push_back(Site{&n, "", {}});
                }
            }
            for (const auto& c : n.children) walk(*c);
        };
        // channels: ports then internal
        for (const auto& p : proc_.ports) {
            ChanInfo& c = chans_[p.name];
            c.name = p.name; c.isInput = p.isInput; c.width = p.width;
            chanOrder_.push_back(p.name);
        }
        for (const auto& k : proc_.chans) {
            ChanInfo& c = chans_[k.name];
            c.name = k.name; c.isInput = true; c.internal = true; c.width = k.width;
            chanOrder_.push_back(k.name);
        }
        for (const auto& a : proc_.arbs) for (const auto& arm : a.arms) chans_[arm].inSelect = true;
        if (proc_.init) walk(*proc_.init);
        walk(*proc_.body);
    }

    // ---- 12.1 ports ----
    void addPort(const std::string& name, bool isInput, int width, bool vec, std::vector<int>& nets) {
        ModulePort p; p.name = name; p.isInput = isInput; p.width = vec ? width : 1; p.isVector = vec;
        for (int b = 0; b < p.width; ++b) {
            int id = m_.newNet(vec ? name + "[" + std::to_string(b) + "]" : name);
            m_.nets[id].isPortBit = true; m_.nets[id].isInputPort = isInput;
            p.nets.push_back(id);
        }
        nets = p.nets;
        m_.ports.push_back(p);
    }

    void buildPorts() {
        std::vector<int> tmp;
        addPort("rst", true, 1, false, tmp);
        rst_ = tmp[0];
        for (const auto& p : proc_.ports) {
            ChanInfo& c = chans_[p.name];
            if (p.width > 0) {
                addPort(p.name + "_t", p.isInput, p.width, true, c.t);
                addPort(p.name + "_f", p.isInput, p.width, true, c.f);
            } else {
                addPort(p.name + "_r", p.isInput, 1, false, tmp);
                c.r = tmp[0];
            }
            addPort(p.name + "_a", !p.isInput, 1, false, tmp);
            c.a = tmp[0];
        }
        for (const auto& k : proc_.chans) chans_[k.name].a = newNet();  // driven by its receive
    }

    // ---- 8.1 registers ----
    void allocRegisters() {
        for (const auto& v : proc_.vars) {
            Reg& r = regs_[v.name];
            r.width = v.width; r.reset = v.reset;
            r.nports = writeSites_[v.name];
            r.written = r.nports > 0;
            if (!r.written) { unwritten_.insert(v.name); continue; }
            for (int b = 0; b < v.width; ++b) { r.q.push_back(newNet()); r.qn.push_back(newNet()); }
            r.done = newNet();
            st_.registerBits += v.width;
        }
    }

    // Builds each register's latches, its S/R merge trees and its one shared
    // write-completion detector (spec 8.1, 8.4). Completion watches the
    // merged S/R, so it acknowledges whichever write site is active.
    void finishRegisters() {
        for (const auto& v : proc_.vars) {
            Reg& r = regs_[v.name];
            if (!r.written) continue;
            if ((int)r.wports.size() != r.nports) throw InternalError{"netlist builder: write-port count mismatch for " + v.name};
            std::string o = "reg " + v.name;
            std::vector<int> wc;  // per bit: the latch now holds the value being written
            for (int b = 0; b < r.width; ++b) {
                std::vector<Sig> S, R;
                for (const auto& port : r.wports) { S.push_back({port[b].t, port[b].low}); R.push_back({port[b].f, port[b].low}); }
                auto never = [](const std::vector<Sig>& xs) { for (const Sig& x : xs) if (x.net != ZERO) return false; return true; };
                int init = (int)((r.reset >> b) & 1);
                std::string ob = o + "[" + std::to_string(b) + "]";
                if (never(S) && never(R)) throw InternalError{"netlist builder: bit with no write rails in " + v.name};
                // A bit only ever written with one value has one input tied off.
                int sn = never(S) ? tieHigh() : orMerge(S, true, o + " S");
                int rn = never(R) ? tieHigh() : orMerge(R, true, o + " R");
                srn(sn, rn, init, r.q[b], r.qn[b], ob);
                // ~(SN & q | RN & qn) is 0 when idle, and 1 once the addressed
                // side of the latch has switched.
                wc.push_back(aoi22(sn, r.q[b], rn, r.qn[b], o + " wc"));
            }
            alias(r.done, cTree(wc, o + " done"));
        }
    }

    // ---- 8.2 / 8.3 expression site ----
    // Builds the evaluator of one expression and returns its output rails,
    // where possible in polarity `wantLow`.
    //
    // dr style: every rail of every gate is written so that at most one of
    // its product terms can fire for given operand values, and that term
    // cannot fire before the operand it depends on is known. So each net
    // pulses at most once per handshake, however late an operand that did
    // not matter arrives (docs/05-datapath.md).
    std::vector<PRail> site(int r, const Aig& aig, bool wantLow, const std::string& o) {
        st_.expressionSites++;
        st_.aigAndNodes += aig.andCount();
        const bool dims = style_ == EvalStyle::DIMS;
        std::map<int, PRail> native;  // AIG node -> its rails as built
        auto rail = [&](Edge e, bool low, bool ungated = false) -> PRail {
            if (ungated && aig.node(e.node).isInput) {
                // The register is stable while the site is active (spec 8.5).
                // q is both the active-high t rail and the active-low f rail.
                const Reg& reg = regs_.at(aig.node(e.node).var);
                int q = reg.q[aig.node(e.node).bit], qn = reg.qn[aig.node(e.node).bit];
                return e.neg != low ? PRail{qn, q, low} : PRail{q, qn, low};
            }
            auto it = native.find(e.node);
            if (it == native.end()) {
                const Aig::NodeData& nd = aig.node(e.node);
                if (!nd.isInput) throw InternalError{"netlist builder: expression gate used before it is built"};
                const Reg& reg = regs_.at(nd.var);
                std::string ro = o + " read " + nd.var;
                PRail x = dims ? PRail{and2(r, reg.q[nd.bit], ro), and2(r, reg.qn[nd.bit], ro), false}
                               : PRail{nand2(r, reg.q[nd.bit], ro), nand2(r, reg.qn[nd.bit], ro), true};
                it = native.emplace(e.node, x).first;
            }
            PRail x = it->second;
            if (x.low != low) x = PRail{dinv(x.t, o + " pol"), dinv(x.f, o + " pol"), low};
            if (e.neg) std::swap(x.t, x.f);
            return x;
        };
        RailMapOptions mo;
        mo.dims = dims;
        mo.wantLow = wantLow;
        for (const RailGate& g : mapRails(aig, mo)) {
            if (dims) {
                native[g.root] = dimsGate(g, rail(g.in[0], false), rail(g.in[1], false), o + " dims");
                continue;
            }
            PRail x = rail(g.in[0], g.low), y = rail(g.in[1], g.low, g.ungated(1)), z;
            if (g.arity() == 3) z = rail(g.in[2], g.low, g.ungated(2));
            native[g.root] = drGate(g, x, y, z, o + " and");
        }
        std::vector<PRail> outs;
        for (const Edge& e : aig.outputs()) {
            if (e.node == 0) outs.push_back(e.neg ? PRail{r, ZERO, false} : PRail{ZERO, r, false});
            else outs.push_back(rail(e, wantLow));
        }
        return outs;
    }

    PRail drGate(const RailGate& g, const PRail& x, const PRail& y, const PRail& z, const std::string& o) {
        switch (g.kind) {
        case RailGate::Kind::And2:  // t = x.t y.t;  f = x.f + x.t y.f
            if (g.low) return PRail{nor2(x.t, y.t, o), aoi22(x.f, x.t, x.f, y.f, o), false};
            return PRail{nand2(x.t, y.t, o), aoi21(x.t, y.f, x.f, o), true};
        case RailGate::Kind::Xor2:  // t = x.t y.f + x.f y.t;  f = x.t y.t + x.f y.f
            if (g.low) return PRail{aoi22(x.t, y.t, x.f, y.f, o), aoi22(x.t, y.f, x.f, y.t, o), false};
            return PRail{aoi22(x.t, y.f, x.f, y.t, o), aoi22(x.t, y.t, x.f, y.f, o), true};
        case RailGate::Kind::Mux2:  // t = x.t y.t + x.f z.t;  f = x.t y.f + x.f z.f
            if (g.low) throw InternalError{"netlist builder: active-low multiplexer"};
            return PRail{aoi22(x.t, y.t, x.f, z.t, o), aoi22(x.t, y.f, x.f, z.f, o), true};
        }
        throw InternalError{"netlist builder: unknown rail gate"};
    }

    // Delay-insensitive minterm gates: one C-element per operand combination.
    PRail dimsGate(const RailGate& g, const PRail& x, const PRail& y, const std::string& o) {
        int p11 = c2(x.t, y.t, o), p00 = c2(x.f, y.f, o), p01 = c2(x.f, y.t, o), p10 = c2(x.t, y.f, o);
        if (g.kind == RailGate::Kind::Xor2) return PRail{or2(p01, p10, o), or2(p00, p11, o), false};
        return PRail{p11, orMerge({{p00}, {p01}, {p10}}, false, o), false};
    }

    // ---- 8.4 write ports ----
    // Builds every assignment, data send and receive once, after the control
    // tree has collected the requests of all its uses.
    //
    // A variable has one completion detector shared by all its write sites
    // (finishRegisters). A lone assignment uses it as its acknowledge
    // directly. Otherwise each use claims it through C2(request, done), so
    // only the active one sees it. Receives always do: their rails stay up
    // until the channel data is gone, even if the request has fallen, and the
    // C-element waits for both. If a receive is shared, the gates see the OR
    // of the requests, which falls a little later than the request itself; the
    // acknowledge must wait for that too, or the gates could still be open
    // when the next token arrives.
    void finishSites() {
        for (Site& s : sites_) {
            const Node& n = *s.node;
            std::vector<Sig> reqs;
            for (const auto& u : s.uses) reqs.push_back({u.first, false});
            int r = orMerge(reqs, false, s.origin + " share");
            if (n.kind == Node::Kind::Send) {
                ChanInfo& c = chans_.at(n.chan);
                sendRails_[&s - &sites_[0]] = site(r, buildAig(*n.expr, proc_, &unwritten_), mergePolarity((int)c.sends.size(), false), s.origin);
                continue;
            }
            Reg& reg = regs_.at(n.var);
            bool low = mergePolarity(reg.nports, true);
            if (n.kind == Node::Kind::Recv) {
                ChanInfo& c = chans_.at(n.chan);
                std::vector<PRail> d;
                for (int b = 0; b < c.width; ++b) d.push_back(PRail{ac2(r, c.t[b], low, s.origin), ac2(r, c.f[b], low, s.origin), low});
                reg.wports.push_back(d);
                for (const auto& u : s.uses) {
                    if (u.first == r) c2(u.first, reg.done, s.origin + " wack", u.second);
                    else alias(u.second, c3(u.first, r, reg.done, s.origin + " wack"));
                    c.recvDone.push_back(u.second);
                }
                continue;
            }
            reg.wports.push_back(site(r, buildAig(*n.expr, proc_, &unwritten_), low, s.origin));
            if (reg.nports == 1 && s.uses.size() == 1) alias(s.uses[0].second, reg.done);
            else for (const auto& u : s.uses) c2(u.first, reg.done, s.origin + " wack", u.second);
        }
    }
    std::map<int, std::vector<PRail>> sendRails_;  // site index -> rails

    // ---- 8.6 validity ----
    int valid(ChanInfo& c) {
        if (c.valid != -2) return c.valid;
        if (c.width == 0) c.valid = c.r;
        else {
            std::vector<int> v;
            for (int b = 0; b < c.width; ++b) v.push_back(or2(c.t[b], c.f[b], "valid " + c.name));
            c.valid = cTree(v, "valid " + c.name);
        }
        return c.valid;
    }

    // ---- 11 select arbitration ----
    struct MergeOut { Bundle k; int la, ra; };

    MergeOut arbmerge2(const Bundle& L, const Bundle& R, int ka, const std::string& o) {
        int gL = newNet(), gR = newNet();
        int hL = and2(gL, ka, o + " hold"), hR = and2(gR, ka, o + " hold");
        int rL = or2(L.v, hL, o + " req"), rR = or2(R.v, hR, o + " req");
        mutex2(rL, rR, gL, gR, o + " mutex");
        auto g = [&](int x, int y) {
            if (x == ZERO || y == ZERO) return x == ZERO ? and2(y, gR, o + " mux") : and2(x, gL, o + " mux");
            return inv(aoi22(x, gL, y, gR, o + " mux"), o + " mux");
        };
        MergeOut out;
        for (size_t j = 0; j < L.rails.size(); ++j) out.k.rails.push_back(Rail{g(L.rails[j].t, R.rails[j].t), g(L.rails[j].f, R.rails[j].f)});
        for (size_t j = 0; j < L.tag.size(); ++j) out.k.tag.push_back(g(L.tag[j], R.tag[j]));
        out.k.v = orTree(out.k.tag, o + " valid");
        out.la = c2(gL, hL, o + " ack");
        out.ra = c2(gR, hR, o + " ack");
        return out;
    }

    void buildArbiters() {
        for (const auto& am : proc_.arbs) {
            ChanInfo& kc = chans_.at(am.chan);
            int n = am.nArms, wp = am.payloadWidth;
            struct Item { Bundle b; int ka; std::vector<std::pair<std::string, bool>> leaf; };
            // leaves
            std::vector<Item> items;
            for (int k = 0; k < n; ++k) {
                ChanInfo& c = chans_.at(am.arms[k]);
                int v = valid(c);
                Item it;
                for (int j = 0; j < n; ++j) it.b.tag.push_back(j == k ? v : ZERO);
                for (int b = 0; b < wp; ++b) it.b.rails.push_back(b < c.width ? Rail{c.t[b], c.f[b]} : Rail{ZERO, v});
                it.b.v = v;
                it.ka = c.a;  // the arm's external ack net (a port output)
                items.push_back(it);
            }
            // balanced tree, pairing left to right; the root's ack is kc.a
            int level = 0;
            while (items.size() > 1) {
                std::vector<Item> nx;
                for (size_t i = 0; i + 1 < items.size(); i += 2) {
                    bool root = items.size() == 2;
                    Item it;
                    it.ka = root ? kc.a : newNet();
                    std::string o = "arb " + am.chan + " L" + std::to_string(level);
                    MergeOut mo = arbmerge2(items[i].b, items[i + 1].b, it.ka, o);
                    alias(items[i].ka, mo.la); alias(items[i + 1].ka, mo.ra);
                    it.b = mo.k;
                    nx.push_back(it);
                }
                if (items.size() % 2) nx.push_back(items.back());
                items = nx;
                ++level;
            }
            // the root bundle becomes the internal channel's rails (11.4)
            Bundle& root = items[0].b;
            kc.width = n + wp;
            kc.t.assign(kc.width, ZERO); kc.f.assign(kc.width, ZERO);
            for (int k = 0; k < n; ++k) {
                std::vector<int> others;
                for (int j = 0; j < n; ++j) if (j != k) others.push_back(root.tag[j]);
                kc.t[k] = root.tag[k];
                kc.f[k] = orTree(others, "arb " + am.chan + " tagf");
            }
            for (int b = 0; b < wp; ++b) { kc.t[n + b] = root.rails[b].t; kc.f[n + b] = root.rails[b].f; }
        }
    }

    // ---- 9.6 / 9.7 ----
    void buildStartLoop() {
        int ba = newNet(), br = newNet();
        if (!proc_.init) {
            nor2(ba, rst_, "loop", br);
        } else {
            int ia = newNet(), ir = newNet();
            int nia = inv(ia, "start");
            int done0 = newNet();
            srl(inv(nia, "start"), ZERO, 0, done0, ZERO, "start done0");
            nor2(done0, rst_, "start", ir);
            and2(and2(done0, nia, "start"), nor2(ba, rst_, "start"), "start", br);
            ctl(*proc_.init, ir, ia, "init");
        }
        ctl(*proc_.body, br, ba, "body");
    }

    void useSite(const Node& n, int r, int a, const std::string& origin) {
        Site& s = sites_[siteIndex_.at(siteKey(n))];
        if (s.uses.empty()) s.origin = origin;
        s.uses.push_back({r, a});
    }

    // ---- 9 control tree; `a` must be driven ----
    void ctl(const Node& n, int r, int a, const std::string& path) {
        switch (n.kind) {
        case Node::Kind::Skip:
            alias(a, r);
            return;
        case Node::Kind::Seq: {
            int i = r;
            for (size_t k = 0; k < n.children.size(); ++k) {
                std::string o = path + " seq" + std::to_string(k);
                // The last child needs no sequencer element: nothing in this
                // Seq waits for it, and whoever activated the Seq waits for
                // its full return to zero anyway.
                if (k + 1 == n.children.size()) { ctl(*n.children[k], i, a, o); return; }
                int cr = newNet(), ca = newNet();
                int na = inv(ca, o);
                int x = c2(i, inv(na, o), o);
                and2(i, inv(x, o), o, cr);
                int t = and2(x, na, o);
                ctl(*n.children[k], cr, ca, o);
                i = t;
            }
            alias(a, i);  // only reached by an empty Seq
            return;
        }
        case Node::Kind::Par: {
            std::vector<int> acks;
            for (size_t k = 0; k < n.children.size(); ++k) {
                int ca = newNet();
                ctl(*n.children[k], r, ca, path + " par" + std::to_string(k));
                acks.push_back(ca);
            }
            alias(a, cTree(acks, path + " par join"));
            return;
        }
        case Node::Kind::Case: {
            const Reg& sel = regs_.at(n.var);
            std::vector<Sig> acks;
            for (size_t k = 0; k < n.children.size(); ++k) {
                int lvl;
                if (n.mode == Node::CaseMode::Bit) lvl = k == 0 ? sel.q[0] : sel.qn[0];
                else lvl = sel.q[k];
                std::string o = path + " case" + std::to_string(k);
                int cr = and2(r, lvl, o), ca = newNet();
                ctl(*n.children[k], cr, ca, o);
                acks.push_back({ca, false});
            }
            alias(a, orMerge(acks, false, path + " case merge"));
            return;
        }
        case Node::Kind::WhileC: {
            const Reg& c = regs_.at(n.var);
            std::string o = path + " while";
            int ca = newNet(), cr = newNet();
            int set = inv(nand3(r, c.q[0], inv(ca, o), o), o);
            srl(set, ca, 0, cr, ZERO, o + " latch");
            ctl(*n.children[0], cr, ca, o);
            alias(a, inv(nand3(r, c.qn[0], nor2(ca, cr, o), o), o));
            return;
        }
        case Node::Kind::Assign:
            useSite(n, r, a, path + " assign " + n.var);
            return;
        case Node::Kind::Send:
            chans_.at(n.chan).uses.push_back({r, a});
            if (n.expr) useSite(n, r, a, path + " send " + n.chan);
            return;
        case Node::Kind::Recv:
            if (n.var.empty()) {
                ChanInfo& c = chans_.at(n.chan);
                c.recvDone.push_back(c2(r, valid(c), path + " recv " + n.chan, a));
                return;
            }
            useSite(n, r, a, path + " recv " + n.chan);
            return;
        }
    }

    // ---- 10.2-10.6, 12 channel merges ----
    void finishChannels() {
        for (const auto& name : chanOrder_) {
            ChanInfo& c = chans_.at(name);
            std::string o = "chan " + name;
            if (!c.isInput) {
                for (int b = 0; b < c.width; ++b) {
                    std::vector<Sig> ts, fs;
                    for (int s : c.sends) { const PRail& x = sendRails_.at(s)[b]; ts.push_back({x.t, x.low}); fs.push_back({x.f, x.low}); }
                    alias(c.t[b], orMerge(ts, false, o));
                    alias(c.f[b], orMerge(fs, false, o));
                }
                if (c.width == 0) {
                    std::vector<Sig> rs;
                    for (const auto& u : c.uses) rs.push_back({u.first, false});
                    alias(c.r, orMerge(rs, false, o));
                }
                for (const auto& u : c.uses) {
                    if (c.uses.size() == 1) alias(u.second, c.a);
                    else c2(u.first, c.a, o + " ack", u.second);
                }
            } else {
                if (c.inSelect) continue;  // its ack is driven by the arbiter leaf
                std::vector<Sig> acks;
                for (int d : c.recvDone) acks.push_back({d, false});
                alias(c.a, orMerge(acks, false, o + " ack"));
            }
        }
    }
};

void buildTop(Netlist& nl, const core::Program& prog) {
    Module top;
    top.name = prog.topName;
    top.isTop = true;
    auto addPort = [&](const std::string& name, bool isInput, int width, bool vec) {
        ModulePort p; p.name = name; p.isInput = isInput; p.width = vec ? width : 1; p.isVector = vec;
        top.ports.push_back(p);
    };
    addPort("rst", true, 1, false);
    for (const auto& p : prog.topPorts) {
        if (p.width > 0) { addPort(p.name + "_t", p.isInput, p.width, true); addPort(p.name + "_f", p.isInput, p.width, true); }
        else addPort(p.name + "_r", p.isInput, 1, false);
        addPort(p.name + "_a", !p.isInput, 1, false);
    }
    std::map<std::string, int> chanWidth;
    std::set<std::string> topPortNames;
    for (const auto& p : prog.topPorts) topPortNames.insert(p.name);
    for (const auto& c : prog.topChans) {
        chanWidth[c.name] = c.width;
        if (c.width > 0) {
            top.wireDecls.push_back("ch_" + c.name + "_t"); top.wireWidths["ch_" + c.name + "_t"] = c.width;
            top.wireDecls.push_back("ch_" + c.name + "_f"); top.wireWidths["ch_" + c.name + "_f"] = c.width;
        } else {
            top.wireDecls.push_back("ch_" + c.name + "_r"); top.wireWidths["ch_" + c.name + "_r"] = 0;
        }
        top.wireDecls.push_back("ch_" + c.name + "_a"); top.wireWidths["ch_" + c.name + "_a"] = 0;
    }
    for (const auto& in : prog.insts) {
        const core::Process* p = prog.findProcess(in.process);
        if (!p) throw InternalError{"buildTop: unknown process " + in.process};
        Instance inst;
        inst.moduleName = "flx_" + p->name;
        inst.instName = "i_" + in.name;
        inst.conns.push_back({"rst", "rst"});
        for (size_t k = 0; k < p->ports.size(); ++k) {
            const auto& pp = p->ports[k];
            const std::string& a = in.args[k];
            std::string base = topPortNames.count(a) ? a : "ch_" + a;
            if (pp.width > 0) { inst.conns.push_back({pp.name + "_t", base + "_t"}); inst.conns.push_back({pp.name + "_f", base + "_f"}); }
            else inst.conns.push_back({pp.name + "_r", base + "_r"});
            inst.conns.push_back({pp.name + "_a", base + "_a"});
        }
        top.insts.push_back(inst);
        if (Module* m = nl.findModule(inst.moduleName)) m->instanceCount++;
    }
    nl.modules.push_back(top);
}

}  // namespace

Netlist buildNetlist(const core::Program& prog, const BuildOptions& opts, BuildStats& stats) {
    Netlist nl;
    nl.topName = prog.topName;
    for (const auto& p : prog.procs) {
        Module m;
        m.instanceCount = 0;
        Builder b(m, p, opts.style, stats.modules["flx_" + p.name]);
        b.build();
        nl.modules.push_back(std::move(m));
    }
    buildTop(nl, prog);
    return nl;
}

}  // namespace flax
