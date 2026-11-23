/*
 * Step 5 comparison harness. Same maps, start positions, planner information (goal + safety
 * replies, no map), speed and braking limits for every controller; only the safety layer or
 * planner differs:
 *   stop-and-replan  expert rule + conventional e-stop layer (brake to zero, 200 ms, replan)
 *   VELUM nofeedback straight-line planner + VELUM's CBF projection
 *   VELUM feedback   expert rule + CBF projection
 *   VELUM network    trained network + CBF projection
 * Maps: see velum_maps.h (open, bay, narrow, offset, blocked; 'narrow' barely discriminates,
 * 'blocked' is unreachable and the right result is a hold that never enters a zone).
 * 50 runs per map with start y = 500 +/- 150 (same seeds for every controller), plus the
 * exact head-on start (y = 500). Min clearance includes the arena walls.
 * Build: cc -O2 -o bench bench.c -lm && ./bench
 */
#include <stdio.h>
#include <string.h>
#include "velum_sim.h"
#include "velum_policy_weights.h"
#include "velum_maps.h"

static const struct velum_params K = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };

static struct sim_task map_task(const char *map, double sy)
{
    struct sim_task t;
    memset(&t, 0, sizeof t);
    velum_map(map, &t.sc);
    t.sx = 150.0; t.sy = sy; t.bx = 1850.0; t.by = 500.0;
    return t;
}

struct agg { int n, reached, interventions, flips; double tsum, tpen, stopped, worst; };

static uint64_t rng;
static double urand(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (rng >> 11) * (1.0 / 9007199254740992.0); }

int main(void)
{
    const char *maps[] = { "open", "bay", "narrow", "offset", "blocked" };
    const char *names[] = { "stop-and-replan", "VELUM nofeedback", "VELUM feedback", "VELUM network" };
    const enum sim_planner pl[] = { SIM_EXPERT, SIM_NOFB, SIM_EXPERT, SIM_NET };
    const enum sim_safety sf[] = { SAFETY_ESTOP, SAFETY_CBF, SAFETY_CBF, SAFETY_CBF };
    const int runs = 50;
    printf("| map | controller | reached | mean time, reached runs (s) | mean time, timeouts = 60 s | mean time stopped (s) | interventions / run | min clearance (mm) | side flips | head-on (y=500) |\n");
    printf("|---|---|---|---|---|---|---|---|---|---|\n");
    for (int m = 0; m < 5; m++) {
        for (int c = 0; c < 4; c++) {
            struct agg a = { 0, 0, 0, 0, 0, 0, 0, INFINITY };
            rng = 0x9E3779B97F4A7C15ull + (uint64_t)m;               /* same starts for every controller */
            for (int i = 0; i < runs; i++) {
                struct sim_task t = map_task(maps[m], 500.0 + (urand() * 2 - 1) * 150.0);
                struct sim_result r = sim_run(pl[c], sf[c], &VP_NET, &t, &K, 150.0, 60.0, NULL, 1);
                a.n++; a.reached += r.reached; a.interventions += r.interventions; a.flips += r.side_flips;
                if (r.reached) a.tsum += r.time_s;
                a.tpen += r.reached ? r.time_s : 60.0;
                a.stopped += r.stopped_s;
                if (r.min_clear < a.worst) a.worst = r.min_clear;
            }
            struct sim_task h = map_task(maps[m], 500.0);
            struct sim_result hr = sim_run(pl[c], sf[c], &VP_NET, &h, &K, 150.0, 60.0, NULL, 1);
            char head[64];
            if (hr.reached) snprintf(head, sizeof head, "reached, %.1f s", hr.time_s);
            else snprintf(head, sizeof head, "held (%.1f s stopped)", hr.stopped_s);
            char mean_t[32];
            if (a.reached) snprintf(mean_t, sizeof mean_t, "%.2f", a.tsum / a.reached); else snprintf(mean_t, sizeof mean_t, "-");
            printf("| %s | %s | %d/%d | %s | %.2f | %.2f | %.1f | %.1f | %d | %s |\n", maps[m], names[c], a.reached, a.n, mean_t,
                   a.tpen / a.n, a.stopped / a.n, (double)a.interventions / a.n, a.worst, a.flips, head);
        }
    }
    return 0;
}
