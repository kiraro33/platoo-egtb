// mktb: Makruk endgame tablebase generator.
//
// Exact tables by forward-iterative retrograde analysis under the Thai rules 2569
// (rule numbers R..: makruk/docs/MAKRUK_RULES.md in platoo-engine).
//
// Value of a position (side to move), one byte:
//   even d  : the side to move loses, d = distance in plies
//   odd d   : the side to move wins,  d = distance in plies
//   DRAW    : no forced result (or beyond MAXD)
//   INVALID : illegal index (overlap, side not to move in check)
//
// Pieces' honor table (exactly one side has only its Khun): d = plain DTM.
//   The chasing side S wins in the game iff d <= the plies S has left (R5.6).
// Board's honor table (both sides have a piece): d = the smallest board-count
//   horizon h = 128 - countPly at which the side to move wins (odd) or loses
//   (even). A mate at ply t needs h >= t; a capture at ply t that strips the
//   opponent bare and wins the following pieces' honor needs h >= t + 2 (R4.5).
//
// Tables with Bia (no count runs, R4.11): d = distance to mate or to the
//   move that removes the last Bia and wins the count that starts with it
//   (board's honor read with h = 127, pieces' honor with the R5.6 budget).
//
// Index: slot 0 = white Khun on files a-d (left-right mirror), slot 1 = black
// Khun, then white pieces, then black pieces, 6 bits each.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>

#include <lzma.h>
#include <zstd.h>
#include <vector>

using u8  = uint8_t;
using u64 = uint64_t;

enum Color { WHITE, BLACK };
enum PT { KHUN, RUA, KHON, MA, MET, BIA, NPT };
static const char PCH[] = "KRSNMP";

constexpr u8 DRAW    = 255;
constexpr u8 INVALID = 254;
constexpr int MAXD   = 253;

constexpr int MAXSLOTS = 6;

static u64 KingAtt[64], MetAtt[64], KhonAtt[2][64], MaAtt[64], BiaCap[2][64];

static inline int file_of(int s) { return s & 7; }
static inline int rank_of(int s) { return s >> 3; }
static inline u64 bb(int s) { return 1ULL << s; }

static void init_attacks() {
    for (int s = 0; s < 64; ++s) {
        int f = file_of(s), r = rank_of(s);
        auto add = [&](u64& a, int df, int dr) {
            int nf = f + df, nr = r + dr;
            if (nf >= 0 && nf < 8 && nr >= 0 && nr < 8) a |= bb(nr * 8 + nf);
        };
        for (int df = -1; df <= 1; ++df)
            for (int dr = -1; dr <= 1; ++dr)
                if (df || dr) add(KingAtt[s], df, dr);
        for (int df : {-1, 1})
            for (int dr : {-1, 1}) add(MetAtt[s], df, dr);
        KhonAtt[WHITE][s] = MetAtt[s];
        KhonAtt[BLACK][s] = MetAtt[s];
        add(KhonAtt[WHITE][s], 0, 1);
        add(KhonAtt[BLACK][s], 0, -1);
        for (auto [df, dr] : std::array<std::pair<int, int>, 8>{
               {{1, 2}, {2, 1}, {-1, 2}, {-2, 1}, {1, -2}, {2, -1}, {-1, -2}, {-2, -1}}})
            add(MaAtt[s], df, dr);
        add(BiaCap[WHITE][s], -1, 1), add(BiaCap[WHITE][s], 1, 1);
        add(BiaCap[BLACK][s], -1, -1), add(BiaCap[BLACK][s], 1, -1);
    }
}

static u64 rua_att(int s, u64 occ) {
    u64       a = 0;
    const int f = file_of(s), r = rank_of(s);
    for (int d = 0; d < 4; ++d) {
        int df = d == 0 ? 1 : d == 1 ? -1 : 0, dr = d == 2 ? 1 : d == 3 ? -1 : 0;
        for (int nf = f + df, nr = r + dr; nf >= 0 && nf < 8 && nr >= 0 && nr < 8;
             nf += df, nr += dr)
        {
            a |= bb(nr * 8 + nf);
            if (occ & bb(nr * 8 + nf)) break;
        }
    }
    return a;
}

static u64 attacks(int pt, int c, int s, u64 occ) {
    switch (pt)
    {
    case KHUN : return KingAtt[s];
    case RUA :  return rua_att(s, occ);
    case KHON : return KhonAtt[c][s];
    case MA :   return MaAtt[s];
    case MET :  return MetAtt[s];
    case BIA :  return BiaCap[c][s];
    }
    return 0;
}

// ---------------------------------------------------------------- signatures

struct Sig {
    std::vector<int> p[2];  // non-Khun piece types per colour, sorted
    void             norm() {
        std::sort(p[0].begin(), p[0].end());
        std::sort(p[1].begin(), p[1].end());
    }
    std::string name() const {
        std::string s = "K";
        for (int t : p[0]) s += PCH[t];
        s += "vK";
        for (int t : p[1]) s += PCH[t];
        return s;
    }
    int  n() const { return 2 + int(p[0].size() + p[1].size()); }
    Sig  flipped() const {
        Sig f;
        f.p[0] = p[1], f.p[1] = p[0];
        return f;
    }
    // Stored orientation: White has more pieces, then the stronger (smaller) types.
    bool canonical() const {
        if (p[0].size() != p[1].size()) return p[0].size() > p[1].size();
        return p[0] <= p[1];
    }
    bool bare(int c) const { return p[c].empty(); }
    bool has_bia() const {
        for (int c : {0, 1})
            for (int t : p[c])
                if (t == BIA) return true;
        return false;
    }
};

static bool parse_sig(const std::string& s, Sig& sig) {
    auto v = s.find('v');
    if (v == std::string::npos || s[0] != 'K' || v + 1 >= s.size() || s[v + 1] != 'K')
        return false;
    for (int c : {0, 1})
    {
        std::string part = c == 0 ? s.substr(1, v - 1) : s.substr(v + 2);
        for (char ch : part)
        {
            const char* q = strchr(PCH, ch);
            if (!q || q == PCH) return false;
            sig.p[c].push_back(int(q - PCH));
        }
    }
    sig.norm();
    return true;
}

