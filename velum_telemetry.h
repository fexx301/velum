/*
 * Telemetry block published by velum-safetyd for the cockpit in QNX 8.0 anonymous shared memory
 * (SHM_ANON, granted per-PID as a read-only NOFD handle via DCMD_VELUM_TELEM_HANDLE on
 * /dev/velum/telemetry and mapped with mmap_handle() — no /dev/shmem/velum-telemetry path exists).
 * The 1 kHz loop writes it with plain stores (no syscalls); readers take a consistent copy with
 * the seqlock: seq is odd while a write is in progress.
 */
#ifndef VELUM_TELEMETRY_H
#define VELUM_TELEMETRY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VELUM_TELEMETRY_PATH  "/dev/shmem/velum-telemetry"
#define VELUM_TELEMETRY_MAGIC 0x56454C54u   /* "VELT" */

struct velum_telemetry {
    uint32_t magic, seq;          /* seqlock */
    uint64_t t_ns;                /* CLOCK_MONOTONIC at publish */
    double x, y, vx, vy;          /* cart (QNX's ground truth), mm and mm/s */
    double req_x, req_y;          /* the planner's latest request, mm/s */
    double out_x, out_y;          /* what the cart is following: the filtered request, or (0,0) when not driving */
    double h, nx, ny;             /* barrier and outward normal of the binding (or nearest) constraint */
    double clear, min_clear;      /* clearance now / over the run, mm (zones and walls) */
    uint32_t mode;                /* 0 TRACK, 1 MRM (fault-latched), 2 DISARMED (standby) */
    uint32_t verdict, reason;     /* filter verdict and reason bits for the latest request */
    int32_t active;               /* binding constraint, -1 if none */
    uint32_t armed, fault;        /* operator arm, fault latch */
    uint32_t requests;            /* gate requests handled */
    uint32_t req_age_ms;          /* time since the planner's last request (UINT32_MAX: none yet) */
    uint32_t updates, missed;     /* control-loop updates, missed updates (gap > 1.5 periods) */
    uint32_t mrm_count;           /* braking episodes after lost commands, this gate process */
    double mrm_x, mrm_y, mrm_v;   /* latest episode: where braking began and the speed then (1 kHz, exact) */
    double stop_mm;               /* its stopping distance, -1 while still braking */
    char map[16];                 /* map name */
    uint32_t nzones;
    float zones[8][3];            /* cx, cy, r (mm) */
};

/* The writer copies everything after magic/seq, i.e. from offset 8. */
_Static_assert(offsetof(struct velum_telemetry, t_ns) == 8, "payload must start at offset 8");

/* Writer: odd seq, release fence, payload, even seq (release). */
static inline void velum_telemetry_publish(struct velum_telemetry *dst, const struct velum_telemetry *src)
{
    uint32_t seq = __atomic_load_n(&dst->seq, __ATOMIC_RELAXED) & ~1u; /* even, even if a killed writer left it odd */
    __atomic_store_n(&dst->seq, seq + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    /* payload after magic/seq */
    memcpy((char *)dst + 8, (const char *)src + 8, sizeof *src - 8);
    __atomic_store_n(&dst->magic, VELUM_TELEMETRY_MAGIC, __ATOMIC_RELAXED);
    __atomic_store_n(&dst->seq, seq + 2u, __ATOMIC_RELEASE);
}

/* Reader: 0 with a consistent copy, -1 if not published yet or no consistent copy (retry later). */
static inline int velum_telemetry_read(const struct velum_telemetry *src, struct velum_telemetry *dst)
{
    for (int tries = 0; tries < 16; tries++) {
        uint32_t a = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        memcpy(dst, src, sizeof *dst);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&src->seq, __ATOMIC_RELAXED) == a && dst->magic == VELUM_TELEMETRY_MAGIC) return 0;
    }
    return -1;
}
#endif
