/* Linux-guest side of the vdev-velum register map (see vdev-velum.c). */
#ifndef VELUM_GUEST_H
#define VELUM_GUEST_H
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#define VG_CMD_VX   (0x00 / 4)
#define VG_CMD_VY   (0x04 / 4)
#define VG_COMMIT   (0x08 / 4)
#define VG_MAGIC    (0x10 / 4)
#define VG_COUNT    (0x14 / 4)
#define VG_VERDICT  (0x18 / 4)
#define VG_ACTIVE   (0x1C / 4)
#define VG_OUT_VX   (0x20 / 4)
#define VG_OUT_VY   (0x24 / 4)
#define VG_H_MM     (0x28 / 4)
#define VG_GRAD_X   (0x2C / 4)
#define VG_GRAD_Y   (0x30 / 4)
#define VG_POS_X    (0x34 / 4)
#define VG_POS_Y    (0x38 / 4)
#define VG_VEL_X    (0x3C / 4)
#define VG_VEL_Y    (0x40 / 4)
#define VG_MODE     (0x44 / 4)
#define VG_REASON   (0x48 / 4)   /* bit0 SPEED, bit1 ZONE (or wall) */
#define VG_R_SPEED  1u
#define VG_R_ZONE   2u
#define VG_GATE_DOWN 2u          /* verdict: the gate is unreachable; the vdev's other fields are placeholders */
#define VG_DISARMED 4u           /* verdict: gate not armed, every command answered stop */
#define VG_MAGIC_VALUE 0x56454C55u

struct vg_reply {
    uint32_t count, verdict;
    int32_t active, out_vx, out_vy, h_mm, grad_x, grad_y, pos_x, pos_y, vel_x, vel_y;
    uint32_t mode, reason;
};

static inline const char *vg_verdict_name(uint32_t v)
{
    return v == 0 ? "PASS" : v == 1 ? "PROJECTED" : v == 2 ? "GATE_DOWN" : v == 3 ? "HOLD" : v == 4 ? "DISARMED" : "?";
}

/* Map the device; NULL (with a message) if /dev/mem or the magic is wrong. */
static inline volatile uint32_t *vg_open(off_t base)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("open /dev/mem"); return NULL; }
    volatile uint32_t *r = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
    close(fd);
    if (r == MAP_FAILED) { perror("mmap"); return NULL; }
    if (r[VG_MAGIC] != VG_MAGIC_VALUE) { printf("no velum device at 0x%llx\n", (unsigned long long)base); return NULL; }
    return r;
}

/* Stage, commit, read back the latched reply. */
static inline struct vg_reply vg_send(volatile uint32_t *r, int32_t vx, int32_t vy)
{
    r[VG_CMD_VX] = (uint32_t)vx;
    r[VG_CMD_VY] = (uint32_t)vy;
    /* Belt and braces for ARM64: the O_SYNC /dev/mem mapping is Device-nGnRnE and every access traps to the
     * hypervisor in program order, so these fences only pin the order against compiler or future mapping changes. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    r[VG_COMMIT] = 1u;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    struct vg_reply o = {
        r[VG_COUNT], r[VG_VERDICT], (int32_t)r[VG_ACTIVE], (int32_t)r[VG_OUT_VX], (int32_t)r[VG_OUT_VY],
        (int32_t)r[VG_H_MM], (int32_t)r[VG_GRAD_X], (int32_t)r[VG_GRAD_Y], (int32_t)r[VG_POS_X],
        (int32_t)r[VG_POS_Y], (int32_t)r[VG_VEL_X], (int32_t)r[VG_VEL_Y], r[VG_MODE], r[VG_REASON],
    };
    return o;
}
#endif
