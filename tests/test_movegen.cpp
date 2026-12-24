// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 Jean-François Collin
//
// Functional tests for `generate_legal_moves` and a perft validator. The
// hand-crafted scenarios cover the trickiest FMJD rules:
//   - mandatory capture
//   - majority-capture rule (longest chain wins)
//   - men capturing in all four directions (including backwards)
//   - kings landing on any empty square past the captured piece
//   - promotion only when the final landing square is on the promotion row
//   - a man passing through the promotion row mid-chain stays a man

#include "test_framework.hpp"

#include "bitboard.hpp"
#include "board.hpp"
#include "movegen.hpp"
#include "position.hpp"
#include "types.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>

using namespace jass;

namespace {

// Convenience: parse a FEN that we know is valid in our hand-crafted tests.
Position parse(std::string_view fen) {
    auto p = Position::from_fen(fen);
    JASS_CHECK(p.has_value());
    return p.value_or(Position{});
}

bool contains_capture(const MoveList& ml, Square from, Square to,
                      std::initializer_list<Square> caps) {
    for (const auto& m : ml) {
        if (m.from != from || m.to != to) continue;
        if (m.num_captures != caps.size()) continue;
        bool ok = true;
        for (Square c : caps) {
            if (!test(m.captured, c)) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

// -----------------------------------------------------------------------------
// Quiet generation
// -----------------------------------------------------------------------------
void test_quiet_start_position() {
    const Position p = Position::start_position();
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(9));
    for (const auto& m : ml) {
        JASS_CHECK(m.is_quiet());
        JASS_CHECK(!m.promotes);
    }
}

void test_quiet_king_slide() {
    // White king alone in the centre; a lonely black king far away keeps the
    // FEN shape valid and avoids any capture interaction.
    const Position p = parse("W:WK28:BK1");
    MoveList ml;
    generate_legal_moves(p, ml);
    // Diagonals from 28: 4 (NW) + 5 (NE) + 4 (SW) + 4 (SE) = 17.
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(17));
    for (const auto& m : ml) {
        JASS_CHECK(m.is_quiet());
        JASS_CHECK_EQ(m.from, static_cast<Square>(28));
    }
}

// -----------------------------------------------------------------------------
// Captures — men
// -----------------------------------------------------------------------------
void test_man_captures_forward() {
    const Position p = parse("W:W28:B22");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
    JASS_CHECK(contains_capture(ml, 28, 17, {22}));
    JASS_CHECK(!ml[0].promotes);
}

void test_man_captures_backward() {
    // White man at 22 has only quiet moves forward (NW/NE) but a black man on
    // 28 sits on its SE diagonal — so a *backward* capture is mandatory.
    const Position p = parse("W:W22:B28");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
    JASS_CHECK(contains_capture(ml, 22, 33, {28}));
}

void test_majority_capture_rule() {
    // From 28, white can either:
    //   - capture 22 only (lands at 17, no continuation), 1 capture
    //   - capture 23 then 14 (lands at 10),               2 captures
    // Only the 2-capture chain is legal under FMJD rules.
    const Position p = parse("W:W28:B22,23,14");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
    JASS_CHECK(contains_capture(ml, 28, 10, {23, 14}));
}

void test_man_through_promotion_no_promote() {
    // 11 captures 7 → lands at 2 (row 0, the promotion row), then captures 8
    // → lands at 13 (row 2). Final square is *not* the promotion row, so the
    // man does NOT promote, despite touching row 0 mid-chain.
    const Position p = parse("W:W11:B7,8");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
    JASS_CHECK(contains_capture(ml, 11, 13, {7, 8}));
    JASS_CHECK(!ml[0].promotes);

    const Position next = p.after(ml[0]);
    JASS_CHECK(next.piece_at(13) == Piece::WhiteMan);
    JASS_CHECK(next.piece_at(7)  == Piece::None);
    JASS_CHECK(next.piece_at(8)  == Piece::None);
    JASS_CHECK(next.side_to_move() == Color::Black);
}

void test_man_promotes_at_end_of_capture() {
    // 11 captures 7 → lands at 2 (row 0). Chain ends there → man promotes.
    const Position p = parse("W:W11:B7");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
    JASS_CHECK(contains_capture(ml, 11, 2, {7}));
    JASS_CHECK(ml[0].promotes);

    const Position next = p.after(ml[0]);
    JASS_CHECK(next.piece_at(2) == Piece::WhiteKing);
    JASS_CHECK(next.piece_at(7) == Piece::None);
}

// -----------------------------------------------------------------------------
// Captures — kings
// -----------------------------------------------------------------------------
void test_existing_king_capture_to_promotion_rank() {
    // A king ending a capture on its own promotion rank remains a king,
    // but no new promotion takes place (important for search and labels).
    for (const auto& fen : {"B:W41:BK19", "W:WK32:B10"}) {
        const Position p = parse(fen);
        MoveList ml;
        generate_legal_moves(p, ml);
        JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));
        if (ml.size() != 1) continue;
        const bool black = p.side_to_move() == Color::Black;
        JASS_CHECK(contains_capture(ml, black ? 19 : 32, black ? 46 : 5,
                                    {static_cast<Square>(black ? 41 : 10)}));
        JASS_CHECK(!ml[0].promotes);
        const auto next = p.after(ml[0]);
        JASS_CHECK(next.piece_at(black ? 46 : 5) ==
                   (black ? Piece::BlackKing : Piece::WhiteKing));
    }
}

