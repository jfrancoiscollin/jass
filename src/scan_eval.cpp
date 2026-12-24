#include "distance.hpp"
// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 Jean-François Collin

#include "scan_eval.hpp"

#include "bitboard.hpp"
#include "board.hpp"
#include "movegen.hpp"
#include "pattern_jass_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// pattern_jass is compiled into jass_lib; reach it via relative include
// (same pattern as pattern_jass_bridge.cpp).
#include "../pattern_jass/src/pattern.hpp"
#include "../pattern_jass/src/weights.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace jass::scan_eval {

// B2 V1 — compact `pat` in place : dense[0] = {0,0}, then one slot per DISTINCT
// non-zero (mg,eg) pair ; build remap[col] → slot so the gather can run
// `pat[remap[col]]` byte-identically. Purely re-indexes (no value change).
void compact_scan_weights(ScanWeights& w) {
    const std::size_t n = w.pat.size();
    if (n == 0 || !w.remap.empty()) return;
    std::vector<PatPair> dense;
    dense.push_back({0, 0});                       // slot 0 = zero pair
    std::unordered_map<std::uint64_t, std::uint32_t> slot;
    slot.reserve(n / 4 + 16);
    std::vector<std::uint32_t> remap(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const PatPair& p = w.pat[i];
        if (p.mg == 0 && p.eg == 0) { remap[i] = 0; continue; }
        const std::uint64_t key =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.mg)) << 32)
            | static_cast<std::uint32_t>(p.eg);
        auto it = slot.find(key);
        if (it == slot.end()) {
            const std::uint32_t s = static_cast<std::uint32_t>(dense.size());
            dense.push_back(p);
            slot.emplace(key, s);
            remap[i] = s;
        } else {
            remap[i] = it->second;
        }
    }
    w.pat.swap(dense);
    // Palette ≤ 256 → store the remap as uint8 (~17 MB, L3-friendly) ; else
    // keep the uint32 remap (~68 MB). Both are byte-identical re-indexings.
    if (w.pat.size() <= 256) {
        std::vector<std::uint8_t> r8(n);
        for (std::size_t i = 0; i < n; ++i)
            r8[i] = static_cast<std::uint8_t>(remap[i]);
        w.remap8.swap(r8);
        w.remap.clear();
    } else {
        w.remap.swap(remap);
    }
}

namespace {

// ---------------------------------------------------------------------------
// Per-direction single-step bitboard shifts (FMJD brick layout). These match
// the deltas documented in bitboard.hpp's reach_all_dirs() exactly.
// ---------------------------------------------------------------------------
constexpr Bitboard shift_nw(Bitboard bb) noexcept {
    const Bitboard even = bb & EVEN_ROW_MASK, odd = bb & ODD_ROW_MASK;
    return ((even >> 5) | ((odd & NOT_COL_FIRST) >> 6)) & FULL_BB;
}
constexpr Bitboard shift_ne(Bitboard bb) noexcept {
    const Bitboard even = bb & EVEN_ROW_MASK, odd = bb & ODD_ROW_MASK;
    return (((even & NOT_COL_LAST) >> 4) | (odd >> 5)) & FULL_BB;
}
constexpr Bitboard shift_sw(Bitboard bb) noexcept {
    const Bitboard even = bb & EVEN_ROW_MASK, odd = bb & ODD_ROW_MASK;
    return ((even << 5) | ((odd & NOT_COL_FIRST) << 4)) & FULL_BB;
}
constexpr Bitboard shift_se(Bitboard bb) noexcept {
    const Bitboard even = bb & EVEN_ROW_MASK, odd = bb & ODD_ROW_MASK;
    return (((even & NOT_COL_LAST) << 6) | (odd << 5)) & FULL_BB;
}

using ShiftFn = Bitboard (*)(Bitboard) noexcept;
constexpr std::array<ShiftFn, 4> ALL_SHIFTS = {
    shift_nw, shift_ne, shift_sw, shift_se};

// King slide mobility : empties reachable by sliding from `kings` through
// empty squares, summed over all 4 diagonals (counts each reachable empty
// square once per direction it is reached from).
int king_slide_mobility(Bitboard kings, Bitboard empty) noexcept {
    int count = 0;
    for (const ShiftFn shift : ALL_SHIFTS) {
        Bitboard frontier = shift(kings) & empty;
        while (frontier) {
            count += popcount(frontier);
            frontier = shift(frontier) & empty;
        }
    }
    return count;
}

// Set (not count) of empty squares a king can slide to (union over 4 diagonals).
Bitboard king_reach(Bitboard kings, Bitboard empty) noexcept {
    Bitboard reach = 0;
    for (const ShiftFn shift : ALL_SHIFTS) {
        Bitboard frontier = shift(kings) & empty;
        while (frontier) { reach |= frontier; frontier = shift(frontier) & empty; }
    }
    return reach;
}

// Squares attacked by `men` = squares x where an enemy man could capture a king
// on x : a man sits diagonally adjacent on one side (x+d) and the square beyond
// (x−d) is empty, for any of the 4 diagonals (FMJD men capture forward & back).
// attacked_d = shift_{−d}(men) & shift_{+d}(empty), OR'd over the 4 directions.
Bitboard man_attacks(Bitboard men, Bitboard empty) noexcept {
    return (shift_se(men) & shift_nw(empty))
         | (shift_sw(men) & shift_ne(empty))
         | (shift_ne(men) & shift_sw(empty))
         | (shift_nw(men) & shift_se(empty));
}

// Per-row / per-column / left-right square masks (bit = square_to_bit). Built
// once at static init from the FMJD layout, so the eval's position-sum features
// (tempo advancement, left/right balance, men skew) become a handful of masked
// POPCOUNTS instead of a pop_lsb loop over every man each node. Integer sums →
// BYTE-IDENTICAL to the per-man loops, just far fewer ops in the midgame.
struct EvalMasks {
    std::array<Bitboard, 10> row{};
    std::array<Bitboard, 10> col{};
    std::array<Bitboard, 4> rbits{}, cbits{};
    Bitboard left{0};
    Bitboard right{0};
    EvalMasks() noexcept {
        for (int s = 1; s <= 50; ++s) {
            const Square sq = static_cast<Square>(s);
            const Bitboard bit = Bitboard{1} << square_to_bit(sq);
            for(int k=0;k<4;++k) {
                if(row_of(sq)&(1<<k)) rbits[k]|=bit;
                if(col_of(sq)&(1<<k)) cbits[k]|=bit;
            }
            row[static_cast<std::size_t>(row_of(sq))] |= bit;
            col[static_cast<std::size_t>(col_of(sq))] |= bit;
            (col_of(sq) < 5 ? left : right) |= bit;
        }
    }
};
const EvalMasks g_emasks;
int sum_coords(Bitboard b,const std::array<Bitboard,4>& masks) noexcept {
    return popcount(b&masks[0])+2*popcount(b&masks[1])+
           4*popcount(b&masks[2])+8*popcount(b&masks[3]);
}


// Scan's tempo-based game stage : wmg = tempo / 300, tempo = total MEN advancement
// (Σ white-men row + Σ black-men (9−row)). Both fully-developed sides at the FMJD
// start = 300 → wmg = 1 (full midgame). Men advance / get captured → tempo drops →
// wmg → 0 (endgame). This is Scan's phase DRIVER (vs jass's piece-count). Men-only.
double tempo_wmg(const Position& pos) noexcept {
    const Bitboard wm = pos.white_men(), bm = pos.black_men();
    // Σ_white row + Σ_black (9−row) = Σ_r r·(pc(wm&row_r) − pc(bm&row_r)) + 9·pc(bm).
    long tempo = 9L * popcount(bm);
    tempo += sum_coords(wm,g_emasks.rbits)-sum_coords(bm,g_emasks.rbits);
    const double w = static_cast<double>(tempo) / 300.0;
    return w < 0.0 ? 0.0 : (w > 1.0 ? 1.0 : w);
}

float lr_balance(Bitboard men) noexcept {
    return static_cast<float>(popcount(men & g_emasks.left)
                              - popcount(men & g_emasks.right));
}

}  // namespace

