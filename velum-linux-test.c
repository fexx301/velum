/*
 * Linux-guest check of the 2-D velum gate: sends a few commands with the cart parked at
 * its start (far from the zone) and checks the QNX side's answers. If the gate is DISARMED
 * (it starts that way until the QNX operator arms it), every answer must be stop.
 * Exit 0 only if all match.
 * Usage: velum-linux-test [base=0xc0000000] [vmax=150]
 */
#include <stdlib.h>
#include "velum_guest.h"

int main(int argc, char **argv)
{
    off_t base = argc > 1 ? (off_t)strtoull(argv[1], NULL, 0) : 0xc0000000;
    int32_t vmax = argc > 2 ? (int32_t)strtol(argv[2], NULL, 0) : 150;
    volatile uint32_t *r = vg_open(base);
    if (r == NULL) return 2;
    printf("linux guest: velum ready at 0x%llx\n", (unsigned long long)base);

    struct { int32_t vx, vy, want_vx, want_vy; uint32_t verdict, reason; } c[] = {
        { 42, 0, 42, 0, 0, 0 },                   /* allowed as is */
        { 300, 0, vmax, 0, 1, VG_R_SPEED },       /* over the speed limit: capped, not a zone refusal */
        { 0, -300, 0, -vmax, 1, VG_R_SPEED },     /* over the speed limit, other axis (and still safe w.r.t. the floor wall) */
        { 0, 0, 0, 0, 0, 0 },                     /* stop */
    };
    int fails = 0, disarmed = 0;
    uint32_t count0 = 0;
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        struct vg_reply o = vg_send(r, c[i].vx, c[i].vy);
        if (i == 0) { count0 = o.count - 1; disarmed = o.verdict == VG_DISARMED; }
        int ok = disarmed ? (o.out_vx == 0 && o.out_vy == 0 && o.verdict == VG_DISARMED && (o.mode == 1 || o.mode == 2))   /* MRM (fault-latched) or DISARMED (standby) */ :
                 abs(o.out_vx - c[i].want_vx) <= 1 && abs(o.out_vy - c[i].want_vy) <= 1 && o.verdict == c[i].verdict && o.reason == c[i].reason && o.active == -1;
        fails += !ok;
        printf("%s cmd (%5d,%5d) -> out (%5d,%5d) %-9s reason %u active %d h %d mm, cart (%d,%d) mode %u\n", ok ? "ok  " : "FAIL",
               c[i].vx, c[i].vy, o.out_vx, o.out_vy, vg_verdict_name(o.verdict), o.reason, o.active, o.h_mm, o.pos_x, o.pos_y, o.mode);
        if (i == sizeof c / sizeof c[0] - 1 && o.count - count0 != 4) { printf("FAIL count advanced by %u, want 4\n", o.count - count0); fails++; }
    }
    if (disarmed) printf(fails ? "LINUX RESULT: FAIL\n" : "LINUX RESULT: PASS (gate DISARMED: every command trapped by velum and answered stop by QNX)\n");
    else printf(fails ? "LINUX RESULT: FAIL\n" : "LINUX RESULT: PASS (2-D commands trapped by velum, answered by the QNX gate)\n");
    return fails ? 1 : 0;
}