void test_king_capture_multiple_landings() {
    // White king at 33, black man at 28 on the NW diagonal. The king may
    // land on any empty square strictly past the captured piece — i.e. one
    // of {22, 17, 11, 6} — which yields four distinct legal moves of length
    // one capture each.
    const Position p = parse("W:WK33:B28");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(4));

    int found = 0;
    for (Square land : {Square{22}, Square{17}, Square{11}, Square{6}}) {
        for (const auto& m : ml) {
            if (m.from == 33 && m.to == land &&
                m.num_captures == 1 && test(m.captured, Square{28})) {
                ++found;
            }
        }
    }
    JASS_CHECK_EQ(found, 4);
}

void test_king_equivalent_capture_paths_are_deduplicated() {
    // Three geometrical routes produce the same semantic move
    // 2x35 capturing {8,30}. FMJD/Scan expose that move once.
    const Position p = parse("W:W40,43,K2:B8,18,29,30");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(9));

    int duplicate_class = 0;
    for (const auto& m : ml) {
        if (m.from == 2 && m.to == 35 && m.num_captures == 2
            && test(m.captured, Square{8})
            && test(m.captured, Square{30})) {
            ++duplicate_class;
        }
    }
    JASS_CHECK_EQ(duplicate_class, 1);
}

// -----------------------------------------------------------------------------
// Position::after — sanity checks against captures
// -----------------------------------------------------------------------------
void test_after_clears_captures_and_flips_stm() {
    const Position p = parse("W:W28:B22,23,14");
    MoveList ml;
    generate_legal_moves(p, ml);
    JASS_CHECK_EQ(ml.size(), static_cast<std::size_t>(1));

    const Position q = p.after(ml[0]);
    JASS_CHECK(q.piece_at(28) == Piece::None);
    JASS_CHECK(q.piece_at(23) == Piece::None);
    JASS_CHECK(q.piece_at(14) == Piece::None);
    JASS_CHECK(q.piece_at(22) == Piece::BlackMan);  // not part of the chain
    JASS_CHECK(q.piece_at(10) == Piece::WhiteMan);
    JASS_CHECK(q.side_to_move() == Color::Black);
}

