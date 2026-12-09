# Step 11: does the planner network use QNX's feedback? (ablation, 2026-12-09)

**Question.** The planner network takes QNX's last reply as 4 of its 11 inputs: the refusal flag, the barrier margin `h`, and the outward normal `(nx, ny)` (`velum_policy.h`, `vp_features`). Does it rely on them, or only have them?

**Method.** Train the network twice with the same procedure, seed and data pipeline (`train_policy.c`: DAgger through the real `velum_filter`, same expert labels). The only difference: with `--blind`, those four inputs are zeroed in training and at run time (`sim_blind_feedback` in `velum_sim.h`). The expert that labels the data still sees them. The network still gets the cart's true position and velocity from QNX, so it can infer part of a correction from how the cart actually moved. Repeated for four training seeds.

```bash
cc -O2 -o train_policy train_policy.c -lm
./train_policy /tmp/sighted.h          # feedback visible (writes weights to a scratch path; the shipped header is untouched)
./train_policy --blind                 # feedback hidden (writes no weights)
VELUM_SEED=1 ./train_policy /tmp/s1.h; VELUM_SEED=1 ./train_policy --blind   # and seeds 2, 3
```

## 200 held-out random scenes (same scenes for every network)

| training seed | refusals, feedback visible | refusals, feedback hidden | ratio | mean time, visible → hidden | reached, visible / hidden |
|---|---|---|---|---|---|
| default | 3.65% of commands | 19.43% | 5.3× | 11.95 → 12.90 s | 198 / 195 |
| 1 | 7.87% | 22.38% | 2.8× | 12.78 → 13.04 s | 191 / 196 |
| 2 | 8.08% | 20.10% | 2.5× | 11.80 → 13.62 s | 194 / 194 |
| 3 | 7.91% | 20.09% | 2.5× | 11.86 → 12.69 s | 195 / 195 |

For reference, on the same scenes: the expert rule 0.30% (200/200, 12.02 s); a planner that ignores QNX's replies and drives straight at the goal 24.34% (196/200, 12.69 s). The shipped network (`velum_policy_weights.h`, trained before the brake-first change) measures 2.33% (198/200, 11.92 s) on the current filter.

## Benchmark maps, default seed (bench.c's 50 starts per map + the exact head-on start)

| map | feedback visible: reached, time, refusals/run | feedback hidden: reached, time, refusals/run | head-on, visible / hidden |
|---|---|---|---|
| open | 50/50, 12.14 s, 0.0 | 50/50, 13.11 s, 55.0 | reached 12.1 s / reached 13.2 s |
| bay | 50/50, 12.99 s, 1.6 | 50/50, 13.13 s, 8.8 | reached 13.3 s / reached 13.3 s |
| narrow | 50/50, 12.16 s, 1.1 | 50/50, 14.22 s, 229.0 | reached 12.1 s / reached 13.5 s |
| offset (tight pass) | 50/50, 12.73 s, 2.7 | 50/50, 14.82 s, 393.1 | reached 12.7 s / reached 14.6 s |
| blocked | holds, 5,336 | holds, 5,507 | held / held |

## What this shows, and what it doesn't

- **The network relies on QNX's feedback.** Hidden, it is refused 2.5–5.3× as often on every seed (about 20% of commands, close to the 24% of a planner that ignores QNX entirely) and is slower on every seed. On the tight pass (default seed) it goes from 2.7 to 393 refusals per run and from 12.73 s to 14.82 s.
- **It does not stop reaching the bay.** Arrivals are about the same either way (one seed is better hidden), and the hidden network still reaches the bay head-on: from its own velocity it can infer that it is being deflected. What the explicit feedback buys is fewer fights with the gate and faster runs, not arrival.
- Safety is unchanged in both: QNX catches every refused command (min clearance 1.5 mm, no zone entered).
- Host simulation only, four training seeds, one network size. The seed-to-seed spread of the sighted network (3.65–8.08%) is larger than the shipped network's 2.33%; the gap to the hidden network is larger still.