// Counting limit L for the chasing side's material (R4.7: smallest applicable).
static int pieces_limit(const std::vector<int>& s) {
    int rua = 0, khon = 0, ma = 0;
    for (int t : s) rua += t == RUA, khon += t == KHON, ma += t == MA;
    int L = 64;
    if (rua >= 2) L = std::min(L, 8);
    if (rua >= 1) L = std::min(L, 16);
    if (khon >= 2) L = std::min(L, 22);
    if (khon >= 1) L = std::min(L, 44);
    if (ma >= 2) L = std::min(L, 32);
    return L;
}

// ---------------------------------------------------------------- tables

struct Table {
    Sig             sig;
    int             n;
    int             type[MAXSLOTS], color[MAXSLOTS];
    u64             size;  // per side to move
    bool            pieces;  // one side bare: pieces' honor DTM
    std::vector<u8> v[2];

    explicit Table(const Sig& s) :
        sig(s),
        n(s.n()) {
        type[0] = KHUN, color[0] = WHITE;
        type[1] = KHUN, color[1] = BLACK;
        int k = 2;
        for (int c : {0, 1})
            for (int t : s.p[c]) type[k] = t, color[k] = c, ++k;
        size   = 32ULL << (6 * (n - 1));
        pieces = s.bare(WHITE) != s.bare(BLACK);
    }

    u64 encode(const int* sq) const {
        int m = file_of(sq[0]) >= 4 ? 7 : 0;
        int k = sq[0] ^ m;
        u64 idx = rank_of(k) * 4 + file_of(k);
        for (int i = 1; i < n; ++i) idx = (idx << 6) | u64(sq[i] ^ m);
        return idx;
    }
    void decode(u64 idx, int* sq) const {
        for (int i = n - 1; i >= 1; --i) sq[i] = int(idx & 63), idx >>= 6;
        sq[0] = int(idx / 4) * 8 + int(idx % 4);
    }
};

static std::string                                  g_dir = ".";
static int                                          g_threads = 24;
static bool                                         g_scan    = false;  // -scan: full scan every level
static std::map<std::string, std::unique_ptr<Table>> g_tables;
static std::mutex                                   g_mtx;

static Table* get_table(const Sig& s);

static inline u8 ld(const u8& x) {
    return std::atomic_ref<u8>(const_cast<u8&>(x)).load(std::memory_order_relaxed);
}
static inline void st(u8& x, u8 val) { std::atomic_ref<u8>(x).store(val, std::memory_order_relaxed); }

// A looked-up position in a (possibly flipped) table.
struct Probe {
    Table* t;
    bool   flip;
};

static Probe probe_for(const Sig& s) {
    if (s.canonical()) return {get_table(s), false};
    return {get_table(s.flipped()), true};
}

// Value of a position given by slot squares in the layout of signature `s`
// (slots: WK, BK, white pieces..., black pieces... in sorted order).
static u8 lookup(const Probe& pr, const Sig& s, const int* sq, int stm) {
    const Table* t = pr.t;
    if (!pr.flip) return ld(t->v[stm][t->encode(sq)]);
    int fsq[MAXSLOTS], k = 2;
    fsq[0] = sq[1] ^ 56, fsq[1] = sq[0] ^ 56;
    int nw = int(s.p[0].size());
    for (size_t i = 0; i < s.p[1].size(); ++i) fsq[k++] = sq[2 + nw + i] ^ 56;
    for (int i = 0; i < nw; ++i) fsq[k++] = sq[2 + i] ^ 56;
    return ld(t->v[stm ^ 1][t->encode(fsq)]);
}

// ---------------------------------------------------------------- position logic

struct Board {
    const Table* t;
    int          sq[MAXSLOTS];
    u64          occ, occc[2];
    void         build() {
        occ = occc[0] = occc[1] = 0;
        for (int i = 0; i < t->n; ++i)
            if (sq[i] >= 0) occ |= bb(sq[i]), occc[t->color[i]] |= bb(sq[i]);
    }
    bool attacked(int s, int by, u64 o, int skip) const {
        for (int i = 0; i < t->n; ++i)
            if (i != skip && sq[i] >= 0 && t->color[i] == by
                && (attacks(t->type[i], by, sq[i], o) & bb(s)))
                return true;
        return false;
    }
};

static bool valid(const Table* t, const int* sq, int stm) {
    u64 o = 0;
    for (int i = 0; i < t->n; ++i)
    {
        if (o & bb(sq[i])) return false;
        o |= bb(sq[i]);
        // a Bia stands on its relative rank 3-5 (R1.5: 6-8 would be promoted, 1-2 never occur)
        if (t->type[i] == BIA)
        {
            int r = t->color[i] == WHITE ? rank_of(sq[i]) : 7 - rank_of(sq[i]);
            if (r < 2 || r > 4) return false;
        }
    }
    Board b{t, {}, 0, {0, 0}};
    std::copy(sq, sq + t->n, b.sq);
    b.build();
    return !b.attacked(sq[stm ^ 1], stm, b.occ, -1);  // side not to move not in check
}

// Legal moves: f(slot, to, capturedSlot or -1, promotes, newSquares)
template<class F>
static void gen_moves(const Table* t, const int* sq0, int stm, F f) {
    Board b{t, {}, 0, {0, 0}};
    std::copy(sq0, sq0 + t->n, b.sq);
    b.build();
    for (int i = 0; i < t->n; ++i)
    {
        if (t->color[i] != stm) continue;
        const int from = b.sq[i];
        u64       tg;
        if (t->type[i] == BIA)
        {
            int push = stm == WHITE ? from + 8 : from - 8;
            tg       = (BiaCap[stm][from] & b.occc[stm ^ 1]) | ((b.occ & bb(push)) ? 0 : bb(push));
        }
        else
            tg = attacks(t->type[i], stm, from, b.occ) & ~b.occc[stm];
        while (tg)
        {
            int to = __builtin_ctzll(tg);
            tg &= tg - 1;
            int cap = -1;
            for (int j = 2; j < t->n; ++j)
                if (b.sq[j] == to && t->color[j] != stm) cap = j;
            int nsq[MAXSLOTS];
            std::copy(b.sq, b.sq + t->n, nsq);
            nsq[i]   = to;
            u64 nocc = (b.occ & ~bb(from)) | bb(to);
            Board nb{t, {}, 0, {0, 0}};
            std::copy(nsq, nsq + t->n, nb.sq);
            if (nb.attacked(nsq[stm], stm ^ 1, nocc, cap)) continue;
            bool promo = t->type[i] == BIA && rank_of(to) == (stm == WHITE ? 5 : 2);
            f(i, to, cap, promo, nsq);
        }
    }
}

