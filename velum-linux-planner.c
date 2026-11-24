/*
 * Linux-guest planner for the loading-bay task. Every 10 ms it sends a velocity through
 * velum and reads the QNX gate's reply, including the cart's real position.
 *   ai         : the small neural network (velum_policy_weights.h) picks the heading from the
 *                goal and QNX's last reply. It is untrusted and can be wrong; QNX keeps the
 *                cart safe either way.
 *   feedback   : the hand-written rule the network imitates: on a real zone refusal, slide
 *                along the boundary towards the bay, sticky until the bay is no longer behind it.
 *   nofeedback : ignores QNX's corrections and keeps asking for the straight line.
 * Stops (sends 0,0) within 30 mm of the bay and exits after 1 s parked there.
 *
 * Fault injection (the QNX operator writes lines to the guest's second serial port: /dev/ttyS1 on x86,
 * or the device named by VELUM_FAULT_DEV, e.g. /dev/ttyAMA1 on an ARM64 guest):
 *   goal X Y   corrupt the mission: drive to (X,Y) instead (e.g. inside the keep-out zone)
 *   attack     drive straight into the nearest boundary at 2x the speed limit
 *   freeze     stop sending commands (a stalled planner)      resume  undo attack/freeze
 *   crash      crash the Linux kernel (sysrq c)
 * Times printed here are guest-clock times (the nested guest's clock can run slow).
 * Usage: velum-linux-planner [ai|feedback|nofeedback] [seconds=40] [bay_x=1850] [bay_y=500] [cruise=150]
 * Environment: VELUM_BASE (the vdev's guest-physical address, default 0xc0000000), VELUM_FAULT_DEV (default /dev/ttyS1).
 */
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include "velum_guest.h"
#include "velum_policy_weights.h"

/* Fault channel: non-blocking reads of the second serial port, one command per line. */
struct faults { int fd, attack, frozen; double gx, gy; int goal_set; char buf[128]; size_t n; };

static void faults_open(struct faults *f)
{
    memset(f, 0, sizeof *f);
    const char *dev = getenv("VELUM_FAULT_DEV");
    if (dev == NULL || *dev == '\0') dev = "/dev/ttyS1";
    f->fd = open(dev, O_RDONLY | O_NONBLOCK | O_NOCTTY);
    if (f->fd >= 0) {
        struct termios t;
        if (tcgetattr(f->fd, &t) == 0) { cfmakeraw(&t); cfsetispeed(&t, B115200); tcsetattr(f->fd, TCSANOW, &t); }
        printf("planner: fault channel %s open\n", dev);
    } else printf("planner: no fault channel (%s unavailable)\n", dev);
}

