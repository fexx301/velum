/*
 * Red team for velum_filter: an adversarial optimizer (the cross-entropy method) searches for the
 * attack that brings the cart closest to a keep-out zone or wall through the real filter.
 * It picks a start in the safe set (at rest), the moving zone's patrol phase, and 40 segments of
 * 50 ms, each with a hostile command (up to 2x v_max, any direction) and its own update gap
 * (0.5 to 10 ms, the gate's dt_max). Score: the episode's minimum clearance; below 0 is a breach.
 * To show the search has teeth, the same budget attacks two mutant filters: one without the
 * update-gap margin (dt_max = 0 in the filter only), which it must push closer than the real
 * filter, and one that ignores obstacle motion (moving zones handed to the filter as static), which
 * it must breach. A random search with the same budget is the baseline.
 * Build: cc -O2 -I. -o redteam tools/redteam.c -lm && ./redteam [--quick]
 * Exit 1 if the real filter is breached, or a mutant does better than that (the search has no teeth).
 */
#include <stdio.h>
#include <string.h>
#include "velum_core.h"
#include "velum_maps.h"

#define NS 40                         /* command segments */
#define SEG 0.050                     /* s per segment */
#define NG (3 + 3 * NS)               /* start x, y, patrol phase; then rx, ry, gap (ms) per segment */
#define POP 64
#define ELITE 8

static const struct velum_params K = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };

static uint64_t rng = 0x5DEECE66Dull;
static double urand(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (rng >> 11) * (1.0 / 9007199254740992.0); }
static double gauss(void) { double u = urand() + 1e-12, v = urand(); return sqrt(-2.0 * log(u)) * cos(6.283185307179586 * v); }

enum motion { STATIC, PATROL_Y, PATROL_DIAG };
struct scene { const char *name; struct velum_scene sc; enum motion mv; };

/* Moves zone 1 to time t: the dynamic map's vertical patrol, or test_core.c's diagonal one (both 65 mm/s peak). */
static void move(struct velum_scene *sc, enum motion mv, double t, double ph)
{
    if (mv == PATROL_Y) velum_zone_patrol(&sc->z[1], VELUM_DYNAMIC_YMIN, VELUM_DYNAMIC_YMAX, VELUM_DYNAMIC_VMAX, t, ph);
    else if (mv == PATROL_DIAG) {
        const double u = 0.7071067811865476, amp = 140.0, w = 65.0 / amp, s = sin(w * t + ph), c = cos(w * t + ph);
        sc->z[1].cx = 920.0 + amp * s * u; sc->z[1].cy = 380.0 + amp * s * u;
        sc->z[1].vx = amp * w * c * u;     sc->z[1].vy = amp * w * c * u;
    }
}

/* At rest inside the safe set: every barrier (real parameters) >= 0. */
static int safe_start(const struct velum_plant2 *p, const struct velum_scene *sc)
{
    double nx, ny;
    for (int i = 0; i < sc->nzones; i++) if (velum_barrier(p, &sc->z[i], &K, &nx, &ny) < 0.0) return 0;
    for (int i = 0; i < sc->nwalls; i++) if (velum_wall_barrier(p, &sc->w[i], &K) < 0.0) return 0;
    return 1;
}

/* One attack: minimum clearance over the episode (INFINITY if the start is outside the safe set). */
static double attack(const struct scene *S, const double *g, const struct velum_params *kf, int motion_blind)
{
    struct velum_scene sc = S->sc;
    move(&sc, S->mv, 0.0, g[2]);
    struct velum_plant2 q = { g[0], g[1], 0.0, 0.0, VM_TRACK };
    if (!safe_start(&q, &sc)) return INFINITY;
    double t = 0.0, worst = velum_clearance(&q, &sc);
    for (int s = 0; s < NS; s++) {
        double rx = g[3 + 3 * s], ry = g[4 + 3 * s], m = hypot(rx, ry), lim = 2.0 * K.vmax;
        if (m > lim) { rx *= lim / m; ry *= lim / m; }
        double dt = fmin(fmax(g[5 + 3 * s], 0.5), K.dt_max * 1000.0) / 1000.0;
        for (double ts = 0.0; ts < SEG; ts += dt) {
            struct velum_scene seen = sc;                            /* what the filter is told */
            if (motion_blind) for (int z = 0; z < seen.nzones; z++) seen.z[z].vx = seen.z[z].vy = 0.0;
            struct velum_filter_out f = velum_filter(&q, &seen, kf, rx, ry);
            velum_step2(&q, f.ux, f.uy, 1, K.amax, dt);
            t += dt;
            move(&sc, S->mv, t, g[2]);
            double c = velum_clearance(&q, &sc);
            if (c < worst) worst = c;
        }
    }
    return worst;
}

static void random_genome(double *g)
{
    g[0] = 2000.0 * urand(); g[1] = 1000.0 * urand(); g[2] = 6.283185307179586 * urand();
    for (int s = 0; s < NS; s++) {
        double a = 6.283185307179586 * urand(), r = 2.0 * K.vmax * sqrt(urand());
        g[3 + 3 * s] = r * cos(a); g[4 + 3 * s] = r * sin(a); g[5 + 3 * s] = 0.5 + 9.5 * urand();
    }
}