// Where a move leads, per (captured slot, promoting slot).
enum ChildKind { SAME, KVK, NORMAL, CONV, START_BOARD, START_PIECES };

struct ChildInfo {
    int   kind = SAME;
    Sig   sig;
    Probe pr{nullptr, false};
    int   perm[MAXSLOTS];  // child slot k = parent slot perm[k]
    int   n     = 0;
    int   bareC = -1;  // CONV / START_PIECES: the bare colour
    int   N = 0, L = 0;
};

struct Gen {
    Table*                 t;
    std::vector<ChildInfo> child;  // index (cap + 1) * (n + 1) + promo + 1

    ChildInfo& ci(int cap, int promo) { return child[(cap + 1) * (t->n + 1) + promo + 1]; }

    explicit Gen(Table* tab) :
        t(tab) {
        const int n = t->n;
        child.resize((n + 1) * (n + 1));
        const bool pBia = t->sig.has_bia();
        for (int cap = -1; cap < n; ++cap)
            for (int promo = -1; promo < n; ++promo)
            {
                if (cap == 0 || cap == 1 || (promo >= 0 && t->type[promo] != BIA)
                    || (cap >= 0 && cap == promo) || (cap >= 0 && promo >= 0 && t->color[cap] == t->color[promo]))
                    continue;
                if (cap < 0 && promo < 0) continue;  // SAME
                ChildInfo& c = ci(cap, promo);
                struct E {
                    int col, type, slot;
                };
                std::vector<E> es;
                for (int j = 2; j < n; ++j)
                    if (j != cap) es.push_back({t->color[j], j == promo ? int(MET) : t->type[j], j});
                std::stable_sort(es.begin(), es.end(), [](const E& x, const E& y) {
                    return x.col != y.col ? x.col < y.col : x.type < y.type;
                });
                c.perm[0] = 0, c.perm[1] = 1, c.n = 2;
                for (auto& e : es) c.sig.p[e.col].push_back(e.type), c.perm[c.n++] = e.slot;
                const bool bw = c.sig.bare(WHITE), bk = c.sig.bare(BLACK);
                if (bw && bk)
                {
                    c.kind = KVK;
                    continue;
                }
                c.pr = probe_for(c.sig);
                c.N  = c.sig.n();
                if (bw || bk)
                {
                    c.bareC = bw ? WHITE : BLACK;
                    c.L     = pieces_limit(c.sig.p[c.bareC ^ 1]);
                }
                if (pBia && !c.sig.has_bia())
                    c.kind = c.bareC < 0 ? START_BOARD : START_PIECES;  // the last Bia is gone
                else if (!pBia && !t->pieces && c.bareC >= 0)
                    c.kind = CONV;  // board's honor -> pieces' honor
                else
                    c.kind = NORMAL;
            }
    }

    // Evaluate a position: best win cost (0 = none), worst loss cost, whether any
    // move is pending or drawn. Returns false if there is no legal move.
    bool eval(const int* sq0, int stm, int& minWin, int& maxLoss, bool& open, bool& inCheck) {
        minWin = 0, maxLoss = 0, open = false;
        bool any = false;
        {
            Board b{t, {}, 0, {0, 0}};
            std::copy(sq0, sq0 + t->n, b.sq);
            b.build();
            inCheck = b.attacked(b.sq[stm], stm ^ 1, b.occ, -1);
        }
        auto win  = [&](int c) { minWin = minWin ? std::min(minWin, c) : c; };
        auto loss = [&](int c) { maxLoss = std::max(maxLoss, c); };
        gen_moves(t, sq0, stm, [&](int i, int, int cap, bool promo, const int* nsq) {
            any = true;
            if (cap < 0 && !promo)
            {
                u8 cv = ld(t->v[stm ^ 1][t->encode(nsq)]);
                if (cv == DRAW) open = true;
                else if (!(cv & 1)) win(cv + 1);
                else loss(cv + 1);
                return;
            }
            const ChildInfo& c = ci(cap, promo ? i : -1);
            if (c.kind == KVK)
            {
                open = true;
                return;
            }
            int csq[MAXSLOTS];
            for (int k = 0; k < c.n; ++k) csq[k] = nsq[c.perm[k]];
            u8 cv = lookup(c.pr, c.sig, csq, stm ^ 1);
            if (cv == 0)
            {
                win(1);  // mate always wins (R3.1)
                return;
            }
            switch (c.kind)
            {
            case CONV : {  // the bare side is to move and cannot win (R4.5: needs ply <= 126)
                int h = 2 * std::max(0, c.L - c.N);
                if (cv != DRAW && !(cv & 1) && cv <= h) win(3);
                else open = true;
                return;
            }
            case START_BOARD :  // this move was counted ply 1: horizon 127 (R4.2)
                if (cv == DRAW || cv > 127) open = true;
                else if (!(cv & 1)) win(1);
                else loss(2);  // losses keep even distances
                return;
            case START_PIECES :
                if (c.bareC != stm)
                {  // opponent bare and to move: S gets L - N moves (R5.6)
                    int h = 2 * std::max(0, c.L - c.N);
                    if (cv != DRAW && !(cv & 1) && cv <= h) win(1);
                    else open = true;
                }
                else
                {  // the bare Khun took the last Bia (counted as N + 1): S to move
                    int h = 2 * (c.L - c.N) - 1;
                    if (cv != DRAW && (cv & 1) && cv <= h) loss(2);
                    else open = true;
                }
                return;
            default :  // NORMAL
                if (cv == DRAW) open = true;
                else if (!(cv & 1)) win(cv + 1);
                else loss(cv + 1);
            }
        });
        return any;
    }

