/* Pure safety logic and the gate request type, shared by the vdev, velum-safetyd and the host self-check. */
#ifndef VELUM_CORE_H
#define VELUM_CORE_H
#include <stdint.h>

/* One request through the gate (2-D): the vdev sends cmd_v*, velum-safetyd fills in the rest. */
#define VELUM_PASS       0u
#define VELUM_PROJECTED  1u
#define VELUM_GATE_DOWN  2u  /* gate unreachable or timed out: vdev answers out = 0 (stop) */
#define VELUM_DISARMED   4u  /* gate not armed (startup, or latched after commands stopped): out = 0 until the QNX operator re-arms */
struct velum_req {
    int32_t  cmd_vx, cmd_vy;    /* proposed velocity from the guest, mm/s */
    int32_t  out_vx, out_vy;    /* velocity the gate allows, mm/s */
    uint32_t verdict;           /* VELUM_PASS / VELUM_PROJECTED / VELUM_GATE_DOWN / VELUM_HOLD / VELUM_DISARMED */
    uint32_t count;             /* requests the gate has handled */
    int32_t  active;            /* binding constraint (zones, then walls), -1 if none */
    int32_t  h_mm;              /* its barrier value (nearest zone if none binds), mm */
    int32_t  grad_x, grad_y;    /* its outward normal x1000: the refusal direction */
    int32_t  pos_x, pos_y;      /* cart position at the request, mm */
    int32_t  vel_x, vel_y;      /* cart velocity at the request, mm/s */
    uint32_t mode;              /* 0 TRACK, 1 MRM, 2 DISARMED (braking/holding until re-armed) */
    uint32_t reason;            /* VELUM_R_SPEED | VELUM_R_ZONE: why the request was changed */
};

/* Age of a timestamp; 0 if it is newer than 'now' (it can be: another CPU may publish
 * between our clock read and our snapshot). Avoids unsigned underflow. */
static inline uint64_t velum_age(uint64_t now, uint64_t then)
{
    return now >= then ? now - then : 0u;
}

/* Plant modes: TRACK follows the allowed command; MRM (commands stale) brakes to zero and
 * holds: the minimum-risk manoeuvre. Units throughout: mm, mm/s, mm/s^2, seconds. */
enum velum_mode { VM_TRACK = 0, VM_MRM = 1, VM_DISARMED = 2 };
/* ===================== 2-D cart, keep-out zones, CBF safety filter ===================== */
#include <math.h>

#define VELUM_MAX_ZONES 8
#define VELUM_MAX_WALLS 4
#define VELUM_MAX_CONS  (VELUM_MAX_ZONES + VELUM_MAX_WALLS)
struct velum_zone { double cx, cy, r; double vx, vy; };   /* circular keep-out zone, mm & mm/s (vx=vy=0 static) */
struct velum_wall { double nx, ny, c; };                  /* allowed side: nx*x + ny*y >= c (unit normal) */
struct velum_scene {
    int nzones; struct velum_zone z[VELUM_MAX_ZONES];
    int nwalls; struct velum_wall w[VELUM_MAX_WALLS];
};
struct velum_params {
    double vmax;    /* speed limit, mm/s */
    double amax;    /* acceleration / braking limit, mm/s^2 */
    double alpha;   /* CBF gain, 1/s: how fast the cart may approach a boundary */
    double dt_max;  /* worst-case time between safety updates, s (margin vmax*dt_max) */
};
struct velum_plant2 { double x, y, vx, vy; enum velum_mode mode; };

#define VELUM_HOLD 3u  /* constraints can't all be met: commanded the safest available action */
#define VELUM_R_SPEED 1u /* reason bit: the request was over vmax */
#define VELUM_R_ZONE  2u /* reason bit: a keep-out zone or wall shaped the answer (binding, or HOLD) */
struct velum_filter_out {
    double ux, uy;      /* allowed velocity command */
    uint32_t verdict;   /* VELUM_PASS / VELUM_PROJECTED / VELUM_HOLD */
    uint32_t reason;    /* VELUM_R_SPEED | VELUM_R_ZONE: why the request was changed (0 if not) */
    int active;         /* constraint that binds at the answer: zones 0..nzones-1, then walls; -1 if none */
    double h;           /* barrier of the active constraint, or of the nearest zone if none binds, mm */
    double gx, gy;      /* its outward unit normal: the refusal direction (nearest zone if none binds) */
};