int mobility(const Position& pos, Color c) noexcept {
    const Bitboard empty = pos.empties();
    const Bitboard men   = pos.men_of(c);
    int m = 0;
    if (c == Color::White) {
        // White men move "up" (toward row 0) : NW / NE.
        m += popcount(shift_nw(men) & empty);
        m += popcount(shift_ne(men) & empty);
    } else {
        // Black men move "down" (toward row 9) : SW / SE.
        m += popcount(shift_sw(men) & empty);
        m += popcount(shift_se(men) & empty);
    }
    m += king_slide_mobility(pos.kings_of(c), empty);
    return m;
}

int game_stage(const Position& pos) noexcept {
    const int pieces = popcount(pos.occupied());
    return pieces < MAX_PIECES ? pieces : MAX_PIECES;
}

bool compute_conditional_context_v2(
    const Position& pos,
    std::array<float, CONDITIONAL_CONTEXT_V2_WIDTH>& out) noexcept {
    out.fill(0.0f);
    if constexpr (!CONDITIONAL_CONTEXT_V2_AVAILABLE) {
        static_cast<void>(pos);
        return false;
    } else {
#if defined(JASS_ENDGAME_FEATURES) && defined(JASS_KING_MOBILITY) \
    && defined(JASS_SCAN_PARITY) && defined(JASS_TEMPO_STAGE)
        std::array<float, NUM_EXTRAS> extras{};
        compute_extras(pos, extras);

        auto legal_summary = [&](Color side) {
            struct Summary {
                int moves = 0;
                int capture_options = 0;
                int max_capture_length = 0;
                int forced = 0;
            } result;
            Position for_side = pos;
            for_side.set_side_to_move(side);
            MoveList legal;
            generate_legal_moves(for_side, legal);
            result.moves = static_cast<int>(legal.size());
            result.forced = legal.size() == 1 ? 1 : 0;
            if (!legal.empty() && legal[0].is_capture()) {
                result.capture_options = static_cast<int>(legal.size());
                result.max_capture_length = legal[0].num_captures;
            }
            return result;
        };
        const auto black_legal = legal_summary(Color::Black);
        const auto white_legal = legal_summary(Color::White);

        auto promotion_pressure = [](Bitboard men, Color side) {
            int pressure = 0;
            for (Bitboard b = men; b; ) {
                const int row = row_of(pop_lsb(b));
                pressure += side == Color::Black ? row : 9 - row;
            }
            return pressure;
        };
        auto blocked_men = [&](Bitboard men, Color side) {
            int blocked = 0;
            const Bitboard empty = pos.empties();
            for (Bitboard b = men; b; ) {
                const Square square = pop_lsb(b);
                bool can_step = false;
                for (const Dir dir : man_forward_dirs(side)) {
                    const Square target = neighbour(square, dir);
                    if (target != NO_SQUARE && test(empty, target)) {
                        can_step = true;
                        break;
                    }
                }
                blocked += can_step ? 0 : 1;
            }
            return blocked;
        };
        auto center_presence = [](Bitboard pieces) {
            int count = 0;
            for (Bitboard b = pieces; b; ) {
                const Square square = pop_lsb(b);
                const int row = row_of(square);
                const int col = col_of(square);
                count += (row >= 3 && row <= 6 && col >= 3 && col <= 6) ? 1 : 0;
            }
            return count;
        };

        std::array<float, CONDITIONAL_CONTEXT_V2_BASES> base{};
        base[CTX2_MEN_DELTA] = extras[EXTRA_BLACK_MEN] - extras[EXTRA_WHITE_MEN];
        base[CTX2_HAS_KING_DELTA] =
            extras[EXTRA_BK_HASKING] - extras[EXTRA_WK_HASKING];
        base[CTX2_EXTRA_KING_DELTA] =
            extras[EXTRA_BK_EXTRAK] - extras[EXTRA_WK_EXTRAK];
        base[CTX2_LEGAL_MOVE_COUNT_DELTA] = static_cast<float>(
            black_legal.moves - white_legal.moves);
        base[CTX2_LEGAL_CAPTURE_OPTION_DELTA] = static_cast<float>(
            black_legal.capture_options - white_legal.capture_options);
        base[CTX2_MAX_CAPTURE_LENGTH_DELTA] = static_cast<float>(
            black_legal.max_capture_length - white_legal.max_capture_length);
        base[CTX2_FORCED_MOVE_DELTA] = static_cast<float>(
            black_legal.forced - white_legal.forced);
        base[CTX2_PROMOTION_PRESSURE_DELTA] = static_cast<float>(
            promotion_pressure(pos.black_men(), Color::Black)
            - promotion_pressure(pos.white_men(), Color::White));
        base[CTX2_BLOCKED_MAN_DELTA] = static_cast<float>(
            blocked_men(pos.black_men(), Color::Black)
            - blocked_men(pos.white_men(), Color::White));
        base[CTX2_CENTER_PRESENCE_DELTA] = static_cast<float>(
            center_presence(pos.blacks()) - center_presence(pos.whites()));
        base[CTX2_WING_SKEW_ABS_DELTA] =
            extras[EXTRA_BK_SKEWABS] - extras[EXTRA_WK_SKEWABS];
        base[CTX2_KING_CENTRALITY_DELTA] =
            extras[EXTRA_BK_CENTRAL] - extras[EXTRA_WK_CENTRAL];
        base[CTX2_KING_PROXIMITY_DELTA] =
            extras[EXTRA_BK_PROX] - extras[EXTRA_WK_PROX];
        base[CTX2_KING_SAFE_MOBILITY_DELTA] =
            extras[EXTRA_BK_SAFEMOB] - extras[EXTRA_WK_SAFEMOB];
        base[CTX2_KING_DENIED_DELTA] =
            extras[EXTRA_BK_DENIED] - extras[EXTRA_WK_DENIED];

        const float wmg = static_cast<float>(tempo_wmg(pos));
        const float weg = 1.0f - wmg;
        for (int i = 0; i < CONDITIONAL_CONTEXT_V2_BASES; ++i) {
            out[static_cast<std::size_t>(i)] = wmg * base[static_cast<std::size_t>(i)];
            out[static_cast<std::size_t>(CONDITIONAL_CONTEXT_V2_BASES + i)] =
                weg * base[static_cast<std::size_t>(i)];
        }
        return true;
#endif
    }
}