    template<class F>
    void parallel(F f) {
        std::atomic<u64>         next{0};
        const u64                total = 2 * t->size, chunk = 1 << 14;
        std::vector<std::thread> th;
        for (int k = 0; k < g_threads; ++k)
            th.emplace_back([&] {
                for (;;)
                {
                    u64 s = next.fetch_add(chunk);
                    if (s >= total) break;
                    u64 e = std::min(total, s + chunk);
                    for (u64 x = s; x < e; ++x)
                    {
                        int stm = x >= t->size;
                        f(stm, stm ? x - t->size : x);
                    }
                }
            });
        for (auto& x : th) x.join();
    }

    void run() {
        t->v[0].assign(t->size, DRAW);
        t->v[1].assign(t->size, DRAW);
        // largest external cost (children in other tables)
        int ext = 3;
        for (auto& c : child)
            if (c.pr.t)
                for (int s : {0, 1})
                    for (u8 x : c.pr.t->v[s])
                        if (x < INVALID) ext = std::max(ext, x + 1);
        std::atomic<u64> nvalid{0};
        // pass 0: invalid and mated positions
        parallel([&](int stm, u64 idx) {
            int sq[MAXSLOTS];
            t->decode(idx, sq);
            if (!valid(t, sq, stm))
            {
                st(t->v[stm][idx], INVALID);
                return;
            }
            nvalid.fetch_add(1, std::memory_order_relaxed);
        });
        parallel([&](int stm, u64 idx) {
            if (ld(t->v[stm][idx]) != DRAW) return;
            int  sq[MAXSLOTS], w, l;
            bool open, chk;
            t->decode(idx, sq);
            if (!eval(sq, stm, w, l, open, chk) && chk) st(t->v[stm][idx], 0);
        });
        int quiet = 0;
        for (int p = 1; p <= MAXD; ++p)
        {
            std::atomic<u64> changed{0};
            parallel([&](int stm, u64 idx) {
                if (ld(t->v[stm][idx]) != DRAW) return;
                int  sq[MAXSLOTS], w, l;
                bool open, chk;
                t->decode(idx, sq);
                if (!eval(sq, stm, w, l, open, chk)) return;  // stalemate: draw
                if (w && w <= p)
                    st(t->v[stm][idx], u8(w)), changed.fetch_add(1, std::memory_order_relaxed);
                else if (!w && !open && l <= p)
                    st(t->v[stm][idx], u8(l)), changed.fetch_add(1, std::memory_order_relaxed);
            });
            quiet = changed ? 0 : quiet + 1;
            if (quiet >= 2 && p > ext) break;
            if (p == MAXD && changed)
                std::cerr << "mktb: WARNING " << t->sig.name() << " still changing at " << MAXD
                          << " plies; longer results are stored as draws\n";
        }
        (void) nvalid;
    }

    // Non-capturing, non-promoting predecessors in this table of position (sq, stm):
    // the side that just moved (stm ^ 1) takes one piece back to an empty square.
    template<class F>
    void unmoves(const int* sq, int stm, F f) const {
        const int q   = stm ^ 1;
        u64       occ = 0;
        for (int i = 0; i < t->n; ++i) occ |= bb(sq[i]);
        for (int i = 0; i < t->n; ++i)
        {
            if (t->color[i] != q) continue;
            const int to = sq[i];
            u64       fr;
            switch (t->type[i])
            {
            case KHON : fr = KhonAtt[q ^ 1][to]; break;  // a forward step comes from behind
            case BIA : {
                int r = q == WHITE ? rank_of(to) : 7 - rank_of(to);
                if (r < 3) continue;  // the Bia came from relative rank >= 3
                fr = bb(q == WHITE ? to - 8 : to + 8);
                break;
            }
            default : fr = attacks(t->type[i], q, to, occ);
            }
            fr &= ~occ;
            while (fr)
            {
                int from = __builtin_ctzll(fr);
                fr &= fr - 1;
                int psq[MAXSLOTS];
                std::copy(sq, sq + t->n, psq);
                psq[i] = from;
                if (valid(t, psq, q)) f(t->encode(psq));
            }
        }
    }

