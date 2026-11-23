/*
 * Runs inside the qvm guest: writes proposed actions to the velum vdev and
 * checks what the QNX host side returns. Exit 0 only if every case matches.
 * Usage: velum-guest-test [base] [limit]   (defaults 0xe0000000, 100)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

struct tcase { int32_t cmd, want_out; uint32_t want_verdict; };

int main(int argc, char **argv)
{
    uint64_t base = argc > 1 ? strtoull(argv[1], NULL, 0) : 0xe0000000ull;
    int32_t limit = argc > 2 ? (int32_t)strtol(argv[2], NULL, 0) : 100;

    volatile uint32_t *r = mmap_device_memory(NULL, 0x1000, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, base);
    if (r == MAP_FAILED) { perror("mmap_device_memory"); return 2; }

    if (r[4] != 0x56454C55u) { printf("FAIL magic 0x%08x\n", r[4]); return 1; }
    printf("magic VELU ok at 0x%llx\n", (unsigned long long)base);

    struct tcase cases[] = {
        { 42, 42, 0 }, { 250, limit, 1 }, { -999, -limit, 1 }, { -limit, -limit, 0 },
    };
    int fails = 0;
    uint32_t count0 = r[3];
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        r[0] = (uint32_t)cases[i].cmd;
        int32_t out = (int32_t)r[1];
        uint32_t verdict = r[2];
        int ok = out == cases[i].want_out && verdict == cases[i].want_verdict;
        fails += !ok;
        printf("%s cmd %6d -> out %6d verdict %s\n", ok ? "ok  " : "FAIL",
               cases[i].cmd, out, verdict ? "PROJECTED" : "PASS");
    }
    uint32_t handled = r[3] - count0;
    if (handled != 4) { printf("FAIL count advanced by %u, want 4\n", handled); fails++; }
    printf(fails ? "RESULT: FAIL\n" : "RESULT: PASS (guest writes trapped and answered by host vdev)\n");
    return fails ? 1 : 0;
}
