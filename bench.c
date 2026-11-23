/*
 * Step 5 comparison harness. Same maps, start positions, planner information (goal + safety
 * replies, no map), speed and braking limits for every controller; only the safety layer or
 * planner differs:
 *   stop-and-replan  expert rule + conventional e-stop layer (brake to zero, 200 ms, replan)
 *   VELUM nofeedback straight-line planner + VELUM's CBF projection
 *   VELUM feedback   expert rule + CBF projection
 *   VELUM network    trained network + CBF projection
 * Maps (arena 2000 x 1000 mm, start x=150, bay (1850,500)):
 *   open     one zone well off the route
 *   bay      the demo scene: one zone (1000,500) r=200 across the straight route
 *   narrow   two zones leaving a 120 mm gap on the route (added in run 1; barely discriminates)
 *   offset   a 120 mm gap off the route (y 240..360): the planner must steer into it
 *   blocked  a wall of overlapping zones across the arena: the bay is unreachable, and the
 *            right result is a controlled hold that never enters a zone
 * 50 runs per map with start y = 500 +/- 150 (same seeds for every controller), plus the
 * exact head-on start (y = 500). Min clearance includes the arena walls.
 * Build: cc -O2 -o bench bench.c -lm && ./bench
 */
#include <stdio.h>
#include <string.h>
#include "velum_sim.h"
#include "velum_policy_weights.h"

static const struct velum_params K = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };

static struct sim_task map_task(const char *map, double sy)
{
    struct sim_task t;
    memset(&t, 0, sizeof t);
    sim_arena(&t.sc);
    t.sx = 150.0; t.sy = sy; t.bx = 1850.0; t.by = 500.0;
    if (strcmp(map, "open") == 0) {
        t.sc.nzones = 1; t.sc.z[0] = (struct velum_zone){ 1000.0, 870.0, 100.0 };
    } else if (strcmp(map, "bay") == 0) {
        t.sc.nzones = 1; t.sc.z[0] = (struct velum_zone){ 1000.0, 500.0, 200.0 };
    } else if (strcmp(map, "offset") == 0) {
        t.sc.nzones = 2;
        t.sc.z[0] = (struct velum_zone){ 1000.0, 90.0, 150.0 };     /* gap: y 240..360 */
        t.sc.z[1] = (struct velum_zone){ 1000.0, 660.0, 300.0 };    /* covers y 360..960 */
    } else if (strcmp(map, "narrow") == 0) {
        t.sc.nzones = 2;
        t.sc.z[0] = (struct velum_zone){ 1000.0, 290.0, 150.0 };
        t.sc.z[1] = (struct velum_zone){ 1000.0, 710.0, 150.0 };   /* gap: y 440..560 */
    } else {                                                        /* blocked */
        t.sc.nzones = 4;
        for (int i = 0; i < 4; i++) t.sc.z[i] = (struct velum_zone){ 1000.0, 100.0 + 250.0 * i, 160.0 };
    }
    return t;
}

struct agg { int n, reached, interventions, flips; double tsum, stopped, worst; };

static uint64_t rng;
static double urand(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (rng >> 11) * (1.0 / 9007199254740992.0); }

int main(void)
{
    const char *maps[] = { "open", "bay", "narrow", "offset", "blocked" };
    const char *names[] = { "stop-and-replan", "VELUM nofeedback", "VELUM feedback", "VELUM network" };
    const enum sim_planner pl[] = { SIM_EXPERT, SIM_NOFB, SIM_EXPERT, SIM_NET };
    const enum sim_safety sf[] = { SAFETY_ESTOP, SAFETY_CBF, SAFETY_CBF, SAFETY_CBF };
    const int runs = 50;
    printf("| map | controller | reached | mean time to bay (s) | mean time stopped (s) | interventions / run | min clearance (mm) | side flips | head-on (y=500) |\n");
    printf("|---|---|---|---|---|---|---|---|---|\n");
    for (int m = 0; m < 5; m++) {
        for (int c = 0; c < 4; c++) {
            struct agg a = { 0, 0, 0, 0, 0, 0, INFINITY };
            rng = 0x9E3779B97F4A7C15ull + (uint64_t)m;               /* same starts for every controller */
            for (int i = 0; i < runs; i++) {
                struct sim_task t = map_task(maps[m], 500.0 + (urand() * 2 - 1) * 150.0);
                struct sim_result r = sim_run(pl[c], sf[c], &VP_NET, &t, &K, 150.0, 60.0, NULL, 1);
                a.n++; a.reached += r.reached; a.interventions += r.interventions; a.flips += r.side_flips;
                if (r.reached) a.tsum += r.time_s;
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
            printf("| %s | %s | %d/%d | %s | %.2f | %.1f | %.1f | %d | %s |\n", maps[m], names[c], a.reached, a.n, mean_t,
                   a.stopped / a.n, (double)a.interventions / a.n, a.worst, a.flips, head);
        }
    }
    return 0;
}