/* Barrier for one zone (static or moving): distance to boundary minus relative braking
 * distance minus inter-sample margin (vmax + |v_zone|)*dt_max. Writes outward unit normal. */
static inline double velum_barrier(const struct velum_plant2 *p, const struct velum_zone *z,
                                   const struct velum_params *k, double *nx, double *ny)
{
    double dx = p->x - z->cx, dy = p->y - z->cy, dist = sqrt(dx * dx + dy * dy);
    if (dist < 1e-9) { *nx = 1.0; *ny = 0.0; } else { *nx = dx / dist; *ny = dy / dist; }
    double rvx = p->vx - z->vx, rvy = p->vy - z->vy;
    double approach = -(*nx * rvx + *ny * rvy);
    if (approach < 0.0) approach = 0.0;
    double zsp = (z->vx != 0.0 || z->vy != 0.0) ? sqrt(z->vx * z->vx + z->vy * z->vy) : 0.0;
    return (dist - z->r) - approach * approach / (2.0 * k->amax) - (k->vmax + zsp) * k->dt_max;
}

/* Smooth, bounded-acceleration sinusoidal patrol between [y_min, y_max] with peak speed vmax_z.
 * Peak acceleration is vmax_z^2 / (0.5*(y_max - y_min)) << amax, avoiding unphysical infinite-jerk flips. */
static inline void velum_zone_patrol(struct velum_zone *z, double y_min, double y_max,
                                     double vmax_z, double t_s, double phase)
{
    double mid = 0.5 * (y_min + y_max), amp = 0.5 * (y_max - y_min);
    if (amp < 1e-6) { z->cy = mid; z->vy = 0.0; return; }
    double w = vmax_z / amp;
    z->cy = mid + amp * sin(w * t_s + phase);
    z->vy = amp * w * cos(w * t_s + phase);
}

/* Barrier for one wall (half-plane), same form as a zone: distance minus braking minus margin. */
static inline double velum_wall_barrier(const struct velum_plant2 *p, const struct velum_wall *w,
                                        const struct velum_params *k)
{
    double approach = -(w->nx * p->vx + w->ny * p->vy);
    if (approach < 0.0) approach = 0.0;
    return (w->nx * p->x + w->ny * p->y - w->c) - approach * approach / (2.0 * k->amax) - k->vmax * k->dt_max;
}

/* Euclidean projection of the request r onto { u : n_i . u >= -alpha*h_i for every zone,
 * and every wall, |u| <= vmax }. Exact for this convex set: the optimum is the request itself, on one facet
 * (a constraint line or the speed circle) or at the meeting of two facets (two lines, or a
 * line and the circle), so those candidates are tried and the nearest feasible one kept. */