void compute_extras(const Position& pos,
                    std::array<float, NUM_EXTRAS>& out) noexcept {
    out.fill(0.0f);

    for (Bitboard b = pos.black_kings(); b; ) {
        const int bit = square_to_bit(pop_lsb(b));
        out[static_cast<std::size_t>(EXTRA_BK_PST_BASE + bit)] = 1.0f;
    }
    for (Bitboard b = pos.white_kings(); b; ) {
        const int bit = square_to_bit(pop_lsb(b));
        out[static_cast<std::size_t>(EXTRA_WK_PST_BASE + bit)] = 1.0f;
    }

    out[EXTRA_BLACK_MEN] = static_cast<float>(popcount(pos.black_men()));
    out[EXTRA_WHITE_MEN] = static_cast<float>(popcount(pos.white_men()));
    out[EXTRA_BLACK_MOB] = static_cast<float>(mobility(pos, Color::Black));
    out[EXTRA_WHITE_MOB] = static_cast<float>(mobility(pos, Color::White));
    out[EXTRA_BLACK_BAL] = lr_balance(pos.black_men());
    out[EXTRA_WHITE_BAL] = lr_balance(pos.white_men());

#ifdef JASS_ENDGAME_FEATURES
    // Endgame king-interaction (Direction B). central = how central each king sits
    // (0 edge .. 9 centre) ; prox = how close each king is to the enemy (9 adjacent
    // .. 0 far, Chebyshev on row/col). Few kings in endgames -> cheap; gated.
    // These features are king-only : with NO king on the board every output equals
    // 0 (== the out.fill above), so skip the whole block then — BYTE-IDENTICAL. The
    // vast majority of nodes (opening / midgame) are king-less, so this is a win.
    if (pos.black_kings() | pos.white_kings()) {
        auto central = [](Square s) -> float {
            const float r = static_cast<float>(row_of(s));
            const float c = static_cast<float>(col_of(s));
            return (4.5f - std::fabs(r - 4.5f)) + (4.5f - std::fabs(c - 4.5f));
        };
        auto min_dist = [](Square ks, Bitboard targets) -> int { return distance::hybrid(ks, targets); };
        const Bitboard whites = pos.white_men() | pos.white_kings();
        const Bitboard blacks = pos.black_men() | pos.black_kings();
        float bk_c = 0, wk_c = 0, bk_p = 0, wk_p = 0;
        for (Bitboard b = pos.black_kings(); b; ) {
            const Square s = pop_lsb(b);
            bk_c += central(s);
            if (whites) bk_p += static_cast<float>(9 - min_dist(s, whites));
        }
        for (Bitboard b = pos.white_kings(); b; ) {
            const Square s = pop_lsb(b);
            wk_c += central(s);
            if (blacks) wk_p += static_cast<float>(9 - min_dist(s, blacks));
        }
        out[EXTRA_BK_CENTRAL] = bk_c;  out[EXTRA_WK_CENTRAL] = wk_c;
        out[EXTRA_BK_PROX]    = bk_p;  out[EXTRA_WK_PROX]    = wk_p;
    }
#endif

#ifdef JASS_KING_MOBILITY
    // Scan's king_mob (audit-faithful) : split each king's empty slide squares
    // into SAFE (not attacked by an enemy man) and DENIED (attacked → the king
    // would be capturable there). The denial count is the confinement gradient.
    // King-only again : no king → all four outputs are 0 (== out.fill), so skip
    // the block AND its two man_attacks() sweeps (≈16 shifts) — BYTE-IDENTICAL.
    if (pos.black_kings() | pos.white_kings()) {
        const Bitboard empty_km = pos.empties();
        const Bitboard watt = man_attacks(pos.white_men(), empty_km);  // squares attacked by WHITE men
        const Bitboard batt = man_attacks(pos.black_men(), empty_km);  // squares attacked by BLACK men
#ifdef JASS_SCAN_EXACT_EVAL
        // Scan 3.1 iterates over kings and counts every reachable square for
        // every king.  The normal Jass feature intentionally uses a union,
        // which differs only when two friendly kings can reach the same square.
        // Keep that learned-feature contract unchanged outside the exact-port
        // diagnostic build.
        int bk_safe = 0, wk_safe = 0, bk_denied = 0, wk_denied = 0;
        for (Bitboard b = pos.black_kings(); b; ) {
            const Square sq = pop_lsb(b);
            const Bitboard reach = king_reach(Bitboard{1} << square_to_bit(sq), empty_km);
            bk_safe += popcount(reach & ~watt);
            bk_denied += popcount(reach & watt);
        }
        for (Bitboard b = pos.white_kings(); b; ) {
            const Square sq = pop_lsb(b);
            const Bitboard reach = king_reach(Bitboard{1} << square_to_bit(sq), empty_km);
            wk_safe += popcount(reach & ~batt);
            wk_denied += popcount(reach & batt);
        }
        out[EXTRA_BK_SAFEMOB] = static_cast<float>(bk_safe);
        out[EXTRA_WK_SAFEMOB] = static_cast<float>(wk_safe);
        out[EXTRA_BK_DENIED]  = static_cast<float>(bk_denied);
        out[EXTRA_WK_DENIED]  = static_cast<float>(wk_denied);
#else
        const Bitboard bkr  = king_reach(pos.black_kings(), empty_km);
        const Bitboard wkr  = king_reach(pos.white_kings(), empty_km);
        out[EXTRA_BK_SAFEMOB] = static_cast<float>(popcount(bkr & ~watt));
        out[EXTRA_WK_SAFEMOB] = static_cast<float>(popcount(wkr & ~batt));
        out[EXTRA_BK_DENIED]  = static_cast<float>(popcount(bkr & watt));
        out[EXTRA_WK_DENIED]  = static_cast<float>(popcount(wkr & batt));
#endif
    }
#endif

#ifdef JASS_SCAN_PARITY
    // Scan parity : absolute men-skew (lopsided wings) + king material split.
    auto skew_abs = [](Bitboard men) -> float {
        return static_cast<float>(std::abs(2*sum_coords(men,g_emasks.cbits)-9*popcount(men)));
    };
    out[EXTRA_BK_SKEWABS] = skew_abs(pos.black_men());
    out[EXTRA_WK_SKEWABS] = skew_abs(pos.white_men());
    const int nbk2 = popcount(pos.black_kings()), nwk2 = popcount(pos.white_kings());
    out[EXTRA_BK_HASKING] = static_cast<float>(nbk2 >= 1 ? 1 : 0);
    out[EXTRA_WK_HASKING] = static_cast<float>(nwk2 >= 1 ? 1 : 0);
    out[EXTRA_BK_EXTRAK]  = static_cast<float>(nbk2 > 1 ? nbk2 - 1 : 0);
    out[EXTRA_WK_EXTRAK]  = static_cast<float>(nwk2 > 1 ? nwk2 - 1 : 0);
#endif
    // NB: the 1st batch of structural extras (king-mob/back-rank/advancement,
    // 106->112) regressed on the v5 base and AGAIN on the clean v4 base (0172:
    // 0.889/0.389 vs the v4+106 champion 0.944/0.389). REVERTED. To re-test on
    // a future base, re-add them here + NUM_EXTRAS, one feature at a time.
}

