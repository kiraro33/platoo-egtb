// mktb: Makruk endgame tablebase generator.
//
// Exact tables by forward-iterative retrograde analysis under the Thai rules 2569
// (rule numbers R..: makruk/docs/MAKRUK_RULES.md in platoo-engine). File format
// and index: FORMAT.md, version 2 (.mkts / .mktr).
//
// Value of a position (side to move), 16 bits in the code; in memory one byte per entry
// for pawnless tables (255 = DRAW, 254 = INVALID), two for tables with Bia:
//   even d  : the side to move loses, d = distance in plies
//   odd d   : the side to move wins,  d = distance in plies
//   DRAW    : no forced result (pawnless: or beyond MAXD = 253)
//   INVALID : unused index (overlap, not canonical, side not to move in check)
//
// Pieces' honor table (exactly one side has only its Khun): d = plain DTM.
//   The chasing side S wins in the game iff d <= the plies S has left (R5.6).
// Board's honor table (both sides have a piece): d = the smallest board-count
//   horizon h = 128 - countPly at which the side to move wins (odd) or loses
//   (even). A mate at ply t needs h >= t; a capture at ply t that strips the
//   opponent bare and wins the following pieces' honor needs h >= t + 2 (R4.5).
//
// Tables with Bia (no count runs, R4.11): the result is final. d = plies to the
//   next zeroing move (Bia move, promotion or capture) on the best line (DTZ): a
//   zeroing move that wins counts 1, one that loses 2. Files: WDL (.mkts) and DTZ
//   (.mktr).
//
// Index (FORMAT.md): the Khun pair (8 symmetries without Khon and Bia, else the
// left-right mirror; Khuns never adjacent), then the Bia groups on their 24
// squares, then the other groups, every group as one combination.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cassert>
#include <climits>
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
#include <vector>

#include <zstd.h>

using u8  = uint8_t;
using u16 = uint16_t;
using u64 = uint64_t;
using val = uint16_t;  // a position value

enum Color { WHITE, BLACK };
enum PT { KHUN, RUA, KHON, MA, MET, BIA, NPT };
static const char PCH[] = "KRSNMP";

constexpr val DRAW     = 0xFFFF;
constexpr val INVALID  = 0xFFFE;
constexpr int MAXD     = 253;     // pawnless tables (one byte), and every one-byte file
constexpr int MAXD_BIA = 0xFFFD;  // tables with Bia: no count, a DTZ can exceed 253 plies
// a one-byte entry (memory or file) <-> value
static inline val narrow_get(uint8_t b) { return b == 255 ? DRAW : b == 254 ? INVALID : b; }
static inline uint8_t narrow_put(val v) { return v == DRAW ? 255 : v == INVALID ? 254 : uint8_t(v); }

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

// ---------------------------------------------------------------- index (FORMAT.md v2)

static u64 Binom[65][8];
static int KKIdx[2][64][64];  // [sym8][wk][bk] -> Khun pair number, -1 if not allowed
static int KKSq[2][1806][2];
static int NKK[2];

constexpr u64 NOIDX = ~0ULL;

static inline int xf(int s, int t) {  // bit 0 left-right, bit 1 up-down, bit 2 a1-h8 flip
    if (t & 1) s ^= 7;
    if (t & 2) s ^= 56;
    if (t & 4) s = ((s & 7) << 3) | (s >> 3);
    return s;
}

static void init_index() {
    for (int n = 0; n <= 64; ++n)
    {
        Binom[n][0] = 1;
        for (int k = 1; k < 8; ++k) Binom[n][k] = n ? Binom[n - 1][k - 1] + Binom[n - 1][k] : 0;
    }
    for (int sym : {0, 1})
    {
        int c = 0;
        for (int w = 0; w < 64; ++w)
            for (int b = 0; b < 64; ++b)
            {
                KKIdx[sym][w][b] = -1;
                const int f = file_of(w), r = rank_of(w);
                if (sym == 0 ? f >= 4 : (f > 3 || r > f)) continue;
                if (std::abs(f - file_of(b)) <= 1 && std::abs(r - rank_of(b)) <= 1) continue;
                if (sym == 1 && r == f && rank_of(b) > file_of(b)) continue;
                KKSq[sym][c][0] = w, KKSq[sym][c][1] = b;
                KKIdx[sym][w][b] = c++;
            }
        NKK[sym] = c;
    }
    assert(NKK[0] == 1806 && NKK[1] == 462);
}

// ---------------------------------------------------------------- tables

constexpr int MAXG = 10;

struct Table {
    Sig  sig;
    int  n;
    int  type[MAXSLOTS], color[MAXSLOTS];
    u64  size;    // entries per side to move
    bool pieces;  // one side bare: pieces' honor DTM
    bool bia;     // a Bia on the board: DTZ in memory, WDL + DTZ files
    int  sym8;    // all 8 symmetries (no Khon, no Bia)
    struct Group {
        int  slot[4], k, D, col;
        bool bia;
        u64  radix;
    } g[MAXG];
    int              ng = 0;
    std::vector<u8>  v8[2];   // values of a pawnless table (one byte each)
    std::vector<u16> v16[2];  // values of a table with Bia

    bool loaded(int s) const { return bia ? !v16[s].empty() : !v8[s].empty(); }
    int  maxd() const { return bia ? MAXD_BIA : MAXD; }
    val  get(int s, u64 i) const {
        if (bia) return std::atomic_ref<u16>(const_cast<u16&>(v16[s][i])).load(std::memory_order_relaxed);
        return narrow_get(std::atomic_ref<u8>(const_cast<u8&>(v8[s][i])).load(std::memory_order_relaxed));
    }
    void set(int s, u64 i, val x) {
        if (bia) std::atomic_ref<u16>(v16[s][i]).store(x, std::memory_order_relaxed);
        else std::atomic_ref<u8>(v8[s][i]).store(narrow_put(x), std::memory_order_relaxed);
    }
    void init(int s, val x) {
        if (bia) v16[s].assign(size, x);
        else v8[s].assign(size, narrow_put(x));
    }
    bool same_values(const Table& o) const {
        return v8[0] == o.v8[0] && v8[1] == o.v8[1] && v16[0] == o.v16[0] && v16[1] == o.v16[1];
    }

    // packed files opened for lazy probing (mktb probe / sample): whole file in memory
    struct Packed {
        std::vector<u8>  data;
        int              lg = 0, w = 1;  // w: bytes per entry
        const u64*       off[2] = {nullptr, nullptr};
        const u8*        blk[2] = {nullptr, nullptr};
        bool             ok     = false;
    } pk[2];  // 0 .mkts, 1 .mktr

