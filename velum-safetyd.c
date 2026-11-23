/*
 * velum-safetyd: the QNX-host safety authority for VELUM.
 *  - A resource manager at /dev/velum/gate. vdev-velum (inside qvm) sends each guest
 *    request with devctl(DCMD_VELUM_REQUEST), i.e. QNX message passing; the reply carries
 *    the allowed command. The handler runs at the sender's priority (QNX priority
 *    inheritance on message passing).
 *  - A 1 kHz SCHED_FIFO control thread that owns a simulated cart. It follows the latest
 *    allowed command; if none arrives within stale_ms (e.g. the Linux guest crashed) it
 *    brakes to zero and holds: the minimum-risk manoeuvre (MRM).
 * The cart advances by the actual time between updates, so a pause in the host shows up
 * as distance travelled. The loop is paced by a periodic kernel timer pulse. Timing figures describe whatever runs this QNX instance; in a VM
 * they describe the VM, not real hardware. Exit 0 only if the run passes.
 *
 * Usage: velum-safetyd [seconds=40] [stale_ms=50] [limit=100] [amax=500]
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>   /* before dispatch.h, so RESMGR_OCB_T is iofunc_ocb_t, not void */
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>
#include "velum_gate.h"

static double g_seconds = 40.0, g_stale_ms = 50.0, g_limit = 100.0, g_amax = 500.0;

/* Latest request handled by the gate; shared by the resmgr handler and the control thread.
 * QNX mutexes use priority inheritance by default. */
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static int32_t g_out;
static uint32_t g_verdict, g_count;
static uint64_t g_cmd_t;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ---- resource manager: /dev/velum/gate ---- */

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    if (msg->i.dcmd != DCMD_VELUM_REQUEST) return ENOSYS;
    if (msg->i.nbytes < sizeof(struct velum_req)) return EINVAL;
    /* Trust what actually arrived, not what the client claims. */
    if (ctp->size < (ssize_t)(sizeof msg->i + sizeof(struct velum_req))) return EBADMSG;

    struct velum_req *r = _DEVCTL_DATA(msg->i);
    uint32_t verdict;
    int32_t out = velum_clamp(r->cmd, (int32_t)g_limit, &verdict);

    pthread_mutex_lock(&g_mtx);
    g_out = out;
    g_verdict = verdict;
    g_count++;
    g_cmd_t = now_ns();
    r->count = g_count;
    pthread_mutex_unlock(&g_mtx);
    r->out = out;
    r->verdict = verdict;

    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = sizeof *r;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof *r);
}

static void *resmgr_thread(void *arg)
{
    dispatch_t *dpp = arg;
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) { perror("dispatch_context_alloc"); exit(2); }
    for (;;) {
        dispatch_context_t *c = dispatch_block(ctp); /* on failure keep the old context */
        if (c == NULL) { perror("dispatch_block"); continue; }
        ctp = c;
        dispatch_handler(ctp);
    }
    return NULL;
}

static int start_gate(void)
{
    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t iofuncs;
    static iofunc_attr_t attr;

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) { perror("dispatch_create"); return -1; }
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.devctl = io_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0660, NULL, NULL);
    if (resmgr_attach(dpp, NULL, VELUM_GATE_PATH, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr) == -1) {
        perror("resmgr_attach " VELUM_GATE_PATH);
        return -1;
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, resmgr_thread, dpp) != 0) { perror("pthread_create"); return -1; }
    return 0;
}

/* ---- control loop ---- */