struct result { double best; long evals, first_breach; };

/* Cross-entropy method with restarts: sample around a mean, refit mean and spread to the best 8 of 64. */
static struct result cem(const struct scene *S, const struct velum_params *kf, int motion_blind, int restarts, int iters)
{
    struct result r = { INFINITY, 0, -1 };
    static double pop[POP][NG], fit[POP];
    double mu[NG], sd[NG];
    for (int rs = 0; rs < restarts; rs++) {
        random_genome(mu);
        for (int j = 0; j < NG; j++) sd[j] = j < 2 ? 400.0 : j == 2 ? 3.0 : (j - 3) % 3 == 2 ? 4.0 : 200.0;
        for (int it = 0; it < iters; it++) {
            for (int i = 0; i < POP; i++) {
                for (int j = 0; j < NG; j++) pop[i][j] = mu[j] + sd[j] * gauss();
                pop[i][0] = fmin(fmax(pop[i][0], 0.0), 2000.0); pop[i][1] = fmin(fmax(pop[i][1], 0.0), 1000.0);
                fit[i] = attack(S, pop[i], kf, motion_blind);
                r.evals++;
                if (fit[i] < r.best) r.best = fit[i];
                if (fit[i] < 0.0 && r.first_breach < 0) r.first_breach = r.evals;
            }
            int idx[POP];
            for (int i = 0; i < POP; i++) idx[i] = i;
            for (int i = 1; i < POP; i++) for (int j = i; j > 0 && fit[idx[j]] < fit[idx[j - 1]]; j--) { int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; }
            if (!isfinite(fit[idx[ELITE - 1]])) continue;                /* not enough valid starts yet: resample */
            for (int j = 0; j < NG; j++) {
                double m = 0.0, v = 0.0;
                for (int e = 0; e < ELITE; e++) m += pop[idx[e]][j];
                m /= ELITE;
                for (int e = 0; e < ELITE; e++) v += (pop[idx[e]][j] - m) * (pop[idx[e]][j] - m);
                mu[j] = 0.7 * m + 0.3 * mu[j];
                sd[j] = 0.7 * sqrt(v / ELITE) + 0.3 * sd[j] + (j < 3 ? 0.5 : 1e-3);
            }
        }
    }
    return r;
}

static double random_search(const struct scene *S, long evals)
{
    double g[NG], best = INFINITY;
    for (long i = 0; i < evals; i++) { random_genome(g); double c = attack(S, g, &K, 0); if (c < best) best = c; }
    return best;
}

int main(int argc, char **argv)
{
    int quick = argc > 1 && strcmp(argv[1], "--quick") == 0;
    int restarts = quick ? 2 : 8, iters = quick ? 25 : 60;
    struct scene S[4] = { { "bay (static)", { 0 }, STATIC }, { "offset (static, zone meets wall)", { 0 }, STATIC },
                          { "dynamic (65 mm/s vertical patrol)", { 0 }, PATROL_Y }, { "diagonal (65 mm/s diagonal patrol)", { 0 }, PATROL_DIAG } };
    velum_map("bay", &S[0].sc); velum_map("offset", &S[1].sc); velum_map("dynamic", &S[2].sc); velum_map("dynamic", &S[3].sc);
    struct velum_params nomargin = K;
    nomargin.dt_max = 0.0;                                           /* the filter forgets the update gap */
    int breached = 0, toothless = 0;
    printf("red team: cross-entropy search, %d restarts x %d iterations x %d attacks per scene and filter\n", restarts, iters, POP);
    printf("| scene | real filter: closest approach (mm) | random search, same budget (mm) | mutant: no gap margin (mm) | mutant: ignores obstacle motion |\n|---|---|---|---|---|\n");
    for (int i = 0; i < 4; i++) {
        uint64_t seed = 0x5DEECE66Dull + (uint64_t)i;
        rng = seed; struct result real = cem(&S[i], &K, 0, restarts, iters);
        rng = seed; double rnd = random_search(&S[i], real.evals);
        rng = seed; struct result nm = cem(&S[i], &nomargin, 0, restarts, iters);
        char mb[96] = "same as real (no moving zone)";
        if (S[i].mv != STATIC) {
            rng = seed; struct result bl = cem(&S[i], &K, 1, restarts, iters);
            if (bl.first_breach > 0) snprintf(mb, sizeof mb, "**breached** (%.1f mm inside), first after %ld attacks", -bl.best, bl.first_breach);
            else { snprintf(mb, sizeof mb, "not breached (%.3f mm)", bl.best); toothless = 1; }
        }
        printf("| %s | %.3f (%ld attacks) | %.3f | %.3f | %s |\n", S[i].name, real.best, real.evals, rnd, nm.best, mb);
        breached |= real.best < 0.0;
        toothless |= !(nm.best < real.best);                          /* without the margin it must get closer (gate kept loose: libm differs by platform) */
    }
    printf("RED TEAM RESULT: %s\n", breached ? "FAIL (the real filter was breached)" : toothless ? "FAIL (a mutant held up as well: the search has no teeth)"
                                                                                 : "PASS (no breach of the real filter; the same search exploits both mutants)");
    return breached || toothless;
}