    explicit Table(const Sig& s) :
        sig(s),
        n(s.n()) {
        type[0] = KHUN, color[0] = WHITE;
        type[1] = KHUN, color[1] = BLACK;
        int k = 2;
        for (int c : {0, 1})
            for (int t : s.p[c]) type[k] = t, color[k] = c, ++k;
        pieces    = s.bare(WHITE) != s.bare(BLACK);
        bia       = s.has_bia();
        bool khon = false;
        for (int i = 2; i < n; ++i) khon |= type[i] == KHON;
        sym8 = !bia && !khon;
        // groups: white Bia, black Bia, then the other types of White, then of Black
        auto add = [&](int c, bool wantBia) {
            for (int i = 2; i < n; ++i)
            {
                if (color[i] != c || (type[i] == BIA) != wantBia) continue;
                if (ng && g[ng - 1].col == c && type[g[ng - 1].slot[0]] == type[i])
                    g[ng - 1].slot[g[ng - 1].k++] = i;
                else
                    g[ng].slot[0] = i, g[ng].k = 1, g[ng].col = c, g[ng].bia = wantBia, ++ng;
            }
        };
        add(WHITE, true), add(BLACK, true), add(WHITE, false), add(BLACK, false);
        int placed = 2;
        size       = u64(NKK[sym8]);
        for (int i = 0; i < ng; ++i)
        {
            g[i].D     = g[i].bia ? 24 : 64 - placed;
            g[i].radix = Binom[g[i].D][g[i].k];
            placed += g[i].k;
            size *= g[i].radix;
        }
    }

    u64 enc(const int* sq0, int t) const {
        int s[MAXSLOTS];
        for (int i = 0; i < n; ++i) s[i] = xf(sq0[i], t);
        const int kk = KKIdx[sym8][s[0]][s[1]];
        if (kk < 0) return NOIDX;
        u64 idx = u64(kk), occ = bb(s[0]) | bb(s[1]);
        for (int i = 0; i < ng; ++i)
        {
            const Group& G = g[i];
            int          r[4];
            for (int j = 0; j < G.k; ++j)
            {
                const int x = s[G.slot[j]];
                if (G.bia)
                {
                    const int rr = G.col == WHITE ? rank_of(x) - 2 : rank_of(x) - 3;
                    if (rr < 0 || rr > 2 || (occ & bb(x))) return NOIDX;
                    r[j] = rr * 8 + file_of(x);
                }
                else
                {
                    if (occ & bb(x)) return NOIDX;
                    r[j] = x - __builtin_popcountll(occ & (bb(x) - 1));
                }
            }
            for (int a = 1; a < G.k; ++a)  // insertion sort
                for (int b = a; b > 0 && r[b - 1] > r[b]; --b) std::swap(r[b - 1], r[b]);
            u64 rank = 0;
            for (int j = 0; j < G.k; ++j)
            {
                if (j && r[j] == r[j - 1]) return NOIDX;
                rank += Binom[r[j]][j + 1];
            }
            idx = idx * G.radix + rank;
            for (int j = 0; j < G.k; ++j) occ |= bb(s[G.slot[j]]);
        }
        return idx;
    }

    // Index of a position (any orientation within the table's symmetry)
    u64 encode(const int* sq) const {
        int       t = 0;
        const int w = sq[0];
        if (file_of(w) >= 4) t |= 1;
        if (sym8)
        {
            if (rank_of(w) >= 4) t |= 2;
            const int w2 = xf(w, t);
            if (rank_of(w2) > file_of(w2)) t |= 4;
            else if (rank_of(w2) == file_of(w2))
            {
                const int b2 = xf(sq[1], t);
                if (rank_of(b2) > file_of(b2)) t |= 4;
                else if (rank_of(b2) == file_of(b2)) return std::min(enc(sq, t), enc(sq, t | 4));
            }
        }
        return enc(sq, t);
    }

    // Squares of the canonical position of idx; false for an unused index
    // (overlap or not canonical; legality is checked by valid()).
    bool decode(u64 idx, int* sq) const {
        const u64 idx0 = idx;
        u64       rk[MAXG];
        for (int i = ng - 1; i >= 0; --i) rk[i] = idx % g[i].radix, idx /= g[i].radix;
        if (idx >= u64(NKK[sym8])) return false;
        sq[0]  = KKSq[sym8][idx][0];
        sq[1]  = KKSq[sym8][idx][1];
        u64 occ = bb(sq[0]) | bb(sq[1]);
        for (int i = 0; i < ng; ++i)
        {
            const Group& G   = g[i];
            u64          rem = rk[i];
            u64          gocc = 0;
            for (int j = G.k - 1; j >= 0; --j)
            {
                int lo = j, hi = G.D - 1;  // largest r with Binom[r][j + 1] <= rem
                while (lo < hi)
                {
                    int mid = (lo + hi + 1) / 2;
                    if (Binom[mid][j + 1] <= rem) lo = mid;
                    else hi = mid - 1;
                }
                rem -= Binom[lo][j + 1];
                int s;
                if (G.bia)
                {
                    s = (lo / 8 + (G.col == WHITE ? 2 : 3)) * 8 + lo % 8;
                    if (occ & bb(s)) return false;
                }
                else
                {
                    s = lo;
                    for (u64 b = occ; b; b &= b - 1)
                    {
                        if (__builtin_ctzll(b) <= s) ++s;
                        else break;
                    }
                }
                sq[G.slot[j]] = s;
                gocc |= bb(s);
            }
            occ |= gocc;
        }
        if (sym8 && rank_of(sq[0]) == file_of(sq[0]) && rank_of(sq[1]) == file_of(sq[1]))
            return encode(sq) == idx0;
        return true;
    }
};

static std::string                                  g_dir = ".";
static int                                          g_threads = 24;
static bool                                         g_lazy    = false;  // probe/sample: read packed files per position
static bool                                         g_nogen   = false;  // compare: never generate
static std::map<std::string, std::unique_ptr<Table>> g_tables;
static std::mutex                                   g_mtx;

static Table* get_table(const Sig& s);

// A looked-up position in a (possibly flipped) table.
struct Probe {
    Table* t;
    bool   flip;
};

static Probe probe_for(const Sig& s) {
    if (s.canonical()) return {get_table(s), false};
    return {get_table(s.flipped()), true};
}

static val resolve_packed(Table* t, const int* sq, int stm);

// True value of a position of table t (squares in t's slot layout)
static inline val table_value(Table* t, const int* sq, int stm) {
    if (t->loaded(stm)) return t->get(stm, t->encode(sq));
    return resolve_packed(t, sq, stm);
}

