/*
 * The Linux-side planner's decision logic, shared by the guest planner and the host trainer
 * so both compute exactly the same thing:
 *  - vp_observe(): turns the goal and QNX's last gate reply into features,
 *  - vp_expert():  the hand-written sticky-slide rule,
 *  - vp_forward(): a small neural network (11 -> 16 -> 16 -> 2, tanh) trained by imitation
 *                  of that rule (see train_policy.c); weights in velum_policy_weights.h.
 * Both output a heading (unit vector). The network is untrusted: it can be wrong, and QNX's
 * gate keeps the cart safe either way.
 */
#ifndef VELUM_POLICY_H
#define VELUM_POLICY_H
#include <math.h>

#define VP_IN  11
#define VP_H   16
#define VP_OUT 2

/* What the planner knows each tick: the goal, and QNX's last reply. */
struct vp_obs {
    double px, py;          /* cart position, from QNX, mm */
    double vx, vy;          /* cart velocity, from QNX, mm/s */
    double bx, by;          /* goal (the bay), mm */
    int refused;            /* last reply: a real zone/wall refusal (reason ZONE and a binding constraint) */
    double h;               /* last reply: barrier of the binding or nearest constraint, mm */
    double nx, ny;          /* last reply: its outward normal */
    double prev_x, prev_y;  /* the planner's previous heading */
};

static inline double vp_goal_dist(const struct vp_obs *o) { return hypot(o->bx - o->px, o->by - o->py); }

static inline void vp_features(const struct vp_obs *o, double vmax, double f[VP_IN])
{
    double gx = o->bx - o->px, gy = o->by - o->py, gd = hypot(gx, gy) + 1e-9;
    double h = o->h < 0 ? 0 : (o->h > 300 ? 300 : o->h);
    f[0] = gx / gd; f[1] = gy / gd; f[2] = (gd > 1000 ? 1000 : gd) / 1000.0;
    f[3] = o->refused ? 1.0 : 0.0; f[4] = h / 300.0; f[5] = o->nx; f[6] = o->ny;
    f[7] = o->vx / vmax; f[8] = o->vy / vmax; f[9] = o->prev_x; f[10] = o->prev_y;
}

/* The expert: head for the goal; on a real refusal slide along the boundary (on the side
 * nearer the goal) and keep sliding that way while the goal is behind it and h < 100 mm. */
static inline void vp_expert(const struct vp_obs *o, int *side, double *hx, double *hy)
{
    double gx = o->bx - o->px, gy = o->by - o->py, gd = hypot(gx, gy) + 1e-9;
    double ux = gx / gd, uy = gy / gd;
    int behind = ux * o->nx + uy * o->ny < 0.0;
    if (behind && (o->refused || (*side != 0 && o->h < 100.0))) {
        if (*side == 0) *side = (-o->ny * ux + o->nx * uy) >= 0.0 ? 1 : -1;
        ux = *side * -o->ny; uy = *side * o->nx;
    } else *side = 0;
    *hx = ux; *hy = uy;
}

/* Network weights (float to keep the guest binary small). */
struct vp_net {
    float w1[VP_H][VP_IN], b1[VP_H];
    float w2[VP_H][VP_H], b2[VP_H];
    float w3[VP_OUT][VP_H], b3[VP_OUT];
};

/* Forward pass; writes the heading (normalised) and, if wanted, the hidden activations. */
static inline void vp_forward(const struct vp_net *n, const double f[VP_IN], double *hx, double *hy,
                              double a1[VP_H], double a2[VP_H])
{
    double t1[VP_H], t2[VP_H], o[VP_OUT];
    for (int i = 0; i < VP_H; i++) {
        double s = n->b1[i];
        for (int j = 0; j < VP_IN; j++) s += n->w1[i][j] * f[j];
        t1[i] = tanh(s);
    }
    for (int i = 0; i < VP_H; i++) {
        double s = n->b2[i];
        for (int j = 0; j < VP_H; j++) s += n->w2[i][j] * t1[j];
        t2[i] = tanh(s);
    }
    for (int i = 0; i < VP_OUT; i++) {
        double s = n->b3[i];
        for (int j = 0; j < VP_H; j++) s += n->w3[i][j] * t2[j];
        o[i] = s;
    }
    double m = hypot(o[0], o[1]) + 1e-9;
    *hx = o[0] / m; *hy = o[1] / m;
    if (a1) for (int i = 0; i < VP_H; i++) a1[i] = t1[i];
    if (a2) for (int i = 0; i < VP_H; i++) a2[i] = t2[i];
}

/* Speed along the heading: cruise, easing in over the last 150 mm. */
static inline double vp_speed(double goal_dist, double cruise)
{
    return goal_dist < 150.0 ? fmax(40.0, cruise * goal_dist / 150.0) : cruise;
}
#endif
