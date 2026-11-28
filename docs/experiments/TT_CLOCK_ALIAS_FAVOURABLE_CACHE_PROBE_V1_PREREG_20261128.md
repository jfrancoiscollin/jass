# TT clock-alias favorable-cache probe V1 — preregistration

Date: 28 November 2026

Status: frozen synthetic mechanism probe; it does not reopen the completed V1
probe or any prior campaign gate.

## Motivation and hypothesis

The completed [`TT half-move-clock alias probe V1`](TT_HALF_MOVE_CLOCK_ALIAS_SYNTHETIC_PROBE_V1_RESULTS_20261128.md)
proved actual exact-entry reuse but no decision change on one unfavorable-to-root
fixture: warm and cold both returned draw. This follow-up tests a distinct,
directional prediction: if the cached low-clock child evaluation favors the
root side, the root may select that stale non-draw score over the cold search's
imminent 50-ply draw.

The test remains synthetic. Its root clock is injected directly; it makes no
claim that the exact 48-ply history is reachable or common.

## Fixed procedure

1. Use only `W:WK1-10:BK50` (11 kings, outside the internal 1-vs-1/2-vs-1/
   3-vs-1 bitbases), no model, one thread, default parameters, and one fixed
   move from the first element of `generate_legal_moves`.
2. Before searching, fail closed if either EGDB path is configured or an
   external full/MTC EGDB is available. Do not read any database.
3. Require a non-empty root move list, a quiet first move, at least one legal
   move in every root child, and no captures in any such reply list. Otherwise
   report `SYNTHETIC_FIXTURE_INVALID_V1` and stop without substituting a
   position or move. The kings are expected to keep all first-ply transitions
   reversible.
4. From the low-clock root, apply that fixed move to get clock 1. Run ordinary
   depth-1 `search` with a fresh TT, and verify the engine produced an Exact
   depth-at-least-1 entry at that child hash. Never inject an entry with
   `TT::store`.
5. Copy the root, set its clock to 48, and apply the same move. Verify child
   clock 49 and identical child Zobrist hash. Search this high-clock root to
   completed depth 2 once with the warm table and once with a fresh cold table.
   Limits, move ordering, and all inputs are identical otherwise.
6. Record score, best move, completed depth, nodes, and TT hits. Do not change
   position, move, depth, ordering, or assertions in response to the output.

## Outcome mapping

- `SYNTHETIC_FAVOURABLE_CLOCK_ALIAS_EFFECT_OBSERVED_V1`: identity, fixture,
  exact-entry, and completed-depth checks pass; warm and cold score or best
  move differs.
- `SYNTHETIC_FAVOURABLE_CLOCK_ALIAS_NO_EFFECT_OBSERVED_V1`: those checks pass
  and both score and best move agree. Node/TT counters are descriptive only.
- `SYNTHETIC_FAVOURABLE_CLOCK_ALIAS_INCONCLUSIVE_V1`: external-DB guard,
  fixture, identity, entry, or completed-depth checks fail.

Even a difference would only establish a mechanism on this injected fixture.
It would not establish production strength, calibration, runtime benefit,
reachable-history frequency, a candidate, or a promotion criterion. No search
or production behavior, evaluation, training/evaluation data, DB, R2, remote
compute, or alpha is changed or used. Any source fix or broader evaluation
requires a separate review and fresh identity/protocol gates.
