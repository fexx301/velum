/* Pure safety logic and the gate request type, shared by the vdev, velum-safetyd and the host self-check. */
#ifndef VELUM_CORE_H
#define VELUM_CORE_H
#include <stdint.h>

/* Clamp a proposed action to [-limit, +limit]; *verdict = 0 PASS, 1 PROJECTED. */
static inline int32_t velum_clamp(int32_t cmd, int32_t limit, uint32_t *verdict)
{
    if (cmd > limit)  { *verdict = 1u; return limit; }
    if (cmd < -limit) { *verdict = 1u; return -limit; }
    *verdict = 0u;
    return cmd;
}

/* One request through the gate (2-D): the vdev sends cmd_v*, velum-safetyd fills in the rest. */
#define VELUM_PASS       0u
#define VELUM_PROJECTED  1u
#define VELUM_GATE_DOWN  2u  /* gate unreachable or timed out: vdev answers out = 0 (stop) */
struct velum_req {
    int32_t  cmd_vx, cmd_vy;    /* proposed velocity from the guest, mm/s */
    int32_t  out_vx, out_vy;    /* velocity the gate allows, mm/s */
    uint32_t verdict;           /* VELUM_PASS / VELUM_PROJECTED / VELUM_GATE_DOWN / VELUM_HOLD */
    uint32_t count;             /* requests the gate has handled */
    int32_t  active;            /* binding (or tightest) keep-out zone, -1 if none */
    int32_t  h_mm;              /* its barrier value, mm */
    int32_t  grad_x, grad_y;    /* its outward normal x1000: the refusal direction */
    int32_t  pos_x, pos_y;      /* cart position at the request, mm */
    int32_t  vel_x, vel_y;      /* cart velocity at the request, mm/s */
    uint32_t mode;              /* 0 TRACK, 1 MRM */
};

/* Age of a timestamp; 0 if it is newer than 'now' (it can be: another CPU may publish
 * between our clock read and our snapshot). Avoids unsigned underflow. */
static inline uint64_t velum_age(uint64_t now, uint64_t then)
{
    return now >= then ? now - then : 0u;
}

/* Control-loop plant: a cart whose velocity follows the allowed command with an
 * acceleration limit. If commands go stale, it performs a minimum-risk manoeuvre:
 * brake to zero at the same limit and hold. Units: mm, mm/s, mm/s^2, seconds. */
enum velum_mode { VM_TRACK = 0, VM_MRM = 1 };
struct velum_plant { double x, v; enum velum_mode mode; };

static inline void velum_step(struct velum_plant *p, double cmd, int fresh, double amax, double dt)
{
    double target = fresh ? cmd : 0.0;
    p->mode = fresh ? VM_TRACK : VM_MRM;
    double dv = target - p->v, lim = amax * dt;
    if (dv > lim) dv = lim;
    if (dv < -lim) dv = -lim;
    p->v += dv;
    p->x += p->v * dt;
}
/* ===================== 2-D cart, keep-out zones, CBF safety filter ===================== */
#include <math.h>

#define VELUM_MAX_ZONES 8
struct velum_zone { double cx, cy, r; };                  /* circular keep-out zone, mm */
struct velum_scene { int nzones; struct velum_zone z[VELUM_MAX_ZONES]; };
struct velum_params {
    double vmax;    /* speed limit, mm/s */
    double amax;    /* acceleration / braking limit, mm/s^2 */
    double alpha;   /* CBF gain, 1/s: how fast the cart may approach a boundary */
    double dt_max;  /* worst-case time between safety updates, s (margin vmax*dt_max) */
};
struct velum_plant2 { double x, y, vx, vy; enum velum_mode mode; };

#define VELUM_HOLD 3u  /* constraints can't all be met: commanded the safest available action */
struct velum_filter_out {
    double ux, uy;      /* allowed velocity command */
    uint32_t verdict;   /* VELUM_PASS / VELUM_PROJECTED / VELUM_HOLD */
    int active;         /* zone whose constraint binds (or is closest to binding), -1 if none */
    double h;           /* barrier value of that zone, mm (>= 0 means outside its margin) */
    double gx, gy;      /* outward unit normal of that zone at the cart: the refusal direction */
};

/* Barrier for one zone: distance to its boundary minus braking distance at the current
 * approach speed minus the inter-sample margin. Writes the outward unit normal. */
static inline double velum_barrier(const struct velum_plant2 *p, const struct velum_zone *z,
                                   const struct velum_params *k, double *nx, double *ny)
{
    double dx = p->x - z->cx, dy = p->y - z->cy, dist = sqrt(dx * dx + dy * dy);
    if (dist < 1e-9) { *nx = 1.0; *ny = 0.0; } else { *nx = dx / dist; *ny = dy / dist; }
    double approach = -(*nx * p->vx + *ny * p->vy);
    if (approach < 0.0) approach = 0.0;
    return (dist - z->r) - approach * approach / (2.0 * k->amax) - k->vmax * k->dt_max;
}

/* Closest velocity to (ax, ay) such that, for every zone i, n_i . u >= -alpha * h_i, and
 * |u| <= vmax. Exact for these few half-planes: try the request, each single-constraint
 * projection and each pairwise vertex, keep the feasible one nearest the request. */