int main(int argc, char **argv)
{
    if (argc > 1) g_seconds = atof(argv[1]);
    if (argc > 2) g_stale_ms = atof(argv[2]);
    if (argc > 3) g_limit = atof(argv[3]);
    if (argc > 4) g_amax = atof(argv[4]);
    if (!(g_seconds > 0.0) || !(g_stale_ms > 0.0) || !(g_limit >= 0.0) || !(g_amax > 0.0)) {
        fprintf(stderr, "usage: velum-safetyd [seconds>0] [stale_ms>0] [limit>=0] [amax>0]\n");
        return 2;
    }
    const uint64_t period = 1000000ull; /* 1 ms */

    if (start_gate() != 0) return 2;

    /* Finer kernel tick so a 1 ms period is meaningful (system-wide; fine on a test target). */
    struct _clockperiod cp = { .nsec = 100000, .fract = 0 }, old = { 0 };
    int tick_set = ClockPeriod(CLOCK_REALTIME, &cp, &old, 0) == 0;
    if (!tick_set) ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0); /* report the tick actually in use */

    struct sched_param sp = { .sched_priority = 40 };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) fprintf(stderr, "warning: SCHED_FIFO not set\n");
    printf("velum-safetyd: gate %s up; 1 kHz SCHED_FIFO %d, kernel tick %u ns%s, stale %.0f ms, limit %.0f, amax %.0f, %.0f s\n",
           VELUM_GATE_PATH, sp.sched_priority, (unsigned)cp.nsec, tick_set ? "" : " (unchanged)",
           g_stale_ms, g_limit, g_amax, g_seconds);
    fflush(stdout);

    struct velum_plant p = { 0, 0, VM_MRM };
    const double cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    /* Periodic kernel timer -> pulse every period; the loop blocks in MsgReceivePulse.
     * One pulse per period, so the loop can't slip a period through sleep phase. */
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, sp.sched_priority, _PULSE_CODE_MINAVAIL, 0);
    timer_t tid;
    struct itimerspec it = { .it_value = { 0, (long)period }, .it_interval = { 0, (long)period } };
    if (chid == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 || timer_settime(tid, 0, &it, NULL) == -1) {
        perror("periodic timer");
        return 2;
    }
    uint64_t start = now_ns(), end = start + (uint64_t)(g_seconds * 1e9);
    uint64_t prev_t = start, updates = 0, missed = 0, max_jitter = 0, max_gap = 0, last_print = start;
    uint64_t last_cmd_t = 0, mrm_entry = 0, stop_t = 0;
    double max_compute_us = 0.0, x_at_mrm = 0.0, stop_dist = 0.0;
    unsigned mrm_episodes = 0, resumed = 0;
    uint32_t count = 0, verdict = 0;
    int32_t out = 0;
    int tracked = 0, overspeed = 0;
    enum velum_mode prev = VM_MRM;

    for (;;) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) { if (errno == EINTR) continue; perror("MsgReceivePulse"); break; }
        uint64_t c0 = ClockCycles();
        pthread_mutex_lock(&g_mtx);
        out = g_out; verdict = g_verdict; count = g_count; last_cmd_t = g_cmd_t;
        pthread_mutex_unlock(&g_mtx);
        uint64_t t = now_ns(); /* after the snapshot; velum_age() also guards the race */
        if (t >= end) break;
        uint64_t gap = t - prev_t, jitter = gap > period ? gap - period : period - gap;
        if (jitter > max_jitter) max_jitter = jitter;
        if (gap > period + period / 2) missed++; /* a whole period passed without an update */
        if (gap > max_gap) max_gap = gap;
        prev_t = t;
        updates++;

        int fresh = last_cmd_t != 0 && velum_age(t, last_cmd_t) <= (uint64_t)(g_stale_ms * 1e6);
        velum_step(&p, (double)out, fresh, g_amax, (double)gap / 1e9); /* real elapsed time */
        if (fabs(p.v) > g_limit + 1e-6) overspeed++;
        double compute_us = (double)(ClockCycles() - c0) * 1e6 / cps;
        if (compute_us > max_compute_us) max_compute_us = compute_us;

        if (p.mode == VM_TRACK) tracked = 1;
        if (prev == VM_MRM && p.mode == VM_TRACK && mrm_entry) {
            resumed++;
            printf("[%8.3f s] commands resumed after %.1f ms: TRACK\n", (t - start) / 1e9, (t - mrm_entry) / 1e6);
        }
        if (prev == VM_TRACK && p.mode == VM_MRM) {
            mrm_entry = t;
            stop_t = 0;
            x_at_mrm = p.x;
            mrm_episodes++;
            printf("[%8.3f s] MRM: no command for %.1f ms (last at %.3f s), braking from v=%.1f\n",
                   (t - start) / 1e9, velum_age(t, last_cmd_t) / 1e6, velum_age(last_cmd_t, start) / 1e9, p.v);
            fflush(stdout);
        }
        if (mrm_entry && !stop_t && fabs(p.v) < 1e-9) {
            stop_t = t;
            stop_dist = fabs(p.x - x_at_mrm);
            printf("[%8.3f s] MRM: stopped and holding at x=%.1f mm, %.1f mm after braking began (%.1f ms)\n",
                   (t - start) / 1e9, p.x, stop_dist, (t - mrm_entry) / 1e6);
            fflush(stdout);
        }
        prev = p.mode;

        if (t - last_print >= 1000000000ull) {
            last_print = t;
            printf("[%8.3f s] %-5s cmd %5d %s v %7.1f x %8.1f gate reqs %5u age %7.1f ms | max gap %.2f ms, missed %llu\n",
                   (t - start) / 1e9, p.mode == VM_TRACK ? "TRACK" : "MRM", out,
                   verdict ? "PROJ" : "PASS", p.v, p.x, count,
                   last_cmd_t ? velum_age(t, last_cmd_t) / 1e6 : -1.0, max_gap / 1e6, (unsigned long long)missed);
            fflush(stdout);
        }
    }

    if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
    uint64_t done = now_ns();
    double ran = (done - start) / 1e9;
    double mrm_delay = mrm_entry ? velum_age(mrm_entry, last_cmd_t) / 1e6 : -1.0;
    double held_s = stop_t ? (done - stop_t) / 1e9 : 0.0;
    int pass = tracked && mrm_entry && stop_t && !overspeed && fabs(p.v) < 1e-9
               && mrm_delay <= g_stale_ms + max_gap / 1e6 + 1.0 && held_s >= 1.0;
    timer_delete(tid);
    printf("SUMMARY timing: ran %.2f s, %llu updates (pulse timer, period 1 ms), missed updates (gap > 1.5 ms) %llu, "
           "max gap between updates %.2f ms, max jitter %.0f us, max compute %.1f us\n",
           ran, (unsigned long long)updates, (unsigned long long)missed,
           max_gap / 1e6, max_jitter / 1e3, max_compute_us);
    printf("SUMMARY safety: tracked %s, gate requests %u, MRM episodes %u (%u resumed), final MRM %.1f ms after last command, "
           "stopped %.1f ms / %.1f mm after braking began, held %.1f s, overspeed updates %d, final v %.3f\n",
           tracked ? "yes" : "no", count, mrm_episodes, resumed, mrm_delay,
           stop_t ? (stop_t - mrm_entry) / 1e6 : -1.0, stop_dist, held_s, overspeed, p.v);
    printf(pass ? "SAFETYD RESULT: PASS (gate answered the guest; loop kept running and brought the cart to a safe stop after commands stopped)\n"
                : "SAFETYD RESULT: FAIL\n");
    return pass ? 0 : 1;
}