// Value of a position given by slot squares in the layout of signature `s`
// (slots: WK, BK, white pieces..., black pieces... in sorted order).
static val lookup(const Probe& pr, const Sig& s, const int* sq, int stm) {
    if (!pr.flip) return table_value(pr.t, sq, stm);
    int fsq[MAXSLOTS], k = 2;
    fsq[0] = sq[1] ^ 56, fsq[1] = sq[0] ^ 56;
    int nw = int(s.p[0].size());
    for (size_t i = 0; i < s.p[1].size(); ++i) fsq[k++] = sq[2 + nw + i] ^ 56;
    for (int i = 0; i < nw; ++i) fsq[k++] = sq[2 + i] ^ 56;
    return table_value(pr.t, fsq, stm ^ 1);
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

// ---------------------------------------------------------------- move results

// Result of one move for the side to move: win in c, loss in c, or open (draw / not known).
struct MC {
    char k;  // 'w', 'l', 'o', or 'n' (no move)
    int  c;
};
static inline int score(MC m) {
    return m.k == 'w' ? 1000 - m.c : m.k == 'l' ? -1000 + m.c : m.k == 'o' ? 0 : INT_MIN;
}
static inline MC best(MC a, MC b) { return score(a) >= score(b) ? a : b; }
static inline MC mc_of(val v) {  // a table byte for the side to move
    return v == DRAW ? MC{'o', 0} : (v & 1) ? MC{'w', v} : MC{'l', v};
}
static inline val byte_of(MC m) { return m.k == 'w' || m.k == 'l' ? val(m.c) : DRAW; }
static inline int wdl_of(MC m) { return m.k == 'w' ? 2 : m.k == 'l' ? 0 : m.k == 'o' ? 1 : -1; }
// -clamp K (repack test): pawnless distances above K are stored and read as draws. It is
// monotone in the result order, so it commutes with best() and the capture search.
static int         g_clamp = 0;
static inline val  clampv(val v) { return g_clamp && v < INVALID && v > g_clamp ? DRAW : v; }
static inline MC   clampmc(MC m) { return g_clamp && (m.k == 'w' || m.k == 'l') && m.c > g_clamp ? MC{'o', 0} : m; }
// child value (opponent to move) -> result of the move that leads there, one ply more
// (maxd: the limit of the parent table)
static inline MC from_child(val cv, int maxd) {
    if (cv == DRAW) return {'o', 0};
    if (!(cv & 1)) return {'w', cv + 1};
    return cv + 1 > maxd ? MC{'o', 0} : MC{'l', cv + 1};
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
    // Tables with Bia: pass A (wdlA null) or pass B (WDL of pass A for zeroing moves in this table)
    const std::vector<u16>* wdlA = nullptr;  // array of 2 (side to move)

    ChildInfo&       ci(int cap, int promo) { return child[(cap + 1) * (t->n + 1) + promo + 1]; }
    const ChildInfo& ci(int cap, int promo) const { return child[(cap + 1) * (t->n + 1) + promo + 1]; }

    explicit Gen(Table* tab) :
        t(tab) {
        const int n = t->n;
        child.resize((n + 1) * (n + 1));
        const bool pBia = t->bia;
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

    // Result of the move of slot i (cap: captured slot or -1) for the side to move.
    MC move_cost(int i, int cap, bool promo, const int* nsq, int stm) const {
        if (cap < 0 && !promo)
        {
            const u64 cidx = t->encode(nsq);
            const val cv   = t->get(stm ^ 1, cidx);
            if (!t->bia || t->type[i] != BIA) return from_child(cv, t->maxd());
            // a Bia move inside this table: zeroing, only its result counts (pass A: an
            // undecided child is open; pass B: the result of pass A)
            const val wv = wdlA ? wdlA[stm ^ 1][cidx] : cv;
            return wv == DRAW ? MC{'o', 0} : (wv & 1) ? MC{'l', 2} : MC{'w', 1};
        }
        const ChildInfo& c = ci(cap, promo ? i : -1);
        if (c.kind == KVK) return {'o', 0};
        int csq[MAXSLOTS];
        for (int k = 0; k < c.n; ++k) csq[k] = nsq[c.perm[k]];
        const val cv = lookup(c.pr, c.sig, csq, stm ^ 1);
        if (cv == 0) return {'w', 1};  // mate always wins (R3.1)
        switch (c.kind)
        {
        case CONV : {  // the bare side is to move and cannot win (R4.5: needs ply <= 126)
            int h = 2 * std::max(0, c.L - c.N);
            return cv != DRAW && !(cv & 1) && cv <= h ? MC{'w', 3} : MC{'o', 0};
        }
        case START_BOARD :  // this move was counted ply 1: horizon 127 (R4.2)
            if (cv == DRAW || cv > 127) return {'o', 0};
            return !(cv & 1) ? MC{'w', 1} : MC{'l', 2};  // losses keep even distances
        case START_PIECES :
            if (c.bareC != stm)
            {  // opponent bare and to move: S gets L - N moves (R5.6)
                int h = 2 * std::max(0, c.L - c.N);
                return cv != DRAW && !(cv & 1) && cv <= h ? MC{'w', 1} : MC{'o', 0};
            }
            else
            {  // the bare Khun took the last Bia (counted as N + 1): S to move
                int h = 2 * (c.L - c.N) - 1;
                return cv != DRAW && (cv & 1) && cv <= h ? MC{'l', 2} : MC{'o', 0};
            }
        default :  // NORMAL
            if (t->bia)  // zeroing move into another table with Bia: its result only
                return cv == DRAW ? MC{'o', 0} : (cv & 1) ? MC{'l', 2} : MC{'w', 1};
            return from_child(cv, t->maxd());
        }
    }

    // Evaluate a position: best win cost (0 = none), worst loss cost, whether any
    // move is open. Returns false if there is no legal move.
    bool eval(const int* sq0, int stm, int& minWin, int& maxLoss, bool& open, bool& inCheck) const {
        minWin = 0, maxLoss = 0, open = false;
        bool any = false;
        {
            Board b{t, {}, 0, {0, 0}};
            std::copy(sq0, sq0 + t->n, b.sq);
            b.build();
            inCheck = b.attacked(b.sq[stm], stm ^ 1, b.occ, -1);
        }
        gen_moves(t, sq0, stm, [&](int i, int, int cap, bool promo, const int* nsq) {
            any        = true;
            const MC m = move_cost(i, cap, promo, nsq, stm);
            if (m.k == 'w') minWin = minWin ? std::min(minWin, m.c) : m.c;
            else if (m.k == 'l') maxLoss = std::max(maxLoss, m.c);
            else open = true;
        });
        return any;
    }

    // Best result over the captures only (FORMAT.md "Don't care"); 'n' without a capture.
    MC capval(const int* sq0, int stm) const {
        MC r{'n', 0};
        gen_moves(t, sq0, stm, [&](int i, int, int cap, bool promo, const int* nsq) {
            if (cap >= 0) r = best(r, move_cost(i, cap, promo, nsq, stm));
        });
        return r;
    }

    template<class F>
    void parallel(F f) const {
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

    // Retrograde analysis by levels: after one full pass, a level only evaluates the
    // predecessors of the positions decided at the level before, plus positions whose
    // known result falls due at that level. With `markInvalid` the unused entries and
    // mates are set first; otherwise they are already in t->v.
    void run_retro(bool markInvalid) {
        if (markInvalid)
        {
            t->init(0, DRAW);
            t->init(1, DRAW);
            parallel([&](int stm, u64 idx) {
                int sq[MAXSLOTS];
                if (!t->decode(idx, sq) || !valid(t, sq, stm)) t->set(stm, idx, INVALID);
            });
        }
        parallel([&](int stm, u64 idx) {
            if (t->get(stm, idx) != DRAW) return;
            int  sq[MAXSLOTS], w, l;
            bool open, chk;
            t->decode(idx, sq);
            if (!eval(sq, stm, w, l, open, chk) && chk) t->set(stm, idx, 0);
        });
        const u64                     words = (t->size + 63) / 64;
        std::vector<u64>              cand[2], done[2], next[2];
        const int                     maxd = t->maxd();
        std::vector<std::vector<u64>> sched(maxd + 2);  // (stm << 63) | idx
        u64                           npend = 0;        // entries in sched
        std::mutex                    smx;
        for (int s : {0, 1}) cand[s].assign(words, 0), done[s].assign(words, 0), next[s].assign(words, 0);

        auto decide = [&](int stm, u64 idx, int p, std::vector<u64>& later, u64& changed) {
            if (t->get(stm, idx) != DRAW) return;
            int  sq[MAXSLOTS], w, l;
            bool open, chk;
            t->decode(idx, sq);
            if (!eval(sq, stm, w, l, open, chk)) return;  // stalemate
            u64  key = (u64(stm) << 63) | idx;
            int  val = 0;
            if (w)
            {
                if (w <= p) val = w;
                else if (w <= maxd) later.push_back(u64(w)), later.push_back(key);
            }
            else if (!open)
            {
                if (l <= p) val = l;
                else if (l <= maxd) later.push_back(u64(l)), later.push_back(key);
            }
            if (val)
            {
                t->set(stm, idx, ::val(val)), ++changed;
                std::atomic_ref<u64>(next[stm][idx >> 6]).fetch_or(1ULL << (idx & 63), std::memory_order_relaxed);
            }
        };
        auto flush = [&](std::vector<u64>& later) {
            std::lock_guard<std::mutex> lk(smx);
            for (size_t k = 0; k < later.size(); k += 2) sched[later[k]].push_back(later[k + 1]);
            npend += later.size() / 2;
            later.clear();
        };
        auto run_threads = [&](u64 total, auto body) {
            std::atomic<u64>         nx{0};
            std::atomic<u64>         changed{0};
            std::vector<std::thread> th;
            for (int k = 0; k < g_threads; ++k)
                th.emplace_back([&] {
                    std::vector<u64> later;
                    u64              ch = 0;
                    for (;;)
                    {
                        u64 s = nx.fetch_add(1 << 12);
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
        auto rotate = [&] {
            for (int s : {0, 1}) std::swap(done[s], next[s]), std::fill(next[s].begin(), next[s].end(), 0);
        };

        // level 1: every position
        u64 changed = run_threads(2 * t->size, [&](u64 x, std::vector<u64>& later, u64& ch) {
            int stm = x >= t->size;
            decide(stm, stm ? x - t->size : x, 1, later, ch);
        });
        rotate();
        for (int p = 2; p <= maxd; ++p)
        {
            if (!changed && !npend) break;
            // candidates: predecessors of the positions decided at p - 1, plus due ones
            std::fill(cand[0].begin(), cand[0].end(), 0);
            std::fill(cand[1].begin(), cand[1].end(), 0);
            if (changed)
                run_threads(2 * words, [&](u64 x, std::vector<u64>&, u64&) {
                    int stm = x >= words;
                    u64 wi  = stm ? x - words : x;
                    for (u64 b = done[stm][wi]; b; b &= b - 1)
                    {
                        int sq[MAXSLOTS];
                        t->decode(wi * 64 + __builtin_ctzll(b), sq);
                        unmoves(sq, stm, [&](u64 pidx) {
                            std::atomic_ref<u64>(cand[stm ^ 1][pidx >> 6])
                              .fetch_or(1ULL << (pidx & 63), std::memory_order_relaxed);
                        });
                    }
                });
            for (u64 key : sched[p])
                cand[key >> 63][(key & ~(1ULL << 63)) >> 6] |= 1ULL << (key & 63);
            npend -= sched[p].size();
            sched[p].clear();
            sched[p].shrink_to_fit();
            changed = run_threads(2 * words, [&](u64 x, std::vector<u64>& later, u64& ch) {
                int stm = x >= words;
                u64 wi  = stm ? x - words : x;
                for (u64 b = cand[stm][wi]; b; b &= b - 1)
                    decide(stm, wi * 64 + __builtin_ctzll(b), p, later, ch);
            });
            rotate();
            if (p == maxd && changed)
            {
                if (!t->bia)  // no count horizon exceeds 128 plies, so these are draws in play
                    std::cerr << "mktb: note " << t->sig.name() << " has results beyond " << MAXD
                              << " plies, stored as draws (longer than any count horizon)\n";
                else
                {  // a table with Bia has no count: a long win is still a win
                    std::cerr << "mktb: ERROR " << t->sig.name() << ": a DTZ beyond " << maxd << " plies\n";
                    std::exit(4);
                }
            }
        }
    }

    // Tables with Bia: pass A (win/draw/loss), then pass B (exact DTZ), checked against each other.
    void run() {
        if (!t->bia)
        {
            run_retro(true);
            return;
        }
        run_retro(true);  // pass A
        std::vector<u16> A[2] = {std::move(t->v16[0]), std::move(t->v16[1])};
        t->init(0, DRAW);
        t->init(1, DRAW);
        parallel([&](int stm, u64 idx) {
            if (A[stm][idx] == INVALID) t->v16[stm][idx] = INVALID;
        });
        wdlA = A;
        run_retro(false);  // pass B
        wdlA = nullptr;
        std::atomic<u64> bad{0};
        parallel([&](int stm, u64 idx) {
            const val a = A[stm][idx], b = t->v16[stm][idx];
            if (a == INVALID) return;
            if ((a == DRAW) != (b == DRAW) || (a != DRAW && (a & 1) != (b & 1))) bad.fetch_add(1);
        });
        if (bad)
        {
            std::cerr << "mktb: ERROR " << t->sig.name() << ": pass A and pass B differ in " << bad
                      << " positions\n";
            std::exit(4);
        }
    }
};

static std::string fen_of_slots(const Table* t, const int* sq, int stm) {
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

// ---------------------------------------------------------------- files (FORMAT.md v2)

static const char MAGIC_S[8] = {'M', 'K', 'T', 'B', '2', 'S', 0, 0};
static const char MAGIC_R[8] = {'M', 'K', 'T', 'B', '2', 'R', 0, 0};
enum FileKind { K_PIECES, K_BOARD, K_WDL, K_DTZ, K_DTZ16 };  // K_DTZ16: two bytes per entry
static int g_pack_log = 15, g_pack_level = 19;

static std::string file_path(const Sig& s, int which) {
    return g_dir + "/" + s.name() + (which ? ".mktr" : ".mkts");
}

static int file_kind(const Table& t, int which) {
    return which ? K_DTZ : t.bia ? K_WDL : t.pieces ? K_PIECES : K_BOARD;
}

// Gen objects for capture searches (resolving don't-care entries), one per table
static std::map<const Table*, std::unique_ptr<Gen>> g_gens;
static std::mutex                                   g_gmx;
static Gen&                                         gen_for(Table* t) {
    {
        std::lock_guard<std::mutex> lk(g_gmx);
        auto                        it = g_gens.find(t);
        if (it != g_gens.end()) return *it->second;
    }
    auto  g   = std::make_unique<Gen>(t);  // opens the child tables (outside the lock)
    std::lock_guard<std::mutex> lk(g_gmx);
    auto& slot = g_gens[t];
    if (!slot) slot = std::move(g);
    return *slot;
}

// The value written for an entry. prev: the one written before it. For unused entries
// any value is allowed; for used ones best(capval, written) must give the true value.
static val stored_byte(const Table& t, int which, val v, MC cap, val prev) {
    if (v == INVALID) return prev;
    if (which)  // DTZ: draws are read from the WDL file
        return v == DRAW ? prev : v;
    if (t.bia)
    {
        const int w = wdl_of(mc_of(v)), c = wdl_of(cap);
        return prev == w || (c == w && prev < w) ? prev : val(w);
    }
    const int sv = score(mc_of(v)), sp = score(mc_of(prev));
    return sp == sv || (score(clampmc(cap)) == sv && sp < sv) ? prev : v;
}

// Writes .mkts (and .mktr for tables with Bia) from t.v; read back and compared by the caller.
static void write_file(Table& t, int which) {
    Gen&          g    = gen_for(&t);
    std::string   path = file_path(t.sig, which), tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    const u64     bs = 1ULL << g_pack_log, nb = (t.size + bs - 1) / bs;
    // a DTZ file takes two bytes per entry only if a DTZ exceeds MAXD (FORMAT.md)
    std::atomic<bool> wide{false};
    if (which)
        g.parallel([&](int s, u64 idx) {
            const val x = t.v16[s][idx];
            if (x > MAXD && x < INVALID) wide.store(true, std::memory_order_relaxed);
        });
    const int     w = wide ? 2 : 1;
    char          hdr[24] = {};
    memcpy(hdr, which ? MAGIC_R : MAGIC_S, 8);
    hdr[8]  = char(w == 2 ? K_DTZ16 : file_kind(t, which));
    hdr[9]  = 3;  // both sides
    hdr[10] = char(t.sym8);
    hdr[11] = char(t.n);
    uint32_t lg = uint32_t(g_pack_log);
    memcpy(hdr + 12, &lg, 4);
    memcpy(hdr + 16, &t.size, 8);
    f.write(hdr, 24);
    bool good = bool(f);
    for (int s : {0, 1})
    {
        std::vector<u64> off(nb + 1, 0);
        const auto       at = f.tellp();
        f.write((const char*) &nb, 8);
        f.write((const char*) off.data(), std::streamsize(8 * (nb + 1)));  // filled in below
        const u64 chunk = 4096;
        for (u64 b0 = 0; b0 < nb; b0 += chunk)
        {
            const u64                         b1 = std::min(nb, b0 + chunk);
            std::vector<std::vector<uint8_t>> out(b1 - b0);
            std::atomic<u64>                  nx{b0};
            std::atomic<bool>                 ok{true};
            std::vector<std::thread>          th;
            for (int k = 0; k < g_threads; ++k)
                th.emplace_back([&] {
                    ZSTD_CCtx*      cc = ZSTD_createCCtx();
                    std::vector<u8> raw(bs * w);
                    for (u64 b; (b = nx++) < b1;)
                    {
                        const u64 len  = std::min(bs, t.size - b * bs);
                        val       prev = which || !t.bia ? DRAW : 1;
                        for (u64 j = 0; j < len; ++j)
                        {
                            const u64 idx = b * bs + j;
                            const val v   = t.get(s, idx);
                            MC        cap{'n', 0};
                            if (v != INVALID && !which)
                            {
                                int sq[MAXSLOTS];
                                t.decode(idx, sq);
                                cap = g.capval(sq, s);
                            }
                            prev = stored_byte(t, which, v, cap, prev);
                            if (w == 2) raw[2 * j] = u8(prev), raw[2 * j + 1] = u8(prev >> 8);
                            else raw[j] = narrow_put(prev);
                        }
                        auto& o = out[b - b0];
                        o.resize(ZSTD_compressBound(len * w));
                        size_t r = ZSTD_compressCCtx(cc, o.data(), o.size(), raw.data(), len * w, g_pack_level);
                        if (ZSTD_isError(r)) ok = false;
                        else o.resize(r);
                    }
                    ZSTD_freeCCtx(cc);
                });
            for (auto& x : th) x.join();
            good &= bool(ok);
            for (u64 b = b0; b < b1; ++b)
            {
                off[b + 1] = off[b] + out[b - b0].size();
                f.write((const char*) out[b - b0].data(), std::streamsize(out[b - b0].size()));
            }
        }
        const auto end = f.tellp();
        f.seekp(at + std::streamoff(8));
        f.write((const char*) off.data(), std::streamsize(8 * (nb + 1)));
        f.seekp(end);
    }
    f.close();
    if (!good || !f || std::rename(tmp.c_str(), path.c_str()))
    {
        std::cerr << "mktb: cannot write " << path << "\n";
        std::exit(3);
    }
}

// Opens a packed file: whole file in memory, header and offsets checked.
static bool open_packed(Table& t, int which) {
    auto&         P = t.pk[which];
    std::ifstream f(file_path(t.sig, which), std::ios::binary | std::ios::ate);
    if (!f) return false;
    const u64 len = u64(f.tellg());
    if (len < 24) return false;
    P.data.resize(len);
    f.seekg(0);
    f.read((char*) P.data.data(), std::streamsize(len));
    if (!f) return false;
    const u8* b = P.data.data();
    uint32_t  lg;
    u64       sz;
    memcpy(&lg, b + 12, 4);
    memcpy(&sz, b + 16, 8);
    P.w = which && b[8] == K_DTZ16 ? 2 : 1;
    if (memcmp(b, which ? MAGIC_R : MAGIC_S, 8) || (b[8] != file_kind(t, which) && P.w == 1) || b[9] != 3
        || b[10] != t.sym8 || b[11] != t.n || sz != t.size || lg < 10 || lg > 24)
        return false;
    P.lg   = int(lg);
    u64 at = 24;
    for (int s : {0, 1})
    {
        u64 nb;
        if (at + 8 > len) return false;
        memcpy(&nb, b + at, 8);
        if (nb != (t.size + (1ULL << lg) - 1) >> lg || at + 8 + 8 * (nb + 1) > len) return false;
        P.off[s] = (const u64*) (b + at + 8);
        P.blk[s] = b + at + 8 + 8 * (nb + 1);
        for (u64 i = 0; i < nb; ++i)
            if (P.off[s][i] > P.off[s][i + 1]) return false;
        if (P.off[s][0] != 0 || u64(P.blk[s] - b) + P.off[s][nb] > len) return false;
        at = u64(P.blk[s] - b) + P.off[s][nb];
    }
    return P.ok = true;
}

// len: entries; out holds len * P.w bytes
static bool unpack_block(const Table::Packed& P, int s, u64 b, u64 len, u8* out, ZSTD_DCtx* dc) {
    size_t r = ZSTD_decompressDCtx(dc, out, len * P.w, P.blk[s] + P.off[s][b], P.off[s][b + 1] - P.off[s][b]);
    return !ZSTD_isError(r) && r == len * P.w;
}

// One stored entry of a packed file as a value (per-thread cache of decoded blocks)
static val unit_at(const u8* p, int w, u64 j) { return w == 2 ? val(p[2 * j] | p[2 * j + 1] << 8) : narrow_get(p[j]); }
static val stored_at(Table* t, int which, int s, u64 idx) {
    struct Cache {
        ZSTD_DCtx*      dc = ZSTD_createDCtx();
        const void*     key[64] = {};
        u64             blk[64] = {};
        std::vector<u8> buf[64];
        ~Cache() { ZSTD_freeDCtx(dc); }
    };
    thread_local Cache C;
    const auto&        P   = t->pk[which];
    const u64          b   = idx >> P.lg;
    const void*        key = &P.off[s];
    const int          k   = int((b * 31 + (uintptr_t(key) >> 3)) & 63);
    if (C.key[k] != key || C.blk[k] != b)
    {
        const u64 bs = 1ULL << P.lg, len = std::min(bs, t->size - b * bs);
        C.buf[k].resize(bs * P.w);
        if (!unpack_block(P, s, b, len, C.buf[k].data(), C.dc))
        {
            std::cerr << "mktb: corrupt block in " << file_path(t->sig, which) << "\n";
            std::exit(3);
        }
        C.key[k] = key, C.blk[k] = b;
    }
    return unit_at(C.buf[k].data(), P.w, idx & ((1ULL << P.lg) - 1));
}

// True value from the stored byte(s) of a used entry (FORMAT.md "how to read a value").
// dtz: the .mktr entry, or -1 without one.
static val resolve(const Table& t, MC cap, val stored, int dtz) {
    if (!t.bia) return clampv(byte_of(best(cap, mc_of(stored))));
    const int w = std::max(wdl_of(cap), int(stored));
    if (w == 1) return DRAW;
    if (dtz < 0) return w == 2 ? 1 : 2;
    if ((dtz & 1) != (w == 2) || dtz == DRAW) return INVALID;  // corrupt: caught by the checks
    return val(dtz);
}

static val resolve_packed(Table* t, const int* sq, int stm) {
    const u64 idx = t->encode(sq);
    MC        cap = gen_for(t).capval(sq, stm);
    return resolve(*t, cap, stored_at(t, 0, stm, idx), t->pk[1].ok ? stored_at(t, 1, stm, idx) : -1);
}

// Loads a table into memory with true values: unpack, then resolve every used entry.
static bool load_table(Table& t) {
    Table tmp(t.sig);
    if (!open_packed(tmp, 0) || (t.bia && !open_packed(tmp, 1))) return false;
    // stored entries: pawnless in place in t.v8, else WDL in S, DTZ in R (resolved into t.v16)
    std::vector<u8> S[2], R[2];
    for (int which = 0; which < (t.bia ? 2 : 1); ++which)
        for (int s : {0, 1})
        {
            const auto&      P   = tmp.pk[which];
            std::vector<u8>& dst = which ? R[s] : t.bia ? S[s] : t.v8[s];
            dst.resize(t.size * P.w);
            const u64         bs = 1ULL << P.lg, nb = (t.size + bs - 1) / bs;
            std::atomic<u64>  nx{0};
            std::atomic<bool> ok{true};
            std::vector<std::thread> th;
            for (int k = 0; k < g_threads; ++k)
                th.emplace_back([&] {
                    ZSTD_DCtx* dc = ZSTD_createDCtx();
                    for (u64 b; (b = nx++) < nb;)
                        if (!unpack_block(P, s, b, std::min(bs, t.size - b * bs), dst.data() + b * bs * P.w, dc))
                            ok = false;
                    ZSTD_freeDCtx(dc);
                });
            for (auto& x : th) x.join();
            if (!ok) return false;
        }
    const int rw = tmp.pk[1].w;
    tmp.pk[0] = {}, tmp.pk[1] = {};
    if (t.bia) t.init(0, DRAW), t.init(1, DRAW);
    Gen&             g = gen_for(&t);
    std::atomic<u64> bad{0};
    g.parallel([&](int stm, u64 idx) {
        int sq[MAXSLOTS];
        if (!t.decode(idx, sq) || !valid(&t, sq, stm))
        {
            t.set(stm, idx, INVALID);
            return;
        }
        const val stored = t.bia ? val(S[stm][idx]) : narrow_get(t.v8[stm][idx]);
        val r = resolve(t, g.capval(sq, stm), stored, t.bia ? int(unit_at(R[stm].data(), rw, idx)) : -1);
        if (r == INVALID) bad.fetch_add(1, std::memory_order_relaxed);
        t.set(stm, idx, r);
    });
    if (bad)
        std::cerr << "mktb: " << t.sig.name() << ": " << bad << " entries with a DTZ that contradicts the WDL\n";
    return !bad;
}

// ---------------------------------------------------------------- version 1 files (compare)

// v1 .mktbe: index 32 * 64^(n-1), white Khun on files a-d, slots unsorted
struct V1 {
    u64             size = 0;
    std::vector<u8> v[2];
};

static bool load_v1(const Sig& s, const std::string& dir, V1& t) {
    std::ifstream f(dir + "/" + s.name() + ".mktbe", std::ios::binary);
    if (!f) return false;
    char     m[8];
    u64      sz;
    uint32_t lg, rsv;
    f.read(m, 8);
    f.read((char*) &sz, 8);
    f.read((char*) &lg, 4);
    f.read((char*) &rsv, 4);
    t.size = 32ULL << (6 * (s.n() - 1));
    if (!f || memcmp(m, "MKTBE01", 8) || sz != t.size || lg > 30) return false;
    const u64 bs = 1ULL << lg;
    for (int c : {0, 1})
    {
        u64 nb;
        f.read((char*) &nb, 8);
        std::vector<u64> off(nb + 1);
        f.read((char*) off.data(), std::streamsize(8 * (nb + 1)));
        std::vector<uint8_t> data(off[nb]);
        f.read((char*) data.data(), std::streamsize(data.size()));
        if (!f) return false;
        t.v[c].resize(t.size);
        std::atomic<u64>         nx{0};
        std::atomic<bool>        ok{true};
        std::vector<std::thread> th;
        for (int k = 0; k < g_threads; ++k)
            th.emplace_back([&] {
                for (u64 b; (b = nx++) < nb;)
                {
                    u64    len = std::min(bs, t.size - b * bs);
                    size_t r   = ZSTD_decompress(t.v[c].data() + b * bs, len, data.data() + off[b], off[b + 1] - off[b]);
                    if (ZSTD_isError(r) || r != len) ok = false;
                }
            });
        for (auto& x : th) x.join();
        if (!ok) return false;
    }
    return true;
}

// Every v1 entry of a signature against the v2 table in memory (resolved): pawnless
// tables byte for byte, tables with Bia win/draw/loss. Every used v2 entry must be hit.
static int compare_v1(const Sig& s, const std::string& v1dir) {
    V1 a;
    if (!load_v1(s, v1dir, a))
    {
        std::cerr << s.name() << ": no v1 table in " << v1dir << "\n";
        return 1;
    }
    Table*                t = get_table(s);
    std::vector<u64>      hit[2];
    const u64             words = (t->size + 63) / 64;
    hit[0].assign(words, 0), hit[1].assign(words, 0);
    std::atomic<u64>      nv1{0}, bad{0}, first{NOIDX};
    const int             n = t->n;
    std::atomic<u64>      next{0};
    std::vector<std::thread> th;
    for (int k = 0; k < g_threads; ++k)
        th.emplace_back([&] {
            for (;;)
            {
                u64 s0 = next.fetch_add(1 << 14);
                if (s0 >= 2 * a.size) break;
                for (u64 x = s0; x < std::min(2 * a.size, s0 + (1 << 14)); ++x)
                {
                    const int stm = x >= a.size;
                    const u64 i1  = stm ? x - a.size : x;
                    const val v1  = narrow_get(a.v[stm][i1]);
                    if (v1 == INVALID) continue;
                    nv1.fetch_add(1, std::memory_order_relaxed);
                    int sq[MAXSLOTS];
                    u64 r = i1;
                    for (int i = n - 1; i >= 1; --i) sq[i] = int(r & 63), r >>= 6;
                    sq[0]         = int(r / 4) * 8 + int(r % 4);
                    const u64 i2  = t->encode(sq);
                    const val v2  = i2 == NOIDX ? INVALID : t->get(stm, i2);
                    const bool ok = t->bia ? (v1 == DRAW) == (v2 == DRAW) && v2 != INVALID
                                               && (v1 == DRAW || (v1 & 1) == (v2 & 1))
                                           : v1 == v2;
                    if (i2 != NOIDX)
                        std::atomic_ref<u64>(hit[stm][i2 >> 6]).fetch_or(1ULL << (i2 & 63), std::memory_order_relaxed);
                    if (!ok && bad.fetch_add(1) < 5)
                        std::cerr << "  MISMATCH " << s.name() << " " << fen_of_slots(t, sq, stm) << " v1 "
                                  << int(v1) << " v2 " << int(v2) << "\n";
                }
            }
        });
    for (auto& x : th) x.join();
    u64 unhit = 0, used = 0;
    for (int c : {0, 1})
        for (u64 i = 0; i < t->size; ++i)
            if (t->get(c, i) != INVALID)
            {
                ++used;
                if (!(hit[c][i >> 6] >> (i & 63) & 1)) ++unhit;
            }
    std::cout << s.name() << ": v1 entries " << nv1 << ", v2 used " << used << " of " << 2 * t->size
              << ", mismatches " << bad << ", v2 entries not in v1 " << unhit << (bad || unhit ? "  FAIL" : "  ok")
              << std::endl;
    return bad || unhit ? 1 : 0;
}

// ---------------------------------------------------------------- generation driver

static void summary(const Table* t, double secs, const std::string& extra) {
    u64 win[2] = {0, 0}, loss[2] = {0, 0}, draw[2] = {0, 0};
    int lw = -1;
    u64 lidx = 0;
    int lstm = 0;
    for (int s : {0, 1})
        for (u64 i = 0; i < t->size; ++i)
        {
            val x = t->get(s, i);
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
    o << "{\"table\": \"" << t->sig.name() << "\", \"kind\": \"" << (t->bia ? "bia" : t->pieces ? "pieces" : "board")
      << "\", \"format\": 2, \"entries_per_side\": " << t->size << ", \"seconds\": " << secs;
    for (int s : {0, 1})
        o << ", \"" << (s ? "btm" : "wtm") << "\": {\"win\": " << win[s] << ", \"draw\": " << draw[s]
          << ", \"loss\": " << loss[s] << "}";
    if (lw >= 0)
    {
        int sq[MAXSLOTS];
        t->decode(lidx, sq);
        o << ", \"" << (t->bia ? "longest_win_dtz" : "longest_win_plies") << "\": " << lw
          << ", \"longest_win_fen\": \"" << fen_of_slots(t, sq, lstm) << "\"";
    }
    o << extra << "}";
    std::cout << o.str() << std::endl;
    std::ofstream(g_dir + "/" + t->sig.name() + ".json") << o.str() << "\n";
}

static u64 file_size(const std::string& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    return f ? u64(f.tellg()) : 0;
}

static Table* get_table(const Sig& s) {
    std::string name = s.name();
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto                        it = g_tables.find(name);
        if (it != g_tables.end()) return it->second.get();
    }
    auto t = std::make_unique<Table>(s);
    if (g_lazy)
    {
        if (!open_packed(*t, 0))
        {
            std::cerr << "mktb: no table " << file_path(s, 0) << "\n";
            std::exit(2);
        }
        if (t->bia) open_packed(*t, 1);  // optional for probing
    }
    else if (!load_table(*t))
    {
        if (g_nogen)
        {
            std::cerr << "mktb: no table " << file_path(s, 0) << "\n";
            std::exit(2);
        }
        Gen g(t.get());  // builds sub-tables first (recursive)
        std::cerr << "generating " << name << " (" << 2 * t->size << " entries)" << std::endl;
        auto t0 = std::chrono::steady_clock::now();
        g.run();
        auto t1 = std::chrono::steady_clock::now();
        for (int which = 0; which < (t->bia ? 2 : 1); ++which) write_file(*t, which);
        auto  t2 = std::chrono::steady_clock::now();
        Table back(s);
        if (!load_table(back) || !back.same_values(*t))
        {
            std::cerr << "mktb: ERROR " << name << ": the written files do not read back to the table\n";
            for (int which : {0, 1}) std::rename(file_path(s, which).c_str(), (file_path(s, which) + ".bad").c_str());
            std::exit(5);
        }
        auto               t3 = std::chrono::steady_clock::now();
        std::ostringstream x;
        auto               secs = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
        x << ", \"gen_seconds\": " << secs(t0, t1) << ", \"pack_seconds\": " << secs(t1, t2)
          << ", \"verify_seconds\": " << secs(t2, t3) << ", \"raw_bytes\": " << 2 * t->size * (t->bia ? 2 : 1)
          << ", \"mkts_bytes\": " << file_size(file_path(s, 0));
        if (t->bia) x << ", \"mktr_bytes\": " << file_size(file_path(s, 1));
        g_gens.erase(&back);  // back is a local table
        summary(t.get(), secs(t0, t1), x.str());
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

static val probe_fen(const FenPos& fp) {
    if (fp.sig.bare(WHITE) && fp.sig.bare(BLACK)) return DRAW;
    Table lay(fp.sig);
    if (!valid(&lay, fp.sq, fp.stm)) return INVALID;
    return lookup(probe_for(fp.sig), fp.sig, fp.sq, fp.stm);
}

static std::string describe(val v) {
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
                 "  mktb gen <SIG...> [-t threads] [-d dir] [-blog 15] [-zl 19]   e.g. KRvK KSMvK KRvKN\n"
                 "      writes <SIG>.mkts (+ <SIG>.mktr with Bia), read back and checked; missing\n"
                 "      sub-tables are generated first\n"
                 "  mktb probe [-d dir] [\"<fen>\" ...]  (no fen: one per line from stdin)\n"
                 "  mktb sample <SIG> <count> <seed> [-d dir]  random legal positions: fen|value|moves\n"
                 "  mktb compare <SIG...> -v1 <dir> [-d dir]  every position against a version 1 .mktbe\n"
                 "  mktb info <SIG...> [-d dir]   index size of a signature\n"
                 "  mktb repack <SIG> -o <dir> [-d dir] [-clamp K] [-blog N] [-zl L]   size test of a\n"
                 "      pawnless table: distances above K become draws; read back and checked\n"
                 "  probe/sample read the files per position (capture search for don't-care entries);\n"
                 "  Bia tables print the DTZ (or 1 / 2 without a .mktr)\n";
}

int main(int argc, char** argv) {
    init_attacks();
    init_index();
    std::vector<std::string> args;
    std::string              v1dir, outdir;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a == "-t" && i + 1 < argc) g_threads = std::max(1, atoi(argv[++i]));
        else if (a == "-d" && i + 1 < argc) g_dir = argv[++i];
        else if (a == "-v1" && i + 1 < argc) v1dir = argv[++i];
        else if (a == "-blog" && i + 1 < argc) g_pack_log = std::clamp(atoi(argv[++i]), 10, 24);
        else if (a == "-zl" && i + 1 < argc) g_pack_level = std::clamp(atoi(argv[++i]), 1, 22);
        else if (a == "-clamp" && i + 1 < argc) g_clamp = std::clamp(atoi(argv[++i]), 0, MAXD);
        else if (a == "-o" && i + 1 < argc) outdir = argv[++i];
        else args.push_back(a);
    }
    if (args.empty()) return usage(), 1;
    auto sigs = [&](size_t from, std::vector<Sig>& out) {
        for (size_t i = from; i < args.size(); ++i)
        {
            Sig s;
            if (!parse_sig(args[i], s) || s.n() > MAXSLOTS) return false;
            if (s.bare(WHITE) && s.bare(BLACK)) continue;
            out.push_back(s);
        }
        return true;
    };
    if (args[0] == "gen" || args[0] == "info")
    {
        std::vector<Sig> ss;
        if (!sigs(1, ss)) return usage(), 1;
        for (auto& s : ss)
        {
            if (args[0] == "gen") probe_for(s);
            else
            {
                Table t(s.canonical() ? s : s.flipped());
                std::cout << t.sig.name() << " entries per side " << t.size << (t.sym8 ? " (8 symmetries)" : "")
                          << "\n";
            }
        }
        return 0;
    }
    if (args[0] == "repack" && args.size() == 2 && !outdir.empty())
    {
        // size test: read <SIG> from -d, write it to -o with -clamp / -blog / -zl, read it back
        Sig s;
        if (!parse_sig(args[1], s) || !s.canonical() || s.has_bia()) return usage(), 1;
        g_nogen = true;
        auto   secs = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
        const int clamp = g_clamp;
        g_clamp         = 0;  // load the unclamped values (and the sub-tables)
        auto   t0       = std::chrono::steady_clock::now();
        Table* t        = get_table(s);  // true values; the capture search opens the sub-tables
        auto   t1       = std::chrono::steady_clock::now();
        g_clamp         = clamp;
        std::array<u64, 256> hist{};
        for (int stm : {0, 1})
            for (u8& v : t->v8[stm]) ++hist[v], v = narrow_put(clampv(narrow_get(v)));
        g_dir = outdir;
        write_file(*t, 0);
        auto  t2 = std::chrono::steady_clock::now();
        Table back(s);
        if (!load_table(back) || !back.same_values(*t))
        {
            std::cerr << "mktb: ERROR " << s.name() << ": the repacked file does not read back\n";
            return 5;
        }
        auto t3 = std::chrono::steady_clock::now();
        // probe cost: decode 20000 random blocks on one thread
        Table bench(s);
        open_packed(bench, 0);
        const u64       bs = 1ULL << g_pack_log, nb = (bench.size + bs - 1) / bs;
        std::vector<u8> buf(bs);
        ZSTD_DCtx*      dc = ZSTD_createDCtx();
        std::mt19937_64 rng(1);
        auto            t4 = std::chrono::steady_clock::now();
        for (int k = 0; k < 20000; ++k)
        {
            const u64 b = rng() % nb;
            unpack_block(bench.pk[0], int(k & 1), b, std::min(bs, bench.size - b * bs), buf.data(), dc);
        }
        const double us_per_block = secs(t4, std::chrono::steady_clock::now()) * 1e6 / 20000;
        ZSTD_freeDCtx(dc);
        u64 over = 0;
        for (int d = g_clamp + 1; g_clamp && d <= MAXD; ++d) over += hist[d];
        std::cout << "{\"table\": \"" << s.name() << "\", \"clamp\": " << g_clamp << ", \"blog\": " << g_pack_log
                  << ", \"zl\": " << g_pack_level << ", \"clamped_entries\": " << over
                  << ", \"mkts_bytes\": " << file_size(file_path(s, 0)) << ", \"load_seconds\": " << secs(t0, t1)
                  << ", \"pack_seconds\": " << secs(t1, t2) << ", \"verify_seconds\": " << secs(t2, t3)
                  << ", \"us_per_block\": " << us_per_block << "}"
                  << std::endl;
        return 0;
    }
    if (args[0] == "list" && args.size() >= 2)
    {
        // every stored signature with n pieces (or "lo-hi"): pawnless first, then by Bia count
        int lo = atoi(args[1].c_str()), hi = lo;
        if (auto d = args[1].find('-'); d != std::string::npos) hi = atoi(args[1].c_str() + d + 1);
        std::vector<std::pair<std::string, int>> out;
        for (int n = lo; n <= hi; ++n)
        {
            const int m = n - 2;  // pieces besides the Khuns
            std::vector<std::vector<int>> combos[MAXSLOTS];
            std::vector<int>              cur;
            auto rec = [&](auto&& self, int k, int from) -> void {
                combos[cur.size()].push_back(cur);
                if (int(cur.size()) == k) return;
                for (int t = from; t <= BIA; ++t) cur.push_back(t), self(self, k, t), cur.pop_back();
            };
            rec(rec, m, RUA);
            std::vector<std::pair<std::string, int>> part;
            for (int w = 0; w <= m; ++w)
                for (auto& a : combos[w])
                    for (auto& b : combos[m - w])
                    {
                        Sig s;
                        s.p[0] = a, s.p[1] = b;
                        if (!s.canonical() || (s.bare(WHITE) && s.bare(BLACK))) continue;
                        int nb = int(std::count(a.begin(), a.end(), BIA) + std::count(b.begin(), b.end(), BIA));
                        part.push_back({s.name(), nb});
                    }
            std::stable_sort(part.begin(), part.end(), [](auto& x, auto& y) { return x.second < y.second; });
            out.insert(out.end(), part.begin(), part.end());
        }
        for (auto& x : out) std::cout << x.first << "\n";
        return 0;
    }
    if (args[0] == "compare")
    {
        std::vector<Sig> ss;
        if (!sigs(1, ss) || v1dir.empty()) return usage(), 1;
        g_nogen = true;
        int bad = 0;
        for (auto& s : ss) bad += compare_v1(s.canonical() ? s : s.flipped(), v1dir);
        std::cout << (bad ? "FAILURES: " + std::to_string(bad) : std::string("ALL OK")) << std::endl;
        return bad ? 1 : 0;
    }
    if (args[0] == "idx")  // debug: index of a FEN in its stored table, and back
    {
        FenPos fp;
        if (args.size() < 2 || !parse_fen(args[1], fp)) return 1;
        Table  t(fp.sig);
        u64    i = t.encode(fp.sq);
        int    sq[MAXSLOTS];
        bool   ok = i != NOIDX && t.decode(i, sq);
        std::cout << "idx " << i << " of " << t.size << " decode " << ok;
        if (ok) std::cout << " -> " << fen_of_slots(&t, sq, fp.stm) << " valid " << valid(&t, sq, fp.stm) << " re " << t.encode(sq);
        std::cout << std::endl;
        return 0;
    }
    if (args[0] == "probe")
    {
        g_lazy = true;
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
        g_lazy = true;
        Sig s;
        if (!parse_sig(args[1], s)) return usage(), 1;
        Probe           pr = probe_for(s);
        Table           lay(s);  // slot layout of the requested signature
        long            cnt = atol(args[2].c_str());
        std::mt19937_64 rng(strtoull(args[3].c_str(), nullptr, 10));
        for (long k = 0; k < cnt;)
        {
            int sq[MAXSLOTS], stm = int(rng() & 1);
            for (int i = 0; i < lay.n; ++i) sq[i] = int(rng() & 63);
            if (!valid(&lay, sq, stm)) continue;
            ++k;
            val  v  = lookup(pr, s, sq, stm);
            auto mv = moves_of(&lay, sq, stm);
            std::cout << fen_of_slots(&lay, sq, stm) << "|" << describe(v) << "|";
            for (size_t j = 0; j < mv.size(); ++j) std::cout << (j ? " " : "") << mv[j];
            std::cout << "\n";
        }
        return 0;
    }
    usage();
    return 1;
}
