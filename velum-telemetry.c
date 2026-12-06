/*
 * velum-telemetry: QNX-host reader for velum-safetyd's anonymous shared-memory telemetry block.
 * Connects to /dev/velum/telemetry (gated by QNX secpol velum:telemetry), requests a PID-scoped,
 * read-only, non-fd-convertible QNX 8.0 sealed handle via DCMD_VELUM_TELEM_HANDLE
 * (shm_create_handle(..., SHM_CREATE_HANDLE_OPT_NOFD)), and maps it directly with mmap_handle().
 * No named /dev/shmem/velum-telemetry file exists on the system.
 *
 * If velum-safetyd is killed and restarted by SLM, velum-telemetry emits gate_up:false and
 * transparently acquires a fresh sealed handle from the restarted gate.
 * Usage: velum-telemetry [hz=20] [seconds=0 (forever)]
 */
#include <devctl.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "velum_gate.h"
#include "velum_telemetry.h"

static const struct velum_telemetry *acquire_telem(void)
{
    int fd = open(VELUM_TELEMETRY_DEV, O_RDONLY);
    if (fd < 0) return NULL;
    struct velum_telem_handle th = { 0, 0, 0 };
    int rc = devctl(fd, DCMD_VELUM_TELEM_HANDLE, &th, sizeof th, NULL);
    close(fd);
    if (rc != 0 || th.size < sizeof(struct velum_telemetry)) return NULL;
    void *m = mmap_handle(NULL, th.size, PROT_READ, MAP_SHARED, th.handle, 0);
    if (m == MAP_FAILED) return NULL;
    return (const struct velum_telemetry *)m;
}

int main(int argc, char **argv)
{
    double hz = argc > 1 ? atof(argv[1]) : 20.0, seconds = argc > 2 ? atof(argv[2]) : 0.0;
    if (!(hz > 0 && hz <= 1000)) { fprintf(stderr, "usage: velum-telemetry [hz 1..1000] [seconds]\n"); return 2; }
    const struct velum_telemetry *t = NULL;
    for (int i = 0; i < 300; i++) {
        t = acquire_telem();
        if (t != NULL) break;
        usleep(100000);
    }
    if (!t) { fprintf(stderr, "%s: telemetry unavailable\n", VELUM_TELEMETRY_DEV); return 2; }

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double t0 = ts.tv_sec + ts.tv_nsec / 1e9;
    static const char *modes[] = { "TRACK", "MRM", "DISARMED" };
    for (;;) {
        struct velum_telemetry s;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        double now = ts.tv_sec + ts.tv_nsec / 1e9;
        int ok = (t != NULL && velum_telemetry_read(t, &s) == 0);
        double age_ms = ok ? (now - s.t_ns / 1e9) * 1e3 : 9999.0;
        if (!ok || age_ms >= 50.0) {
            /* Gate may have restarted with a new anonymous SHM_ANON block: try to re-acquire a fresh sealed handle. */
            const struct velum_telemetry *nt = acquire_telem();
            if (nt != NULL) {
                struct velum_telemetry ns;
                if (velum_telemetry_read(nt, &ns) == 0 && (now - ns.t_ns / 1e9) * 1e3 < 50.0) {
                    if (t) munmap((void *)t, sizeof *t);
                    t = nt;
                    s = ns;
                    ok = 1;
                    age_ms = (now - s.t_ns / 1e9) * 1e3;
                } else {
                    munmap((void *)nt, sizeof *nt);
                }
            }
        }
        if (!ok) {
            printf("{\"t\":%.3f,\"gate_up\":false,\"age_ms\":null}\n", now);
            fflush(stdout);
        } else {
            printf("{\"t\":%.3f,\"gate_up\":%s,\"age_ms\":%.1f,\"map\":\"%.15s\",\"x\":%.1f,\"y\":%.1f,\"vx\":%.1f,\"vy\":%.1f,"
                   "\"req\":[%.0f,%.0f],\"out\":[%.1f,%.1f],\"mode\":\"%s\",\"verdict\":%u,\"reason\":%u,\"active\":%d,"
                   "\"h\":%.1f,\"n\":[%.3f,%.3f],\"clear\":%.1f,\"min_clear\":%.1f,\"armed\":%u,\"fault\":%u,"
                   "\"requests\":%u,\"req_age_ms\":%.0f,\"updates\":%u,\"missed\":%u,"
                   "\"mrm_n\":%u,\"mrm\":[%.1f,%.1f,%.1f],\"stop_mm\":%.1f,\"zones\":[",
                   s.t_ns / 1e9, age_ms < 50.0 ? "true" : "false", age_ms, s.map, s.x, s.y, s.vx, s.vy, s.req_x, s.req_y, s.out_x, s.out_y,
                   s.mode < 3 ? modes[s.mode] : "?", s.verdict, s.reason, s.active, s.h, s.nx, s.ny,
                   s.clear, s.min_clear, s.armed, s.fault, s.requests,
                   s.req_age_ms == UINT32_MAX ? -1.0 : (double)s.req_age_ms, s.updates, s.missed,
                   s.mrm_count, s.mrm_x, s.mrm_y, s.mrm_v, s.stop_mm);
            for (uint32_t i = 0; i < s.nzones && i < 8; i++)
                printf("%s[%.0f,%.0f,%.0f]", i ? "," : "", s.zones[i][0], s.zones[i][1], s.zones[i][2]);
            printf("]}\n");
            fflush(stdout);
        }
        if (seconds > 0 && now - t0 >= seconds) break;
        usleep((useconds_t)(1e6 / hz));
    }
    if (t) munmap((void *)t, sizeof *t);
    return 0;
}
