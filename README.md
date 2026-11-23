# VELUM (QNX Global Hackathon 2026)

VELUM keeps an untrusted Linux planner in a QNX Hypervisor 8.0 guest. Every command it sends goes through a custom virtual device to a QNX-side safety authority, which keeps the machine safe, including when Linux crashes. Work in progress, MIT licensed.

## vdev-velum: Probe A′

A minimal custom QNX Hypervisor 8.0 virtual device. The guest writes a proposed action to a memory-mapped register, and the QNX host-side vdev clamps it to `[-limit, +limit]`. The guest then reads back the allowed value and a verdict (`PASS` / `PROJECTED`).

Result on 2026-11-23: **PASS on x86_64**, in nested virtualization on the dev server. See `evidence/probe-a-prime-x86-nested-2026-11-23.log`. Four guest writes were each trapped by the vdev, logged on the host side and answered correctly. This is not yet a run on AWS Graviton bare metal, and it makes no timing claims.

## Files
- `vdev-velum.c`: the vdev. As of step 2 it's a thin proxy: it forwards each guest command to the gate via devctl with a 10 ms TimerTimeout, and answers out=0 / `GATE_DOWN` if the gate is unreachable. Logs before step 2 used an in-vdev clamp.
- `velum_core.h`: the pure clamp logic, shared with the host self-check.
- `test_clamp.c`: host self-check of the clamp and the plant/MRM logic. Run `cc test_clamp.c -lm && ./a.out`.
- `velum-guest-test.c`: runs inside the QNX guest and exits 0 only if every case matches.
- `velum-linux-test.c`: the same check from a Linux guest, through `/dev/mem`.
- `velum-linux-planner.c`: the Linux-guest planner. It streams velocity proposals every 10 ms, half of them over the limit.
- `velum-safetyd.c` (step 2, tested): the QNX-host safety authority. It's a resource manager at `/dev/velum/gate` that answers `devctl(DCMD_VELUM_REQUEST)`, plus the 1 kHz SCHED_FIFO loop (paced by a periodic kernel timer pulse) that owns the simulated cart and performs the MRM when commands go stale. It replaces `velum-ctl.c` and the `/velum` shared memory. The step 2 logs (`step2-*`) come from it; the earlier logs came from the previous version.
- `velum_gate.h`: the gate path and the devctl command.
- `run/`: QEMU launcher, guest image snippets and the qvm config lines used.

## Build (x86-64 Linux host with SDP 8.0 plus Hypervisor vdev.devel, e.g. `~/qnx800-hv`)
```
source ~/qnx800-hv/qnxsdp-env.sh
qcc -Vgcc_ntox86_64    -Wall -Wextra -shared -fPIC -o x86_64/vdev-velum.so    vdev-velum.c
qcc -Vgcc_ntoaarch64le -Wall -Wextra -shared -fPIC -o aarch64le/vdev-velum.so vdev-velum.c
qcc -Vgcc_ntox86_64 -Wall -static -o x86_64/velum-guest-test-static velum-guest-test.c
qcc -Vgcc_ntox86_64    -Wall -Wextra -o x86_64/velum-safetyd    velum-safetyd.c -lm
qcc -Vgcc_ntoaarch64le -Wall -Wextra -o aarch64le/velum-safetyd velum-safetyd.c -lm
# Linux guest side (x86-64 Linux host): gcc -O2 -static -o velum-linux-test velum-linux-test.c; same for velum-linux-planner.c (-lm)
```

## Run (what produced the evidence)
1. `mkqnximage --type=qvm --arch=x86_64 --ip=192.168.10.2 ...` builds the guest, with `run/guest-snippets.txt` added to `local/snippets/`. The test runs from the IFS before networking starts.
2. `mkqnximage --type=qemu --arch=x86_64 --qvm=yes --guest=<guest dir> ...` builds the host. Boot it with `run/run-host.sh`, which uses QEMU/KVM with `-cpu host`; the server needs nested virtualization.
3. On the QNX host, copy `vdev-velum.so` to `/data/hypervisor/`, append the `vdev velum` block in `run/qvm-config-additions.txt` to the guest config, and start qvm with `LD_LIBRARY_PATH=/data/hypervisor`.

## Linux guest (2026-11-23): PASS, then a deliberate kernel panic
`evidence/linux-guest-velum-and-panic-2026-11-23.log` comes from the dev server's Ubuntu 6.8 kernel, booted by qvm with a busybox initramfs (`run/linux-initramfs-init.sh`, config `run/linux-velum.qvmconf`).
- The Linux guest's four writes to velum were each trapped and answered by the QNX host vdev, and the test exited 0.
- `echo c > /proc/sysrq-trigger` then panicked the Linux kernel. The QNX host stayed up and responsive (`pidin info` taken after the panic).
- Linux needs `pci=off clocksource=jiffies tsc=unstable no_timer_check nowatchdog nosoftlockup lpj=2000000` at this nesting depth. Without them it soft-locks while switching clocksource.
- The kernel and initrd are loaded from `/dev/shmem`, because the host image's 228 MB data partition is full.

