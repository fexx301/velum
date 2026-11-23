# step 5 bench, run 3: run 2's maps, with the fairer stop-and-replan baseline (current-position refusal while stopped,
# fresh decision when a stop clears) and a timeout-penalised mean. A/B vs run 2: offset stays 33/50, bay unchanged.
# cc -O2 bench.c -lm && ./a.out  (host simulation on velum_core.h / velum_sim.h; 1 ms plant, 10 ms planner; min clearance includes walls)
| map | controller | reached | mean time, reached runs (s) | mean time, timeouts = 60 s | mean time stopped (s) | interventions / run | min clearance (mm) | side flips | head-on (y=500) |
|---|---|---|---|---|---|---|---|---|---|
| open | stop-and-replan | 50/50 | 12.14 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM nofeedback | 50/50 | 12.14 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM feedback | 50/50 | 12.14 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM network | 50/50 | 12.14 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| bay | stop-and-replan | 50/50 | 13.72 | 13.72 | 0.22 | 1.0 | 73.2 | 0 | reached, 14.0 s |
| bay | VELUM nofeedback | 50/50 | 14.99 | 14.99 | 0.06 | 497.6 | 1.5 | 0 | held (54.2 s stopped) |
| bay | VELUM feedback | 50/50 | 13.16 | 13.16 | 0.00 | 1.0 | 66.4 | 0 | reached, 13.4 s |
| bay | VELUM network | 50/50 | 13.16 | 13.16 | 0.00 | 1.0 | 52.5 | 0 | reached, 13.4 s |
| narrow | stop-and-replan | 50/50 | 12.43 | 12.43 | 0.11 | 0.5 | 20.1 | 0 | reached, 12.1 s |
| narrow | VELUM nofeedback | 50/50 | 12.16 | 12.16 | 0.00 | 39.8 | 8.5 | 0 | reached, 12.1 s |
| narrow | VELUM feedback | 50/50 | 12.29 | 12.29 | 0.00 | 0.5 | 20.1 | 0 | reached, 12.1 s |
| narrow | VELUM network | 50/50 | 12.18 | 12.18 | 0.00 | 0.1 | 39.2 | 0 | reached, 12.1 s |
| offset | stop-and-replan | 33/50 | 15.60 | 30.70 | 14.87 | 70.2 | 44.0 | 0 | reached, 18.0 s |
| offset | VELUM nofeedback | 50/50 | 13.35 | 13.35 | 0.00 | 380.1 | 1.5 | 0 | reached, 13.2 s |
| offset | VELUM feedback | 50/50 | 15.73 | 15.73 | 0.00 | 9.3 | 5.8 | 0 | reached, 17.2 s |
| offset | VELUM network | 50/50 | 12.79 | 12.79 | 0.00 | 1.0 | 45.9 | 0 | reached, 12.8 s |
| blocked | stop-and-replan | 0/50 | - | 60.00 | 16.59 | 78.9 | 62.5 | 0 | held (5.3 s stopped) |
| blocked | VELUM nofeedback | 0/50 | - | 60.00 | 53.13 | 5571.7 | 1.5 | 0 | held (53.4 s stopped) |
| blocked | VELUM feedback | 0/50 | - | 60.00 | 0.08 | 37.1 | 48.7 | 0 | held (0.1 s stopped) |
| blocked | VELUM network | 0/50 | - | 60.00 | 48.63 | 5203.2 | 1.5 | 0 | held (48.4 s stopped) |
