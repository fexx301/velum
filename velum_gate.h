/* QNX-only: the devctl command the vdev uses to reach velum-safetyd at /dev/velum/gate. */
#ifndef VELUM_GATE_H
#define VELUM_GATE_H
#include <devctl.h>
#include "velum_core.h"
#define VELUM_GATE_PATH     "/dev/velum/gate"
#define DCMD_VELUM_REQUEST  __DIOTF(_DCMD_MISC, 0x58, struct velum_req) /* 0x58: 2-D + reason */
#endif
