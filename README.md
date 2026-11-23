# VELUM (QNX Global Hackathon 2026)

VELUM lets an untrusted Linux planner drive a machine, and keeps it safe.

The planner runs in a QNX Hypervisor 8.0 guest. Every command it sends is trapped by a custom virtual device (`vdev-velum`) and goes, by QNX message passing, to a QNX-side safety authority (`velum-safetyd`). That authority owns the machine. It corrects unsafe commands with a control barrier function (CBF), tells the planner what it changed and why, and brakes to a safe stop if Linux goes silent or crashes.

Work in progress, MIT licensed. The machine is a simulated 2-D cart. All timing figures come from a nested VM and are not hardware claims.

## How it fits together
```
Linux guest (planner)                    QNX host
  writes CMD_VX, CMD_VY, COMMIT  ──trap──▶  vdev-velum.so (inside qvm)
                                              │ devctl(DCMD_VELUM_REQUEST), 10 ms TimerTimeout
                                              ▼
                                           velum-safetyd  (/dev/velum/gate)
                                              ├─ CBF filter: nearest safe velocity to the request
                                              └─ 1 kHz loop (timer pulse, SCHED_FIFO): owns the cart,
                                                 re-applies the filter every tick, MRM if commands stop
  reads OUT_V*, VERDICT, ZONE, H, ◀───────── reply latched in the vdev
  refusal direction, cart state
```
- **Safety rule.** For each circular keep-out zone, h = distance − approach²/(2·a_max) − v_max·Δt_max, which accounts for braking distance plus the worst gap between safety updates. The filter returns the velocity nearest the request with n·u ≥ −α·h for every zone and |u| ≤ v_max. If the gate is unreachable, the vdev answers "stop".
- **Feedback.** Each reply tells the planner which zone bound, how close it is (h), the direction it was pushed away from (the outward normal), and where QNX says the cart actually is.

## Results so far (2026-11-23, nested x86 VM on AWS)
| Run | What happened | Evidence |
|---|---|---|
| Deliver | The feedback planner drives round the keep-out zone to the loading bay, with min clearance 16.6 mm and 135/719 commands corrected. After parking, Linux is crashed: the cart brakes and holds | `step3-scenario-deliver` |
| Crash mid-route | Linux is killed while the cart slides past the zone at 120.6 mm/s, 68.8 mm from its edge. MRM comes 150.8 ms after the last command, and the cart stops in 14.5 mm, 55.7 mm clear | `step3-scenario-crash` |
| No feedback | A planner that ignores the corrections still reaches the bay (the CBF slides it round), but takes about 40% longer, has 662/971 commands corrected and keeps 1.5 mm clearance. It deadlocks only when exactly head-on (host simulation) | `step3-scenario-nofeedback` |
| Gate down | With `velum-safetyd` not running, every command is answered "stop" (`GATE_DOWN`) | `step2-gate-down-run-b`, `step2-audit-gate-down-run-b2` |
| Safety property (host) | 1.14M steps of hostile commands (up to 2× v_max, aimed at zones), random update gaps up to 10 ms: min clearance 2.5 mm. A mutant without the gap margin breaches it | `test_core.c` |

Timing in the nested VM: about 20 to 30 missed 1 ms updates per minute, a max gap of 6.4 ms and max compute of 53 µs per tick. The guest's clock runs about 0.6× real time, so planner-printed times are guest times.

## Files
- `vdev-velum.c`: the virtual device. The guest stages `CMD_VX/CMD_VY` and writes `COMMIT`; the vdev forwards the command to the gate and latches the full reply (register map at the top of the file).
- `velum-safetyd.c`: the safety authority. It's a resource manager at `/dev/velum/gate` plus the 1 kHz control loop, and it prints separate SAFETY and CRASH verdicts.
- `velum_core.h`: the shared pure logic (2-D cart, zones, CBF filter, barrier, gate request type). `velum_gate.h` holds the devctl command.
- `velum_guest.h`, `velum-linux-test.c`, `velum-linux-planner.c`: the Linux-guest side (register map, gate check, loading-bay planner with `feedback` / `nofeedback` modes).
- `test_core.c`: host self-check, including the safety property test. Run `cc -O2 test_core.c -lm && ./a.out`.
- `run/`: QEMU launcher, guest init (`velum_scenario=deliver|nofeedback|crash`), qvm config, `run-scenario.sh`.
- `evidence/`: logs from every run, oldest first (probe, Linux guest, control loop, steps 1 to 3).

## Build (x86-64 Linux host with QNX SDP 8.0 plus Hypervisor vdev.devel, e.g. `~/qnx800-hv`)
```
source ~/qnx800-hv/qnxsdp-env.sh
for a in x86_64 aarch64le; do
  qcc -Vgcc_nto$a -Wall -Wextra -Werror -shared -fPIC -o $a/vdev-velum.so vdev-velum.c
  qcc -Vgcc_nto$a -Wall -Wextra -Werror -o $a/velum-safetyd velum-safetyd.c -lm
done
gcc -O2 -static -Wall -Wextra -Werror -o velum-linux-test velum-linux-test.c
gcc -O2 -static -Wall -Wextra -Werror -o velum-linux-planner velum-linux-planner.c -lm
```

## Run (what produced the evidence)
1. Build a QNX host image with the hypervisor (`mkqnximage --type=qemu --arch=x86_64 --qvm=yes`) and boot it with `run/run-host.sh`. That uses QEMU/KVM with `-cpu host`, so the server needs nested virtualization.
2. Build a busybox initramfs containing the two Linux programs and `run/linux-initramfs-init.sh` as `/init`. Use a stock x86-64 kernel (here Ubuntu 6.8).
3. `run/run-scenario.sh deliver|nofeedback|crash` copies the binaries, sets the scenario, starts `velum-safetyd`, boots the guest under qvm with `run/linux-velum.qvmconf`, and saves both outputs.

## Known limits
- At this nesting depth (AWS Nitro → KVM → QNX qvm → guest), stock qvm crashes when a guest starts networking, with or without velum. Guests run without networking (`pci=off`, plus the clock options in the qvm config).
- The vdev uses `0xc0000000`, because `0xe0000000` is taken in the x86 guest layout. The kernel and initrd load from `/dev/shmem`, because the host image's data partition is small.
- Not yet run on ARM (the aarch64 builds compile) or on real hardware, and there are no hardware timing claims.
- If a hung gate accepts the connect, `open()` in the vdev's reconnect path is unbounded (documented in the code). A gate crashing and restarting mid-run is untested.
- The planner's steering is a hand-written rule. A small learned policy is the next step. There's no visual cockpit yet.
- Earlier evidence logs (before step 2) came from a 1-D clamp and a shared-memory version. One of them reported "40,000/40,000 steps", which didn't prove on-time execution; step 1 corrected that.