    // Event-driven version of run(): after one full pass, a level only evaluates
    // the predecessors of positions decided one level earlier, plus positions
    // whose known result becomes due at that level. Same values as run().
    void run_retro() {
        t->v[0].assign(t->size, DRAW);
        t->v[1].assign(t->size, DRAW);
        parallel([&](int stm, u64 idx) {
            int sq[MAXSLOTS];
            t->decode(idx, sq);
            if (!valid(t, sq, stm)) st(t->v[stm][idx], INVALID);
        });
        parallel([&](int stm, u64 idx) {
            if (ld(t->v[stm][idx]) != DRAW) return;
            int  sq[MAXSLOTS], w, l;
            bool open, chk;
            t->decode(idx, sq);
            if (!eval(sq, stm, w, l, open, chk) && chk) st(t->v[stm][idx], 0);
        });
        const u64                     words = (t->size + 63) / 64;
        std::vector<u64>              cand[2];
        std::vector<std::vector<u64>> sched(MAXD + 2);  // (stm << 63) | idx
        std::mutex                    smx;
        cand[0].assign(words, 0), cand[1].assign(words, 0);

        auto decide = [&](int stm, u64 idx, int p, std::vector<u64>& later, u64& changed) {
            if (ld(t->v[stm][idx]) != DRAW) return;
            int  sq[MAXSLOTS], w, l;
            bool open, chk;
            t->decode(idx, sq);
            if (!eval(sq, stm, w, l, open, chk)) return;  // stalemate
            u64 key = (u64(stm) << 63) | idx;
            if (w)
            {
                if (w <= p) st(t->v[stm][idx], u8(w)), ++changed;
                else if (w <= MAXD) later.push_back(u64(w)), later.push_back(key);
            }
            else if (!open)
            {
                if (l <= p) st(t->v[stm][idx], u8(l)), ++changed;
                else if (l <= MAXD) later.push_back(u64(l)), later.push_back(key);
            }
        };
        auto flush = [&](std::vector<u64>& later) {
            std::lock_guard<std::mutex> lk(smx);
            for (size_t k = 0; k < later.size(); k += 2) sched[later[k]].push_back(later[k + 1]);
            later.clear();
        };
        auto run_threads = [&](u64 total, auto body) {
            std::atomic<u64>         next{0};
            std::atomic<u64>         changed{0};
            std::vector<std::thread> th;
            for (int k = 0; k < g_threads; ++k)
                th.emplace_back([&] {
                    std::vector<u64> later;
                    u64              ch = 0;
                    for (;;)
                    {
                        u64 s = next.fetch_add(1 << 12);
                        if (s >= total) break;
                        u64 e = std::min(total, s + (1 << 12));
                        for (u64 x = s; x < e; ++x) body(x, later, ch);
                        if (later.size() > (1 << 16)) flush(later);
                    }
                    flush(later);
                    changed += ch;
                });
            for (auto& x : th) x.join();
            return changed.load();
        };

        // level 1: every position
        u64 changed = run_threads(2 * t->size, [&](u64 x, std::vector<u64>& later, u64& ch) {
            int stm = x >= t->size;
            decide(stm, stm ? x - t->size : x, 1, later, ch);
        });
        for (int p = 2; p <= MAXD; ++p)
        {
            bool pending = false;
            for (int k = p; k <= MAXD; ++k) pending |= !sched[k].empty();
            if (!changed && !pending) break;
            // candidates: predecessors of the positions decided at p - 1, plus due ones
            std::fill(cand[0].begin(), cand[0].end(), 0);
            std::fill(cand[1].begin(), cand[1].end(), 0);
            if (changed)
                run_threads(2 * t->size, [&](u64 x, std::vector<u64>&, u64&) {
                    int stm = x >= t->size;
                    u64 idx = stm ? x - t->size : x;
                    if (ld(t->v[stm][idx]) != p - 1) return;
                    int sq[MAXSLOTS];
                    t->decode(idx, sq);
                    unmoves(sq, stm, [&](u64 pidx) {
                        std::atomic_ref<u64>(cand[stm ^ 1][pidx >> 6])
                          .fetch_or(1ULL << (pidx & 63), std::memory_order_relaxed);
                    });
                });
            for (u64 key : sched[p])
                cand[key >> 63][(key & ~(1ULL << 63)) >> 6] |= 1ULL << (key & 63);
            sched[p].clear();
            sched[p].shrink_to_fit();
            changed = run_threads(2 * words, [&](u64 x, std::vector<u64>& later, u64& ch) {
                int stm = x >= words;
                u64 wi  = stm ? x - words : x;
                for (u64 b = cand[stm][wi]; b; b &= b - 1)
                    decide(stm, wi * 64 + __builtin_ctzll(b), p, later, ch);
            });
            if (p == MAXD && changed)
                std::cerr << "mktb: WARNING " << t->sig.name() << " still changing at " << MAXD
                          << " plies; longer results are stored as draws\n";
        }
    }
};

// ---------------------------------------------------------------- I/O

// Raw format (.mktb): MAGIC, u64 size, then v[0] and v[1] (size bytes each).
// Compressed format (.mktbz): MAGICZ, u64 size, u32 log2 block size, then for
// each side to move: u64 nblocks, u64 offsets[nblocks + 1] (from the start of
// that side's data), then nblocks independent xz streams. One block can be
// decoded alone, so a prober can read single positions.
static const char MAGIC[8]  = {'M', 'K', 'T', 'B', '0', '0', '1', 0};
static const char MAGICZ[8] = {'M', 'K', 'T', 'B', 'Z', '0', '1', 0};
constexpr int     BLOCK_LOG = 18;  // 256 KiB of values per block
static bool       g_raw     = false;  // -raw: write .mktb instead of .mktbz

static std::string path_for(const Sig& s, bool z) {
    return g_dir + "/" + s.name() + (z ? ".mktbz" : ".mktb");
}

static bool load_raw(Table& t, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char m[8];
    u64  sz;
    f.read(m, 8);
    f.read((char*) &sz, 8);
    if (memcmp(m, MAGIC, 8) || sz != t.size) return false;
    for (int s : {0, 1})
    {
        t.v[s].resize(t.size);
        f.read((char*) t.v[s].data(), std::streamsize(t.size));
    }
    return bool(f);
}

static bool load_z(Table& t, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char     m[8];
    u64      sz;
    uint32_t lg;
    f.read(m, 8);
    f.read((char*) &sz, 8);
    f.read((char*) &lg, 4);
    if (!f || memcmp(m, MAGICZ, 8) || sz != t.size || lg > 30) return false;
    const u64 bs = 1ULL << lg;
    for (int s : {0, 1})
    {
        u64 nb;
        f.read((char*) &nb, 8);
        std::vector<u64> off(nb + 1);
        f.read((char*) off.data(), std::streamsize(8 * (nb + 1)));
        std::vector<uint8_t> data(off[nb]);
        f.read((char*) data.data(), std::streamsize(data.size()));
        if (!f) return false;
        t.v[s].resize(t.size);
        std::atomic<u64>         next{0};
        std::atomic<bool>        ok{true};
        std::vector<std::thread> th;
        for (int k = 0; k < g_threads; ++k)
            th.emplace_back([&] {
                for (u64 b; (b = next++) < nb;)
                {
                    size_t   inpos = 0, outpos = 0;
                    uint64_t memlim = UINT64_MAX;
                    u64      len    = std::min(bs, t.size - b * bs);
                    if (lzma_stream_buffer_decode(&memlim, 0, nullptr, data.data() + off[b], &inpos,
                                                  off[b + 1] - off[b], t.v[s].data() + b * bs,
                                                  &outpos, len)
                          != LZMA_OK
                        || outpos != len)
                        ok = false;
                }
            });
        for (auto& x : th) x.join();
        if (!ok) return false;
    }
    return true;
}

