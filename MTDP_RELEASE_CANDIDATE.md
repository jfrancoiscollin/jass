# MTDP cumulative runtime release candidate — 2026-12-24

This is a staging-only candidate against `03c0c0b1532d08d2a262aeb240332c11f6e053d6` (develop at preparation time). No model weights, training recipe, search parameters or production target are changed. The candidate is the ALL+D_K cumulative exact runtime optimization; its packed representation is now private to `ScanEvalNetwork`, preserving the public `load_scan_weights` and the palette/diagnostic contracts used by other consumers. R1/R2 are explicitly enabled in the engine's CMake search translation unit. D_COL and all experimental search/learning changes are excluded.

## Evidence

- 400 games at nominal 100 ms: +28.73 Elo, paired bootstrap 95% CI [+4.34,+52.51], 158 W / 117 D / 125 L; +32.77% nodes/s.
- Independent confirmation, 366/400 games at nominal 200 ms: +43.90 Elo, paired bootstrap 95% CI [+20.91,+67.28], 167 W / 78 D / 121 L; +33.64% nodes/s. The run is interrupted by SIGILL in BOTH pinned binaries on a different CPU (AVX-VNNI missing). The results are interim; do not combine games from different builds or CPUs as one trial.
- Same authenticated CURRICULUM raw weights SHA-256 `319d174f4b548b1655aad4bb30d4c6dc86c08dd715c9c23f8b19ba1937dc0be1`; no weights in the commit.
- Full evidence: https://github.com/jfrancoiscollin/dilf/tree/research/mtdp-2026-12-23/research/mtdp/experiments/2026-12-23

## Required release gates (not asserted as passed)

1. Clean native and WASM build and existing unit/contract tests; test private 16-bit layout including overflow fallback and public loader compatibility. Portable distribution builds must disable `JASS_NATIVE` and select supported SIMD features. Do not copy native binaries between CPUs.
2. Fixed-node parity against both original baseline and validated cumulative candidate, all scores/coups/PV/nodes/trace and exact weight SHA; perft and HUB/front-end smoke tests. Compare throughput on the same core and hardware, not against timing on the previous host.
3. Deadline overshoots in both earlier engines require a separate symmetric clock-control evaluation, replaying actual worst positions with full history. Earlier results are nominal cadence, not strict clocks. Any changes to time management must be independently tested; do not silently include them in the Elo claim.
4. Check the actual production runtime, model and feature flags, including native/WASM consumer, confirm deployment target and retain the prior version for immediate rollback. No silent production deployment, champion weight swap, training, or chargeable compute.
