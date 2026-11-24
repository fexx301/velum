/*
 * vdev-velum: custom QNX Hypervisor 8.0 vdev for VELUM, a thin MMIO proxy (2-D).
 * The guest stages a proposed velocity in CMD_VX / CMD_VY and writes COMMIT. The vdev
 * forwards it with devctl(DCMD_VELUM_REQUEST) (QNX message passing) to velum-safetyd at
 * /dev/velum/gate, bounded by a 10 ms kernel timeout (TimerTimeout), and latches the full
 * reply so every read sees one consistent answer. If the gate is unreachable or slow, it
 * answers out = (0, 0), VELUM_GATE_DOWN.
 *
 * Register map (32-bit accesses only), offsets from the 'loc' base:
 *   0x00 CMD_VX   W   proposed velocity x, mm/s (signed)      (reads back the staged value)
 *   0x04 CMD_VY   W   proposed velocity y, mm/s (signed)
 *   0x08 COMMIT   W   any value: send the staged command to the gate
 *   0x10 MAGIC    R   0x56454C55 ("VELU")
 *   0x14 COUNT    R   requests the gate has handled
 *   0x18 VERDICT  R   0 PASS, 1 PROJECTED, 2 GATE_DOWN (other fields are placeholders), 3 HOLD, 4 DISARMED
 *   0x1C ACTIVE   R   binding constraint (zones, then walls), -1 if none
 *   0x20 OUT_VX   R   allowed velocity x, mm/s
 *   0x24 OUT_VY   R   allowed velocity y, mm/s
 *   0x28 H_MM     R   barrier value of that zone, mm
 *   0x2C GRAD_X   R   refusal direction x (outward normal x1000)
 *   0x30 GRAD_Y   R   refusal direction y
 *   0x34 POS_X    R   cart position x, mm (QNX's ground truth)
 *   0x38 POS_Y    R   cart position y, mm
 *   0x3C VEL_X    R   cart velocity x, mm/s
 *   0x40 VEL_Y    R   cart velocity y, mm/s
 *   0x44 MODE     R   0 TRACK, 1 MRM (fault-latched: commands stopped while armed; re-arm needed), 2 DISARMED (standby)
 *   0x48 REASON   R   why the request was changed: bit0 SPEED, bit1 ZONE (or wall)
 *
 * qvm config:
 *   vdev velum
 *       loc mem:0xc0000000
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>
#include <qvm/vdev-core.h>
#include <qvm/guest.h>
#include <qvm/log.h>
#include <qvm/abi.h>
#include "velum_gate.h"

#define VELUM_SIZE      0x1000u
#define REG_CMD_VX      0x00u
#define REG_CMD_VY      0x04u
#define REG_COMMIT      0x08u
#define REG_MAGIC       0x10u
#define REG_FIRST_OUT   0x14u   /* 0x14..0x48: latched reply fields, see the map above */
#define REG_LAST_OUT    0x48u
#define VELUM_MAGIC     0x56454C55u

#define GATE_TIMEOUT_NS 10000000ull  /* 10 ms */
#define GATE_RETRY_NS   100000000ull /* reconnect at most every 100 ms */

struct velum_state {
    int      gate_fd;
    int      open_errno;     /* errno of the last failed open (0: none yet) */
    int32_t  stage_vx, stage_vy;
    struct velum_req last;   /* latched reply */
    uint32_t down;     /* requests answered GATE_DOWN */
    uint32_t open_tries;
    uint64_t next_open_ns;
    uint64_t max_rtt_cycles;
};

static const char *const velum_options[] = { NULL };

/* Forward one request to velum-safetyd; on any failure answer "stop". */
static void velum_forward(vdev_t *vdp, struct velum_state *st)
{
    if (st->gate_fd < 0) {
        /* The gate may start later or restart. Throttle reconnects: this runs in the vCPU
         * trap path. shortcut: open() itself is unbounded if a hung gate accepts the
         * connect; move reconnects to a vdev thread if that case matters. */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        if (now >= st->next_open_ns) {
            st->open_tries++;
            st->gate_fd = open(VELUM_GATE_PATH, O_RDWR);
            if (st->gate_fd < 0) { st->open_errno = errno; st->next_open_ns = now + GATE_RETRY_NS; }
            else st->open_errno = 0;
        }
    }
    struct velum_req r = { .cmd_vx = st->stage_vx, .cmd_vy = st->stage_vy };
    int rc = st->open_errno ? st->open_errno : ENOENT;   /* the real reason the last open failed */
    if (st->gate_fd >= 0) {
        uint64_t t0 = ClockCycles(), to = GATE_TIMEOUT_NS;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
        rc = devctl(st->gate_fd, DCMD_VELUM_REQUEST, &r, sizeof r, NULL);
        uint64_t rtt = ClockCycles() - t0;
        if (rc == EOK && rtt > st->max_rtt_cycles) st->max_rtt_cycles = rtt;
        if (rc != EOK) { close(st->gate_fd); st->gate_fd = -1; }
    }
    if (rc == EOK) {
        st->last = r;
    } else {
        uint32_t count = st->last.count;
        memset(&st->last, 0, sizeof st->last);  /* no stale state from an earlier answer */
        st->last.cmd_vx = st->stage_vx; st->last.cmd_vy = st->stage_vy;
        st->last.count = count; st->last.active = -1; st->last.verdict = VELUM_GATE_DOWN;
        st->down++;
        if (st->down <= 3u || st->down % 100u == 0u)
            vdev_logf(QL_QVM_WARN, vdp, "velum: gate %s unavailable (%s): answering stop (#%u, %u reconnect attempts)",
                      VELUM_GATE_PATH, strerror(rc), st->down, st->open_tries);
    }
}

