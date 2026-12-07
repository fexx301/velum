/* QNX-only: devctl commands for /dev/velum/gate and /dev/velum/telemetry. */
#ifndef VELUM_GATE_H
#define VELUM_GATE_H
#include <devctl.h>
#include <sys/mman.h>
#include "velum_core.h"
#define VELUM_GATE_PATH          "/dev/velum/gate"
#define VELUM_OPERATOR_PATH      "/dev/velum/operator"      /* QNX operator: arm | disarm | zone <idx> <r> | patrol <on|off> */
#define VELUM_TELEMETRY_DEV      "/dev/velum/telemetry"     /* read-only SHM_ANON handle dispenser (secpol velum:telemetry) */
#define VELUM_ACTUATOR_FILE      "/dev/shmem/velum-actuator" /* simulated actuator position register (0600, owned by gate UID) */
#define DCMD_VELUM_REQUEST       __DIOTF(_DCMD_MISC, 0x58, struct velum_req)
struct velum_telem_handle {
    shm_handle_t handle;    /* PID-scoped RO handle from shm_create_handle(..., SHM_CREATE_HANDLE_OPT_NOFD) */
    uint32_t     size;      /* sizeof(struct velum_telemetry) */
    uint32_t     pad;
};
#define DCMD_VELUM_TELEM_HANDLE  __DIOF(_DCMD_MISC, 0x59, struct velum_telem_handle)
#endif
