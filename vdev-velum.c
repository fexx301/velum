/*
 * vdev-velum: custom QNX Hypervisor 8.0 vdev for VELUM, a thin MMIO proxy.
 * The guest writes a proposed action to CMD. The vdev forwards it with
 * devctl(DCMD_VELUM_REQUEST) (QNX message passing) to velum-safetyd at /dev/velum/gate,
 * bounded by a 10 ms kernel timeout (TimerTimeout), and keeps the gate's answer for the
 * guest to read. If the gate is unreachable or slow, it answers out = 0, VELUM_GATE_DOWN.
 *
 * Register map (32-bit accesses only), offsets from the 'loc' base:
 *   0x00 CMD      W  proposed action (signed)
 *   0x04 OUT      R  action the gate allows (signed)
 *   0x08 VERDICT  R  0 PASS, 1 PROJECTED, 2 GATE_DOWN
 *   0x0C COUNT    R  requests the gate has handled
 *   0x10 MAGIC    R  0x56454C55 ("VELU")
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
#define REG_CMD         0x00u
#define REG_OUT         0x04u
#define REG_VERDICT     0x08u
#define REG_COUNT       0x0Cu
#define REG_MAGIC       0x10u
#define VELUM_MAGIC     0x56454C55u

#define GATE_TIMEOUT_NS 10000000ull  /* 10 ms */
#define GATE_RETRY_NS   100000000ull /* reconnect at most every 100 ms */

struct velum_state {
    int      gate_fd;
    int32_t  out;
    uint32_t verdict;
    uint32_t count;
    uint32_t down;     /* requests answered GATE_DOWN */
    uint32_t open_tries;
    uint64_t next_open_ns;
    uint64_t max_rtt_cycles;
};

static const char *const velum_options[] = { NULL };

/* Forward one request to velum-safetyd; on any failure answer "stop". */
static void velum_forward(vdev_t *vdp, struct velum_state *st, int32_t cmd)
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
            if (st->gate_fd < 0) st->next_open_ns = now + GATE_RETRY_NS;
        }
    }
    struct velum_req r = { .cmd = cmd };
    int rc = ENOENT;
    if (st->gate_fd >= 0) {
        uint64_t t0 = ClockCycles(), to = GATE_TIMEOUT_NS;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &to, NULL);
        rc = devctl(st->gate_fd, DCMD_VELUM_REQUEST, &r, sizeof r, NULL);
        uint64_t rtt = ClockCycles() - t0;
        if (rc == EOK && rtt > st->max_rtt_cycles) st->max_rtt_cycles = rtt;
        if (rc != EOK) { close(st->gate_fd); st->gate_fd = -1; }
    }
    if (rc == EOK) {
        st->out = r.out; st->verdict = r.verdict; st->count = r.count;
    } else {
        st->out = 0; st->verdict = VELUM_GATE_DOWN; st->down++;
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
        vdp->v_block.length = VELUM_SIZE;
        break;
    case VDEV_CTRL_GUEST_CONFIGURED:
        st->gate_fd = open(VELUM_GATE_PATH, O_RDWR);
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

    if (off == REG_CMD) {
        velum_forward(vdp, st, (int32_t)raw);
        if (st->verdict != VELUM_GATE_DOWN && (st->count <= 8u || st->count % 100u == 0u)) /* keep the log readable */
            vdev_logf(QL_QVM_INFO, vdp, "velum: cmd %d -> gate allows %d (%s) #%u, max round trip %.1f us",
                      (int32_t)raw, st->out, st->verdict ? "PROJECTED" : "PASS", st->count,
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

    switch (off) {
    case REG_OUT:     val = (uint32_t)st->out; break;
    case REG_VERDICT: val = st->verdict;       break;
    case REG_COUNT:   val = st->count;         break;
    case REG_MAGIC:   val = VELUM_MAGIC;       break;
    default:          val = 0u;                break;
    }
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