static inline struct velum_filter_out velum_filter(const struct velum_plant2 *p, const struct velum_scene *sc,
                                                   const struct velum_params *k, double ax, double ay)
{
    struct velum_filter_out o = { 0, 0, VELUM_PASS, -1, INFINITY, 0, 0 };
    double an[VELUM_MAX_ZONES][2], b[VELUM_MAX_ZONES], h[VELUM_MAX_ZONES];
    int n = sc->nzones < VELUM_MAX_ZONES ? sc->nzones : VELUM_MAX_ZONES;
    for (int i = 0; i < n; i++) {
        h[i] = velum_barrier(p, &sc->z[i], k, &an[i][0], &an[i][1]);
        b[i] = -k->alpha * h[i];
    }
    const double rx = ax, ry = ay;                             /* the original request */
    double sp = sqrt(ax * ax + ay * ay);                       /* desired speed capped first */
    if (sp > k->vmax) { ax *= k->vmax / sp; ay *= k->vmax / sp; }

    const double eps = 1e-6;
    double best_x = 0, best_y = 0, best_d = INFINITY;
    double cand[1 + VELUM_MAX_ZONES + VELUM_MAX_ZONES * VELUM_MAX_ZONES][2];
    int nc = 0;
    cand[nc][0] = ax; cand[nc][1] = ay; nc++;
    for (int i = 0; i < n; i++) {                              /* project onto n_i . u = b_i */
        double t = b[i] - (an[i][0] * ax + an[i][1] * ay);
        if (t > 0) { cand[nc][0] = ax + t * an[i][0]; cand[nc][1] = ay + t * an[i][1]; nc++; }
    }
    for (int i = 0; i < n; i++)                                /* vertex of two constraints */
        for (int j = i + 1; j < n; j++) {
            double det = an[i][0] * an[j][1] - an[i][1] * an[j][0];
            if (fabs(det) < 1e-9) continue;
            cand[nc][0] = (b[i] * an[j][1] - b[j] * an[i][1]) / det;
            cand[nc][1] = (an[i][0] * b[j] - an[j][0] * b[i]) / det;
            nc++;
        }
    for (int c = 0; c < nc; c++) {
        double ux = cand[c][0], uy = cand[c][1], s = sqrt(ux * ux + uy * uy);
        if (s > k->vmax + eps) { ux *= k->vmax / s; uy *= k->vmax / s; } /* respect the speed limit */
        int ok = 1;
        for (int i = 0; i < n && ok; i++) ok = an[i][0] * ux + an[i][1] * uy >= b[i] - eps;
        if (!ok) continue;
        double d = (ux - ax) * (ux - ax) + (uy - ay) * (uy - ay);
        if (d < best_d) { best_d = d; best_x = ux; best_y = uy; }
    }
    if (best_d < INFINITY) {
        o.ux = best_x; o.uy = best_y;
        double moved = (best_x - rx) * (best_x - rx) + (best_y - ry) * (best_y - ry); /* vs what was asked */
        o.verdict = moved > 1e-6 ? VELUM_PROJECTED : VELUM_PASS;
    } else {                                                   /* no feasible point: escape the worst zone */
        int w = 0;
        for (int i = 1; i < n; i++) if (b[i] > b[w]) w = i;
        double sp_out = b[w] < k->vmax ? (b[w] > 0 ? b[w] : 0) : k->vmax;
        o.ux = an[w][0] * sp_out; o.uy = an[w][1] * sp_out;
        o.verdict = VELUM_HOLD;
    }
    for (int i = 0; i < n; i++) {                              /* report the tightest constraint */
        double slack = an[i][0] * o.ux + an[i][1] * o.uy - b[i];
        if (o.active < 0 || slack < an[o.active][0] * o.ux + an[o.active][1] * o.uy - b[o.active]) o.active = i;
    }
    if (o.active >= 0) { o.h = h[o.active]; o.gx = an[o.active][0]; o.gy = an[o.active][1]; }
    return o;
}

/* 2-D plant: velocity follows the target with |dv| <= amax*dt; stale commands -> brake to zero. */
static inline void velum_step2(struct velum_plant2 *p, double ux, double uy, int fresh, double amax, double dt)
{
    double tx = fresh ? ux : 0.0, ty = fresh ? uy : 0.0;
    p->mode = fresh ? VM_TRACK : VM_MRM;
    double dvx = tx - p->vx, dvy = ty - p->vy, dv = sqrt(dvx * dvx + dvy * dvy), lim = amax * dt;
    if (dv > lim) { dvx *= lim / dv; dvy *= lim / dv; }
    p->vx += dvx; p->vy += dvy;
    p->x += p->vx * dt; p->y += p->vy * dt;
}

/* Clearance to the nearest zone boundary, mm (negative = inside a zone). */
static inline double velum_clearance(const struct velum_plant2 *p, const struct velum_scene *sc)
{
    double c = INFINITY;
    for (int i = 0; i < sc->nzones; i++) {
        double dx = p->x - sc->z[i].cx, dy = p->y - sc->z[i].cy, d = sqrt(dx * dx + dy * dy) - sc->z[i].r;
        if (d < c) c = d;
    }
    return c;
}
#endif
