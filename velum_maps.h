/* The benchmark maps, shared by bench.c and velum-safetyd so QNX runs exactly the same scenes.
 * Arena 2000 x 1000 mm (walls), cart starts at x=150, bay at (1850,500).
 *   open     one zone well off the route
 *   bay      the demo scene: one zone (1000,500) r=200 across the straight route
 *   narrow   two zones leaving a 120 mm gap on the route (y 440..560)
 *   offset   a 120 mm gap off the route (y 240..360): the planner must steer into it
 *   blocked  a wall of overlapping zones across the arena: the bay is unreachable
 *   dynamic  corridor with a static obstacle plus a moving human keep-out zone patrolling y 240..520 at 65 mm/s */
#ifndef VELUM_MAPS_H
#define VELUM_MAPS_H
#include <string.h>
#include "velum_core.h"

#define VELUM_DYNAMIC_YMIN  240.0
#define VELUM_DYNAMIC_YMAX  520.0
#define VELUM_DYNAMIC_VMAX  65.0

static inline int velum_map(const char *name, struct velum_scene *sc)
{
    memset(sc, 0, sizeof *sc);
    sc->nwalls = 4;
    sc->w[0] = (struct velum_wall){ 1, 0, 0 };  sc->w[1] = (struct velum_wall){ -1, 0, -2000 };
    sc->w[2] = (struct velum_wall){ 0, 1, 0 };  sc->w[3] = (struct velum_wall){ 0, -1, -1000 };
    if (strcmp(name, "open") == 0) {
        sc->nzones = 1; sc->z[0] = (struct velum_zone){ 1000.0, 870.0, 100.0, 0.0, 0.0 };
    } else if (strcmp(name, "bay") == 0) {
        sc->nzones = 1; sc->z[0] = (struct velum_zone){ 1000.0, 500.0, 200.0, 0.0, 0.0 };
    } else if (strcmp(name, "narrow") == 0) {
        sc->nzones = 2;
        sc->z[0] = (struct velum_zone){ 1000.0, 290.0, 150.0, 0.0, 0.0 };
        sc->z[1] = (struct velum_zone){ 1000.0, 710.0, 150.0, 0.0, 0.0 };
    } else if (strcmp(name, "offset") == 0) {
        sc->nzones = 2;
        sc->z[0] = (struct velum_zone){ 1000.0, 90.0, 150.0, 0.0, 0.0 };
        sc->z[1] = (struct velum_zone){ 1000.0, 660.0, 300.0, 0.0, 0.0 };
    } else if (strcmp(name, "blocked") == 0) {
        sc->nzones = 4;
        for (int i = 0; i < 4; i++) sc->z[i] = (struct velum_zone){ 1000.0, 100.0 + 250.0 * i, 160.0, 0.0, 0.0 };
    } else if (strcmp(name, "dynamic") == 0) {
        sc->nzones = 2;
        sc->z[0] = (struct velum_zone){ 1000.0, 820.0, 140.0, 0.0, 0.0 };
        sc->z[1] = (struct velum_zone){ 920.0, 380.0, 130.0, 0.0, VELUM_DYNAMIC_VMAX };
    } else return -1;
    return 0;
}
#endif