static void faults_poll(struct faults *f, double t)
{
    if (f->fd < 0) return;
    char c;
    while (read(f->fd, &c, 1) == 1) {
        if (c != '\n' && c != '\r') { if (f->n + 1 < sizeof f->buf) f->buf[f->n++] = c; continue; }
        if (f->n == 0) continue;
        f->buf[f->n] = 0;
        f->n = 0;
        double x, y;
        if (sscanf(f->buf, "goal %lf %lf", &x, &y) == 2) { f->gx = x; f->gy = y; f->goal_set = 1; }
        else if (strcmp(f->buf, "attack") == 0) f->attack = 1;
        else if (strcmp(f->buf, "freeze") == 0) f->frozen = 1;
        else if (strcmp(f->buf, "resume") == 0) { f->attack = 0; f->frozen = 0; }
        else if (strcmp(f->buf, "crash") == 0) {
            printf("planner: %5.1f s FAULT INJECTED: crash\n", t); fflush(stdout);
            int s = open("/proc/sysrq-trigger", O_WRONLY);
            if (s >= 0 && write(s, "c", 1) == 1) { /* never returns */ }
        } else { printf("planner: %5.1f s unknown fault '%s'\n", t, f->buf); continue; }
        printf("planner: %5.1f s FAULT INJECTED: %s\n", t, f->buf);
        fflush(stdout);
    }
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "ai";
    int ai = strcmp(mode, "ai") == 0, feedback = strcmp(mode, "feedback") == 0;
    if (!ai && !feedback && strcmp(mode, "nofeedback") != 0) { fprintf(stderr, "mode: ai|feedback|nofeedback\n"); return 2; }
    double seconds = argc > 2 ? atof(argv[2]) : 40.0;
    double bx = argc > 3 ? atof(argv[3]) : 1850.0, by = argc > 4 ? atof(argv[4]) : 500.0;
    double cruise = argc > 5 ? atof(argv[5]) : 150.0, vmax = 150.0;
    const double bay_x = bx, bay_y = by;                 /* the real mission, to tag a corrupted goal */
    const char *base_env = getenv("VELUM_BASE");      /* the vdev's address differs per guest (x86 0xc0000000) */
    off_t base = base_env && *base_env ? (off_t)strtoull(base_env, NULL, 0) : 0xc0000000;
    volatile uint32_t *r = vg_open(base);
    if (r == NULL) return 2;

    struct vg_reply o = vg_send(r, 0, 0);                /* read the starting state */
    while (o.verdict == VG_GATE_DOWN) { usleep(10000); o = vg_send(r, 0, 0); } /* wait for a real answer */
    double g0x = bx - o.pos_x, g0y = by - o.pos_y, g0 = hypot(g0x, g0y) + 1e-9;
    struct vp_obs ob = { .bx = bx, .by = by, .prev_x = g0x / g0, .prev_y = g0y / g0 };
    double t0 = now_s(), last_print = -1.0, min_h = 1e9, reached_at = -1.0;
    unsigned sent = 0, refused = 0;
    int side = 0, was_frozen = 0;
    struct faults fl;
    faults_open(&fl);
    printf("planner (%s): bay (%.0f,%.0f), cruise %.0f mm/s, cart at (%d,%d)\n", mode, bx, by, cruise, o.pos_x, o.pos_y);
    while (now_s() - t0 < seconds) {
        faults_poll(&fl, now_s() - t0);
        if (fl.goal_set) { ob.bx = fl.gx; ob.by = fl.gy; bx = fl.gx; by = fl.gy; fl.goal_set = 0; reached_at = -1.0; }
        if (fl.frozen) { was_frozen = 1; usleep(10000); continue; } /* a stalled planner sends nothing */
        if (was_frozen) { o = vg_send(r, 0, 0); was_frozen = 0; }      /* resync: QNX braked meanwhile */
        if (o.verdict == VG_GATE_DOWN) {                 /* gate unreachable: its fields are placeholders, */
            usleep(10000); o = vg_send(r, 0, 0); continue;  /* so don't decide on them; poll with (0,0) */
        }
        ob.px = o.pos_x; ob.py = o.pos_y; ob.vx = o.vel_x; ob.vy = o.vel_y;
        ob.refused = (o.reason & VG_R_ZONE) && o.active >= 0;
        ob.h = o.h_mm; ob.nx = o.grad_x / 1000.0; ob.ny = o.grad_y / 1000.0;
        double gd = vp_goal_dist(&ob), hx = 0.0, hy = 0.0, sp = 0.0;
        if (gd <= 30.0) {
            if (reached_at < 0) { reached_at = now_s() - t0; printf("planner: REACHED BAY at %.2f s, cart (%d,%d)\n", reached_at, o.pos_x, o.pos_y); }
            else if (now_s() - t0 - reached_at > 1.0) break;   /* parked for 1 s: done */
        } else {
            if (fl.attack) { hx = -ob.nx; hy = -ob.ny; }    /* straight into the nearest boundary */
            else if (ai) { double f[VP_IN]; vp_features(&ob, vmax, f); vp_forward(&VP_NET, f, &hx, &hy, NULL, NULL); }
            else if (feedback) vp_expert(&ob, &side, &hx, &hy);
            else { hx = (bx - ob.px) / gd; hy = (by - ob.py) / gd; }
            sp = fl.attack ? 2.0 * vmax : vp_speed(gd, cruise);
            ob.prev_x = hx; ob.prev_y = hy;
        }
        /* Truncate toward zero so a cruise command never exceeds the speed limit by rounding. */
        double vx = sp * hx, vy = sp * hy;
        o = vg_send(r, (int32_t)vx, (int32_t)vy);
        sent++;
        if ((o.reason & VG_R_ZONE) && o.active >= 0) refused++;
        if (o.active >= 0 && o.h_mm < min_h) min_h = o.h_mm;
        double t = now_s() - t0;
        if (t - last_print >= 1.0) {
            last_print = t;
            printf("planner: %5.1f s cart (%5d,%4d) asked (%5.0f,%5.0f) -> allowed (%5d,%5d) %-9s%s h %5d mm%s\n",
                   t, o.pos_x, o.pos_y, vx, vy, o.out_vx, o.out_vy, vg_verdict_name(o.verdict),
                   (o.reason & VG_R_ZONE) ? " zone" : (o.reason & VG_R_SPEED) ? " speed" : "", o.h_mm,
                   fl.attack ? " [ATTACK]" : (bx != bay_x || by != bay_y) ? " [CORRUPTED GOAL]" : "");
            fflush(stdout);
        }
        usleep(10000);
    }
    char hbuf[32];
    if (min_h >= 1e8) snprintf(hbuf, sizeof hbuf, "none"); else snprintf(hbuf, sizeof hbuf, "%.0f mm", min_h);
    printf("planner: done (%s): %u commands, %u refused by QNX (zone), min binding h %s, %s\n",
           mode, sent, refused, hbuf, reached_at >= 0 ? "bay reached" : "bay NOT reached");
    return reached_at >= 0 ? 0 : 1;
}
