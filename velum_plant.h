/*
 * QNX-side physical plant adapter interface for VELUM.
 *
 * In the hackathon build, velum-safetyd drives an in-process simulated 2-D cart and persists
 * its pose in a seqlock shared-memory block (/dev/shmem/velum-actuator). Moving VELUM onto a
 * real autonomous mobile robot (AMR) or clinical delivery platform leaves vdev-velum.so, the
 * 1 kHz CBF core (velum_core.h), SLM supervision, and the enforcing secpol unchanged — only
 * this 4-callback plant adapter changes to talk to QNX-attached safety-rated hardware:
 *   1. read_state():    read safety-rated wheel/joint encoders + 2-D safety LiDAR/ToF zones
 *   2. apply_velocity(): send QNX-filtered (ux, uy) setpoint to motor controller (CAN/EtherCAT)
 *   3. engage_brake():  assert fail-safe electromagnetic/dynamic brake on MRM or disarm
 *   4. heartbeat():     pet external hardware watchdog covering SLM's 15-19 ms gate restart
 *
 * All callbacks are called from the 1 kHz SCHED_FIFO 40 safety thread and must be bounded
 * and non-blocking (no heap allocation, no unbounded I/O).
 */
#ifndef VELUM_PLANT_H
#define VELUM_PLANT_H

#include <stdint.h>
#include "velum_core.h"

struct velum_plant_ops {
    void *ctx;

    /* Populate current measured pose/velocity and active keep-out zones from trusted QNX
     * sensors. Return 0 on fresh valid sensor data, or <0 to force immediate MRM braking. */
    int (*read_state)(void *ctx, struct velum_plant2 *out_pose, struct velum_scene *out_scene);

    /* Apply the CBF-verified safe velocity command (mm/s) for the current tick dt_s.
     * Return 0 on success, or <0 to latch a hardware fault and engage_brake(). */
    int (*apply_velocity)(void *ctx, double ux_mm_s, double uy_mm_s, double dt_s);

    /* Command immediate deceleration / safe stop (MRM, DISARMED, or fault latch).
     * Must be idempotent and safe to call every tick while stopped. */
    void (*engage_brake)(void *ctx, double amax_mm_s2, double dt_s);

    /* Optional external hardware watchdog pet (e.g. GPIO toggle or CAN heartbeat frame).
     * If velum-safetyd dies, missed heartbeats trip the physical brake independently during
     * SLM's 15-19 ms restart window. May be NULL in simulation. */
    void (*heartbeat)(void *ctx, uint64_t tick_ns);
};

/* Reference adapter backed by the in-process 2-D cart simulator (velum_core.h). */
struct velum_sim_plant {
    struct velum_plant2 pose;
    struct velum_scene  scene;
    double              amax;
};

static inline int velum_sim_read_state(void *ctx, struct velum_plant2 *out_pose, struct velum_scene *out_scene)
{
    const struct velum_sim_plant *sp = (const struct velum_sim_plant *)ctx;
    *out_pose = sp->pose;
    if (out_scene) *out_scene = sp->scene;
    return 0;
}

static inline int velum_sim_apply_velocity(void *ctx, double ux, double uy, double dt_s)
{
    struct velum_sim_plant *sp = (struct velum_sim_plant *)ctx;
    velum_step2(&sp->pose, ux, uy, 1, sp->amax, dt_s);
    return 0;
}

static inline void velum_sim_engage_brake(void *ctx, double amax, double dt_s)
{
    struct velum_sim_plant *sp = (struct velum_sim_plant *)ctx;
    velum_step2(&sp->pose, 0.0, 0.0, 0, amax, dt_s);
}

static inline struct velum_plant_ops velum_sim_plant_ops(struct velum_sim_plant *sp)
{
    struct velum_plant_ops ops = {
        .ctx = sp,
        .read_state = velum_sim_read_state,
        .apply_velocity = velum_sim_apply_velocity,
        .engage_brake = velum_sim_engage_brake,
        .heartbeat = NULL,
    };
    return ops;
}

#endif
