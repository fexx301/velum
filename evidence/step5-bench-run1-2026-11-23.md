# step 5 bench, first run: 3 maps (open, narrow with the gap on the route, blocked), 50 jittered starts + head-on each
# cc -O2 bench.c -lm && ./a.out  (host simulation on velum_core.h / velum_sim.h; 1 ms plant, 10 ms planner)
| map | controller | reached | mean time to bay (s) | mean time stopped (s) | interventions / run | min clearance (mm) | side flips | head-on (y=500) |
|---|---|---|---|---|---|---|---|---|
| open | stop-and-replan | 50/50 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM nofeedback | 50/50 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM feedback | 50/50 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| open | VELUM network | 50/50 | 12.14 | 0.00 | 0.0 | 150.0 | 0 | reached, 12.1 s |
| narrow | stop-and-replan | 50/50 | 12.39 | 0.09 | 0.4 | 20.1 | 0 | reached, 12.1 s |
| narrow | VELUM nofeedback | 50/50 | 12.16 | 0.00 | 35.6 | 8.5 | 0 | reached, 12.1 s |
| narrow | VELUM feedback | 50/50 | 12.29 | 0.00 | 0.4 | 20.1 | 0 | reached, 12.1 s |
| narrow | VELUM network | 50/50 | 12.18 | 0.00 | 0.1 | 39.2 | 0 | reached, 12.1 s |
| blocked | stop-and-replan | 0/50 | - | 5.91 | 27.6 | 62.2 | 0 | held (5.3 s stopped) |
| blocked | VELUM nofeedback | 0/50 | - | 53.11 | 5572.2 | 1.5 | 0 | held (53.4 s stopped) |
| blocked | VELUM feedback | 0/50 | - | 0.07 | 37.6 | 47.7 | 0 | held (0.1 s stopped) |
| blocked | VELUM network | 0/50 | - | 48.57 | 5196.7 | 1.5 | 0 | held (48.4 s stopped) |
