/* Host-side self-check of velum_core.h. Build: cc test_clamp.c && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "velum_core.h"

static uint32_t rng_state = 12345u;
static double rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state / 4294967296.0; }

int main(void)
{
    uint32_t v;
    assert(velum_clamp(42, 100, &v) == 42 && v == 0);
    assert(velum_clamp(250, 100, &v) == 100 && v == 1);
    assert(velum_clamp(-999, 100, &v) == -100 && v == 1);
    assert(velum_clamp(100, 100, &v) == 100 && v == 0);
    assert(velum_clamp(-100, 100, &v) == -100 && v == 0);
    assert(velum_clamp(5, 0, &v) == 0 && v == 1);

    /* Tracking: velocity reaches the command at no more than amax. */
    struct velum_plant p = { 0, 0, VM_TRACK };
    const double dt = 0.001, amax = 500.0;
    for (int i = 0; i < 100; i++) velum_step(&p, 100.0, 1, amax, dt);  /* 0.1 s */
    assert(fabs(p.v - 50.0) < 1e-6 && p.mode == VM_TRACK);              /* 500 mm/s^2 * 0.1 s */
    for (int i = 0; i < 200; i++) velum_step(&p, 100.0, 1, amax, dt);
    assert(fabs(p.v - 100.0) < 1e-6);

    /* Stale commands: brake to zero (the MRM) within v/amax seconds, then hold. */
    for (int i = 0; i < 199; i++) velum_step(&p, 100.0, 0, amax, dt);
    assert(p.v > 0.0 && p.mode == VM_MRM);
    for (int i = 0; i < 2; i++) velum_step(&p, 100.0, 0, amax, dt);
    assert(fabs(p.v) < 1e-9);
    double x_stop = p.x;
    for (int i = 0; i < 1000; i++) velum_step(&p, 100.0, 0, amax, dt);
    assert(fabs(p.v) < 1e-9 && fabs(p.x - x_stop) < 1e-9);

    /* Age guard: a timestamp newer than "now" is age 0, not ~1.8e19. */
    assert(velum_age(1000, 400) == 600 && velum_age(400, 1000) == 0);

    /* ---- 2-D CBF filter ---- */
    const struct velum_params k = { .vmax = 200.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };
    struct velum_scene none = { 0 }, one = { 1, { { 1000.0, 500.0, 200.0 } } };
    struct velum_plant2 c = { 100.0, 500.0, 0.0, 0.0, VM_TRACK };
    struct velum_filter_out f = velum_filter(&c, &none, &k, 300.0, 0.0);      /* no zones: only the speed cap */
    assert(f.verdict == VELUM_PROJECTED && fabs(f.ux - 200.0) < 1e-9 && fabs(f.uy) < 1e-9);
    f = velum_filter(&c, &one, &k, 150.0, 0.0);                               /* far away: untouched */
    assert(f.verdict == VELUM_PASS && fabs(f.ux - 150.0) < 1e-9 && f.active == 0 && f.h > 0);

    /* Close to the zone, heading at it while also asking to move sideways: the approach
     * is limited, the sideways motion is kept. */
    struct velum_plant2 near = { 760.0, 500.0, 0.0, 0.0, VM_TRACK };           /* 40 mm from the edge */
    f = velum_filter(&near, &one, &k, 150.0, 100.0);
    double hn = 40.0 - 200.0 * 0.010;                                          /* 38 mm (cart at rest) */
    assert(f.verdict == VELUM_PROJECTED && f.active == 0 && fabs(f.h - hn) < 1e-6);
    assert(fabs(f.gx + 1.0) < 1e-9 && fabs(f.gy) < 1e-9);                      /* refusal points away from the zone */
    assert(fabs(-f.ux - (-2.0 * hn)) < 1e-6 || -f.ux <= 2.0 * hn + 1e-6);      /* approach speed <= alpha*h */
    assert(fabs(f.uy - 100.0) < 1e-6);                                         /* sideways motion untouched */

    /* Inside the margin: the cart must move away. */
    struct velum_plant2 inside = { 790.0, 500.0, 0.0, 0.0, VM_TRACK };         /* 10 mm from the edge, margin 2 mm... */
    inside.vx = 150.0;                                                         /* ...but approaching at 150 mm/s */
    f = velum_filter(&inside, &one, &k, 150.0, 0.0);
    assert(f.h < 0 && f.ux < 0 && f.verdict != VELUM_PASS);

    /* Property: random, often hostile commands, random update gaps up to dt_max, plant with
     * the acceleration limit. The cart must never enter a zone. */
    struct velum_scene two = { 2, { { 1000.0, 500.0, 200.0 }, { 1000.0, 1050.0, 150.0 } } };
    double worst = INFINITY;
    long steps = 0;
    for (int ep = 0; ep < 300; ep++) {
        double qx = 100.0 + 300.0 * rnd(), qy = 200.0 + 900.0 * rnd();
        struct velum_plant2 q = { qx, qy, 0.0, 0.0, VM_TRACK };
        if (velum_clearance(&q, &two) < 50.0) continue;
        double t = 0.0, next_cmd = 0.0, rx = 0.0, ry = 0.0;
        while (t < 20.0) {
            if (t >= next_cmd) {                                               /* new hostile request every 50 ms */
                int zi = rnd() < 0.5 ? 0 : 1;
                double dx = two.z[zi].cx - q.x, dy = two.z[zi].cy - q.y, d = sqrt(dx * dx + dy * dy) + 1e-9;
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
    printf("property: %ld steps over 300 episodes of hostile commands, min clearance %.3f mm\n", steps, worst);
    assert(worst >= 0.0);

    puts("velum_core: all checks pass");
    return 0;
}
