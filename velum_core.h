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

/* One request through the gate: the vdev sends cmd, velum-safetyd fills in the rest. */
#define VELUM_PASS       0u
#define VELUM_PROJECTED  1u
#define VELUM_GATE_DOWN  2u  /* gate unreachable or timed out: vdev answers out = 0 (stop) */
struct velum_req {
    int32_t  cmd;      /* proposed velocity from the guest, mm/s */
    int32_t  out;      /* velocity the gate allows */
    uint32_t verdict;  /* VELUM_PASS / VELUM_PROJECTED / VELUM_GATE_DOWN */
    uint32_t count;    /* requests the gate has handled */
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
#endif
