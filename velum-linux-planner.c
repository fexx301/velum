/*
 * Linux-guest planner for the loading-bay task. Every 10 ms it sends a velocity through
 * velum and reads the QNX gate's reply, including the cart's real position.
 *   feedback   : heads for the bay; on a real zone refusal it slides along the boundary
 *                (perpendicular to the refusal direction, on the side towards the bay) and keeps
 *                sliding that way until the bay is no longer behind the boundary.
 *   nofeedback : ignores the reply's correction and keeps asking for the straight line.
 * Stops (sends 0,0) once within 30 mm of the bay, and exits after 1 s parked there.
 * Times printed here are guest-clock times (the nested guest's clock can run slow).
 * Usage: velum-linux-planner [feedback|nofeedback] [seconds=40] [bay_x=1850] [bay_y=500] [cruise=150]
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "velum_guest.h"

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    int feedback = !(argc > 1 && strcmp(argv[1], "nofeedback") == 0);
    double seconds = argc > 2 ? atof(argv[2]) : 40.0;
    double bx = argc > 3 ? atof(argv[3]) : 1850.0, by = argc > 4 ? atof(argv[4]) : 500.0;
    double cruise = argc > 5 ? atof(argv[5]) : 150.0;
    volatile uint32_t *r = vg_open(0xc0000000);
    if (r == NULL) return 2;

    struct vg_reply o = vg_send(r, 0, 0);                /* read the starting state */
    double t0 = now_s(), last_print = -1.0, min_h = 1e9, reached_at = -1.0;
    unsigned sent = 0, corrected = 0, sliding = 0;
    int side = 0;                                        /* sticky slide direction: 0 none, +1/-1 */
    printf("planner (%s): bay (%.0f,%.0f), cruise %.0f mm/s, cart at (%d,%d)\n",
           feedback ? "feedback" : "nofeedback", bx, by, cruise, o.pos_x, o.pos_y);
    while (now_s() - t0 < seconds) {
        double px = o.pos_x, py = o.pos_y, gx = bx - px, gy = by - py, gd = hypot(gx, gy);
        double vx = 0.0, vy = 0.0;
        if (gd <= 30.0) {
            if (reached_at < 0) { reached_at = now_s() - t0; printf("planner: REACHED BAY at %.2f s, cart (%d,%d)\n", reached_at, o.pos_x, o.pos_y); }
            else if (now_s() - t0 - reached_at > 1.0) break;   /* parked for 1 s: done */
        } else {
            double ux = gx / gd, uy = gy / gd;           /* straight at the bay */
            if (feedback) {
                /* The reply's normal is the binding constraint's, or the nearest one's. Start sliding
                 * on a real refusal; keep sliding the same way while the bay is still behind that
                 * boundary and the cart is close to it (otherwise a safe slide reply would send it
                 * straight back into the refusal and it would oscillate). */
                double nx = o.grad_x / 1000.0, ny = o.grad_y / 1000.0;
                int behind = ux * nx + uy * ny < 0.0;
                int refused = (o.reason & VG_R_ZONE) && o.active >= 0;
                if (behind && (refused || (side != 0 && o.h_mm < 100))) {
                    if (side == 0) side = (-ny * ux + nx * uy) >= 0.0 ? 1 : -1;  /* tangent nearer the bay */
                    ux = side * -ny; uy = side * nx;
                    sliding++;
                } else side = 0;
            }
            double sp = gd < 150.0 ? fmax(40.0, cruise * gd / 150.0) : cruise; /* ease in */
            vx = sp * ux; vy = sp * uy;
        }
        /* Truncate toward zero so a cruise command never exceeds the speed limit by rounding. */
        o = vg_send(r, (int32_t)vx, (int32_t)vy);
        sent++;
        if (o.reason & VG_R_ZONE) corrected++;
        if (o.active >= 0 && o.h_mm < min_h) min_h = o.h_mm;
        double t = now_s() - t0;
        if (t - last_print >= 1.0) {
            last_print = t;
            printf("planner: %5.1f s cart (%5d,%4d) asked (%5.0f,%5.0f) -> allowed (%5d,%5d) %-9s h %5d mm\n",
                   t, o.pos_x, o.pos_y, vx, vy, o.out_vx, o.out_vy, vg_verdict_name(o.verdict), o.h_mm);
            fflush(stdout);
        }
        usleep(10000);
    }
    printf("planner: done (%s): %u commands, %u zone-corrected by QNX, %u sliding steps, min h %.0f mm, %s\n",
           feedback ? "feedback" : "nofeedback", sent, corrected, sliding, min_h,
           reached_at >= 0 ? "bay reached" : "bay NOT reached");
    return reached_at >= 0 ? 0 : 1;
}
