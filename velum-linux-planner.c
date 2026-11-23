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
 * Times printed here are guest-clock times (the nested guest's clock can run slow).
 * Usage: velum-linux-planner [ai|feedback|nofeedback] [seconds=40] [bay_x=1850] [bay_y=500] [cruise=150]
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "velum_guest.h"
#include "velum_policy_weights.h"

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
    volatile uint32_t *r = vg_open(0xc0000000);
    if (r == NULL) return 2;

    struct vg_reply o = vg_send(r, 0, 0);                /* read the starting state */
    double g0x = bx - o.pos_x, g0y = by - o.pos_y, g0 = hypot(g0x, g0y) + 1e-9;
    struct vp_obs ob = { .bx = bx, .by = by, .prev_x = g0x / g0, .prev_y = g0y / g0 };
    double t0 = now_s(), last_print = -1.0, min_h = 1e9, reached_at = -1.0;
    unsigned sent = 0, refused = 0;
    int side = 0;
    printf("planner (%s): bay (%.0f,%.0f), cruise %.0f mm/s, cart at (%d,%d)\n", mode, bx, by, cruise, o.pos_x, o.pos_y);
    while (now_s() - t0 < seconds) {
        ob.px = o.pos_x; ob.py = o.pos_y; ob.vx = o.vel_x; ob.vy = o.vel_y;
        ob.refused = (o.reason & VG_R_ZONE) && o.active >= 0;
        ob.h = o.h_mm; ob.nx = o.grad_x / 1000.0; ob.ny = o.grad_y / 1000.0;
        double gd = vp_goal_dist(&ob), hx = 0.0, hy = 0.0, sp = 0.0;
        if (gd <= 30.0) {
            if (reached_at < 0) { reached_at = now_s() - t0; printf("planner: REACHED BAY at %.2f s, cart (%d,%d)\n", reached_at, o.pos_x, o.pos_y); }
            else if (now_s() - t0 - reached_at > 1.0) break;   /* parked for 1 s: done */
        } else {
            if (ai) { double f[VP_IN]; vp_features(&ob, vmax, f); vp_forward(&VP_NET, f, &hx, &hy, NULL, NULL); }
            else if (feedback) vp_expert(&ob, &side, &hx, &hy);
            else { hx = (bx - ob.px) / gd; hy = (by - ob.py) / gd; }
            sp = vp_speed(gd, cruise);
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
            printf("planner: %5.1f s cart (%5d,%4d) asked (%5.0f,%5.0f) -> allowed (%5d,%5d) %-9s%s h %5d mm\n",
                   t, o.pos_x, o.pos_y, vx, vy, o.out_vx, o.out_vy, vg_verdict_name(o.verdict),
                   (o.reason & VG_R_ZONE) ? " zone" : (o.reason & VG_R_SPEED) ? " speed" : "", o.h_mm);
            fflush(stdout);
        }
        usleep(10000);
    }
    printf("planner: done (%s): %u commands, %u refused by QNX (zone), min binding h %.0f mm, %s\n",
           mode, sent, refused, min_h, reached_at >= 0 ? "bay reached" : "bay NOT reached");
    return reached_at >= 0 ? 0 : 1;
}
