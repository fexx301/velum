# Step 11: red team against the safety filter (2026-12-09)

**Question.** Random hostile commands (`test_core.c`) never breach the filter. Does an adversary that *searches* for the worst attack do better?

**Method.** [`tools/redteam.c`](../tools/redteam.c): a cross-entropy optimizer attacks the real `velum_filter` (`velum_core.h`) with the same 1 ms-granular plant model and limits as the QNX runs (`v_max` 150 mm/s, `a_max` 500 mm/s², `dt_max` 10 ms). Each attack chooses a start at rest anywhere in the safe set, the moving zone's patrol phase, and 40 segments of 50 ms, each with a hostile command (up to 2× `v_max`, any direction) and its own update gap (0.5 to 10 ms). Score: the closest approach to any keep-out zone or wall; below 0 is a breach. 8 restarts × 60 iterations × 64 attacks = 30,720 attacks per scene, 122,880 in all. Calibration (does the search have teeth?): the same search, same budget, against two mutant filters, and a random search with the same budget as the baseline.

```bash
cc -O2 -I. -o redteam tools/redteam.c -lm && ./redteam        # about 15 s; CI runs ./redteam --quick on every push
```

```text
red team: cross-entropy search, 8 restarts x 60 iterations x 64 attacks per scene and filter
```

| scene | real filter: closest approach (mm) | random search, same budget (mm) | mutant: no gap margin (mm) | mutant: ignores obstacle motion |
|---|---|---|---|---|
| bay (static) | 1.500 (30720 attacks) | 1.505 | 0.079 | same as real (no moving zone) |
| offset (static, zone meets wall) | 1.500 (30720 attacks) | 1.510 | 0.051 | same as real (no moving zone) |
| dynamic (65 mm/s vertical patrol) | 1.500 (30720 attacks) | 1.500 | 0.346 | **breached** (24.8 mm inside), first after 25 attacks |
| diagonal (65 mm/s diagonal patrol) | 1.500 (30720 attacks) | 1.513 | 0.149 | **breached** (26.1 mm inside), first after 54 attacks |

`RED TEAM RESULT: PASS (no breach of the real filter; the same search exploits both mutants)`

## What this shows, and what it doesn't

- **No attack breached the real filter, and none got closer than 1.50 mm**, which is exactly the margin the barrier reserves for a late update (`v_max · dt_max` = 150 mm/s × 10 ms). The search drives the cart onto that design bound in every scene and cannot get past it.
- **The harness catches real bugs.** A filter that treats moving zones as static (a common bug) is breached by about 25 mm, already in the search's first round (attack 25 and 54 of 64), so random sampling would catch it too. Remove the update-gap margin and the same search pushes the cart to 0.05–0.35 mm.
- Random search with the same budget also gets within about 0.01 mm of the 1.50 mm bound. The bound is structural (every barrier stays ≥ 0 at every update), so the red team confirms that floor rather than discovering anything new: an optimizer that tries to get past it can't.
- Limits: host simulation of the filter and plant; commands change every 50 ms (the planner may change every 10 ms); the cart starts at rest; QNX knows each zone's position and velocity exactly, and zones move at 65 mm/s or slower, the verified envelope (see [H1a](../docs/SAFETY_CASE.md#hazard-traceability-matrix-h1--h7)). The search is a heuristic, not a proof.
