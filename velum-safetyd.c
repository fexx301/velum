/*
 * velum-safetyd: the QNX-host safety authority for VELUM.
 *  - A resource manager at /dev/velum/gate. vdev-velum (inside qvm) sends each guest
 *    request with devctl(DCMD_VELUM_REQUEST), i.e. QNX message passing. The reply carries
 *    the allowed velocity, the verdict, the binding keep-out zone, its barrier value and
 *    refusal direction, and the cart's state. The handler runs at the sender's priority
 *    (QNX priority inheritance on message passing).
 *  - An operator node at /dev/velum/operator (owner-only): write "arm" or "disarm". The gate
 *    starts DISARMED; arming is refused unless the planner is sending fresh commands and the
 *    restored pose is valid. If commands stop while armed (guest crash or stall) or the
 *    control-loop update gap exceeds dt_max (10 ms) while armed/moving, the loop brakes (MRM)
 *    and latches DISARMED: every reply is out = (0,0), verdict DISARMED, until the operator
 *    re-arms, even for a restarted guest. A restarted velum-safetyd also comes up DISARMED.
 *  - The cart's position is published to a simulated actuator register (/dev/shmem/velum-actuator,
 *    memory-mapped seqlock) every tick; on start a consistent snapshot is validated against the
 *    configured scene before accepting it (held, v = 0). Corrupt or out-of-bounds state latches
 *    a restore fault and refuses arming.
 *  - A 1 kHz SCHED_FIFO control thread (fail-closed if SCHED_FIFO cannot be acquired), paced by
 *    a periodic kernel timer pulse, that owns a simulated 2-D cart. Every tick it re-applies the
 *    CBF filter to the latest request against the cart's current state, so safety holds between
 *    requests too. Blocking log writes are offloaded to a low-priority logger thread via a
 *    lock-free ring buffer.
 * The cart advances by the actual time between updates. Timing figures describe whatever
 * runs this QNX instance; in a VM they describe the VM, not real hardware.
 * Two verdicts: SAFETY (moved, never in a zone, never over vmax, no active dt_max overruns)
 * and CRASH (the run ended with commands stopped: braked within stale_ms and held; NOT OBSERVED
 * if commands never stopped). Exit 0 only if SAFETY passes and CRASH didn't fail.
 *
 * Usage: velum-safetyd [seconds=40] [stale_ms=50] [vmax=150] [amax=500] [map=bay] [operator_uid=0] [gate_uid=0]
 * Maps (velum_maps.h, shared with bench.c): open | bay | narrow | offset | blocked | dynamic;
 * arena 2000 x 1000 mm with walls; the cart starts at (150, 500), the bay is at (1850, 500).
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>   /* before dispatch.h, so RESMGR_OCB_T is iofunc_ocb_t, not void */
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/syspage.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/trace.h>
#include <secpol/secpol.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include "velum_gate.h"
#include "velum_maps.h"
#include "velum_telemetry.h"

static double g_seconds = 40.0, g_stale_ms = 50.0;
/* Kernel-trace user events (tracelogger/traceprinter), on state transitions only: never per tick. */
enum { VT_GATE_UP = 1, VT_RESTORE, VT_ARM, VT_DISARM, VT_MRM, VT_STOPPED, VT_TRACK, VT_ZONE_ON, VT_ZONE_OFF, VT_DENIED, VT_ZONE_UPD };
static void vtrace(int code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void vtrace(int code, const char *fmt, ...)
{
    char buf[128];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, sizeof buf - 1, fmt, ap); va_end(ap);
    if (n > 0 && n < (int)sizeof buf - 2 && n % 4 == 0) { buf[n] = ' '; buf[n + 1] = 0; } /* traceprinter drops STR when len % 4 == 0 */
    TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, _NTO_TRACE_USERFIRST + code, buf); /* no-op cost when nothing is logging */
}

/* Lock-free SPSC ring buffer so the 1 kHz SCHED_FIFO control thread never blocks on stdout IPC. */
#define LOG_RING_CAP 64u
#define LOG_LINE_MAX 256u
static char     g_log_ring[LOG_RING_CAP][LOG_LINE_MAX];
static uint32_t g_log_head, g_log_tail, g_log_dropped;
static int      g_log_stop;