// ---------------------------------------------------------------------------
// v3 loader.
// ---------------------------------------------------------------------------
namespace {

std::uint32_t rd_u32(const unsigned char* p) noexcept {
    return  static_cast<std::uint32_t>(p[0])
         | (static_cast<std::uint32_t>(p[1]) <<  8)
         | (static_cast<std::uint32_t>(p[2]) << 16)
         | (static_cast<std::uint32_t>(p[3]) << 24);
}

}  // namespace

std::optional<ScanWeights> load_scan_weights(const std::string& path,
                                             std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return std::nullopt; }
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    f.seekg(0, std::ios::beg);
    if (size < static_cast<std::streamoff>(V3_HEADER)) {
        if (err) *err = "file too short"; return std::nullopt;
    }
    std::vector<unsigned char> raw(static_cast<std::size_t>(size));
    f.read(reinterpret_cast<char*>(raw.data()), size);
    if (!f) { if (err) *err = "read failure"; return std::nullopt; }

    const std::uint32_t magic   = rd_u32(raw.data() +  0);
    const std::uint32_t version = rd_u32(raw.data() +  4);
    const std::uint32_t scale   = rd_u32(raw.data() +  8);
    const std::uint32_t n_pat   = rd_u32(raw.data() + 12);
    const std::uint32_t n_ext   = rd_u32(raw.data() + 16);

    if (magic != V3_MAGIC)   { if (err) *err = "bad magic"; return std::nullopt; }
    const std::uint32_t base_ver = version & V_VERMASK;
    const bool is_v4 = (base_ver == V4_VERSION);
    if (base_ver != V3_VERSION && !is_v4) {
        if (err) *err = "not a v3/v4 PJTW (version " + std::to_string(version) + ")";
        return std::nullopt;
    }
    // Self-describing king/men marker : a wrong binary/weights pairing fails loudly
    // instead of silently mis-evaluating. Legacy files (no SELFDESC bit) load as-is.
    if ((version & V_SELFDESC_BIT) &&
        ((((version & V_KING_BIT) != 0)) != KING_AWARE_PATTERNS)) {
        if (err) *err = std::string("king-aware mismatch: this .pjtw is ")
            + (((version & V_KING_BIT) != 0) ? "KING-AWARE" : "men-only")
            + " but this binary is " + (KING_AWARE_PATTERNS ? "KING-AWARE" : "men-only")
            + " (use the matching build / (re)train with"
            + (((version & V_KING_BIT) != 0) ? "" : "out") + " --king-patterns)";
        return std::nullopt;
    }
    if (n_pat != pattern_jass::TOTAL_BUCKETS) {
        if (err) *err = "n_pat " + std::to_string(n_pat) + " != "
                      + std::to_string(pattern_jass::TOTAL_BUCKETS);
        return std::nullopt;
    }
    if (n_ext != static_cast<std::uint32_t>(NUM_EXTRAS)) {
        if (err) *err = "n_ext " + std::to_string(n_ext) + " != "
                      + std::to_string(NUM_EXTRAS);
        return std::nullopt;
    }
    const std::size_t total = 2 * (static_cast<std::size_t>(n_pat) + n_ext);
    const std::size_t lin_bytes = V3_HEADER + total * sizeof(std::int32_t);
    // FM section (v4) : uint32 fm_rank, fm_hash, fm_npat, then float32 V[...].
    std::uint32_t fm_rank = 0, fm_hash = 0, fm_npat = 0;
    std::size_t expected = lin_bytes;
    if (is_v4) {
        if (raw.size() < lin_bytes + 12) {
            if (err) *err = "v4 file too short for FM header"; return std::nullopt;
        }
        fm_rank = rd_u32(raw.data() + lin_bytes + 0);
        fm_hash = rd_u32(raw.data() + lin_bytes + 4);
        fm_npat = rd_u32(raw.data() + lin_bytes + 8);
        if (fm_npat != pattern_jass::NUM_PATTERNS) {
            if (err) *err = "fm_npat " + std::to_string(fm_npat) + " != "
                          + std::to_string(pattern_jass::NUM_PATTERNS);
            return std::nullopt;
        }
        const std::size_t n_fm =
            static_cast<std::size_t>(fm_npat) * fm_hash * fm_rank;
        expected = lin_bytes + 12 + n_fm * sizeof(float);
    }
    if (raw.size() != expected) {
        if (err) *err = "size " + std::to_string(raw.size())
                      + " != expected " + std::to_string(expected);
        return std::nullopt;
    }

    ScanWeights w;
    w.scale = scale ? scale : 1U;
    w.pat.resize(n_pat);

    const unsigned char* p = raw.data() + V3_HEADER;
    auto next = [&p]() noexcept {
        const std::int32_t v = static_cast<std::int32_t>(rd_u32(p));
        p += 4;
        return v;
    };
    // Disk order is [all mg][all eg]; interleave into pat[i].{mg,eg}. Same values.
    for (std::uint32_t i = 0; i < n_pat; ++i) w.pat[i].mg = next();
    for (std::uint32_t i = 0; i < n_pat; ++i) w.pat[i].eg = next();
    for (int e = 0; e < NUM_EXTRAS; ++e) w.ext_mg[static_cast<std::size_t>(e)] = next();
    for (int e = 0; e < NUM_EXTRAS; ++e) w.ext_eg[static_cast<std::size_t>(e)] = next();

    if (is_v4) {
        w.fm_rank = fm_rank;
        w.fm_hash = fm_hash;
        const std::size_t n_fm =
            static_cast<std::size_t>(fm_npat) * fm_hash * fm_rank;
        w.fm_v.resize(n_fm);
        // FM floats start right after the 12-byte FM header (p is currently at
        // lin_bytes after reading all linear int32s).
        const unsigned char* fp = raw.data() + lin_bytes + 12;
        std::memcpy(w.fm_v.data(), fp, n_fm * sizeof(float));
    }
    // B2 V1 — optional in-memory dense compaction (env JASS_DENSE_REMAP=1).
    // Re-index the 17M-entry pat table to keep only DISTINCT non-zero weight
    // pairs (slot 0 = {0,0}), with remap[col] → slot. Byte-identical eval ;
    // the file on disk is untouched. Diagnostic for the cache hypothesis.
    if (const char* e = std::getenv("JASS_DENSE_REMAP"); e && e[0] == '1') {
        compact_scan_weights(w);
    }
    return w;
}

