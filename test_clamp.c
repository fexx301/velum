/* Host-side self-check of velum_core.h. Build: cc test_clamp.c && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "velum_core.h"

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

    puts("velum_core: all checks pass");
    return 0;
}
