/*
 * Host-side simulation shared by train_policy.c and bench.c: scenes, and one episode of a
 * planner driving the cart through a safety layer, with the same timing as the QNX setup
 * (planner every 10 ms, plant + safety every 1 ms).
 *
 * Planners (all see the same things: the goal and the safety layer's last reply; no map):
 *   SIM_EXPERT  the hand-written sticky-slide rule (vp_expert)
 *   SIM_NET     the trained network (vp_forward)
 *   SIM_NOFB    straight at the goal, ignoring replies
 * Safety layers:
 *   SAFETY_CBF       VELUM: project every request onto the safe set (velum_filter), every tick
 *   SAFETY_ESTOP     conventional stop-and-replan: an unsafe request (one a zone or wall would
 *                    have to change) triggers a brake to zero and a short replanning pause; the
 *                    planner then gets that stop as a refusal (its normal recomputed from the
 *                    cart's current position) and, the moment the stop clears, decides afresh.
 *                    Requests that are only too fast are capped, as in VELUM.
 */
#ifndef VELUM_SIM_H
#define VELUM_SIM_H
#include <string.h>
#include "velum_core.h"
#include "velum_policy.h"

enum sim_planner { SIM_EXPERT, SIM_NET, SIM_NOFB };
enum sim_safety  { SAFETY_CBF, SAFETY_ESTOP };

struct sim_task { struct velum_scene sc; double sx, sy, bx, by; };

struct sim_result {
    int reached;            /* got within 30 mm of the goal */
    double time_s;          /* time to goal (or the time limit) */
    double stopped_s;       /* time spent (nearly) stationary before the goal, after the first 0.3 s */
    double min_clear;       /* min clearance to any zone or wall, mm */
    int interventions;      /* CBF: planner ticks whose request a zone/wall changed; ESTOP: stops */
    int cmds;               /* planner ticks */
    int side_flips;         /* expert rule: slide direction reversed without first releasing */
};

/* Arena walls, 2000 x 1000 mm. */
static inline void sim_arena(struct velum_scene *sc)
{
    sc->nwalls = 4;
    sc->w[0] = (struct velum_wall){ 1, 0, 0 };  sc->w[1] = (struct velum_wall){ -1, 0, -2000 };
    sc->w[2] = (struct velum_wall){ 0, 1, 0 };  sc->w[3] = (struct velum_wall){ 0, -1, -1000 };
}

/* Optional: called every simulated millisecond (for recording traces). NULL in the benchmark and trainer. */
typedef void (*sim_step_fn)(int ms, const struct velum_plant2 *p, double rx, double ry, double ux, double uy, int stopped,
                            int interventions);
static sim_step_fn sim_on_step = NULL;

/* Feedback ablation (train_policy.c --blind): the planner's features lose QNX's refusal flag, h and
 * normal (the expert, which labels the data, still sees them). 0 everywhere else. */
static int sim_blind_feedback = 0;

/* Called for every planner tick with the features and the expert's heading (for training). */
typedef void (*sim_record_fn)(const double f[VP_IN], double ex, double ey);

