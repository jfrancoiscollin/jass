# TT half-move-clock alias synthetic probe V1 — preregistration

Date: 28 November 2026
Status: frozen, synthetic engineering diagnostic only.

## Question

Can a real engine-generated exact transposition-table entry, obtained for a
position at a low half-move clock, be reused by the same board at a near-draw
clock and change the fixed-depth search result?

The hypothesis is motivated by `zobrist_hash` representing board and
side-to-move while `Position::halfmove_clock()` is not part of the TT key.
`negamax` checks an already-reached 50-ply draw before probing TT, but a
position at ply 49 can still consume an exact entry whose descendants were
searched without an imminent 50-ply draw.

## Fixed procedure

1. Use only the fixed composed FEN `W:WK50:BK1-10` (11 kings, outside the
   internal bitbase), its first move from `generate_legal_moves`, and no model.
2. Require that first move to be quiet and non-promoting; otherwise report
   or if its origin is not square 50, report `FIXTURE_INVALID` and stop without
   substituting a move or position. The fixed placement keeps the lone white
   king far from the black-king cluster, so the selected move is reversible.
3. Let `child_low = start.after(first_move)` (clock 1). Create one fresh TT and
   call ordinary `search(child_low)` with depth 1, one thread, no node/time cap,
   and no NNUE. This must generate the table entry through normal search; do
   not call `TT::store`.
4. Create `root_high` by copying the fixed start position and setting its clock
   to 48. Replay the same first move to obtain `child_high` (clock 49). Confirm
   identical `zobrist_hash(child_low, child_high)` and an exact depth-at-least-1
   entry for that key in the warm TT.
5. Search `root_high` to depth 2 using (a) the warm TT and (b) a fresh cold TT,
   with identical limits and default search parameters. Record score, best
   move, completed depth, nodes, and TT hits. Do not change limits, fixture,
   ordering, or code in response to the output.
6. Before any search call, fail closed if an external EGDB is configured or
   available. The fixed 11-piece fixture must never consult an external DB.

Directly setting the copied root clock to 48 is a synthetic boundary injection,
not a replayed 48-ply history. This probe does not establish reachability of
this exact state, prevalence, user-visible loss, or an evaluation/search gain.
It does not access training/evaluation data, models, R2, or remote compute.

## Outcome mapping

- `SYNTHETIC_CLOCK_ALIAS_EFFECT_OBSERVED_V1`: all fixture and identity checks
  pass and warm/cold score or best move differs.
- `SYNTHETIC_CLOCK_ALIAS_NO_EFFECT_OBSERVED_V1`: all checks pass and score and
  best move agree; cache/node counters remain descriptive only.
- `SYNTHETIC_CLOCK_ALIAS_PROBE_INCONCLUSIVE_V1`: cache entry, hash identity,
  or completed-depth requirements fail, or the external-DB guard prevents
  execution.

Any observed difference is confined to this fixed synthetic probe. No result
authorizes a production change, candidate admission, strength claim, data
access, compute, bake, promotion, or scale-up. Any follow-up fix or broader
causal experiment needs a separate review/version.
