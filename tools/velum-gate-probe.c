/*
 * velum-gate-probe: send one cart command (0, 0) to the gate and report what QNX answers. For checking the
 * security policy: run it from a type that should be refused (a root login) and from one that shouldn't.
 * Exit 0 if the gate answered, 1 if the open or the command was refused (errno printed), 2 on bad use.
 * Build: qcc -Vgcc_ntox86_64 -I. -o velum-gate-probe tools/velum-gate-probe.c
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "velum_gate.h"

int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) { fprintf(stderr, "usage: velum-gate-probe\n"); return 2; }
    int fd = open(VELUM_GATE_PATH, O_RDWR);
    if (fd < 0) { printf("open %s: refused (%s)\n", VELUM_GATE_PATH, strerror(errno)); return 1; }
    struct velum_req r;
    memset(&r, 0, sizeof r);
    int rc = devctl(fd, DCMD_VELUM_REQUEST, &r, sizeof r, NULL);
    close(fd);
    if (rc != EOK) { printf("cart command: refused (%s)\n", strerror(rc)); return 1; }
    printf("cart command: answered (verdict %u, mode %u, cart at %d,%d)\n", r.verdict, r.mode, r.pos_x, r.pos_y);
    return 0;
}