static void log_push(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_push(const char *fmt, ...)
{
    uint32_t head = __atomic_load_n(&g_log_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&g_log_tail, __ATOMIC_ACQUIRE);
    if ((uint32_t)(head - tail) >= LOG_RING_CAP) {
        __atomic_add_fetch(&g_log_dropped, 1u, __ATOMIC_RELAXED);
        return;
    }
    char *slot = g_log_ring[head & (LOG_RING_CAP - 1u)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(slot, LOG_LINE_MAX, fmt, ap);
    va_end(ap);
    __atomic_store_n(&g_log_head, head + 1u, __ATOMIC_RELEASE);
}

static void log_drain_once(void)
{
    int wrote = 0;
    for (;;) {
        uint32_t tail = __atomic_load_n(&g_log_tail, __ATOMIC_RELAXED);
        uint32_t head = __atomic_load_n(&g_log_head, __ATOMIC_ACQUIRE);
        if (tail == head) break;
        fputs(g_log_ring[tail & (LOG_RING_CAP - 1u)], stdout);
        __atomic_store_n(&g_log_tail, tail + 1u, __ATOMIC_RELEASE);
        wrote = 1;
    }
    if (wrote) fflush(stdout);
}

static void *logger_thread(void *arg)
{
    (void)arg;
    struct sched_param sp = { .sched_priority = 10 };
    (void)pthread_setschedparam(pthread_self(), SCHED_RR, &sp); /* best effort: lower than 1 kHz prio 40 */
    struct timespec nap = { 0, 20000000L }; /* 20 ms */
    while (!__atomic_load_n(&g_log_stop, __ATOMIC_ACQUIRE)) {
        log_drain_once();
        nanosleep(&nap, NULL);
    }
    log_drain_once();
    return NULL;
}

static struct velum_params g_k = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };
static struct velum_scene g_scene;   /* set from the map argument (velum_maps.h); default 'bay' */
static const char *g_map = "bay";

/* Shared between the resmgr handler and the control thread (QNX mutexes use priority
 * inheritance by default): the latest raw request and the cart's latest state. */
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static double g_req_x, g_req_y;
static uint32_t g_count;
static uint64_t g_req_t;
static struct velum_plant2 g_cart = { 150.0, 500.0, 0.0, 0.0, VM_DISARMED };
static int g_armed;                  /* 0 at start: the operator arms */
static int g_fault;                  /* 1 = latched fault (MRM); cleared by arm unless g_restore_fault */
static int g_restore_fault;          /* 1 = corrupt or out-of-scene actuator state on startup: refuse arm */
static int g_shutting_down;          /* 1 = control loop exited: refuse drive commands immediately */
static int g_patrol;                 /* 1 = smooth moving-human patrol active (default on 'dynamic' map) */
static int g_tel_fd = -1;            /* anonymous SHM_ANON telemetry fd (sealed handles only; no /dev/shmem path) */

/* QNX security policy: the policy, not this code, decides which client types may arm/disarm (velum:arm),
 * send cart commands (velum:request), and obtain read-only sealed telemetry handles (velum:telemetry).
 * With no policy loaded (a dev host), root is allowed, as before.
 * The object type is this process's own type, so a rule reads "allow X velum_gate_t:velum { arm };". */
static secpol_permission_t *g_perm_arm, *g_perm_request, *g_perm_telemetry;
static uint32_t g_self_type;
static int g_operator_uid = 0;          /* owner of /dev/velum/operator (root unless given) */
static int g_gate_uid = 0;              /* non-root UID to drop to (e.g. 1008 velumgate); 0 = keep current UID */
static unsigned g_denied_arm, g_denied_request, g_denied_telemetry;
static int permitted(resmgr_context_t *ctp, const secpol_permission_t *perm)
{
    return perm && secpol_check_permission(&ctp->info, g_self_type, perm) == 0;   /* no handle: fail closed */
}
static const char *g_disarm_why = "startup";

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int32_t clamp_i32(double v)
{
    if (!(v == v)) return 0;               /* NaN */
    if (v > 2.0e9) return 2000000000;
    if (v < -2.0e9) return -2000000000;
    return (int32_t)lround(v);
}

/* ---- resource manager: /dev/velum/gate ---- */

static int io_open_gate(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    if ((msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR)) != 0 && !permitted(ctp, g_perm_request)) {
        if (g_denied_request++ % 1000 == 0)
            printf("velum-safetyd: open %s DENIED by the security policy (pid %d, %u so far)\n",
                   VELUM_GATE_PATH, ctp->info.pid, g_denied_request), fflush(stdout);
        return EPERM;
    }
    return iofunc_open_default(ctp, msg, handle, extra);
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    if (msg->i.dcmd != DCMD_VELUM_REQUEST) return ENOSYS;
    if (!permitted(ctp, g_perm_request)) {                 /* only types the policy allows may command the cart */
        if (g_denied_request++ % 1000 == 0)
            printf("velum-safetyd: cart command DENIED by the security policy (pid %d, %u so far)\n", ctp->info.pid, g_denied_request), fflush(stdout);
        return EPERM;
    }
    if (msg->i.nbytes < sizeof(struct velum_req)) return EINVAL;
    /* Trust what actually arrived, not what the client claims. */
    if (ctp->size < (ssize_t)(sizeof msg->i + sizeof(struct velum_req))) return EBADMSG;

    struct velum_req *r = _DEVCTL_DATA(msg->i);
    pthread_mutex_lock(&g_mtx);
    if (g_shutting_down) {
        pthread_mutex_unlock(&g_mtx);
        return ENODEV;                                     /* control loop stopped: vdev fails closed (GATE_DOWN) */
    }
    struct velum_plant2 cart = g_cart;
    struct velum_scene sc = g_scene;                       /* atomic snapshot for live moving/resized zones */
    int armed = g_armed;                 /* same snapshot as the cart: verdict and mode agree */
    g_req_x = r->cmd_vx;
    g_req_y = r->cmd_vy;
    g_count++;
    g_req_t = now_ns();
    uint32_t count = g_count;
    pthread_mutex_unlock(&g_mtx);

    struct velum_filter_out f = velum_filter(&cart, &sc, &g_k, r->cmd_vx, r->cmd_vy);
    r->out_vx = armed ? clamp_i32(f.ux) : 0;
    r->out_vy = armed ? clamp_i32(f.uy) : 0;
    r->verdict = armed ? f.verdict : VELUM_DISARMED;
    r->count = count;
    r->active = f.active;
    r->h_mm = clamp_i32(f.h);
    r->grad_x = clamp_i32(f.gx * 1000.0);
    r->grad_y = clamp_i32(f.gy * 1000.0);
    r->pos_x = clamp_i32(cart.x);
    r->pos_y = clamp_i32(cart.y);
    r->vel_x = clamp_i32(cart.vx);
    r->vel_y = clamp_i32(cart.vy);
    r->mode = (uint32_t)cart.mode;
    r->reason = f.reason;

    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = sizeof *r;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof *r);
}

/* ---- sealed telemetry handle dispenser: /dev/velum/telemetry ---- */

static int io_open_telemetry(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    if ((msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR)) != 0 && !permitted(ctp, g_perm_telemetry)) {
        if (g_denied_telemetry++ % 100 == 0)
            printf("velum-safetyd: open %s DENIED by the security policy (pid %d)\n",
                   VELUM_TELEMETRY_DEV, ctp->info.pid), fflush(stdout);
        return EPERM;
    }
    return iofunc_open_default(ctp, msg, handle, extra);
}