static inline struct sim_result sim_run(enum sim_planner pl, enum sim_safety sf, const struct vp_net *net,
                                        const struct sim_task *t, const struct velum_params *k,
                                        double cruise, double time_limit, sim_record_fn rec, int rec_every)
{
    struct velum_plant2 p = { t->sx, t->sy, 0, 0, VM_TRACK };
    struct velum_filter_out last = velum_filter(&p, &t->sc, k, 0, 0);
    double gx0 = t->bx - t->sx, gy0 = t->by - t->sy, g0 = hypot(gx0, gy0) + 1e-9;
    struct vp_obs o = { .bx = t->bx, .by = t->by, .prev_x = gx0 / g0, .prev_y = gy0 / g0 };
    int side = 0, estop = 0, estop_hold_ms = 0, tick_now = 0;
    double srx = 0, sry = 0;                                       /* the request that triggered the stop */
    struct sim_result r = { 0, time_limit, 0, INFINITY, 0, 0, 0 };
    double rx = 0, ry = 0;
    int limit_ms = (int)(time_limit * 1000.0);
    for (int ms = 0; ms < limit_ms; ms++) {
        if (ms % 10 == 0 || tick_now) {                            /* planner tick (or right after a stop clears) */
            tick_now = 0;
            o.px = p.x; o.py = p.y; o.vx = p.vx; o.vy = p.vy;
            o.refused = (last.reason & VELUM_R_ZONE) && last.active >= 0;
            o.h = last.h; o.nx = last.gx; o.ny = last.gy;
            double gd = vp_goal_dist(&o);
            if (gd <= 30.0) { r.reached = 1; r.time_s = ms / 1000.0; break; }
            double f[VP_IN], ex, ey, hx, hy;
            vp_features(&o, k->vmax, f);
            if (sim_blind_feedback) f[3] = f[4] = f[5] = f[6] = 0.0;
            int prev_side = side;
            vp_expert(&o, &side, &ex, &ey);                        /* label / expert decision */
            if (prev_side != 0 && side != 0 && side != prev_side) r.side_flips++;
            if (rec && (ms / 10) % rec_every == 0) rec(f, ex, ey);
            if (pl == SIM_EXPERT) { hx = ex; hy = ey; }
            else if (pl == SIM_NET) vp_forward(net, f, &hx, &hy, NULL, NULL);
            else { hx = (o.bx - o.px) / gd; hy = (o.by - o.py) / gd; }
            double sp = vp_speed(gd, cruise);
            rx = (int)(sp * hx); ry = (int)(sp * hy);              /* truncated, as the guest sends it */
            o.prev_x = hx; o.prev_y = hy;
            r.cmds++;
            if (sf == SAFETY_CBF) {
                last = velum_filter(&p, &t->sc, k, rx, ry);        /* the gate's reply */
                if ((last.reason & VELUM_R_ZONE) && last.active >= 0) r.interventions++;
            } else {
                /* The stop-and-replan planner hears about a refusal only through a stop. */
                if (estop) {                                       /* stopping: the refusal, from where the cart is now */
                    last = velum_filter(&p, &t->sc, k, srx, sry);
                    last.reason |= VELUM_R_ZONE;
                    if (last.active < 0) last.active = 0;          /* the stop itself is the refusal */
                } else last = velum_filter(&p, &t->sc, k, rx, ry); /* its refusal (if any) and proximity */
            }
        }
        double ux, uy;
        if (sf == SAFETY_CBF) {
            struct velum_filter_out f = velum_filter(&p, &t->sc, k, rx, ry); /* safetyd re-applies it */
            ux = f.ux; uy = f.uy;
        } else {
            struct velum_filter_out f = velum_filter(&p, &t->sc, k, rx, ry);
            if (!estop && (f.reason & VELUM_R_ZONE)) {             /* unsafe request: stop */
                estop = 1; estop_hold_ms = 0; srx = rx; sry = ry; r.interventions++;
            }
            if (estop) {
                ux = uy = 0.0;                                     /* brake to zero */
                if (hypot(p.vx, p.vy) < 1e-6 && ++estop_hold_ms >= 200) { estop = 0; tick_now = 1; } /* 200 ms to replan, then decide afresh */
            } else { ux = f.ux; uy = f.uy; }                       /* safe: only the speed cap applies */
        }
        velum_step2(&p, ux, uy, 1, k->amax, 0.001);
        if (sim_on_step) sim_on_step(ms, &p, rx, ry, ux, uy, sf == SAFETY_ESTOP && estop, r.interventions);
        double c = velum_clearance(&p, &t->sc);
        if (c < r.min_clear) r.min_clear = c;
        if (ms > 300 && hypot(p.vx, p.vy) < 5.0) r.stopped_s += 0.001;
    }
    return r;
}
#endif