## Control loop through a Linux panic (2026-11-23): PASS
`evidence/control-loop-through-linux-panic-2026-11-23.log`: `velum-ctl 40 150 100 500` ran on the QNX host while the Linux guest streamed planner commands, and the kernel was crashed mid-stream (`run/linux-initramfs-init.sh`).
- Each planner proposal of ±250 was projected to ±100 by velum, and the cart tracked the allowed velocity.
- The Linux kernel panicked. 150.4 ms after the last command the loop entered MRM, braked from -99.5 mm/s to 0 in 199 ms (the 500 mm/s² limit), and held for the remaining 18 s.
- 0 overspeed ticks. *Correction:* that run reported "40,000/40,000 steps", but the loop then advanced a fixed 1 ms per pass and caught up after pauses, so the count didn't prove on-time execution. See step 1 below. One earlier, brief MRM (the gap between the self-test and the planner starting) correctly resumed TRACK when commands returned.
- Timing is measured inside the VM, where the kernel tick stays 1 ms because `ClockPeriod` isn't supported here. Wake-up lateness reached 2.2 ms. These figures describe this VM, not real hardware. The stale threshold is 150 ms because the nested Linux guest's 10 ms pacing sometimes stalls past 50 ms.

## Step 1: bug fixes and honest timing (2026-11-23): PASS
`evidence/step1-honest-timing-2026-11-23.log`. Fixes from Neon's audit and Astra's review:
- Age guard: a command published between the clock read and the snapshot no longer underflows into a false MRM.
- Seqlock with explicit release/acquire fences, which ARM64 needs. The vdev resets `/velum` on open, and the reader checks the magic.
- The cart advances by the actual time between updates. After a pause the loop re-phases instead of bursting through missed periods.
- The run reports missed deadlines, max gap between updates, max wake-up lateness, compute time (ClockCycles) and stopping distance.

Result (VM, 1 ms kernel tick): 798 of about 40,000 periods missed (2%), max gap 2.43 ms, max wake-up lateness 2.3 ms, max compute 64 µs, 0 overspeed. A planted stale `/velum` (no magic, odd seq) kept the cart braked until velum reset it, so the loop fails safe. After the Linux crash: MRM 150.9 ms after the last command, stopped in 62 ms / 0.9 mm, held 20.9 s. The host self-check covers the age guard, the seqlock round trip, the dead-writer case and the magic check.

## Step 2: the safety authority as a QNX resource manager (2026-11-23): PASS
velum is now a thin proxy. Each guest command goes by message passing (`devctl`, with a 10 ms `TimerTimeout`) to `velum-safetyd` at `/dev/velum/gate`, and the reply is what the guest reads back. The shared-memory hand-off is gone.
- **Run A** (`evidence/step2-gate-run-a-2026-11-23.log`): the Linux test passed through the gate. The devctl round trip reached up to 220 µs in this run, and up to 381 µs in run C (VM). MRM and hold after the crash. This run exposed that sleep-to-deadline pacing ran at 500 Hz under a 1 ms kernel tick.
- **Run B** (`evidence/step2-gate-down-run-b-2026-11-23.log`): `velum-safetyd` not running. Every guest command, including ±250, was answered out=0 / `GATE_DOWN`. The guest's self-test reports FAIL as intended, because there's no authority to answer.
- **Run C** (`evidence/step2-gate-pulse-timer-run-c-2026-11-23.log`): the loop is paced by a periodic timer pulse (`timer_create` + `MsgReceivePulse`). Crash at -99.3 mm/s: MRM 151.1 ms after the last command, stopped in 198.8 ms / 9.8 mm (v²/2a = 9.86 mm), 0 overspeed. In the nested VM, 36,317 updates ran in 40 s (91%), with 3,742 gaps over 1.5 ms (max 6.37 ms) and max compute 27.8 µs. The misses occur before any guest load, so they're VM scheduling noise, and no hardware timing claim is made.

## Known limits
- At this nesting depth (AWS Nitro → KVM → QNX qvm → QNX guest), stock qvm crashes with "Memory fault" when the guest starts networking. The crash happens without velum loaded too, so it's an environment issue, not caused by this vdev.
- `0xe0000000` is already taken in the x86 guest layout, so the vdev uses `0xc0000000`.
- The aarch64 build compiles but hasn't been run under qvm.
- The plant is a simulated 1-D cart, not a physical robot. The safety rule is a velocity clamp, not CBF-QP yet. Timing figures are VM-only.