static int velum_control(vdev_t *vdp, vdev_ctrl_options_t ctrl, const char *arg)
{
    (void)arg; /* no options: the limit now lives in velum-safetyd */
    struct velum_state *st = vdp->v_device;

    switch (ctrl) {
    case VDEV_CTRL_OPTIONS_START:
        memset(st, 0, sizeof *st); /* extra_space isn't guaranteed zeroed */
        st->gate_fd = -1;
        st->last.active = -1;
        vdp->v_block.length = VELUM_SIZE;
        break;
    case VDEV_CTRL_GUEST_CONFIGURED:
        st->gate_fd = open(VELUM_GATE_PATH, O_RDWR);
        st->open_errno = st->gate_fd < 0 ? errno : 0;
        vdev_logf(QL_QVM_INFO, vdp, "velum: ready, base 0x%llx, gate %s %s",
                  (unsigned long long)vdp->v_block.location, VELUM_GATE_PATH,
                  st->gate_fd >= 0 ? "connected" : "not available yet (will answer stop)");
        break;
    default:
        break;
    }
    return EOK;
}

static vdev_ref_status_t velum_vwrite(vdev_t *vdp, unsigned cookie,
                                      const struct qvm_state_block *vopnd,
                                      const struct qvm_state_block *oopnd,
                                      struct guest_cpu *gcp)
{
    (void)cookie;
    struct velum_state *st = vdp->v_device;
    uint64_t off = vopnd->location - vdp->v_block.location;
    uint32_t raw = 0;

    int rc = guest_cpu_read(gcp, GXF_NONE, oopnd, 1, &raw, sizeof raw);
    if (rc != EOK) return guest_cpu_to_vrs(rc);

    if (off == REG_CMD_VX) st->stage_vx = (int32_t)raw;
    else if (off == REG_CMD_VY) st->stage_vy = (int32_t)raw;
    else if (off == REG_COMMIT) {
        velum_forward(vdp, st);
        const struct velum_req *l = &st->last;
        if (l->verdict != VELUM_GATE_DOWN && (l->count <= 8u || l->count % 200u == 0u)) /* keep the log readable */
            vdev_logf(QL_QVM_INFO, vdp, "velum: cmd (%d,%d) -> gate allows (%d,%d) verdict %u reason %u active %d h %d mm, cart (%d,%d) #%u, max round trip %.1f us",
                      l->cmd_vx, l->cmd_vy, l->out_vx, l->out_vy, l->verdict, l->reason, l->active, l->h_mm,
                      l->pos_x, l->pos_y, l->count,
                      (double)st->max_rtt_cycles * 1e6 / (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec);
    }
    return VRS_NORMAL; /* writes to other registers are ignored */
}

static vdev_ref_status_t velum_vread(vdev_t *vdp, unsigned cookie,
                                     const struct qvm_state_block *vopnd,
                                     const struct qvm_state_block *oopnd,
                                     struct guest_cpu *gcp)
{
    (void)cookie;
    struct velum_state *st = vdp->v_device;
    uint64_t off = vopnd->location - vdp->v_block.location;
    uint32_t val;

    if (off == REG_MAGIC) val = VELUM_MAGIC;
    else if (off == REG_CMD_VX) val = (uint32_t)st->stage_vx;
    else if (off == REG_CMD_VY) val = (uint32_t)st->stage_vy;
    else if (off >= REG_FIRST_OUT && off <= REG_LAST_OUT && (off & 3u) == 0u) {
        /* Latched reply: one 32-bit register per field, in the order of the register map. */
        uint32_t idx = (uint32_t)(off - REG_FIRST_OUT) / 4u;
        switch (idx) {
        case 0: val = st->last.count; break;
        case 1: val = st->last.verdict; break;
        case 2: val = (uint32_t)st->last.active; break;
        case 3: val = (uint32_t)st->last.out_vx; break;
        case 4: val = (uint32_t)st->last.out_vy; break;
        case 5: val = (uint32_t)st->last.h_mm; break;
        case 6: val = (uint32_t)st->last.grad_x; break;
        case 7: val = (uint32_t)st->last.grad_y; break;
        case 8: val = (uint32_t)st->last.pos_x; break;
        case 9: val = (uint32_t)st->last.pos_y; break;
        case 10: val = (uint32_t)st->last.vel_x; break;
        case 11: val = (uint32_t)st->last.vel_y; break;
        case 12: val = st->last.mode; break;
        case 13: val = st->last.reason; break;
        default: val = 0u; break;
        }
    } else val = 0u;
    int rc = guest_cpu_write(gcp, GXF_NONE, oopnd, 1, &val, sizeof val);
    return (rc == EOK) ? VRS_NORMAL : guest_cpu_to_vrs(rc);
}

static struct vdev_factory velum_factory = {
    .control       = velum_control,
    .vread         = velum_vread,
    .vwrite        = velum_vwrite,
    .option_list   = velum_options,
    .name          = NULL, /* taken from the shared object name: "velum" */
    .factory_flags = VFF_MUTEX | VFF_VDEV_MEM | VFF_INTR_NO,
    .acc_sizes     = 1u << 4,
    .extra_space   = sizeof(struct velum_state),
};

static void __attribute__((constructor)) velum_register(void)
{
    vdev_register_factory(&velum_factory, QVM_VDEV_ABI);
}
