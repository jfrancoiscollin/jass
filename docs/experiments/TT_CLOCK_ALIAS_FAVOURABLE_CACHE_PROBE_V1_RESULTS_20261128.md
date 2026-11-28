# TT clock-alias favorable-cache probe V1 — results

Date: 28 November 2026

Preregistration: [`TT_CLOCK_ALIAS_FAVOURABLE_CACHE_PROBE_V1_PREREG_20261128.md`](TT_CLOCK_ALIAS_FAVOURABLE_CACHE_PROBE_V1_PREREG_20261128.md)

Verdict: **`SYNTHETIC_FAVOURABLE_CLOCK_ALIAS_INCONCLUSIVE_V1`** — fixed fixture
invalid by static legality review.

## Finding

The preregistered position `W:WK1-10:BK50` does not meet its no-capture
prerequisite. White has the quiet move `6-11`; afterward Black has the
compulsory capture `50x6`, jumping the white king on 11 and landing on the
vacated square 6. This is independent of which root move is chosen as the
first element, because the preregistered condition checks all root children.

The fail-closed fixture guard therefore terminates before seeding the
transposition table. No search/test run was made, no result score was read,
and no replacement position or relaxed condition was selected. This is a
fixture-design failure only, not evidence for or against TT score contamination
or search quality.

## Limits

No source/search/evaluation change, dataset, model, DB, R2, remote compute,
cohort, or alpha was used. P4 V1 remains closed at
`P4_INTERNAL_ROOT_ROLLOUT_FEASIBILITY_NOT_ESTABLISHED_V1`; the data identity
gate remains `IDENTITY_PROJECTION_COVERAGE_NOT_ESTABLISHED_V1`; CURRICULUM
remains champion and the 0.0125 alpha remains preserved. Any follow-up needs a
separate preregistration and a non-outcome-based fixture validity rule before
execution.