void test_composed_halfmove_clock_hash_alias() {
    // Fixed synthetic witness: see TT_CLOCK_SYNTHETIC_ALIAS_WITNESS_V1_20261128.
    // Only apply moves emitted by the legal generator, and stop on any mismatch.
    auto replay = [](Position& position, const Square (&route)[4][2]) {
        for (const auto& step : route) {
            MoveList moves;
            generate_legal_moves(position, moves);
            const Move* selected = nullptr;
            int matches = 0;
            for (const auto& move : moves) {
                if (move.from == step[0] && move.to == step[1]) {
                    selected = &move;
                    ++matches;
                }
            }
            JASS_CHECK_EQ(matches, 1);
            if (matches != 1) return false;
            JASS_CHECK(selected->is_quiet());
            JASS_CHECK(!selected->promotes);
            if (!selected->is_quiet() || selected->promotes) return false;
            position = position.after(*selected);
        }
        return true;
    };

    const Square route_a[4][2] = {{42, 37}, {9, 13}, {50, 45}, {1, 6}};
    const Square route_b[4][2] = {{50, 45}, {1, 6}, {42, 37}, {9, 13}};
    Position a = parse("W:W42,K50:B9,K1");
    Position b = parse("W:W42,K50:B9,K1");
    JASS_CHECK_EQ(a.halfmove_clock(), 0);
    JASS_CHECK_EQ(b.halfmove_clock(), 0);
    const bool a_complete = replay(a, route_a);
    const bool b_complete = replay(b, route_b);
    if (!a_complete || !b_complete) return;

    const Position expected = parse("W:W37,K45:B13,K6");
    JASS_CHECK(a == expected);
    JASS_CHECK(b == expected);
    JASS_CHECK(a == b);
    JASS_CHECK_EQ(a.hash(), b.hash());
    JASS_CHECK_EQ(a.halfmove_clock(), 2);
    JASS_CHECK_EQ(b.halfmove_clock(), 0);
    JASS_CHECK(a.halfmove_clock() != b.halfmove_clock());
}

// -----------------------------------------------------------------------------
// Perft
// -----------------------------------------------------------------------------
std::uint64_t perft(const Position& pos, int depth) {
    if (depth == 0) return 1;
    MoveList ml;
    generate_legal_moves(pos, ml);
    if (depth == 1) return ml.size();
    std::uint64_t total = 0;
    for (const auto& m : ml) {
        total += perft(pos.after(m), depth - 1);
    }
    return total;
}

// Validate the SIMD-batched reach_all_dirs against the canonical
// neighbour()-per-bit implementation on randomized bitboards.
void test_reach_all_dirs_matches_canonical() {
    auto canonical = [](Bitboard bb) -> Bitboard {
        Bitboard out = 0;
        Bitboard b = bb;
        while (b) {
            const Square s = pop_lsb(b);
            for (Dir d : ALL_DIRS) {
                const Square n = neighbour(s, d);
                if (n != NO_SQUARE) set(out, n);
            }
        }
        return out;
    };

    // Single-bit positions : every square in turn.
    for (int bit = 0; bit < NUM_SQUARES; ++bit) {
        const Bitboard bb = (Bitboard{1} << bit);
        JASS_CHECK_EQ(reach_all_dirs(bb), canonical(bb));
    }
    // Empty + full.
    JASS_CHECK_EQ(reach_all_dirs(EMPTY_BB), canonical(EMPTY_BB));
    JASS_CHECK_EQ(reach_all_dirs(FULL_BB),  canonical(FULL_BB));

    // A handful of randomized bitboards (LFSR-ish to be deterministic).
    Bitboard seed = 0x123456789ABCDEFULL;
    for (int trial = 0; trial < 64; ++trial) {
        seed ^= (seed << 13);
        seed ^= (seed >> 7);
        seed ^= (seed << 17);
        const Bitboard bb = seed & FULL_BB;
        JASS_CHECK_EQ(reach_all_dirs(bb), canonical(bb));
    }
}

void test_perft_start() {
    const Position p = Position::start_position();
    // FMJD international draughts perft from the standard initial position.
    // The depths 1..5 values are well-known and stable.
    JASS_CHECK_EQ(perft(p, 1), static_cast<std::uint64_t>(9));
    JASS_CHECK_EQ(perft(p, 2), static_cast<std::uint64_t>(81));
    JASS_CHECK_EQ(perft(p, 3), static_cast<std::uint64_t>(658));
    JASS_CHECK_EQ(perft(p, 4), static_cast<std::uint64_t>(4265));
    JASS_CHECK_EQ(perft(p, 5), static_cast<std::uint64_t>(27117));
}

}  // namespace

void run_movegen_tests() {
    test_quiet_start_position();
    test_quiet_king_slide();
    test_man_captures_forward();
    test_man_captures_backward();
    test_majority_capture_rule();
    test_man_through_promotion_no_promote();
    test_man_promotes_at_end_of_capture();
    test_king_capture_multiple_landings();
    test_existing_king_capture_to_promotion_rank();
    test_king_equivalent_capture_paths_are_deduplicated();
    test_after_clears_captures_and_flips_stm();
    test_composed_halfmove_clock_hash_alias();
    test_reach_all_dirs_matches_canonical();
    test_perft_start();
}