// Compact the private runtime copy only; public ScanWeights loaders retain
// their original dense/remap representation for diagnostics and adapters.
ScanEvalNetwork::ScanEvalNetwork(ScanWeights w) : w_(std::move(w)) {
    if (w_.remap.empty() &&
            w_.remap8.empty() && w_.fm_rank == 0) {
        bool fit = true;
        for (auto v : w_.pat)
            if(v.mg < -32768 || v.mg > 32767 || v.eg < -32768 || v.eg > 32767) {fit=false;break;}
        if(fit) {
            w_.mtdp_pat16.reserve(w_.pat.size());
            for(auto v : w_.pat) w_.mtdp_pat16.push_back({static_cast<std::int16_t>(v.mg), static_cast<std::int16_t>(v.eg)});
            std::vector<PatPair>().swap(w_.pat);
        }
    }
}

int ScanEvalNetwork::evaluate(const Position& pos) const noexcept {
    // Patterns (sparse one-hots, base-3), recomputed from scratch. Occupancy is
    // men-only or men|kings (pat_black/pat_white) per the king-aware switch. The
    // accumulator path (evaluate_with_idx) shares everything below.
    std::array<std::uint32_t, pattern_jass::NUM_PATTERNS> idx{};
    pattern_jass::extract_all(pat_black(pos), pat_white(pos), idx);
    return evaluate_with_idx(pos, idx.data());
}