static int io_devctl_telemetry(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    if (msg->i.dcmd != DCMD_VELUM_TELEM_HANDLE) return ENOSYS;
    if (!permitted(ctp, g_perm_telemetry)) return EPERM;
    if (g_tel_fd < 0) return ENODEV;
    if (msg->i.nbytes < sizeof(struct velum_telem_handle)) return EINVAL;

    struct velum_telem_handle *th = _DEVCTL_DATA(msg->i);
    memset(th, 0, sizeof *th);
    if (shm_create_handle(g_tel_fd, ctp->info.pid, O_RDONLY, &th->handle, SHM_CREATE_HANDLE_OPT_NOFD) == -1)
        return errno;
    th->size = (uint32_t)sizeof(struct velum_telemetry);

    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = sizeof *th;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof *th);
}

/* ---- operator node: /dev/velum/operator ---- */

static int io_open_operator(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    if ((msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR)) != 0 && !permitted(ctp, g_perm_arm)) {
        g_denied_arm++;
        printf("velum-safetyd: open %s DENIED by the security policy (pid %d)\n", VELUM_OPERATOR_PATH, ctp->info.pid);
        fflush(stdout);
        vtrace(VT_DENIED, "DENIED open operator from pid %d (security policy)", ctp->info.pid);
        return EPERM;
    }
    return iofunc_open_default(ctp, msg, handle, extra);
}

static int io_write_operator(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (!permitted(ctp, g_perm_arm)) {                     /* arm/disarm/zone: only the operator's type */
        g_denied_arm++;
        printf("velum-safetyd: operator command DENIED by the security policy (pid %d)\n", ctp->info.pid); fflush(stdout);
        vtrace(VT_DENIED, "DENIED operator command from pid %d (security policy)", ctp->info.pid);
        return EPERM;
    }
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char buf[64];
    size_t n = nbytes < sizeof buf - 1 ? nbytes : sizeof buf - 1;
    if (resmgr_msgread(ctp, buf, n, sizeof msg->i) == -1) return errno;
    buf[n] = 0;
    for (size_t i = 0; i < n; i++) if (buf[i] == '\n' || buf[i] == '\r') { buf[i] = 0; break; }
    size_t len = strlen(buf);
    while (len > 0 && buf[len - 1] == ' ') buf[--len] = 0;

    int rc = EOK, zidx = -1;
    double zrad = 0.0;
    pthread_mutex_lock(&g_mtx);
    uint64_t age = g_req_t ? velum_age(now_ns(), g_req_t) : UINT64_MAX;
    if (strcmp(buf, "arm") == 0) {
        if (g_shutting_down) {
            rc = ENODEV; printf("velum-safetyd: arm refused: gate shutting down\n");
        } else if (g_restore_fault) {
            rc = EPERM; printf("velum-safetyd: arm refused: invalid or corrupt restored actuator pose\n");
        } else if (age <= (uint64_t)(g_stale_ms * 1e6)) {
            g_armed = 1; g_fault = 0; printf("velum-safetyd: ARMED by the operator\n"); vtrace(VT_ARM, "ARM by the operator");
        } else {
            rc = EAGAIN; printf("velum-safetyd: arm refused: no fresh commands from the planner\n");
        }
    } else if (strcmp(buf, "disarm") == 0) {
        g_armed = 0;
        if (!g_restore_fault) g_fault = 0;
        g_disarm_why = "operator";
        printf("velum-safetyd: DISARMED by the operator\n");
        vtrace(VT_DISARM, "DISARM by the operator");
    } else if (sscanf(buf, "zone %d %lf", &zidx, &zrad) == 2) {
        if (zidx < 0 || zidx >= g_scene.nzones || !isfinite(zrad) || zrad < 60.0 || zrad > 350.0) {
            rc = EINVAL;
            printf("velum-safetyd: zone update refused: out of bounds (idx %d, r %.1f)\n", zidx, zrad);
        } else {
            double dist = hypot(g_cart.x - g_scene.z[zidx].cx, g_cart.y - g_scene.z[zidx].cy);
            if (dist < zrad + 15.0) {
                rc = EINVAL;
                printf("velum-safetyd: zone %d resize to %.0f mm refused: cart only %.1f mm from center\n", zidx, zrad, dist);
            } else {
                g_scene.z[zidx].r = zrad;
                printf("velum-safetyd: operator updated zone %d radius -> %.0f mm\n", zidx, zrad);
                vtrace(VT_ZONE_UPD, "ZONE %d radius %.0f mm", zidx, zrad);
            }
        }
    } else if (strcmp(buf, "patrol on") == 0) {
        g_patrol = 1;
        printf("velum-safetyd: operator enabled dynamic obstacle patrol\n");
    } else if (strcmp(buf, "patrol off") == 0) {
        g_patrol = 0;
        for (int i = 0; i < g_scene.nzones; i++) { g_scene.z[i].vx = 0.0; g_scene.z[i].vy = 0.0; }
        printf("velum-safetyd: operator paused dynamic obstacle patrol\n");
    } else rc = EINVAL;
    pthread_mutex_unlock(&g_mtx);
    fflush(stdout);
    if (rc != EOK) return rc;
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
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
    cfuncs.open = io_open_gate;
    iofuncs.devctl = io_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0660, NULL, NULL);
    /* secpol_resmgr_attach: with a security policy, its mount_point rule may set the node's Unix permissions
     * (the kernel's channel rules already limit who can connect); without one, this is resmgr_attach. */
    if (secpol_resmgr_attach(NULL, dpp, NULL, VELUM_GATE_PATH, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &attr, NULL) == -1) {
        perror("resmgr_attach " VELUM_GATE_PATH);
        return -1;
    }
    static resmgr_connect_funcs_t ocfuncs;
    static resmgr_io_funcs_t oiofuncs;
    static iofunc_attr_t oattr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &ocfuncs, _RESMGR_IO_NFUNCS, &oiofuncs);
    ocfuncs.open = io_open_operator;
    oiofuncs.write = io_write_operator;
    iofunc_attr_init(&oattr, S_IFCHR | 0600, NULL, NULL);       /* owner only: the operator boundary */
    oattr.uid = (uid_t)g_operator_uid; oattr.gid = (gid_t)g_operator_uid;
    /* With a security policy, its mount_point rule sets who owns the operator node (the operator login);
     * without one this is resmgr_attach (root, 0600). */
    bool perms_from_policy = false;
    if (secpol_resmgr_attach(NULL, dpp, NULL, VELUM_OPERATOR_PATH, _FTYPE_ANY, 0, &ocfuncs, &oiofuncs, &oattr,
                             &perms_from_policy) == -1) {
        perror("resmgr_attach " VELUM_OPERATOR_PATH);
        return -1;
    }
    if (perms_from_policy)
        printf("velum-safetyd: %s owner %u:%u, mode %o, set by the security policy\n", VELUM_OPERATOR_PATH,
               (unsigned)oattr.uid, (unsigned)oattr.gid, (unsigned)(oattr.mode & 0777));

    static resmgr_connect_funcs_t tcfuncs;
    static resmgr_io_funcs_t tiofuncs;
    static iofunc_attr_t tattr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &tcfuncs, _RESMGR_IO_NFUNCS, &tiofuncs);
    tcfuncs.open = io_open_telemetry;
    tiofuncs.devctl = io_devctl_telemetry;
    iofunc_attr_init(&tattr, S_IFCHR | 0444, NULL, NULL);       /* read-only sealed handle dispenser */
    if (secpol_resmgr_attach(NULL, dpp, NULL, VELUM_TELEMETRY_DEV, _FTYPE_ANY, 0, &tcfuncs, &tiofuncs, &tattr, NULL) == -1) {
        perror("resmgr_attach " VELUM_TELEMETRY_DEV);
        return -1;
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, resmgr_thread, dpp) != 0) { perror("pthread_create"); return -1; }
    return 0;
}

