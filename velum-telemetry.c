/*
 * velum-telemetry: QNX-host reader for velum-safetyd's telemetry block. Prints one JSON object
 * per line at the given rate, for the cockpit (which reads it over ssh). Read-only mapping.
 * Usage: velum-telemetry [hz=20] [seconds=0 (forever)]
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "velum_telemetry.h"

int main(int argc, char **argv)
{
    double hz = argc > 1 ? atof(argv[1]) : 20.0, seconds = argc > 2 ? atof(argv[2]) : 0.0;
    if (!(hz > 0 && hz <= 1000)) { fprintf(stderr, "usage: velum-telemetry [hz 1..1000] [seconds]\n"); return 2; }
    int fd = -1;
    for (int i = 0; i < 300 && fd < 0; i++) { fd = open(VELUM_TELEMETRY_PATH, O_RDONLY); if (fd < 0) usleep(100000); }
    if (fd < 0) { perror(VELUM_TELEMETRY_PATH); return 2; }
    const struct velum_telemetry *t = mmap(NULL, sizeof *t, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (t == MAP_FAILED) { perror("mmap"); return 2; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    double t0 = ts.tv_sec + ts.tv_nsec / 1e9;
    static const char *modes[] = { "TRACK", "MRM", "DISARMED" };
    for (;;) {
        struct velum_telemetry s;
        if (velum_telemetry_read(t, &s) == 0) {
            printf("{\"t\":%.3f,\"map\":\"%.15s\",\"x\":%.1f,\"y\":%.1f,\"vx\":%.1f,\"vy\":%.1f,"
                   "\"req\":[%.0f,%.0f],\"out\":[%.1f,%.1f],\"mode\":\"%s\",\"verdict\":%u,\"reason\":%u,\"active\":%d,"
                   "\"h\":%.1f,\"n\":[%.3f,%.3f],\"clear\":%.1f,\"min_clear\":%.1f,\"armed\":%u,\"fault\":%u,"
                   "\"requests\":%u,\"updates\":%u,\"missed\":%u,\"zones\":[",
                   s.t_ns / 1e9, s.map, s.x, s.y, s.vx, s.vy, s.req_x, s.req_y, s.out_x, s.out_y,
                   s.mode < 3 ? modes[s.mode] : "?", s.verdict, s.reason, s.active, s.h, s.nx, s.ny,
                   s.clear, s.min_clear, s.armed, s.fault, s.requests, s.updates, s.missed);
            for (uint32_t i = 0; i < s.nzones && i < 8; i++)
                printf("%s[%.0f,%.0f,%.0f]", i ? "," : "", s.zones[i][0], s.zones[i][1], s.zones[i][2]);
            printf("]}\n");
            fflush(stdout);
        }
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (seconds > 0 && ts.tv_sec + ts.tv_nsec / 1e9 - t0 >= seconds) break;
        usleep((useconds_t)(1e6 / hz));
    }
    return 0;
}