int ScanEvalNetwork::evaluate_with_idx(const Position& pos,
                                       const std::uint32_t* idx) const noexcept {
    static constexpr auto offsets = pattern_jass::pattern_offsets();
    // The 32 gather columns depend only on `idx` (no memory latency), so compute
    // them ALL first, then software-prefetch the weight lines a few patterns ahead
    // of the summation — this hides the DRAM latency of the random 17M-entry gather
    // (the eval's dominant cost). The int32 sums are accumulated in int64 (exact:
    // ≤32 terms, |Σ|<2^36) and converted once → BYTE-IDENTICAL to the double loop.
    constexpr bool kHashIsNoop =
        (pattern_jass::BUCKETS_PER_PATTERN
         == pattern_jass::POW3[pattern_jass::PATTERN_SIZE]);
    std::array<std::size_t, pattern_jass::NUM_PATTERNS> cols{};
    for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
        // Bucket hashing : reduce the base-3 index mod PATTERN_HASH. When
        // PATTERN_HASH == POW3[PATTERN_SIZE] the index is provably < the modulus
        // (base-3 PATTERN_SIZE index) → the mod is a no-op, elided at compile time.
        const std::uint32_t r =
            kHashIsNoop ? idx[i] : (idx[i] % pattern_jass::BUCKETS_PER_PATTERN);
        cols[i] = offsets[i] + r;
    }
    constexpr std::size_t PF = 4;   // prefetch distance (patterns ahead)
    std::int64_t smg = 0, seg = 0;
    if (!w_.remap8.empty()) {
        // B2 V1 palette path : uint8 remap (~17 MB, L3-friendly) → compact pat.
        // Two prefetched passes ; byte-identical (pat[remap8[col]] == old pat[col]).
        std::array<std::size_t, pattern_jass::NUM_PATTERNS> slots{};
        for (std::size_t i = 0; i < PF && i < pattern_jass::NUM_PATTERNS; ++i)
            __builtin_prefetch(&w_.remap8[cols[i]]);
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            if (i + PF < pattern_jass::NUM_PATTERNS)
                __builtin_prefetch(&w_.remap8[cols[i + PF]]);
            slots[i] = w_.remap8[cols[i]];
        }
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            const PatPair& pw = w_.pat[slots[i]];   // palette ≤256 → cache-resident
            smg += pw.mg;
            seg += pw.eg;
        }
    } else if (!w_.remap.empty()) {
        // B2 V1 dense path : two prefetched passes — resolve slots via the
        // (uint32, ~half-size) remap gather, then read the compact `pat`. Both
        // levels stay prefetchable ; result is byte-identical to the dense loop
        // (dense[remap[col]] == old pat[col]).
        std::array<std::size_t, pattern_jass::NUM_PATTERNS> slots{};
        for (std::size_t i = 0; i < PF && i < pattern_jass::NUM_PATTERNS; ++i)
            __builtin_prefetch(&w_.remap[cols[i]]);
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            if (i + PF < pattern_jass::NUM_PATTERNS)
                __builtin_prefetch(&w_.remap[cols[i + PF]]);
            slots[i] = w_.remap[cols[i]];
        }
        for (std::size_t i = 0; i < PF && i < pattern_jass::NUM_PATTERNS; ++i)
            __builtin_prefetch(&w_.pat[slots[i]]);
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            if (i + PF < pattern_jass::NUM_PATTERNS)
                __builtin_prefetch(&w_.pat[slots[i + PF]]);
            const PatPair& pw = w_.pat[slots[i]];
            smg += pw.mg;
            seg += pw.eg;
        }
    } else if (!w_.mtdp_pat16.empty()) {
        for (std::size_t i = 0; i < PF && i < pattern_jass::NUM_PATTERNS; ++i)
            __builtin_prefetch(&w_.mtdp_pat16[cols[i]]);
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            if (i + PF < pattern_jass::NUM_PATTERNS)
                __builtin_prefetch(&w_.mtdp_pat16[cols[i + PF]]);
            const PatPair16& pw = w_.mtdp_pat16[cols[i]];
            smg += pw.mg;
            seg += pw.eg;
        }
    } else {
        for (std::size_t i = 0; i < PF && i < pattern_jass::NUM_PATTERNS; ++i)
            __builtin_prefetch(&w_.pat[cols[i]]);
        for (std::size_t i = 0; i < pattern_jass::NUM_PATTERNS; ++i) {
            if (i + PF < pattern_jass::NUM_PATTERNS)
                __builtin_prefetch(&w_.pat[cols[i + PF]]);
            const PatPair& pw = w_.pat[cols[i]];   // mg+eg adjacent → 1 cache line
            smg += pw.mg;
            seg += pw.eg;
        }
    }
    double pat_mg = static_cast<double>(smg), pat_eg = static_cast<double>(seg);

    double ext_mg=0.0,ext_eg=0.0;
