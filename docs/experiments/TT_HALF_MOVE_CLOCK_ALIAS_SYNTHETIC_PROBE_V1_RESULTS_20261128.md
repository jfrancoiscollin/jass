# TT half-move-clock alias synthetic probe V1 — results

Date: 28 November 2026  
Preregistration: [`TT_HALF_MOVE_CLOCK_ALIAS_SYNTHETIC_PROBE_V1_PREREG_20261128.md`](TT_HALF_MOVE_CLOCK_ALIAS_SYNTHETIC_PROBE_V1_PREREG_20261128.md)  
Verdict: **`SYNTHETIC_CLOCK_ALIAS_NO_EFFECT_OBSERVED_V1`**

## Fixed probe

The probe used only the preregistered composed position `W:WK50:BK1-10`,
without NNUE. A depth-1 ordinary search generated the exact TT entry at clock
1; the comparison used the same board/hash at injected clock 49 and depth 2.
The external-EGDB guard did not skip the test.

```text
warm score / move / completed depth = 0 / 50-45 / 2
cold score / move / completed depth = 0 / 50-45 / 2
warm nodes / TT hits                = 78 / 2
cold nodes / TT hits                = 81 / 0
```

The terminal mapping was fixed in advance: score and move agreed, so this
fixture did **not** show a decision change. The warm table was in fact reused;
the three-node difference is recorded descriptively and is not a runtime claim.

## Validation and limits

On PR head `8f81da494cff1bbb0fac1af8298272a097f23c7e` (CI merge checkout
`5f38b5b8c699a660c2484ca966488b3af6fc5dd4`), GitHub build run `46155817289`
passed native build/tests (27,759 assertions), WASM build, and Python checks;
technical-incident-register run `46155817334` passed. The native log emitted
the fixed-probe line above. No local C++/CMake toolchain was available.

The clock-48 root was directly injected; no legal 48-ply history was replayed.
This single composed fixture does not establish reachability, error prevalence,
strength/calibration change, or that adding the clock to production TT keys is
warranted. No search code, evaluation, model, dataset, DB, R2, or remote
compute was changed or used. P4 V1 remains closed at
`P4_INTERNAL_ROOT_ROLLOUT_FEASIBILITY_NOT_ESTABLISHED_V1`; the identity gate
remains `IDENTITY_PROJECTION_COVERAGE_NOT_ESTABLISHED_V1`; CURRICULUM remains
champion and alpha 0.0125 remains preserved.