/* ---- control loop ---- */

static const char *verdict_name(uint32_t v)
{
    return v == VELUM_PASS ? "PASS" : v == VELUM_PROJECTED ? "PROJ" : v == VELUM_HOLD ? "HOLD" : "?";
}

/* Optional per-tick timing record (VELUM_TIMING_CSV=path): gap since the previous update and compute time, kept in a
 * pre-faulted RAM buffer (no syscalls in the loop) and written with percentiles after the loop ends. With it set,
 * SIGTERM/SIGINT end the loop cleanly, so a gate killed with slay still writes its record. Unset: no change. */
struct vtick { uint32_t gap_ns, compute_ns; };
static volatile sig_atomic_t g_stop;
static void on_stop(int sig) { (void)sig; g_stop = 1; }
static int cmp_u32(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
static void timing_report(const char *path, const struct vtick *tk, size_t n, size_t dropped, double cps, uint64_t period, unsigned tick_ns)
{
    FILE *fp = fopen(path, "w");
    if (!fp) { perror("VELUM_TIMING_CSV"); return; }
    fprintf(fp, "# velum-safetyd per-tick timing: cycles_per_sec=%.0f period_ns=%llu kernel_tick_ns=%u ticks=%zu dropped=%zu\n",
            cps, (unsigned long long)period, tick_ns, n, dropped);
    fprintf(fp, "tick,gap_ns,compute_ns\n");
    for (size_t i = 0; i < n; i++) fprintf(fp, "%zu,%u,%u\n", i, tk[i].gap_ns, tk[i].compute_ns);
    fclose(fp);
    if (n == 0) return;
    uint32_t *v = malloc(n * sizeof *v);
    if (!v) return;
    for (int k = 0; k < 2; k++) {
        for (size_t i = 0; i < n; i++) v[i] = k ? tk[i].compute_ns : tk[i].gap_ns;
        qsort(v, n, sizeof *v, cmp_u32);
        #define PCT(q) (v[(size_t)((q) * (double)(n - 1))] / 1e3)
        printf("TIMING %s (us, %zu ticks): p50 %.1f  p95 %.1f  p99 %.1f  p99.9 %.1f  max %.1f\n",
               k ? "compute" : "gap", n, PCT(0.5), PCT(0.95), PCT(0.99), PCT(0.999), v[n - 1] / 1e3);
        #undef PCT
    }
    free(v);
    printf("TIMING record: %s (%zu ticks%s)\n", path, n, dropped ? ", buffer full: later ticks not recorded" : "");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc > 1) g_seconds = atof(argv[1]);
    if (argc > 2) g_stale_ms = atof(argv[2]);
    if (argc > 3) g_k.vmax = atof(argv[3]);
    if (argc > 4) g_k.amax = atof(argv[4]);
    if (argc > 5) g_map = argv[5];
    if (argc > 6) g_operator_uid = atoi(argv[6]);   /* operator node owner; a security policy's mount_point overrides it */
    if (argc > 7) g_gate_uid = atoi(argv[7]);       /* non-root UID to drop to (e.g. 1008 velumgate); 0 = keep current UID */
    if (!(g_seconds > 0.0) || !(g_stale_ms > 0.0) || !(g_k.vmax > 0.0) || !(g_k.amax > 0.0) || g_operator_uid < 0 || g_gate_uid < 0) {
        fprintf(stderr, "usage: velum-safetyd [seconds>0] [stale_ms>0] [vmax>0] [amax>0] [map] [operator_uid] [gate_uid]\n");
        return 2;
    }
    if (velum_map(g_map, &g_scene) != 0) { fprintf(stderr, "unknown map '%s' (open|bay|narrow|offset|blocked|dynamic)\n", g_map); return 2; }
    if (strcmp(g_map, "dynamic") == 0) g_patrol = 1;
    const uint64_t period = 1000000ull; /* 1 ms */
    const uint64_t dt_max_ns = (uint64_t)llround(g_k.dt_max * 1e9);

    /* Acquire real-time scheduling BEFORE dropping privileges or exposing /dev/velum nodes; fail closed if scheduling fails. */
    struct _clockperiod cp = { .nsec = 100000, .fract = 0 }, old = { 0 };
    int tick_set = ClockPeriod(CLOCK_REALTIME, &cp, &old, 0) == 0;
    if (!tick_set) ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0); /* report the tick actually in use */

    struct sched_param sp = { .sched_priority = 40 };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
        perror("velum-safetyd: SCHED_FIFO setup failed (fail-closed)");
        if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
        return 2;
    }

    /* Drop to dedicated non-root gate UID (e.g. 1008 velumgate) before opening shared memory or serving requests. */
    if (g_gate_uid > 0 && geteuid() == 0) {
        if (setgid((gid_t)g_gate_uid) != 0 || setuid((uid_t)g_gate_uid) != 0) {
            perror("velum-safetyd: drop to gate_uid failed (fail-closed)");
            if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
            return 2;
        }
        (void)procmgr_ability(0,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_SETUID,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_SETGID,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_SPAWN,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_FORK,
            PROCMGR_AID_EOL);
    }

    /* Restore and validate the cart pose before the gate starts serving. Reject symlinks or
     * group/world-accessible actuator mappings; validate restored coordinates against g_scene. */
    struct velum_actuator *act = NULL;
    int act_fd = open(VELUM_ACTUATOR_FILE, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
    if (act_fd >= 0) {
        struct stat st;
        if (fstat(act_fd, &st) != 0 || S_ISLNK(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077) != 0) {
            fprintf(stderr, "velum-safetyd: actuator mapping %s failed ownership/mode check; refusing restore\n", VELUM_ACTUATOR_FILE);
            g_restore_fault = 1; g_fault = 1; g_cart.mode = VM_MRM; g_disarm_why = "untrusted actuator mapping";
        } else {
            if (st.st_size < (off_t)sizeof *act && ftruncate(act_fd, sizeof *act) != 0) perror("ftruncate");
            void *m = mmap(NULL, sizeof *act, PROT_READ | PROT_WRITE, MAP_SHARED, act_fd, 0);
            if (m != MAP_FAILED) act = m; else perror("mmap actuator");
        }
        close(act_fd);
    }
    if (act) {
        double rx = 0.0, ry = 0.0;
        int rrc = velum_actuator_read(act, &rx, &ry);
        if (rrc == 1) {
            if (velum_pose_valid(rx, ry, &g_scene)) {
                g_cart.x = rx; g_cart.y = ry;
                printf("velum-safetyd: restored cart from the actuator register at (%.0f,%.0f), held (v = 0)\n", g_cart.x, g_cart.y);
                vtrace(VT_RESTORE, "RESTORE cart (%.0f,%.0f) DISARMED", g_cart.x, g_cart.y);
            } else {
                fprintf(stderr, "velum-safetyd: restored pose (%.1f,%.1f) violates scene '%s' bounds/zones: latching fault\n", rx, ry, g_map);
                g_restore_fault = 1; g_fault = 1; g_cart.mode = VM_MRM; g_disarm_why = "invalid restored actuator pose";
            }
        } else if (rrc < 0) {
            fprintf(stderr, "velum-safetyd: corrupt or torn actuator register %s: latching fault\n", VELUM_ACTUATOR_FILE);
            g_restore_fault = 1; g_fault = 1; g_cart.mode = VM_MRM; g_disarm_why = "corrupt actuator register";
        }
    }

    /* Anonymous shared memory for telemetry (SHM_ANON): no path in /dev/shmem; readers obtain a
     * single-use PID-scoped read-only SHM_CREATE_HANDLE_OPT_NOFD handle from /dev/velum/telemetry. */
    struct velum_telemetry *tel = NULL, tl;
    memset(&tl, 0, sizeof tl);
    g_tel_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (g_tel_fd >= 0) {
        if (ftruncate(g_tel_fd, sizeof *tel) != 0) perror("ftruncate telemetry");
        void *m = mmap(NULL, sizeof *tel, PROT_READ | PROT_WRITE, MAP_SHARED, g_tel_fd, 0);
        if (m != MAP_FAILED) tel = m; else perror("mmap telemetry");
    } else {
        perror("shm_open SHM_ANON telemetry");
    }
    snprintf(tl.map, sizeof tl.map, "%s", g_map);
    tl.nzones = (uint32_t)(g_scene.nzones < 8 ? g_scene.nzones : 8);
    for (uint32_t i = 0; i < tl.nzones; i++) {
        tl.zones[i][0] = (float)g_scene.z[i].cx; tl.zones[i][1] = (float)g_scene.z[i].cy; tl.zones[i][2] = (float)g_scene.z[i].r;
    }
    g_self_type = secpol_type_id();
    g_perm_arm = secpol_get_permission(NULL, "velum", "arm", 0);
    g_perm_request = secpol_get_permission(NULL, "velum", "request", 0);
    g_perm_telemetry = secpol_get_permission(NULL, "velum", "telemetry", 0);
    if (!g_perm_arm || !g_perm_request || !g_perm_telemetry) perror("velum-safetyd: secpol_get_permission (checks will deny)");
    uint32_t policy_id = 0;
    if (secpol_get_policy_id(&policy_id) == 0 && (policy_id != 0 || g_self_type != 0))   /* id 0 and type 0: no policy */
        printf("velum-safetyd: QNX security policy in use (id %#x, type %u, uid %u): arm, request, telemetry follow it\n",
               policy_id, g_self_type, (unsigned)geteuid());
    else printf("velum-safetyd: no QNX security policy loaded (uid %u): root clients are allowed\n", (unsigned)geteuid());

    /* Start resmgr and background logger after SCHED_FIFO and privilege drop are verified. */
    if (start_gate() != 0) {
        if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
        return 2;
    }
    pthread_t log_tid;
    int log_started = (pthread_create(&log_tid, NULL, logger_thread, NULL) == 0);
    if (!log_started) perror("velum-safetyd: logger thread");

    /* Periodic kernel timer -> pulse every period; the loop blocks in MsgReceivePulse. */
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, sp.sched_priority, _PULSE_CODE_MINAVAIL, 0);
    timer_t tid;
    struct itimerspec it = { .it_value = { 0, (long)period }, .it_interval = { 0, (long)period } };
    if (chid == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 || timer_settime(tid, 0, &it, NULL) == -1) {
        perror("periodic timer");
        if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
        return 2;
    }
    printf("velum-safetyd: gate %s up; 1 kHz SCHED_FIFO %d (timer pulse), kernel tick %u ns%s, stale %.0f ms\n",
           VELUM_GATE_PATH, sp.sched_priority, (unsigned)cp.nsec, tick_set ? "" : " (unchanged)", g_stale_ms);
    printf("velum-safetyd: CBF vmax %.0f mm/s, amax %.0f mm/s^2, alpha %.1f /s, dt_max %.0f ms; map '%s' (%d zones, arena walls 2000x1000); cart at (%.0f,%.0f)\n",
           g_k.vmax, g_k.amax, g_k.alpha, g_k.dt_max * 1e3, g_map, g_scene.nzones, g_cart.x, g_cart.y);
    printf("velum-safetyd: %s (%s); the operator arms with: echo arm > %s\n",
           g_restore_fault ? "FAULT-LATCHED" : "DISARMED", g_disarm_why, VELUM_OPERATOR_PATH);
    fflush(stdout);
    vtrace(VT_GATE_UP, "GATE UP map %s %s", g_map, g_restore_fault ? "FAULT" : "DISARMED");

    struct velum_plant2 p = g_cart;
    const double cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    const char *timing_csv = getenv("VELUM_TIMING_CSV");
    struct vtick *tk = NULL;
    size_t tk_cap = 0, tk_n = 0, tk_dropped = 0;
    if (timing_csv && *timing_csv) {
        tk_cap = (size_t)fmin(g_seconds * 1000.0 + 1000.0, 600000.0);    /* <= 600 s of ticks, 4.8 MB */
        tk = malloc(tk_cap * sizeof *tk);
        if (tk) {
            memset(tk, 0, tk_cap * sizeof *tk);                         /* pre-fault: no page faults in the loop */
            signal(SIGTERM, on_stop); signal(SIGINT, on_stop);
            printf("velum-safetyd: per-tick timing on, up to %zu ticks -> %s\n", tk_cap, timing_csv);
            fflush(stdout);
        } else perror("velum-safetyd: timing buffer");
    }
    uint64_t start = now_ns(), end = start + (uint64_t)(g_seconds * 1e9);
    uint64_t prev_t = start, updates = 0, missed = 0, max_jitter = 0, max_gap = 0, last_print = start;
    uint64_t active_overruns = 0, idle_overruns = 0;
    uint64_t last_cmd_t = 0, mrm_entry = 0, stop_t = 0, cmd_t_at_mrm = 0;
    double max_compute_us = 0.0, x_at_mrm = 0.0, y_at_mrm = 0.0, v_at_mrm = 0.0, stop_dist = 0.0, min_clear = INFINITY, path = 0.0;
    unsigned mrm_episodes = 0, resumed = 0, zone_ticks = 0, speed_ticks = 0;
    uint32_t count = 0;
    int tracked = 0, overspeed = 0, zone_on = 0, mrm_from_overrun = 0;
    enum velum_mode prev = VM_MRM;
    struct velum_filter_out f = { .verdict = VELUM_PASS, .active = -1, .h = INFINITY };

    for (;;) {
        struct _pulse pulse;
        if (g_stop) break;
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) { if (errno == EINTR) continue; log_push("MsgReceivePulse failed: %s\n", strerror(errno)); break; }
        uint64_t c0 = ClockCycles();
        pthread_mutex_lock(&g_mtx);
        double rx = g_req_x, ry = g_req_y;
        count = g_count; last_cmd_t = g_req_t;
        pthread_mutex_unlock(&g_mtx);
        uint64_t t = now_ns(); /* after the snapshot; velum_age() also guards the race */
        if (t >= end) break;
        uint64_t gap = t - prev_t, jitter = gap > period ? gap - period : period - gap;
        if (jitter > max_jitter) max_jitter = jitter;
        if (gap > period + period / 2) missed++; /* a whole period passed without an update */
        if (gap > max_gap) max_gap = gap;
        prev_t = t;
        updates++;

        int overrun = gap > dt_max_ns;
        int fresh = last_cmd_t != 0 && velum_age(t, last_cmd_t) <= (uint64_t)(g_stale_ms * 1e6);
        int moving = hypot(p.vx, p.vy) > 1e-9;
        int latched_overrun_now = 0;
        pthread_mutex_lock(&g_mtx);
        if (g_patrol && g_scene.nzones > 0) {
            int pi = g_scene.nzones > 1 ? 1 : 0;
            velum_zone_patrol(&g_scene.z[pi], VELUM_DYNAMIC_YMIN, VELUM_DYNAMIC_YMAX, VELUM_DYNAMIC_VMAX,
                              (double)(t - start) / 1e9, 0.0);
        }
        struct velum_scene sc = g_scene;
        if (overrun && (g_armed || moving)) {
            active_overruns++;
            g_armed = 0;
            g_fault = 1;
            g_disarm_why = "control-loop timing bound exceeded (MRM), needs re-arm";
            latched_overrun_now = 1;
        } else if (overrun) {
            idle_overruns++;
        } else if (g_armed && !fresh) {
            g_armed = 0;
            g_fault = 1;
            g_disarm_why = "commands stopped (MRM), needs re-arm";
        }
        int armed = g_armed, fault = g_fault;
        pthread_mutex_unlock(&g_mtx);

        int drive = armed && fresh && !overrun;   /* follow the planner only within dt_max while armed and fresh */
        f = velum_filter(&p, &sc, &g_k, rx, ry);                /* re-applied every tick against live scene */
        if (drive && (f.reason & VELUM_R_ZONE)) zone_ticks++;
        else if (drive && (f.reason & VELUM_R_SPEED)) speed_ticks++;
        double ox = p.x, oy = p.y;
        velum_step2(&p, f.ux, f.uy, drive, g_k.amax, (double)gap / 1e9); /* real elapsed time; brakes if !drive */
        if (!drive) p.mode = fault ? VM_MRM : VM_DISARMED;   /* MRM: fault-latched (re-arm needed); DISARMED: standby */
        if (act && !g_restore_fault) velum_actuator_write(act, p.x, p.y); /* seqlock actuator register */
        path += hypot(p.x - ox, p.y - oy);
        double cl = velum_clearance(&p, &sc);
        if (cl < min_clear) min_clear = cl;
        if (hypot(p.vx, p.vy) > g_k.vmax + 1e-6) overspeed++;
        pthread_mutex_lock(&g_mtx);
        g_cart = p;
        pthread_mutex_unlock(&g_mtx);
        if (tel) {
            tl.t_ns = t; tl.x = p.x; tl.y = p.y; tl.vx = p.vx; tl.vy = p.vy; tl.req_x = rx; tl.req_y = ry;
            tl.out_x = drive ? f.ux : 0.0; tl.out_y = drive ? f.uy : 0.0;
            tl.h = isfinite(f.h) ? f.h : 1e9; tl.nx = f.gx; tl.ny = f.gy; tl.clear = cl; tl.min_clear = min_clear;
            tl.mode = (uint32_t)p.mode; tl.verdict = armed ? (uint32_t)f.verdict : VELUM_DISARMED; tl.reason = f.reason;
            tl.active = f.active; tl.armed = (uint32_t)armed; tl.fault = (uint32_t)fault; tl.requests = count;
            tl.req_age_ms = last_cmd_t ? (uint32_t)fmin(velum_age(t, last_cmd_t) / 1e6, 4e9) : UINT32_MAX;
            tl.updates = (uint32_t)updates; tl.missed = (uint32_t)missed;
            tl.mrm_count = mrm_episodes; tl.mrm_x = x_at_mrm; tl.mrm_y = y_at_mrm; tl.mrm_v = v_at_mrm;
            tl.stop_mm = stop_t ? stop_dist : -1.0;
            tl.nzones = (uint32_t)(sc.nzones < 8 ? sc.nzones : 8);
            for (uint32_t zi = 0; zi < tl.nzones; zi++) {
                tl.zones[zi][0] = (float)sc.z[zi].cx;
                tl.zones[zi][1] = (float)sc.z[zi].cy;
                tl.zones[zi][2] = (float)sc.z[zi].r;
            }
            velum_telemetry_publish(tel, &tl);
        }
        double compute_us = (double)(ClockCycles() - c0) * 1e6 / cps;
        if (compute_us > max_compute_us) max_compute_us = compute_us;
        if (tk) {
            if (tk_n < tk_cap) tk[tk_n++] = (struct vtick){ (uint32_t)fmin((double)gap, 4e9), (uint32_t)fmin(compute_us * 1e3, 4e9) };
            else tk_dropped++;
        }

        if (p.mode == VM_TRACK) tracked = 1;
        if (prev != VM_TRACK && p.mode == VM_TRACK && mrm_entry) {
            resumed++;
            log_push("[%8.3f s] armed and commanded again after %.1f ms: TRACK\n", (t - start) / 1e9, (t - mrm_entry) / 1e6);
        }
        if (prev != VM_TRACK && p.mode == VM_TRACK) vtrace(VT_TRACK, "TRACK at (%.0f,%.0f)", p.x, p.y);
        int zone_now = drive && (f.reason & VELUM_R_ZONE);
        if (zone_now != zone_on) {
            zone_on = zone_now;
            if (zone_now) vtrace(VT_ZONE_ON, "ZONE projection begins, constraint %d, h %.0f mm", f.active, f.h);
            else vtrace(VT_ZONE_OFF, "ZONE projection ends, clearance %.0f mm", cl);
        }
        if (prev == VM_TRACK && p.mode == VM_DISARMED) /* the operator disarmed: not a fault */
            log_push("[%8.3f s] DISARMED by the operator: braking from (%.1f,%.1f) mm/s at (%.0f,%.0f), clearance %.1f mm\n",
                     (t - start) / 1e9, p.vx, p.vy, p.x, p.y, cl);
        if (prev == VM_TRACK && p.mode == VM_MRM) {
            mrm_entry = t;
            cmd_t_at_mrm = last_cmd_t;
            stop_t = 0;
            x_at_mrm = p.x; y_at_mrm = p.y; v_at_mrm = hypot(p.vx, p.vy);
            mrm_episodes++;
            mrm_from_overrun = latched_overrun_now;
            if (latched_overrun_now) {
                vtrace(VT_MRM, "MRM timing overrun %.1f ms (> %.0f ms), braking from %.0f mm/s", gap / 1e6, g_k.dt_max * 1e3, v_at_mrm);
                log_push("[%8.3f s] MRM: update gap %.2f ms exceeded dt_max (%.0f ms), braking from (%.1f,%.1f) mm/s at (%.0f,%.0f), clearance %.1f mm; fault latched\n",
                         (t - start) / 1e9, gap / 1e6, g_k.dt_max * 1e3, p.vx, p.vy, p.x, p.y, cl);
            } else {
                vtrace(VT_MRM, "MRM no command for %.0f ms, braking from %.0f mm/s", velum_age(t, last_cmd_t) / 1e6, v_at_mrm);
                log_push("[%8.3f s] MRM: no command for %.1f ms (last at %.3f s), braking from (%.1f,%.1f) mm/s at (%.0f,%.0f), clearance %.1f mm; fault latched (MRM) until re-armed\n",
                         (t - start) / 1e9, velum_age(t, last_cmd_t) / 1e6, velum_age(last_cmd_t, start) / 1e9,
                         p.vx, p.vy, p.x, p.y, cl);
            }
        }
        if (p.mode == VM_MRM && mrm_entry && !stop_t && hypot(p.vx, p.vy) < 1e-9) { /* only after a fault */
            stop_t = t;
            stop_dist = hypot(p.x - x_at_mrm, p.y - y_at_mrm);
            vtrace(VT_STOPPED, "STOPPED %.1f mm after braking began, clearance %.0f mm", stop_dist, cl);
            log_push("[%8.3f s] MRM: stopped and holding at (%.0f,%.0f), %.1f mm after braking began (%.1f ms), clearance %.1f mm\n",
                     (t - start) / 1e9, p.x, p.y, stop_dist, (t - mrm_entry) / 1e6, cl);
        }
        prev = p.mode;

        if (t - last_print >= 500000000ull) {
            last_print = t;
            if (p.mode == VM_TRACK)
                log_push("[%8.3f s] TRACK pos (%6.0f,%5.0f) v (%6.1f,%6.1f) req (%5.0f,%5.0f) -> u (%6.1f,%6.1f) %s%s%s h %7.1f clear %6.1f reqs %u\n",
                         (t - start) / 1e9, p.x, p.y, p.vx, p.vy, rx, ry, f.ux, f.uy, verdict_name(f.verdict),
                         (f.reason & VELUM_R_ZONE) ? " zone" : "", (f.reason & VELUM_R_SPEED) ? " speed" : "", f.h, cl, count);
            else /* not driving: MRM (fault-latched, re-arm needed) or DISARMED (standby) */
                log_push("[%8.3f s] %-5s pos (%6.0f,%5.0f) v (%6.1f,%6.1f) u (0.0,0.0) braking/holding, clear %6.1f, last request %.0f ms ago, reqs %u\n",
                         (t - start) / 1e9, p.mode == VM_MRM ? "MRM" : "DISARM", p.x, p.y, p.vx, p.vy, cl, last_cmd_t ? velum_age(t, last_cmd_t) / 1e6 : -1.0, count);
        }
    }

    /* Capture end timestamp and immediately disarm + refuse drive requests BEFORE diagnostic/CSV I/O. */
    uint64_t done = now_ns();
    pthread_mutex_lock(&g_mtx);
    g_shutting_down = 1;
    g_armed = 0;
    g_cart.mode = g_fault ? VM_MRM : VM_DISARMED;
    pthread_mutex_unlock(&g_mtx);

    timer_delete(tid);
    if (tick_set) ClockPeriod(CLOCK_REALTIME, &old, NULL, 0);
    if (log_started) {
        __atomic_store_n(&g_log_stop, 1, __ATOMIC_RELEASE);
        pthread_join(log_tid, NULL);
    } else {
        log_drain_once();
    }
    if (tk) { timing_report(timing_csv, tk, tk_n, tk_dropped, cps, period, (unsigned)cp.nsec); free(tk); }

    double ran = (done - start) / 1e9;
    double mrm_delay = mrm_entry ? velum_age(mrm_entry, cmd_t_at_mrm) / 1e6 : -1.0; /* last command before *that* MRM */
    double held_s = stop_t ? (done - stop_t) / 1e9 : 0.0;
    int safe = tracked && min_clear >= 0.0 && !overspeed && active_overruns == 0 && !g_restore_fault;
    int ended_in_mrm = p.mode == VM_MRM && mrm_entry != 0 && !mrm_from_overrun; /* commands stopped */
    int crash_ok = ended_in_mrm && stop_t && hypot(p.vx, p.vy) < 1e-9
                   && mrm_delay <= g_stale_ms + max_gap / 1e6 + 1.0 && held_s >= 1.0;
    printf("SUMMARY timing: ran %.2f s, %llu updates (pulse timer, period 1 ms), missed updates (gap > 1.5 ms) %llu, "
           "overruns (>%.0f ms) %llu active / %llu idle, max gap between updates %.2f ms, max jitter %.0f us, max compute %.1f us, log dropped %u\n",
           ran, (unsigned long long)updates, (unsigned long long)missed, g_k.dt_max * 1e3,
           (unsigned long long)active_overruns, (unsigned long long)idle_overruns,
           max_gap / 1e6, max_jitter / 1e3, max_compute_us, __atomic_load_n(&g_log_dropped, __ATOMIC_RELAXED));
    printf("SUMMARY safety: tracked %s, gate requests %u, zone-corrected ticks %u, speed-capped ticks %u, path %.0f mm, min clearance %.1f mm, "
           "MRM episodes %u (%u resumed), final MRM %.1f ms after last command, stopped %.1f ms / %.1f mm after braking began, "
           "held %.1f s, overspeed updates %d, active timing overruns %llu, final pos (%.0f,%.0f)\n",
           tracked ? "yes" : "no", count, zone_ticks, speed_ticks, path, min_clear, mrm_episodes, resumed, mrm_delay,
           stop_t ? (stop_t - mrm_entry) / 1e6 : -1.0, stop_dist, held_s, overspeed, (unsigned long long)active_overruns, p.x, p.y);
    printf(safe ? "SAFETY RESULT: PASS (cart moved under the planner, never entered the keep-out zone, never over vmax, no active dt_max overruns)\n"
                : "SAFETY RESULT: FAIL\n");
    printf(!ended_in_mrm ? "CRASH RESULT: NOT OBSERVED (commands were still arriving when the run ended)\n"
           : crash_ok ? "CRASH RESULT: PASS (commands stopped; braked within stale_ms and held)\n"
                      : "CRASH RESULT: FAIL\n");
    return safe && (!ended_in_mrm || crash_ok) ? 0 : 1;
}
