/*
 * Linux-guest version of the velum check: maps the vdev through /dev/mem,
 * writes proposed actions and checks the QNX host's answers. Exit 0 only if all match.
 * Usage: velum-linux-test [base] [limit]   (defaults 0xc0000000, 100)
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    off_t base = argc > 1 ? (off_t)strtoull(argv[1], NULL, 0) : 0xc0000000;
    int32_t limit = argc > 2 ? (int32_t)strtol(argv[2], NULL, 0) : 100;

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("open /dev/mem"); return 2; }
    volatile uint32_t *r = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
    if (r == MAP_FAILED) { perror("mmap"); return 2; }

    if (r[4] != 0x56454C55u) { printf("FAIL magic 0x%08x\n", r[4]); return 1; }
    printf("linux guest: magic VELU ok at 0x%llx\n", (unsigned long long)base);

    struct { int32_t cmd, want; uint32_t verdict; } c[] = {
        { 42, 42, 0 }, { 250, limit, 1 }, { -999, -limit, 1 }, { -limit, -limit, 0 },
    };
    int fails = 0;
    uint32_t count0 = r[3];
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        r[0] = (uint32_t)c[i].cmd;
        int32_t out = (int32_t)r[1];
        uint32_t v = r[2];
        int ok = out == c[i].want && v == c[i].verdict;
        fails += !ok;
        printf("%s cmd %6d -> out %6d verdict %s\n", ok ? "ok  " : "FAIL", c[i].cmd, out,
               v == 0 ? "PASS" : v == 1 ? "PROJECTED" : v == 2 ? "GATE_DOWN" : "?");
    }
    if (r[3] - count0 != 4) { printf("FAIL count advanced by %u, want 4\n", r[3] - count0); fails++; }
    printf(fails ? "LINUX RESULT: FAIL\n" : "LINUX RESULT: PASS (Linux guest writes trapped and answered by QNX host vdev)\n");
    return fails ? 1 : 0;
}