static bool load_e(Table& t, const std::string& path);

// .mktbz, .mktb, then the engine format .mktbe (as published)
static bool load_table(Table& t) {
    return load_z(t, path_for(t.sig, true)) || load_raw(t, path_for(t.sig, false))
        || load_e(t, g_dir + "/" + t.sig.name() + ".mktbe");
}

static void write_or_die(const std::string& tmp, const std::string& path, bool good) {
    if (!good || std::rename(tmp.c_str(), path.c_str()))
    {
        std::cerr << "mktb: cannot write " << path << "\n";
        std::exit(3);
    }
}

static void save_raw(const Table& t) {
    std::string   path = path_for(t.sig, false), tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    f.write(MAGIC, 8);
    f.write((const char*) &t.size, 8);
    for (int s : {0, 1}) f.write((const char*) t.v[s].data(), std::streamsize(t.size));
    f.close();
    write_or_die(tmp, path, bool(f));
}

static void save_z(const Table& t) {
    std::string   path = path_for(t.sig, true), tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    const u64     bs = 1ULL << BLOCK_LOG, nb = (t.size + bs - 1) / bs;
    uint32_t      lg = BLOCK_LOG;
    f.write(MAGICZ, 8);
    f.write((const char*) &t.size, 8);
    f.write((const char*) &lg, 4);
    for (int s : {0, 1})
    {
        std::vector<std::vector<uint8_t>> out(nb);
        std::atomic<u64>                  next{0};
        std::atomic<bool>                 ok{true};
        std::vector<std::thread>          th;
        for (int k = 0; k < g_threads; ++k)
            th.emplace_back([&] {
                for (u64 b; (b = next++) < nb;)
                {
                    u64 len = std::min(bs, t.size - b * bs);
                    out[b].resize(lzma_stream_buffer_bound(len));
                    size_t pos = 0;
                    if (lzma_easy_buffer_encode(6, LZMA_CHECK_CRC32, nullptr,
                                                t.v[s].data() + b * bs, len, out[b].data(), &pos,
                                                out[b].size())
                        != LZMA_OK)
                        ok = false;
                    out[b].resize(pos);
                }
            });
        for (auto& x : th) x.join();
        if (!ok) write_or_die(tmp, path, false);
        std::vector<u64> off(nb + 1, 0);
        for (u64 b = 0; b < nb; ++b) off[b + 1] = off[b] + out[b].size();
        f.write((const char*) &nb, 8);
        f.write((const char*) off.data(), std::streamsize(8 * (nb + 1)));
        for (auto& o : out) f.write((const char*) o.data(), std::streamsize(o.size()));
    }
    f.close();
    write_or_die(tmp, path, bool(f));
}

// Engine format .mktbe: same layout as .mktbz, but zstd blocks of
// 2^g_pack_log values, so the engine can decode one small block per probe.
static const char MAGICE[8] = {'M', 'K', 'T', 'B', 'E', '0', '1', 0};
static int        g_pack_log = 15, g_pack_level = 19;

static bool load_e(Table& t, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char     m[8];
    u64      sz;
    uint32_t lg, rsv;
    f.read(m, 8);
    f.read((char*) &sz, 8);
    f.read((char*) &lg, 4);
    f.read((char*) &rsv, 4);
    if (!f || memcmp(m, MAGICE, 8) || sz != t.size || lg > 30) return false;
    const u64 bs = 1ULL << lg;
    for (int s : {0, 1})
    {
        u64 nb;
        f.read((char*) &nb, 8);
        std::vector<u64> off(nb + 1);
        f.read((char*) off.data(), std::streamsize(8 * (nb + 1)));
        std::vector<uint8_t> data(off[nb]);
        f.read((char*) data.data(), std::streamsize(data.size()));
        if (!f) return false;
        t.v[s].resize(t.size);
        for (u64 b = 0; b < nb; ++b)
        {
            u64    len = std::min(bs, t.size - b * bs);
            size_t r   = ZSTD_decompress(t.v[s].data() + b * bs, len, data.data() + off[b], off[b + 1] - off[b]);
            if (ZSTD_isError(r) || r != len) return false;
        }
    }
    return true;
}

static void save_e(const Table& t) {
    std::string   path = g_dir + "/" + t.sig.name() + ".mktbe", tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    const u64     bs = 1ULL << g_pack_log, nb = (t.size + bs - 1) / bs;
    uint32_t      lg = g_pack_log, rsv = 0;
    f.write(MAGICE, 8);
    f.write((const char*) &t.size, 8);
    f.write((const char*) &lg, 4);
    f.write((const char*) &rsv, 4);
    for (int s : {0, 1})
    {
        std::vector<std::vector<uint8_t>> out(nb);
        std::atomic<u64>                  next{0};
        std::atomic<bool>                 ok{true};
        std::vector<std::thread>          th;
        for (int k = 0; k < g_threads; ++k)
            th.emplace_back([&] {
                ZSTD_CCtx* cc = ZSTD_createCCtx();
                for (u64 b; (b = next++) < nb;)
                {
                    u64 len = std::min(bs, t.size - b * bs);
                    out[b].resize(ZSTD_compressBound(len));
                    size_t r = ZSTD_compressCCtx(cc, out[b].data(), out[b].size(), t.v[s].data() + b * bs, len,
                                                 g_pack_level);
                    if (ZSTD_isError(r)) ok = false;
                    else out[b].resize(r);
                }
                ZSTD_freeCCtx(cc);
            });
        for (auto& x : th) x.join();
        if (!ok) write_or_die(tmp, path, false);
        std::vector<u64> off(nb + 1, 0);
        for (u64 b = 0; b < nb; ++b) off[b + 1] = off[b] + out[b].size();
        f.write((const char*) &nb, 8);
        f.write((const char*) off.data(), std::streamsize(8 * (nb + 1)));
        for (auto& o : out) f.write((const char*) o.data(), std::streamsize(o.size()));
    }
    f.close();
    write_or_die(tmp, path, bool(f));
}

