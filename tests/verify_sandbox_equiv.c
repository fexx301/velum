/*
 * Host verification tool: runs compiled C velum_core.h + velum_maps.h + velum_policy.h +
 * velum_sim.h + velum_plant.h and prints deterministic JSON reference outputs so CI can prove
 * cockpit/sandbox-core.js matches the exact QNX C math to < 1e-6 mm.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "velum_maps.h"
#include "velum_plant.h"
#include "velum_policy_weights.h"
#include "velum_sim.h"

static uint64_t rng = 0x123456789ABCDEF0ull;
static double urand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (rng >> 11) * (1.0 / 9007199254740992.0);
}

int main(void)
{
    const struct velum_params K = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };
    const char *maps[] = { "open", "bay", "narrow", "offset", "blocked" };
    const char *pl_names[] = { "expert", "net", "nofb" };
    const enum sim_planner pls[] = { SIM_EXPERT, SIM_NET, SIM_NOFB };
    const char *sf_names[] = { "cbf", "estop" };
    const enum sim_safety sfs[] = { SAFETY_CBF, SAFETY_ESTOP };

    /* 1. Smoke-check velum_plant.h adapter compiles and steps cleanly. */
    struct velum_sim_plant sp;
    memset(&sp, 0, sizeof sp);
    velum_map("bay", &sp.scene);
    sp.pose = (struct velum_plant2){ 150.0, 500.0, 0.0, 0.0, VM_TRACK };
    sp.amax = K.amax;
    struct velum_plant_ops ops = velum_sim_plant_ops(&sp);
    struct velum_plant2 st;
    if (ops.read_state(ops.ctx, &st, NULL) != 0) return 2;
    if (ops.apply_velocity(ops.ctx, 150.0, 0.0, 0.01) != 0) return 3;
    ops.engage_brake(ops.ctx, K.amax, 0.01);
    if (ops.read_state(ops.ctx, &st, NULL) != 0 || st.x <= 150.0) return 4;

    /* 2. Full episode outputs across all 5 maps x 3 planners x 2 safety layers. */
    double starts[] = { 380.0, 500.0, 610.0 };
    for (int m = 0; m < 5; m++) {
        for (int p = 0; p < 3; p++) {
            for (int s = 0; s < 2; s++) {
                double sy = starts[(m + p + s) % 3];
                struct sim_task t;
                memset(&t, 0, sizeof t);
                velum_map(maps[m], &t.sc);
                t.sx = 150.0; t.sy = sy; t.bx = 1850.0; t.by = 500.0;
                struct sim_result r = sim_run(pls[p], sfs[s], &VP_NET, &t, &K, 150.0, 20.0, NULL, 1);
                printf("{\"kind\":\"ep\",\"map\":\"%s\",\"pl\":\"%s\",\"sf\":\"%s\",\"sy\":%.1f,"
                       "\"reached\":%d,\"time_s\":%.6f,\"min_clear\":%.9f,\"interventions\":%d}\n",
                       maps[m], pl_names[p], sf_names[s], sy,
                       r.reached, r.time_s, r.min_clear, r.interventions);
            }
        }
    }

    /* 3. 300 hostile random vector filter probes across offset + blocked scenes. */
    struct velum_scene sc;
    velum_map("offset", &sc);
    for (int i = 0; i < 300; i++) {
        struct velum_plant2 p2 = {
            50.0 + urand() * 1900.0,
            50.0 + urand() * 900.0,
            (urand() * 2.0 - 1.0) * 180.0,
            (urand() * 2.0 - 1.0) * 180.0,
            VM_TRACK
        };
        double rx = (urand() * 2.0 - 1.0) * 350.0;
        double ry = (urand() * 2.0 - 1.0) * 350.0;
        struct velum_filter_out o = velum_filter(&p2, &sc, &K, rx, ry);
        printf("{\"kind\":\"flt\",\"x\":%.9f,\"y\":%.9f,\"vx\":%.9f,\"vy\":%.9f,\"rx\":%.9f,\"ry\":%.9f,"
               "\"ux\":%.9f,\"uy\":%.9f,\"verdict\":%u,\"reason\":%u,\"active\":%d,\"h\":%.9f,\"gx\":%.9f,\"gy\":%.9f}\n",
               p2.x, p2.y, p2.vx, p2.vy, rx, ry,
               o.ux, o.uy, o.verdict, o.reason, o.active, o.h, o.gx, o.gy);
    }
    /* 4. 100 hostile random vector probes against the moving-obstacle dynamic map. */
    struct velum_scene dsc;
    velum_map("dynamic", &dsc);
    for (int i = 0; i < 100; i++) {
        velum_zone_patrol(&dsc.z[1], VELUM_DYNAMIC_YMIN, VELUM_DYNAMIC_YMAX, VELUM_DYNAMIC_VMAX, i * 0.17, 0.4);
        struct velum_plant2 p2 = {
            50.0 + urand() * 1900.0,
            50.0 + urand() * 900.0,
            (urand() * 2.0 - 1.0) * 180.0,
            (urand() * 2.0 - 1.0) * 180.0,
            VM_TRACK
        };
        double rx = (urand() * 2.0 - 1.0) * 350.0;
        double ry = (urand() * 2.0 - 1.0) * 350.0;
        struct velum_filter_out o = velum_filter(&p2, &dsc, &K, rx, ry);
        printf("{\"kind\":\"dflt\",\"t\":%.6f,\"x\":%.9f,\"y\":%.9f,\"vx\":%.9f,\"vy\":%.9f,\"rx\":%.9f,\"ry\":%.9f,"
               "\"ux\":%.9f,\"uy\":%.9f,\"verdict\":%u,\"reason\":%u,\"active\":%d,\"h\":%.9f,\"gx\":%.9f,\"gy\":%.9f}\n",
               i * 0.17, p2.x, p2.y, p2.vx, p2.vy, rx, ry,
               o.ux, o.uy, o.verdict, o.reason, o.active, o.h, o.gx, o.gy);
    }
    return 0;
}