#if defined(JASS_SCAN_PARITY)
    if(!(pos.black_kings()|pos.white_kings())) {
        const auto bm=pos.black_men(), wm=pos.white_men();
        const int nb=popcount(bm),nw=popcount(wm);
        const auto empty=pos.empties();
        const int mb=popcount(shift_sw(bm)&empty)+popcount(shift_se(bm)&empty);
        const int mw=popcount(shift_nw(wm)&empty)+popcount(shift_ne(wm)&empty);
        const int balb=2*popcount(bm&g_emasks.left)-nb;
        const int balw=2*popcount(wm&g_emasks.left)-nw;
        const int skb=std::abs(2*sum_coords(bm,g_emasks.cbits)-9*nb);
        const int skw=std::abs(2*sum_coords(wm,g_emasks.cbits)-9*nw);
        const auto add=[&](int i,int x){
            ext_mg+=static_cast<double>(w_.ext_mg[i])*static_cast<double>(x);
            ext_eg+=static_cast<double>(w_.ext_eg[i])*static_cast<double>(x);
        };
        add(EXTRA_BLACK_MEN,nb); add(EXTRA_WHITE_MEN,nw);
        add(EXTRA_BLACK_MOB,mb); add(EXTRA_WHITE_MOB,mw);
        add(EXTRA_BLACK_BAL,balb); add(EXTRA_WHITE_BAL,balw);
        add(EXTRA_BK_SKEWABS,skb); add(EXTRA_WK_SKEWABS,skw);
    } else
#endif
    {
    // Dense extras (king PST, material, mobility, balance).
    std::array<float, NUM_EXTRAS> extras{};
    compute_extras(pos, extras);
    // The extras dot is dominated by ZEROS : the king-PST block [0..99] is a
    // one-hot with ≤ a handful of set squares (kings), so ~96 of the 120 terms
    // are w·0. Summing only the NON-ZERO terms in ASCENDING index order is
    // byte-identical (x+0.0 == x) : iterate the king squares (ascending bit →
    // ascending index, black [0..49] then white [50..99]) for the PST one-hots,
    // then the dense tail [100..NUM_EXTRAS). Skips the ~96 zero FMAs per node.
    for (Bitboard b = pos.black_kings(); b; ) {
        const std::size_t e =
            static_cast<std::size_t>(EXTRA_BK_PST_BASE + square_to_bit(pop_lsb(b)));
        ext_mg += static_cast<double>(w_.ext_mg[e]);   // extras[e] == 1
        ext_eg += static_cast<double>(w_.ext_eg[e]);
    }
    for (Bitboard b = pos.white_kings(); b; ) {
        const std::size_t e =
            static_cast<std::size_t>(EXTRA_WK_PST_BASE + square_to_bit(pop_lsb(b)));
        ext_mg += static_cast<double>(w_.ext_mg[e]);
        ext_eg += static_cast<double>(w_.ext_eg[e]);
    }
    for (std::size_t e = static_cast<std::size_t>(EXTRA_BLACK_MEN);
         e < static_cast<std::size_t>(NUM_EXTRAS); ++e) {
        const double x = static_cast<double>(extras[e]);
        ext_mg += static_cast<double>(w_.ext_mg[e]) * x;
        ext_eg += static_cast<double>(w_.ext_eg[e]) * x;
    }

    }
    // Phase interpolation : sharpenable ramp (default = legacy stage/40).
#ifdef JASS_TEMPO_STAGE
    const double wmg = tempo_wmg(pos);            // Scan's man-advancement phase
#else
    const double wmg = phase_wmg(game_stage(pos));