// Write the engine format for loaded tables (.mktbz or .mktb), read back and compared.
static int pack_tables(const std::vector<std::string>& names) {
    int bad = 0;
    for (auto& name : names)
    {
        Sig s;
        if (!parse_sig(name, s)) continue;
        Table t(s), back(s);
        if (!load_table(t))
        {
            std::cerr << name << ": no table\n";
            ++bad;
            continue;
        }
        auto t0 = std::chrono::steady_clock::now();
        save_e(t);
        auto t1   = std::chrono::steady_clock::now();
        bool same = load_e(back, g_dir + "/" + s.name() + ".mktbe") && back.v[0] == t.v[0] && back.v[1] == t.v[1];
        auto t2   = std::chrono::steady_clock::now();
        std::ifstream e(g_dir + "/" + s.name() + ".mktbe", std::ios::binary | std::ios::ate);
        std::cout << name << ": " << 2 * t.size << " -> " << u64(e.tellg()) << " pack "
                  << std::chrono::duration<double>(t1 - t0).count() << " s, unpack (1 thread) "
                  << std::chrono::duration<double>(t2 - t1).count() << " s" << (same ? " ok" : " MISMATCH")
                  << std::endl;
        if (!same) ++bad;
    }
    return bad ? 1 : 0;
}

static void save_table(const Table& t) {
    if (g_raw) save_raw(t);
    else save_z(t);
}

// Convert raw tables in g_dir to .mktbz; each is read back and compared before
// its .mktb is removed.
static int compress_dir(const std::vector<std::string>& names) {
    int bad = 0;
    for (auto& name : names)
    {
        Sig s;
        if (!parse_sig(name, s)) continue;
        Table raw(s), back(s);
        if (!load_raw(raw, path_for(s, false)))
        {
            std::cerr << name << ": no raw table\n";
            ++bad;
            continue;
        }
        save_z(raw);
        bool same = load_z(back, path_for(s, true)) && back.v[0] == raw.v[0] && back.v[1] == raw.v[1];
        std::ifstream a(path_for(s, false), std::ios::binary | std::ios::ate),
          z(path_for(s, true), std::ios::binary | std::ios::ate);
        std::cout << name << ": " << u64(a.tellg()) << " -> " << u64(z.tellg())
                  << (same ? " ok" : " MISMATCH, raw kept") << std::endl;
        if (same) std::remove(path_for(s, false).c_str());
        else ++bad;
    }
    return bad ? 1 : 0;
}

static std::string fen_of(const Table* t, const int* sq, int stm) {
    char brd[64];
    memset(brd, 0, 64);
    for (int i = 0; i < t->n; ++i)
    {
        char ch = PCH[t->type[i]];
        brd[sq[i]] = t->color[i] == WHITE ? ch : char(tolower(ch));
    }
    std::string s;
    for (int r = 7; r >= 0; --r)
    {
        int e = 0;
        for (int f = 0; f < 8; ++f)
        {
            char c = brd[r * 8 + f];
            if (!c) ++e;
            else
            {
                if (e) s += char('0' + e), e = 0;
                s += c;
            }
        }
        if (e) s += char('0' + e);
        if (r) s += '/';
    }
    return s + (stm ? " b" : " w") + " - - 0 1";
}

static void summary(const Table* t, double secs) {
    u64 win[2] = {0, 0}, loss[2] = {0, 0}, draw[2] = {0, 0};
    int lw = -1;
    u64 lidx = 0;
    int lstm = 0;
    for (int s : {0, 1})
        for (u64 i = 0; i < t->size; ++i)
        {
            u8 x = t->v[s][i];
            if (x == INVALID) continue;
            if (x == DRAW) ++draw[s];
            else if (x & 1)
            {
                ++win[s];
                if (x > lw) lw = x, lidx = i, lstm = s;
            }
            else
                ++loss[s];
        }
    std::ostringstream o;
    o << "{\"table\": \"" << t->sig.name() << "\", \"kind\": \"" << (t->sig.has_bia() ? "bia" : t->pieces ? "pieces" : "board")
      << "\", \"seconds\": " << secs;
    for (int s : {0, 1})
        o << ", \"" << (s ? "btm" : "wtm") << "\": {\"win\": " << win[s] << ", \"draw\": " << draw[s]
          << ", \"loss\": " << loss[s] << "}";
    if (lw >= 0)
    {
        int sq[MAXSLOTS];
        t->decode(lidx, sq);
        o << ", \"longest_win_plies\": " << lw << ", \"longest_win_fen\": \"" << fen_of(t, sq, lstm)
          << "\"";
    }
    o << "}";
    std::cout << o.str() << std::endl;
    std::ofstream(g_dir + "/" + t->sig.name() + ".json") << o.str() << "\n";
}

static Table* get_table(const Sig& s) {
    std::string name = s.name();
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto                        it = g_tables.find(name);
        if (it != g_tables.end()) return it->second.get();
    }
    auto t = std::make_unique<Table>(s);
    if (!load_table(*t))
    {
        Gen g(t.get());  // builds sub-tables first (recursive)
        std::cerr << "generating " << name << " (" << 2 * t->size << " positions)" << std::endl;
        auto t0 = std::chrono::steady_clock::now();
        if (g_scan) g.run();
        else g.run_retro();
        double secs =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        save_table(*t);
        summary(t.get(), secs);
    }
    std::lock_guard<std::mutex> lk(g_mtx);
    Table*                      raw = t.get();
    g_tables[name]                  = std::move(t);
    return raw;
}

// ---------------------------------------------------------------- FEN probing

struct FenPos {
    Sig sig;
    int sq[MAXSLOTS];
    int stm;
};