static inline struct velum_filter_out velum_filter(const struct velum_plant2 *p, const struct velum_scene *sc,
                                                   const struct velum_params *k, double rx, double ry)
{
    struct velum_filter_out o = { 0, 0, VELUM_PASS, 0, -1, INFINITY, 0, 0 };
    double an[VELUM_MAX_CONS][2], b[VELUM_MAX_CONS], h[VELUM_MAX_CONS];
    int nz = sc->nzones < VELUM_MAX_ZONES ? sc->nzones : VELUM_MAX_ZONES;
    int nw = sc->nwalls < VELUM_MAX_WALLS ? sc->nwalls : VELUM_MAX_WALLS;
    int n = nz + nw, nearest = -1;
    for (int i = 0; i < n; i++) {
        if (i < nz) {
            h[i] = velum_barrier(p, &sc->z[i], k, &an[i][0], &an[i][1]);
            b[i] = (an[i][0] * sc->z[i].vx + an[i][1] * sc->z[i].vy) - k->alpha * h[i];
        } else {
            const struct velum_wall *w = &sc->w[i - nz];
            h[i] = velum_wall_barrier(p, w, k);
            an[i][0] = w->nx; an[i][1] = w->ny;
            b[i] = -k->alpha * h[i];
        }
        if (nearest < 0 || h[i] < h[nearest]) nearest = i;
    }
    const double eps = 1e-6, V = k->vmax, rs = sqrt(rx * rx + ry * ry);
    if (rs > V + eps) o.reason |= VELUM_R_SPEED;

    double cand[2 + 3 * VELUM_MAX_CONS + VELUM_MAX_CONS * VELUM_MAX_CONS][2];
    int nc = 0;
    cand[nc][0] = rx; cand[nc][1] = ry; nc++;                                  /* the request */
    if (rs > V) { cand[nc][0] = rx * V / rs; cand[nc][1] = ry * V / rs; nc++; } /* onto the speed circle */
    for (int i = 0; i < n; i++) {
        double t = b[i] - (an[i][0] * rx + an[i][1] * ry);                     /* onto line i */
        cand[nc][0] = rx + t * an[i][0]; cand[nc][1] = ry + t * an[i][1]; nc++;
        if (fabs(b[i]) <= V) {                                                 /* line i meets the circle */
            double s0 = sqrt(V * V - b[i] * b[i]), tx = -an[i][1], ty = an[i][0];
            cand[nc][0] = b[i] * an[i][0] + s0 * tx; cand[nc][1] = b[i] * an[i][1] + s0 * ty; nc++;
            cand[nc][0] = b[i] * an[i][0] - s0 * tx; cand[nc][1] = b[i] * an[i][1] - s0 * ty; nc++;
        }
    }
    for (int i = 0; i < n; i++)                                                /* lines i and j meet */
        for (int j = i + 1; j < n; j++) {
            double det = an[i][0] * an[j][1] - an[i][1] * an[j][0];
            if (fabs(det) < 1e-9) continue;
            cand[nc][0] = (b[i] * an[j][1] - b[j] * an[i][1]) / det;
            cand[nc][1] = (an[i][0] * b[j] - an[j][0] * b[i]) / det;
            nc++;
        }
    double best_x = 0, best_y = 0, best_d = INFINITY;
    for (int c = 0; c < nc; c++) {
        double ux = cand[c][0], uy = cand[c][1];
        int ok = ux * ux + uy * uy <= (V + eps) * (V + eps);
        for (int i = 0; i < n && ok; i++) ok = an[i][0] * ux + an[i][1] * uy >= b[i] - eps;
        if (!ok) continue;
        double d = (ux - rx) * (ux - rx) + (uy - ry) * (uy - ry);
        if (d < best_d) { best_d = d; best_x = ux; best_y = uy; }
    }
    if (best_d < INFINITY) {
        /* Brake first. The braking term in h assumes the full amax goes into the normal direction, but the
         * plant accelerates along (u - v): a command that also swings the tangential velocity leaves less
         * than amax to brake, and the cart drifts in (seen as ~2 mm breaches beside a zone sweeping past).
         * While the current velocity breaks a constraint, keep its tangential part and change only the
         * normal part, so all of amax brakes. shortcut: handles the worst-broken constraint only. */
        int wv = -1;
        double worst = -eps;
        for (int i = 0; i < n; i++) {
            double s = an[i][0] * p->vx + an[i][1] * p->vy - b[i];
            if (s < worst) { worst = s; wv = i; }
        }
        if (wv >= 0) {
            double nx = an[wv][0], ny = an[wv][1];
            double un = nx * best_x + ny * best_y, vn = nx * p->vx + ny * p->vy;
            double tx = p->vx - vn * nx, ty = p->vy - vn * ny, tl = sqrt(tx * tx + ty * ty);
            double tmax = V * V > un * un ? sqrt(V * V - un * un) : 0.0;
            if (tl > tmax) { tx *= tmax / tl; ty *= tmax / tl; }
            double ux = un * nx + tx, uy = un * ny + ty;
            int ok = 1;
            for (int i = 0; i < n && ok; i++) ok = an[i][0] * ux + an[i][1] * uy >= b[i] - eps;
            if (ok) {
                best_x = ux; best_y = uy;
                best_d = (ux - rx) * (ux - rx) + (uy - ry) * (uy - ry);
            }
        }
        o.ux = best_x; o.uy = best_y;
        o.verdict = best_d > 1e-9 ? VELUM_PROJECTED : VELUM_PASS;
    } else {                                                   /* no feasible point: escape the worst zone */
        int w = 0;
        for (int i = 1; i < n; i++) if (b[i] > b[w]) w = i;
        double sp_out = b[w] < V ? (b[w] > 0 ? b[w] : 0) : V;
        o.ux = an[w][0] * sp_out; o.uy = an[w][1] * sp_out;
        o.verdict = VELUM_HOLD;
    }
    /* Note for displays: on an exact boundary the answer can be PASS with active >= 0 and no ZONE
     * reason (the request was already just safe). Treat a refusal as (reason & ZONE) && active >= 0. */
    double tight = INFINITY;                                   /* binding constraint at the answer, if any */
    for (int i = 0; i < n; i++) {
        double slack = an[i][0] * o.ux + an[i][1] * o.uy - b[i];
        if (slack < 1e-6 && slack < tight) { tight = slack; o.active = i; }
    }
    /* ZONE only if a zone or wall actually shaped the answer (it binds there, or nothing
     * feasible existed); a request that the speed cap alone made safe is SPEED only. */
    if ((o.active >= 0 && o.verdict == VELUM_PROJECTED) || o.verdict == VELUM_HOLD) o.reason |= VELUM_R_ZONE;
    int rep = o.active >= 0 ? o.active : nearest;
    if (rep >= 0) { o.h = h[rep]; o.gx = an[rep][0]; o.gy = an[rep][1]; }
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

/* Clearance to the nearest zone boundary or wall, mm (negative = inside a zone or past a wall). */
static inline double velum_clearance(const struct velum_plant2 *p, const struct velum_scene *sc)
{
    double c = INFINITY;
    for (int i = 0; i < sc->nzones; i++) {
        double dx = p->x - sc->z[i].cx, dy = p->y - sc->z[i].cy, d = sqrt(dx * dx + dy * dy) - sc->z[i].r;
        if (d < c) c = d;
    }
    for (int i = 0; i < sc->nwalls; i++) {
        double d = sc->w[i].nx * p->x + sc->w[i].ny * p->y - sc->w[i].c;
        if (d < c) c = d;
    }
    return c;
}

/* True iff (x, y) is finite and clear of every keep-out zone and arena wall in sc. */
static inline int velum_pose_valid(double x, double y, const struct velum_scene *sc)
{
    if (!isfinite(x) || !isfinite(y)) return 0;
    struct velum_plant2 p = { x, y, 0.0, 0.0, VM_DISARMED };
    return velum_clearance(&p, sc) >= 0.0;
}

/* Memory-mapped simulated actuator register with seqlock snapshot protection.
 * magic == 0 && seq == 0 means fresh/uninitialized; magic == VELUM_ACTUATOR_MAGIC with even seq
 * holds a consistent (x, y) pair. Any odd seq or unknown magic is treated as corrupt. */
#define VELUM_ACTUATOR_MAGIC 0x41435456u /* "ACTV" (v2 seqlock format) */
struct velum_actuator {
    uint32_t magic;
    uint32_t seq;
    double   x, y;
};

static inline void velum_actuator_write(struct velum_actuator *a, double x, double y)
{
    uint32_t s = __atomic_load_n(&a->seq, __ATOMIC_RELAXED);
    if (s & 1u) s++;                                             /* recover to even if a prior writer died mid-write */
    __atomic_store_n(&a->seq, s + 1u, __ATOMIC_RELEASE);         /* odd: write in progress */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    a->x = x;
    a->y = y;
    __atomic_store_n(&a->magic, VELUM_ACTUATOR_MAGIC, __ATOMIC_RELEASE);
    __atomic_store_n(&a->seq, s + 2u, __ATOMIC_RELEASE);         /* even: consistent snapshot */
}

/* Returns: 0 = uninitialized (fresh boot), 1 = consistent snapshot read into *x and *y, -1 = corrupt/torn. */
static inline int velum_actuator_read(const struct velum_actuator *a, double *x, double *y)
{
    for (int tries = 0; tries < 16; tries++) {
        uint32_t s1 = __atomic_load_n(&a->seq, __ATOMIC_ACQUIRE);
        uint32_t m1 = __atomic_load_n(&a->magic, __ATOMIC_ACQUIRE);
        if (m1 == 0u && s1 == 0u) return 0;
        if (m1 != VELUM_ACTUATOR_MAGIC) return -1;
        if (s1 & 1u) continue;                                   /* writer active or crashed mid-write */
        double rx = a->x, ry = a->y;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&a->seq, __ATOMIC_ACQUIRE);
        uint32_t m2 = __atomic_load_n(&a->magic, __ATOMIC_ACQUIRE);
        if (s1 == s2 && m2 == VELUM_ACTUATOR_MAGIC) {
            *x = rx; *y = ry;
            return 1;
        }
    }
    return -1;
}
#endif
