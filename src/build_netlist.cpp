// build_netlist.cpp -- Core IR to abstract-cell netlist (spec 7-12)
//
// This is a direct port of spec/validation/qdisim.py, the Python reference
// that passed 600 random-delay simulations, with the hazard fixes of spec
// 9.0 (inverter pairs in the S-element, START and ARBMERGE2) included.
//
// Conventions inside the builder:
//   * nets are ints; the special value ZERO (-1) is "constant 0, no net".
//     Gates simplify constant-0 inputs per spec 8.7; a tie-low cell is only
//     materialised when a 0 must reach a cell pin or an output port.
//   * a dual-rail bit is a Rail {t, f}.
//   * every control component is built by ctl(node, r, a): it reads the
//     request net r and must drive the pre-allocated acknowledge net a.
#include "build_netlist.h"

#include <functional>
#include <map>
#include <set>

#include "diag.h"

namespace flax {

namespace {

using core::Node;

const int ZERO = -1;

struct Rail { int t = ZERO, f = ZERO; };

struct SendSite { int r, a; std::vector<Rail> rails; };

struct ChanInfo {
    std::string name;
    bool isInput = true;
    bool internal = false;   // _K channel
    int width = 0;
    std::vector<int> t, f;   // data rails (port nets or arbiter outputs)
    int r = ZERO;            // dataless request
    int a = ZERO;            // acknowledge net
    int valid = -2;          // validity detector net; -2 = not built
    std::vector<SendSite> sendSites;
    std::vector<int> recvDone;
    int sendCount = 0, recvCount = 0;
    bool inSelect = false;
};

struct Reg {
    int width = 0;
    uint64_t reset = 0;
    bool written = false;
    std::vector<int> q, qn;
    std::vector<std::vector<Rail>> wports;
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
        finishRegisters();         // step 5
        finishChannels();          // step 6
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
    std::map<std::string, int> writeCount_;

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
    // A C-element with a permanently-0 input never leaves 0 (its output
    // resets to 0 and both inputs are never 1), so it is constant 0.
    int c2(int a, int b, const std::string& o = "", int out = ZERO) {
        if (a == ZERO || b == ZERO) { if (out != ZERO) alias(out, ZERO); return out != ZERO ? out : ZERO; }
        return cell(CellType::C2, {{"A", a}, {"B", b}, {"RST", rst_}, {"Y", out != ZERO ? out : newNet()}}, {"Y"}, o);
    }
    // SRL drives Q (and QN when qn != ZERO is requested).
    void srl(int S, int R, int init, int q, int qn, const std::string& o) {
        Cell c; c.type = CellType::SRL; c.inst = "u" + std::to_string(cellCounter_++);
        c.pins = {{"S", materialize(S)}, {"R", materialize(R)}, {"RST", rst_}, {"Q", q}, {"QN", qn == ZERO ? newNet() : qn}};
        c.outputPins = {"Q", "QN"}; c.param = init; c.origin = o;
        m_.cells.push_back(c);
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
    int andTree(std::vector<int> xs, const std::string& o = "") { return tree(xs, [&](int a, int b) { return and2(a, b, o); }); }
    int orTree(std::vector<int> xs, const std::string& o = "") { return tree(xs, [&](int a, int b) { return or2(a, b, o); }); }
    int cTree(std::vector<int> xs, const std::string& o = "") {
        for (int x : xs) if (x == ZERO) throw InternalError{"netlist builder: C-tree with constant input"};
        return tree(xs, [&](int a, int b) { return c2(a, b, o); });
    }

    // ---- pre-pass: counts ----
    void prePass() {
        std::function<void(const Node&)> walk = [&](const Node& n) {
            if (n.kind == Node::Kind::Assign) writeCount_[n.var]++;
            if (n.kind == Node::Kind::Recv && !n.var.empty()) writeCount_[n.var]++;
            if (n.kind == Node::Kind::Send) chans_[n.chan].sendCount++;
            if (n.kind == Node::Kind::Recv) chans_[n.chan].recvCount++;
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
            r.written = writeCount_[v.name] > 0;
            if (!r.written) continue;
            for (int b = 0; b < v.width; ++b) { r.q.push_back(newNet()); r.qn.push_back(newNet()); }
            st_.registerBits += v.width;
        }
    }

    void finishRegisters() {
        for (const auto& v : proc_.vars) {
            Reg& r = regs_[v.name];
            if (!r.written) continue;
            for (int b = 0; b < r.width; ++b) {
                std::vector<int> S, R;
                for (const auto& port : r.wports) { S.push_back(port[b].t); R.push_back(port[b].f); }
                int s = S.empty() ? ZERO : orTree(S, "reg " + v.name + " S"), rr = R.empty() ? ZERO : orTree(R, "reg " + v.name + " R");
                srl(s, rr, (int)((r.reset >> b) & 1), r.q[b], r.qn[b], "reg " + v.name + "[" + std::to_string(b) + "]");
            }
        }
    }

    // ---- 8.2 / 8.3 expression site ----
    std::vector<Rail> site(int r, const Aig& aig, const std::string& o) {
        st_.expressionSites++;
        st_.aigAndNodes += aig.andCount();
        std::map<int, Rail> memo;
        std::function<Rail(Edge)> edge = [&](Edge e) -> Rail {
            Rail rail;
            if (e.node == 0) rail = Rail{ZERO, r};
            else {
                auto it = memo.find(e.node);
                if (it != memo.end()) rail = it->second;
                else {
                    const Aig::NodeData& nd = aig.node(e.node);
                    if (nd.isInput) {
                        const Reg& reg = regs_.at(nd.var);
                        if (!reg.written) {
                            bool bit = (reg.reset >> nd.bit) & 1;
                            rail = bit ? Rail{r, ZERO} : Rail{ZERO, r};
                        } else {
                            rail = Rail{and2(r, reg.q[nd.bit], o + " read " + nd.var), and2(r, reg.qn[nd.bit], o + " read " + nd.var)};
                        }
                    } else {
                        Rail x = edge(nd.a), y = edge(nd.b);
                        if (style_ == EvalStyle::DR) {
                            rail = Rail{and2(x.t, y.t, o + " and"), or2(x.f, y.f, o + " and")};
                        } else {
                            int p11 = c2(x.t, y.t, o + " dims"), p00 = c2(x.f, y.f, o + " dims");
                            int p01 = c2(x.f, y.t, o + " dims"), p10 = c2(x.t, y.f, o + " dims");
                            rail = Rail{p11, orTree({p00, p01, p10}, o + " dims")};
                        }
                    }
                    memo[e.node] = rail;
                }
            }
            if (e.neg) std::swap(rail.t, rail.f);
            return rail;
        };
        std::vector<Rail> outs;
        for (const Edge& e : aig.outputs()) outs.push_back(edge(e));
        return outs;
    }

    // ---- 8.4 write port ----
    int wport(const std::string& var, const std::vector<Rail>& d, const std::string& o) {
        Reg& r = regs_.at(var);
        if (!r.written) throw InternalError{"netlist builder: write to unwritten variable " + var};
        r.wports.push_back(d);
        std::vector<int> wc;
        for (int b = 0; b < r.width; ++b)
            wc.push_back(or2(and2(d[b].t, r.q[b], o + " wc"), and2(d[b].f, r.qn[b], o + " wc"), o + " wc"));
        return cTree(wc, o + " done");
    }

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
        auto g = [&](int x, int y) { return or2(and2(x, gL, o + " mux"), and2(y, gR, o + " mux"), o + " mux"); };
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
                int cr = newNet(), ca = newNet();
                int na = inv(ca, o);
                int x = c2(i, inv(na, o), o);
                and2(i, inv(x, o), o, cr);
                int t = and2(x, na, o);
                ctl(*n.children[k], cr, ca, o);
                i = t;
            }
            alias(a, i);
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
            std::vector<int> acks;
            for (size_t k = 0; k < n.children.size(); ++k) {
                int lvl;
                if (n.mode == Node::CaseMode::Bit) lvl = k == 0 ? sel.q[0] : sel.qn[0];
                else lvl = sel.q[k];
                std::string o = path + " case" + std::to_string(k);
                int cr = and2(r, lvl, o), ca = newNet();
                ctl(*n.children[k], cr, ca, o);
                acks.push_back(ca);
            }
            alias(a, orTree(acks, path + " case merge"));
            return;
        }
        case Node::Kind::WhileC: {
            const Reg& c = regs_.at(n.var);
            std::string o = path + " while";
            int ca = newNet(), cr = newNet();
            int set = andTree({r, c.q[0], inv(ca, o)}, o);
            srl(set, ca, 0, cr, ZERO, o + " latch");
            ctl(*n.children[0], cr, ca, o);
            and2(and2(r, c.qn[0], o), nor2(ca, cr, o), o, a);
            return;
        }
        case Node::Kind::Assign: {
            std::string o = path + " assign " + n.var;
            Aig aig = buildAig(*n.expr, proc_);
            std::vector<Rail> d = site(r, aig, o);
            alias(a, wport(n.var, d, o));
            return;
        }
        case Node::Kind::Send: {
            ChanInfo& c = chans_.at(n.chan);
            SendSite s; s.r = r; s.a = a;
            if (n.expr) {
                Aig aig = buildAig(*n.expr, proc_);
                s.rails = site(r, aig, path + " send " + n.chan);
            }
            c.sendSites.push_back(s);
            return;
        }
        case Node::Kind::Recv: {
            ChanInfo& c = chans_.at(n.chan);
            std::string o = path + " recv " + n.chan;
            if (n.var.empty()) {
                int g = c2(r, valid(c), o);
                c.recvDone.push_back(g);
                alias(a, g);
                return;
            }
            std::vector<Rail> d;
            for (int b = 0; b < c.width; ++b) d.push_back(Rail{c2(r, c.t[b], o), c2(r, c.f[b], o)});
            int done = wport(n.var, d, o);
            c.recvDone.push_back(done);
            alias(a, done);
            return;
        }
        }
    }

    // ---- 10.2-10.6, 12 channel merges ----
    void finishChannels() {
        for (const auto& name : chanOrder_) {
            ChanInfo& c = chans_.at(name);
            std::string o = "chan " + name;
            if (!c.isInput) {
                if (c.width > 0) {
                    for (int b = 0; b < c.width; ++b) {
                        std::vector<int> ts, fs;
                        for (const auto& s : c.sendSites) { ts.push_back(s.rails[b].t); fs.push_back(s.rails[b].f); }
                        alias(c.t[b], ts.empty() ? ZERO : orTree(ts, o));
                        alias(c.f[b], fs.empty() ? ZERO : orTree(fs, o));
                    }
                } else {
                    std::vector<int> rs;
                    for (const auto& s : c.sendSites) rs.push_back(s.r);
                    alias(c.r, rs.empty() ? ZERO : orTree(rs, o));
                }
                for (const auto& s : c.sendSites) {
                    if (c.sendSites.size() == 1) alias(s.a, c.a);
                    else c2(s.r, c.a, o + " ack", s.a);
                }
            } else {
                if (c.inSelect) continue;  // its ack is driven by the arbiter leaf
                alias(c.a, c.recvDone.empty() ? ZERO : orTree(c.recvDone, o + " ack"));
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