static bool parse_fen(const std::string& fen, FenPos& fp) {
    std::istringstream is(fen);
    std::string        board, side;
    is >> board >> side;
    std::vector<std::pair<int, int>> pcs[2];  // (type, square)
    int                              ksq[2] = {-1, -1};
    int                              r = 7, f = 0;
    for (char ch : board)
    {
        if (ch == '/') --r, f = 0;
        else if (isdigit(ch)) f += ch - '0';
        else
        {
            const char* q = strchr(PCH, toupper(ch));
            if (!q || r < 0 || f > 7) return false;
            int c = islower(ch) ? BLACK : WHITE, t = int(q - PCH), s = r * 8 + f++;
            if (t == KHUN) ksq[c] = s;
            else pcs[c].push_back({t, s});
        }
    }
    if (ksq[0] < 0 || ksq[1] < 0) return false;
    for (int c : {0, 1})
    {
        std::sort(pcs[c].begin(), pcs[c].end());
        for (auto& x : pcs[c]) fp.sig.p[c].push_back(x.first);
    }
    if (fp.sig.n() > MAXSLOTS) return false;
    fp.sq[0] = ksq[0], fp.sq[1] = ksq[1];
    int k = 2;
    for (int c : {0, 1})
        for (auto& x : pcs[c]) fp.sq[k++] = x.second;
    fp.stm = side == "b";
    return true;
}

static u8 probe_fen(const FenPos& fp) {
    if (fp.sig.bare(WHITE) && fp.sig.bare(BLACK)) return DRAW;
    return lookup(probe_for(fp.sig), fp.sig, fp.sq, fp.stm);
}

static std::string describe(u8 v) {
    if (v == DRAW) return "draw";
    if (v == INVALID) return "invalid";
    return std::string(v & 1 ? "win " : "loss ") + std::to_string(v);
}

// Legal moves of a position (UCI), for checks against the engine's perft.
static std::vector<std::string> moves_of(const Table* t, const int* sq0, int stm) {
    std::vector<std::string> out;
    auto sqs = [](int x) { return std::string{char('a' + file_of(x)), char('1' + rank_of(x))}; };
    gen_moves(t, sq0, stm, [&](int i, int to, int, bool promo, const int*) {
        out.push_back(sqs(sq0[i]) + sqs(to) + (promo ? "m" : ""));  // R6.2
    });
    std::sort(out.begin(), out.end());
    return out;
}

static void usage() {
    std::cerr << "usage:\n"
                 "  mktb gen <SIG...> [-t threads] [-d dir] [-scan]   e.g. KRvK KSMvK KRvKN\n"
                 "      (-scan: old full-scan levels instead of retrograde candidates; same values)\n"
                 "      (-raw: write uncompressed .mktb instead of .mktbz)\n"
                 "  mktb compress <SIG...> [-d dir]   .mktb -> .mktbz, checked, then the .mktb is removed\n"
                 "  mktb pack <SIG...> [-d dir] [-blog 15] [-zl 19]   engine format .mktbe (zstd blocks)\n"
                 "  mktb probe [-d dir] [\"<fen>\" ...]  (no fen: one per line from stdin)\n"
                 "  mktb sample <SIG> <count> <seed> [-d dir]  random legal positions: fen|value|moves\n";
}

int main(int argc, char** argv) {
    init_attacks();
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a == "-t" && i + 1 < argc) g_threads = std::max(1, atoi(argv[++i]));
        else if (a == "-d" && i + 1 < argc) g_dir = argv[++i];
        else if (a == "-scan") g_scan = true;
        else if (a == "-raw") g_raw = true;
        else if (a == "-blog" && i + 1 < argc) g_pack_log = std::clamp(atoi(argv[++i]), 10, 24);
        else if (a == "-zl" && i + 1 < argc) g_pack_level = std::clamp(atoi(argv[++i]), 1, 22);
        else args.push_back(a);
    }
    if (args.empty()) return usage(), 1;
    if (args[0] == "gen")
    {
        for (size_t i = 1; i < args.size(); ++i)
        {
            Sig s;
            if (!parse_sig(args[i], s) || s.n() > MAXSLOTS) return usage(), 1;
            if (s.bare(WHITE) && s.bare(BLACK)) continue;
            probe_for(s);
        }
        return 0;
    }
    if (args[0] == "pack") return pack_tables(std::vector<std::string>(args.begin() + 1, args.end()));
    if (args[0] == "compress")
        return compress_dir(std::vector<std::string>(args.begin() + 1, args.end()));
    if (args[0] == "probe")
    {
        // FENs from the arguments, or one per line from stdin
        std::vector<std::string> fens(args.begin() + 1, args.end());
        if (fens.empty())
            for (std::string line; std::getline(std::cin, line);)
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) fens.push_back(line);
            }
        for (auto& f : fens)
        {
            FenPos fp;
            if (!parse_fen(f, fp)) return std::cerr << "bad fen: " << f << "\n", 1;
            std::cout << f << "|" << fp.sig.name() << "|" << describe(probe_fen(fp)) << "\n";
        }
        return 0;
    }
    if (args[0] == "sample" && args.size() >= 4)
    {
        Sig s;
        if (!parse_sig(args[1], s)) return usage(), 1;
        Table*       t = probe_for(s).t;  // generates if needed
        Probe        pr = probe_for(s);
        Table        lay(s);  // slot layout of the requested signature
        long         cnt = atol(args[2].c_str());
        std::mt19937_64 rng(strtoull(args[3].c_str(), nullptr, 10));
        (void) t;
        for (long k = 0; k < cnt;)
        {
            int sq[MAXSLOTS], stm = int(rng() & 1);
            for (int i = 0; i < lay.n; ++i) sq[i] = int(rng() & 63);
            if (!valid(&lay, sq, stm)) continue;
            ++k;
            u8   v  = lookup(pr, s, sq, stm);
            auto mv = moves_of(&lay, sq, stm);
            std::cout << fen_of(&lay, sq, stm) << "|" << describe(v) << "|";
            for (size_t j = 0; j < mv.size(); ++j) std::cout << (j ? " " : "") << mv[j];
            std::cout << "\n";
        }
        return 0;
    }
    usage();
    return 1;
}