#endif
    const double weg = 1.0 - wmg;
    const double eval_black = wmg * (pat_mg + ext_mg) + weg * (pat_eg + ext_eg);

    // Linear eval in piece-units, plus the optional FM pairwise pattern term
    // (PJTW v4) — also in piece-units, in black-POV, using the same per-pattern
    // buckets `idx` the accumulator maintains, hashed to fm_hash slots.
    double pu_black = eval_black / static_cast<double>(w_.scale);
    if (w_.fm_rank != 0) {
        const std::uint32_t k = w_.fm_rank, H = w_.fm_hash;
        double fm = 0.0;
        // ½ Σ_f [ (Σ_p V_{p,f})² − Σ_p V_{p,f}² ], factor loop outermost.
        for (std::uint32_t f = 0; f < k; ++f) {
            double a = 0.0, bsq = 0.0;
            for (std::size_t p = 0; p < pattern_jass::NUM_PATTERNS; ++p) {
                const std::size_t slot = p * H + (idx[p] % H);
                const double v = static_cast<double>(w_.fm_v[slot * k + f]);
                a += v; bsq += v * v;
            }
            fm += a * a - bsq;
        }
        pu_black += 0.5 * fm;
    }

#if defined(JASS_DRAWISH_SCALING) && !defined(JASS_SCAN_EXACT_EVAL)
    // Drawish-material draw-scaling (Scan, Normal variant) — the one non-linear
    // term Scan has that the linear net cannot learn. When the side AHEAD has too
    // little to win and the DEFENDER has a king, shrink the score toward a draw:
    // winner ≤3 pieces → ÷8 ; else equal kings & |Δmen|≤1 → ÷2. Play-time only
    // (the trained WDL weights are unchanged). Gated; -DJASS_DRAWISH_SCALING.
    {
        const int nwm = popcount(pos.white_men()), nwk = popcount(pos.white_kings());
        const int nbm = popcount(pos.black_men()), nbk = popcount(pos.black_kings());
        const bool near_equal = (nwk == nbk) && ((nwm > nbm ? nwm - nbm : nbm - nwm) <= 1);
        if (pu_black > 0.0 && nwk != 0) {            // black ahead, white (loser) has a king
            if (nbm + nbk <= 3)  pu_black *= 0.125;
            else if (near_equal) pu_black *= 0.5;
        } else if (pu_black < 0.0 && nbk != 0) {     // white ahead, black (loser) has a king
            if (nwm + nwk <= 3)  pu_black *= 0.125;
            else if (near_equal) pu_black *= 0.5;
        }
    }
#endif

    const double cp_black = pu_black * 100.0;
#ifdef JASS_SCAN_EXACT_EVAL
    // Scan first rounds its WHITE-POV blended score with floor(x + 0.5),
    // then applies the integer drawish-material division, and only afterwards
    // flips to side-to-move POV.  Reproduce that order exactly for the frozen
    // raw-weight diagnostic.  (Normal PJTW builds retain the historical
    // truncating black-POV path below.)
    int scan_white = static_cast<int>(std::floor(-cp_black + 0.5));
#ifdef JASS_DRAWISH_SCALING
    {
        const int nwm = popcount(pos.white_men()), nwk = popcount(pos.white_kings());
        const int nbm = popcount(pos.black_men()), nbk = popcount(pos.black_kings());
        if (scan_white > 0 && nbk != 0) {
            if (nwm + nwk <= 3) {
                scan_white /= 8;
            } else if (nwk == nbk && std::abs(nwm - nbm) <= 1) {
                scan_white /= 2;
            }
        } else if (scan_white < 0 && nwk != 0) {
            if (nbm + nbk <= 3) {
                scan_white /= 8;
            } else if (nwk == nbk && std::abs(nwm - nbm) <= 1) {
                scan_white /= 2;
            }
        }
    }
#endif
    const int scan_stm =
        (pos.side_to_move() == Color::White) ? scan_white : -scan_white;
    if (scan_stm >  20000) return  20000;
    if (scan_stm < -20000) return -20000;
    return scan_stm;
#else
    const double cp_stm   = (pos.side_to_move() == Color::Black) ? cp_black : -cp_black;

    if (cp_stm >  20000.0) return  20000;
    if (cp_stm < -20000.0) return -20000;
    return static_cast<int>(cp_stm);
#endif
}

std::unique_ptr<ScanEvalNetwork> load_scan_eval_network(const std::string& path,
                                                        std::string* err) {
    auto w = load_scan_weights(path, err);
    if (!w) return nullptr;
    return std::make_unique<ScanEvalNetwork>(std::move(*w));
}

}  // namespace jass::scan_eval

namespace jass {

std::unique_ptr<INetwork> load_eval_network(const std::string& path,
                                            std::string* err) {
    // Peek the version word (offset 4) to dispatch v3 vs v1/v2.
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return nullptr; }
    unsigned char hdr[8];
    f.read(reinterpret_cast<char*>(hdr), 8);
    if (!f) { if (err) *err = "cannot read header of " + path; return nullptr; }
    const std::uint32_t version =
          static_cast<std::uint32_t>(hdr[4])
        | (static_cast<std::uint32_t>(hdr[5]) <<  8)
        | (static_cast<std::uint32_t>(hdr[6]) << 16)
        | (static_cast<std::uint32_t>(hdr[7]) << 24);
    f.close();

    const std::uint32_t base_ver = version & scan_eval::V_VERMASK;  // strip self-desc/king bits
    if (base_ver == scan_eval::V3_VERSION || base_ver == scan_eval::V4_VERSION) {
        return scan_eval::load_scan_eval_network(path, err);
    }
    return load_pattern_jass_network(path, err);
}

}  // namespace jass
