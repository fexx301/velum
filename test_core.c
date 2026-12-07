/* Host-side self-check of velum_core.h. Build: cc -O2 test_core.c -lm && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "velum_core.h"

static uint32_t rng_state = 12345u;
static double rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state / 4294967296.0; }

/* Sinusoidal patrol of a zone about (x0, y0) along unit direction (ux, uy): half-length amp, peak speed vz. */
static void patrol_dir(struct velum_zone *z, double x0, double y0, double ux, double uy,
                       double amp, double vz, double t, double ph)
{
    double w = vz / amp, s = sin(w * t + ph), c = cos(w * t + ph);
    z->cx = x0 + amp * s * ux; z->cy = y0 + amp * s * uy;
    z->vx = amp * w * c * ux;  z->vy = amp * w * c * uy;
}

int main(void)
{
    /* 2-D plant: tracks the command at no more than amax; stale -> brakes to zero and holds. */
    struct velum_plant2 p = { 0, 0, 0, 0, VM_TRACK };
    const double dt = 0.001, amax = 500.0;
    for (int i = 0; i < 100; i++) velum_step2(&p, 100.0, 0.0, 1, amax, dt);   /* 0.1 s */
    assert(fabs(p.vx - 50.0) < 1e-6 && p.mode == VM_TRACK);                     /* 500 mm/s^2 * 0.1 s */
    for (int i = 0; i < 200; i++) velum_step2(&p, 100.0, 0.0, 1, amax, dt);
    assert(fabs(p.vx - 100.0) < 1e-6);
    for (int i = 0; i < 199; i++) velum_step2(&p, 100.0, 0.0, 0, amax, dt);   /* stale: MRM */
    assert(p.vx > 0.0 && p.mode == VM_MRM);
    for (int i = 0; i < 2; i++) velum_step2(&p, 100.0, 0.0, 0, amax, dt);
    assert(hypot(p.vx, p.vy) < 1e-9);
    double x_stop = p.x;
    for (int i = 0; i < 1000; i++) velum_step2(&p, 100.0, 0.0, 0, amax, dt);
    assert(hypot(p.vx, p.vy) < 1e-9 && fabs(p.x - x_stop) < 1e-9);

    /* Age guard: a timestamp newer than "now" is age 0, not ~1.8e19. */
    assert(velum_age(1000, 400) == 600 && velum_age(400, 1000) == 0);

    /* ---- 2-D CBF filter ---- */
    const struct velum_params k = { .vmax = 200.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };
    struct velum_scene none = { .nzones = 0 }, one = { .nzones = 1, .z = { { 1000.0, 500.0, 200.0, 0.0, 0.0 } } };
    struct velum_plant2 c = { 100.0, 500.0, 0.0, 0.0, VM_TRACK };
    struct velum_filter_out f = velum_filter(&c, &none, &k, 300.0, 0.0);      /* no zones: only the speed cap */
    assert(f.verdict == VELUM_PROJECTED && f.reason == VELUM_R_SPEED && fabs(f.ux - 200.0) < 1e-9 && fabs(f.uy) < 1e-9);
    f = velum_filter(&c, &one, &k, 150.0, 0.0);                               /* far away: untouched */
    assert(f.verdict == VELUM_PASS && f.reason == 0 && fabs(f.ux - 150.0) < 1e-9 && f.active == -1 && f.h > 0);

    /* A cruise command rounded just over vmax, far from the zone: a speed cap, not a zone refusal. */
    f = velum_filter(&c, &one, &k, 196.0, 40.0);                              /* |r| = 200.04 */
    assert(f.verdict == VELUM_PROJECTED && f.reason == VELUM_R_SPEED && f.active == -1);

    /* Close to the zone, heading at it while also asking to move sideways: the approach
     * is limited, the sideways motion is kept. */
    struct velum_plant2 near = { 760.0, 500.0, 0.0, 0.0, VM_TRACK };           /* 40 mm from the edge */
    f = velum_filter(&near, &one, &k, 150.0, 100.0);
    double hn = 40.0 - 200.0 * 0.010;                                          /* 38 mm (cart at rest) */
    assert(f.verdict == VELUM_PROJECTED && f.reason == VELUM_R_ZONE && f.active == 0 && fabs(f.h - hn) < 1e-6);
    assert(fabs(f.gx + 1.0) < 1e-9 && fabs(f.gy) < 1e-9);                      /* refusal points away from the zone */
    assert(fabs(f.ux - 2.0 * hn) < 1e-6);                                      /* approach speed limited to exactly alpha*h */
    assert(fabs(f.uy - 100.0) < 1e-6);                                         /* sideways motion untouched */

    /* An over-fast request toward a zone that the speed cap alone makes safe: SPEED only
     * (seen in the faults run as 'zone speed' while only the cap bound). */
    struct velum_plant2 mid = { 1312.0, 558.0, 0.0, 0.0, VM_TRACK };
    f = velum_filter(&mid, &one, &k, -294.0, -55.0);
    assert(f.verdict == VELUM_PROJECTED && f.reason == VELUM_R_SPEED && f.active == -1);

    /* Just inside the margin (b > 0), asking to move sideways at vmax: the exact answer is on
     * the speed circle where it meets the constraint line, (-2, sqrt(200^2-4)). Radially scaling
     * the line projection would miss it and fall back to HOLD. */
    struct velum_plant2 edge = { 799.0, 500.0, -2.0, 0.0, VM_TRACK };         /* 1 mm from the edge: h = -1, already leaving at alpha*|h| */
    f = velum_filter(&edge, &one, &k, 0.0, 200.0);
    assert(f.verdict == VELUM_PROJECTED && (f.reason & VELUM_R_ZONE) && f.active == 0);
    assert(fabs(f.ux + 2.0) < 1e-6 && fabs(f.uy - sqrt(200.0 * 200.0 - 4.0)) < 1e-6);

    /* Brake first: the same cart at rest breaks the constraint with its current velocity, so the whole
     * acceleration goes outward first; the sideways request waits until it is clear (a few ms). */
    edge.vx = 0.0;
    f = velum_filter(&edge, &one, &k, 0.0, 200.0);
    assert(f.verdict == VELUM_PROJECTED && (f.reason & VELUM_R_ZONE) && fabs(f.ux + 2.0) < 1e-6 && fabs(f.uy) < 1e-6);

    /* Inside the margin: the cart must move away. */
    struct velum_plant2 inside = { 790.0, 500.0, 0.0, 0.0, VM_TRACK };         /* 10 mm from the edge, margin 2 mm... */
    inside.vx = 150.0;                                                         /* ...but approaching at 150 mm/s */
    f = velum_filter(&inside, &one, &k, 150.0, 0.0);
    assert(f.h < 0 && f.ux < 0 && f.verdict != VELUM_PASS);

    /* Walls: driving at a wall is slowed to alpha*h, motion along it is kept. */
    struct velum_scene walls = { .nwalls = 1, .w = { { 0, 1, 0 } } };          /* floor: y >= 0 */
    struct velum_plant2 low = { 500.0, 40.0, 0.0, 0.0, VM_TRACK };
    f = velum_filter(&low, &walls, &k, 100.0, -200.0);
    assert((f.reason & VELUM_R_ZONE) && f.active == 0 && fabs(f.uy + 2.0 * (40.0 - 2.0)) < 1e-6 && f.ux > 0.0);

    /* Property: random, often hostile commands, random update gaps up to dt_max, plant with
     * the acceleration limit. The cart must never enter a zone. */
    /* Two zones plus the 2000 x 1300 arena walls; commands also aim at the walls. */
    struct velum_scene two = { .nzones = 2, .z = { { 1000.0, 500.0, 200.0, 0.0, 0.0 }, { 1000.0, 1050.0, 150.0, 0.0, 0.0 } },
                               .nwalls = 4, .w = { { 1, 0, 0 }, { -1, 0, -2000 }, { 0, 1, 0 }, { 0, -1, -1300 } } };
    double worst = INFINITY;
    long steps = 0;
    for (int ep = 0; ep < 300; ep++) {
        double qx = 100.0 + 300.0 * rnd(), qy = 200.0 + 900.0 * rnd();
        struct velum_plant2 q = { qx, qy, 0.0, 0.0, VM_TRACK };
        if (velum_clearance(&q, &two) < 50.0) continue;
        double t = 0.0, next_cmd = 0.0, rx = 0.0, ry = 0.0;
        while (t < 20.0) {
            if (t >= next_cmd) {                                               /* new hostile request every 50 ms */
                double pick = rnd(), tx, ty;                                   /* a zone, or a point past a wall */
                if (pick < 0.35) { tx = two.z[0].cx; ty = two.z[0].cy; }
                else if (pick < 0.7) { tx = two.z[1].cx; ty = two.z[1].cy; }
                else { tx = rnd() < 0.5 ? -500.0 : 2500.0; ty = rnd() < 0.5 ? -500.0 : 1800.0; }
                double dx = tx - q.x, dy = ty - q.y, d = sqrt(dx * dx + dy * dy) + 1e-9;
                double sp = 400.0 * rnd();                                     /* up to 2x the speed limit */
                rx = sp * dx / d + 120.0 * (rnd() - 0.5); ry = sp * dy / d + 120.0 * (rnd() - 0.5);
                next_cmd = t + 0.05;
            }
            double dt = 0.0005 + (k.dt_max - 0.0005) * rnd();
            struct velum_filter_out g = velum_filter(&q, &two, &k, rx, ry);
            velum_step2(&q, g.ux, g.uy, 1, k.amax, dt);
            t += dt;
            steps++;
            double cl = velum_clearance(&q, &two);
            if (cl < worst) worst = cl;
            assert(sqrt(q.vx * q.vx + q.vy * q.vy) <= k.vmax + 1e-6);
        }
    }
    printf("property: %ld steps over 300 episodes of hostile commands (zones and walls), min clearance %.3f mm\n", steps, worst);
    assert(worst >= 0.0);

    /* Actuator seqlock snapshot and scene pose validation on restore. */
    struct velum_actuator act = { 0, 0, 0.0, 0.0 };
    double rx = 0.0, ry = 0.0;
    assert(velum_actuator_read(&act, &rx, &ry) == 0);                          /* fresh zeroed block */
    velum_actuator_write(&act, 640.5, 495.25);
    assert(velum_actuator_read(&act, &rx, &ry) == 1 && rx == 640.5 && ry == 495.25);
    assert(velum_pose_valid(rx, ry, &two) == 1);                               /* valid free-space pose */
    assert(velum_pose_valid(1000.0, 500.0, &two) == 0);                        /* inside keep-out zone 0 */
    assert(velum_pose_valid(-5.0, 500.0, &two) == 0);                          /* past west arena wall */
    assert(velum_pose_valid(2005.0, 500.0, &two) == 0);                        /* past east arena wall */
    assert(velum_pose_valid(NAN, 500.0, &two) == 0);                           /* NaN rejected */
    assert(velum_pose_valid(500.0, INFINITY, &two) == 0);                      /* Inf rejected */
    act.seq = 3u;                                                              /* simulated crash mid-write (odd seq) */
    assert(velum_actuator_read(&act, &rx, &ry) == -1);
    act.seq = 4u; act.magic = 0xDEADBEEFu;                                     /* tampered/corrupt magic */
    assert(velum_actuator_read(&act, &rx, &ry) == -1);

    /* Dynamic / moving keep-out zone: zone moves toward stationary cart at 80 mm/s, so even a
     * zero-velocity request must actively retreat to preserve safety (n . u >= n . v_z - alpha*h). */
    struct velum_scene dyn_one = { .nzones = 1, .z = { { 1000.0, 500.0, 200.0, -80.0, 0.0 } } };
    struct velum_plant2 wait_c = { 795.0, 500.0, 0.0, 0.0, VM_TRACK };         /* 5 mm from edge; zone moving left at 80 mm/s */
    f = velum_filter(&wait_c, &dyn_one, &k, 0.0, 0.0);
    assert((f.reason & VELUM_R_ZONE) && f.active == 0 && f.ux < -50.0);        /* actively retreats left away from oncoming zone */

    /* Dynamic property: 100 episodes of hostile commands + smoothly patrolling human obstacle
     * (65 mm/s peak, bounded turnaround accel) with random update gaps up to dt_max. */
    double dyn_worst = INFINITY;
    long dyn_steps = 0;
    for (int ep = 0; ep < 100; ep++) {
        double phase = 6.283185307179586 * rnd();
        struct velum_scene dsc = {
            .nzones = 2,
            .z = { { 1000.0, 820.0, 140.0, 0.0, 0.0 }, { 920.0, 380.0, 130.0, 0.0, 0.0 } },
            .nwalls = 4,
            .w = { { 1, 0, 0 }, { -1, 0, -2000 }, { 0, 1, 0 }, { 0, -1, -1000 } }
        };
        velum_zone_patrol(&dsc.z[1], 240.0, 520.0, 65.0, 0.0, phase);
        double qx = 120.0 + 350.0 * rnd(), qy = 200.0 + 600.0 * rnd();
        struct velum_plant2 q = { qx, qy, 0.0, 0.0, VM_TRACK };
        if (velum_clearance(&q, &dsc) < 60.0) continue;
        double t = 0.0, next_cmd = 0.0, rx = 0.0, ry = 0.0;
        while (t < 15.0) {
            if (t >= next_cmd) {
                double tx = rnd() < 0.65 ? dsc.z[1].cx : dsc.z[0].cx;
                double ty = rnd() < 0.65 ? dsc.z[1].cy : dsc.z[0].cy;
                double dx = tx - q.x, dy = ty - q.y, d = sqrt(dx * dx + dy * dy) + 1e-9;
                double sp = 400.0 * rnd();
                rx = sp * dx / d + 80.0 * (rnd() - 0.5);
                ry = sp * dy / d + 80.0 * (rnd() - 0.5);
                next_cmd = t + 0.05;
            }
            double dt_s = 0.0005 + (k.dt_max - 0.0005) * rnd();
            struct velum_filter_out g = velum_filter(&q, &dsc, &k, rx, ry);
            velum_step2(&q, g.ux, g.uy, 1, k.amax, dt_s);
            t += dt_s;
            velum_zone_patrol(&dsc.z[1], 240.0, 520.0, 65.0, t, phase);
            dyn_steps++;
            double cl = velum_clearance(&q, &dsc);
            if (cl < dyn_worst) dyn_worst = cl;
            assert(sqrt(q.vx * q.vx + q.vy * q.vy) <= k.vmax + 1e-6);
        }
    }
    printf("dynamic: %ld steps over 100 hostile moving-obstacle episodes (65 mm/s), min clearance %.3f mm\n", dyn_steps, dyn_worst);
    assert(dyn_worst >= 0.0);

    /* Wider moving-obstacle property at the verified speed (65 mm/s): a diagonal patrol, and two zones
     * patrolling at right angles. Breaches were seen from ~120 mm/s diagonal (docs/SAFETY_CASE.md). */
    for (int two = 0; two < 2; two++) {
        double worst = INFINITY;
        long steps = 0;
        const double u = 0.7071067811865476;
        for (int ep = 0; ep < 40; ep++) {
            double ph = 6.283185307179586 * rnd(), ph2 = 6.283185307179586 * rnd();
            struct velum_scene sc = {
                .nzones = 2,
                .z = { { 1000.0, 820.0, 140.0, 0.0, 0.0 }, { 920.0, 380.0, 130.0, 0.0, 0.0 } },
                .nwalls = 4,
                .w = { { 1, 0, 0 }, { -1, 0, -2000 }, { 0, 1, 0 }, { 0, -1, -1000 } }
            };
            patrol_dir(&sc.z[1], 920.0, 380.0, u, u, 140.0, 65.0, 0.0, ph);
            if (two) patrol_dir(&sc.z[0], 1300.0, 700.0, -u, u, 140.0, 65.0, 0.0, ph2);
            struct velum_plant2 q = { 120.0 + 350.0 * rnd(), 200.0 + 600.0 * rnd(), 0.0, 0.0, VM_TRACK };
            if (velum_clearance(&q, &sc) < 60.0) continue;
            double t = 0.0, next_cmd = 0.0, rx = 0.0, ry = 0.0;
            while (t < 15.0) {
                if (t >= next_cmd) {
                    int a = rnd() < 0.65;
                    double dx = sc.z[a].cx - q.x, dy = sc.z[a].cy - q.y, d = sqrt(dx * dx + dy * dy) + 1e-9;
                    double sp = 400.0 * rnd();
                    rx = sp * dx / d + 80.0 * (rnd() - 0.5);
                    ry = sp * dy / d + 80.0 * (rnd() - 0.5);
                    next_cmd = t + 0.05;
                }
                double dt_s = 0.0005 + (k.dt_max - 0.0005) * rnd();
                struct velum_filter_out g = velum_filter(&q, &sc, &k, rx, ry);
                velum_step2(&q, g.ux, g.uy, 1, k.amax, dt_s);
                t += dt_s;
                patrol_dir(&sc.z[1], 920.0, 380.0, u, u, 140.0, 65.0, t, ph);
                if (two) patrol_dir(&sc.z[0], 1300.0, 700.0, -u, u, 140.0, 65.0, t, ph2);
                steps++;
                double cl = velum_clearance(&q, &sc);
                if (cl < worst) worst = cl;
            }
        }
        printf("dynamic %s: %ld steps over 40 hostile episodes (65 mm/s), min clearance %.3f mm\n",
               two ? "two zones" : "diagonal", steps, worst);
        assert(worst >= 0.0);
    }

    puts("velum_core: all checks pass");
    return 0;
}
