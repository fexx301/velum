/*
 * Linux-guest "planner": streams proposed velocities to vdev-velum every 10 ms for a
 * few seconds. Half of them exceed the limit on purpose, so velum projects them.
 * Usage: velum-linux-planner [seconds=8] [base=0xc0000000] [amplitude=250]
 */
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    double seconds = argc > 1 ? atof(argv[1]) : 8.0;
    off_t base = argc > 2 ? (off_t)strtoull(argv[2], NULL, 0) : 0xc0000000;
    double amp = argc > 3 ? atof(argv[3]) : 250.0;

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("open /dev/mem"); return 2; }
    volatile uint32_t *r = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
    if (r == MAP_FAILED) { perror("mmap"); return 2; }
    if (r[4] != 0x56454C55u) { printf("planner: no velum device\n"); return 1; }

    int steps = (int)(seconds * 100.0), pass = 0, proj = 0;
    for (int i = 0; i < steps; i++) {
        int32_t cmd = (int32_t)lround(amp * sin(2.0 * M_PI * i / 200.0)); /* 2 s period */
        r[0] = (uint32_t)cmd;
        int32_t out = (int32_t)r[1];
        if (r[2]) proj++; else pass++;
        if (i % 100 == 50) /* sine peaks, so projections show */
            printf("planner: step %4d proposed %5d -> allowed %5d (%s)\n", i, cmd, out, r[2] == 0 ? "PASS" : r[2] == 1 ? "PROJECTED" : "GATE_DOWN");
        usleep(10000);
    }
    printf("planner: done, %d commands, %d PASS, %d PROJECTED\n", steps, pass, proj);
    return 0;
}
