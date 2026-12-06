<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/velum-header.svg">
  <img alt="VELUM" src="assets/velum-header-dark.svg" width="252">
</picture>

# VELUM (QNX Global Hackathon 2026)

VELUM lets an untrusted Linux AI planner drive a robot or clinical delivery platform while QNX 8.0 keeps it safe.

The planner runs inside a QNX Hypervisor 8.0 Linux guest. Every command it sends is trapped by a custom virtual device (`vdev-velum.so`) and forwarded over QNX message passing to a QNX-side safety authority (`velum-safetyd`). That authority owns the machine: it bends unsafe commands around keep-out zones with a 1 kHz control barrier function (CBF), tells the planner what it changed and why, and brakes to a fault-latched stop if Linux freezes, attacks, or kernel-panics.

| | |
|---|---|
| **Track & Bonus** | **Robotics and Medical** · **Best Use of QNX-specific Technologies** |
| **Target Domain** | Mixed-criticality autonomous mobile robots (AMRs) & hospital/clinical delivery platforms |
| **QNX 8.0 Stack** | Custom Hypervisor MMIO `vdev` (`vdev-velum.so`), `devctl` + `10 ms` `TimerTimeout`, `1 kHz` `SCHED_FIFO` 40 loop, `SLM`, enforcing `secpol`, seqlock shared memory, `TraceEvent` / `tracelogger` |
| **Targets & License** | `x86_64` live on QNX Hypervisor 8.0 · `aarch64le` cross-compiled (`-Werror`) · [MIT License](LICENSE) |
| **Verified Results** | `0 / 1,000` zone breaches (`50/50` vs `33/50` tight pass) · `15–19 ms` SLM restart · `22 mm` panic stop · `14/14` fresh-boot `secpol` checks (`exit 0`) |
| **Honest Scope** | Simulated 2-D cart; all QNX timing comes from a nested x86 VM on AWS (not hardware timing claims) |

**[Side-by-Side Replay](https://fexx301.github.io/velum/)** · **[Interactive Sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html)** · **[Verify Instantly](#verify-instantly-no-qnx-sdk-required)** · **[QNX 8.0 Primitives](#load-bearing-qnx-80-primitives)** · **[Architecture](#how-it-fits-together)** · **[Results](#results-2026-11-23-to-11-28-nested-x86-vm-on-aws)** · **[Safety Case](docs/SAFETY_CASE.md)** · **[Security Policy](#qnx-security-policy)**

## What sets VELUM apart

1. **Keeps the machine moving instead of e-stopping.** Across 1,000 benchmark runs (`0` zone breaches), VELUM completes **50/50** tight-pass runs where a conventional stop-and-replan layer stalls out (**33/50**).
2. **Survives Linux panics and gate kills automatically.** A Linux kernel panic at `149 mm/s` brakes in **22 mm** and fault-latches (`MRM`) across a full guest reboot; killing `velum-safetyd` fails closed immediately and SLM restores it in **15–19 ms**.
3. **Kernel-enforced QNX `secpol` blocks even root.** Only the dedicated `operator` login (`UID 1007`, public key on read-only `/system`) can arm; **14/14** fresh-boot policy checks block root from arming, `su`, `settypeid`, spoofing the gate, or remounting `/system`.

## Verify instantly (no QNX SDK required)

Everything below runs in 15 seconds to 2 minutes on macOS or Linux with just a browser, `cc`, `node`, and standard-library `python3` (also verified automatically on every push in [`.github/workflows/ci.yml`](.github/workflows/ci.yml)):

1. **Try VELUM live in your browser (15 s, zero install):**
   - **[Side-by-Side Comparison](https://fexx301.github.io/velum/)** ([`cockpit/compare.html`](cockpit/compare.html)): watch the identical planner on stop-and-replan (`205 stops`, never arrives) vs VELUM (`17.4 s`, `0` stops).
   - **[Interactive Safety Sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html)** ([`cockpit/sandbox.html`](cockpit/sandbox.html)): drag/add/resize keep-out zones live, click **Hijack AI**, **Crash Linux**, or **Kill QNX Gate**, switch maps, and compare `VELUM (CBF)` vs `Stop-and-replan` (runs a 1:1 port of [`velum_core.h`](velum_core.h) + the 498-weight network, CI-verified against compiled C to `< 1e-6 mm`).
2. **Run the full host CI suite in one command (~15 s):**
   ```bash
   python3 tests/run_ci_tests.py
   # runs test_core.c (-O2 + ASan/UBSan), bench.c (asserts 0/1,000 breaches & offset 33/50 vs 50/50),
   # C <-> JS sandbox equivalence (< 1e-6 mm), Python/ROS 2 guest bridge tests, cockpit CSRF/auth
   # security tests, run-scenario.sh / secpol-check.sh checks, and Markdown link verification
   ```
3. **Or run the standalone C proofs directly (~5 s):**
   ```bash
   cc -O2 test_core.c -lm && ./a.out
   # expected: property: 1143355 steps ... min clearance 3.226 mm / velum_core: all checks pass
   cc -O2 bench.c -lm && ./a.out
   # expected: 0 zone entries across 1,000 runs; offset: 33/50 (stop-and-replan) vs 50/50 (VELUM network, 12.79 s)
   ```
4. **Replay a recorded live QNX 8.0 run in the cockpit (~25 s at `1.5×`, zero dependencies):**
   ```bash
   python3 cockpit/server.py --replay evidence/step7-audit-telemetry-2026-11-24.jsonl.gz --speed 1.5
   # open http://127.0.0.1:8077/ (labelled REPLAY; shows gate kill, restart/standby hold,
   # re-arm, Linux panic MRM stop, reboot hold in MRM, post-reboot re-arm, and bay arrival)
   ```

## See it run

**Live on QNX 8.0, real time.** These clips come from the cockpit running against the secure image in a VM.

<img src="assets/demo/hijack.gif" alt="Hijack: the planner demands 300 mm/s into the keep-out zone; QNX trims the command, holds the cart off the zone, then lets it slide around" width="720">

**Hijack.** Linux is made to demand 300 mm/s straight into the zone. QNX trims each command (98, then 4, then stop) and holds the cart just off the zone. When released, the planner slides around the zone on the commands QNX corrected.

<img src="assets/demo/crash.gif" alt="Crash: Linux panics at 149 mm/s; QNX stops the cart in 22 mm and holds it after Linux reboots" width="720">

**Crash.** Linux panics at 149 mm/s. QNX stops the cart in 22 mm. When Linux reboots and asks to drive, QNX holds the cart until the operator re-arms. The 11 s reboot wait is cut out of the clip.

**Simulation.** It uses the same safety code as the QNX gate.

<img src="assets/demo/opener.gif" alt="Side by side: stop-and-replan makes 205 stops and never arrives; VELUM arrives in 17.4 s; both stay safe" width="720">

**Same start, same planner.** Only the safety layer differs. Stop-and-replan stops 205 times and never arrives. VELUM arrives in 17.4 s. You can replay it in your browser at [fexx301.github.io/velum](https://fexx301.github.io/velum/), or open [`cockpit/compare.html`](cockpit/compare.html).

## How it fits together

<p align="center">
  <a href="assets/architecture-light.svg">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/architecture-dark.svg">
      <img src="assets/architecture-light.svg" width="100%" alt="VELUM QNX Hypervisor 8.0 Safety Architecture: untrusted Linux guest writes CMD_VX/CMD_VY/COMMIT into vdev-velum.so, which sends bounded 10 ms devctl IPC to velum-safetyd running a 1 kHz SCHED_FIFO 2-D CBF loop with fault-latched MRM, SLM recovery, enforcing secpol, seqlock telemetry, and kernel trace markers." />
    </picture>
  </a>
</p>

```text
Linux Guest (untrusted AI planner)
  ──MMIO CMD_VX/CMD_VY/COMMIT──▶ vdev-velum.so (QNX Hypervisor 8.0 custom vdev)
  ──devctl (10 ms TimerTimeout)─▶ velum-safetyd (1 kHz SCHED_FIFO 40 CBF + MRM, SLM + enforcing secpol)
  ◀──atomic reply (allowed velocity, verdict, binding constraint, h, outward normal, true cart pose)──
  └── seqlock /dev/shmem/velum-telemetry + TraceEvent() markers ──▶ Cockpit / tracelogger
```

- **Safety rule.** For each circular keep-out zone and each arena wall, h = distance − approach²/(2·a_max) − v_max·Δt_max, which accounts for braking distance plus the worst gap between safety updates. The filter returns the exact Euclidean projection of the request onto {n·u ≥ −α·h for every constraint, |u| ≤ v_max}. If the gate is unreachable, the vdev answers "stop".
- **Operator arm (latched).** Mode tells two cases apart. MRM (1) means fault-latched: commands stopped while armed, and a re-arm is needed. DISARMED (2) means standby: at start-up or after an operator disarm. The verdict is DISARMED (4) in both. The gate starts DISARMED. The QNX operator arms it through `/dev/velum/operator` (owner-only: `echo arm > /dev/velum/operator`); arming is refused unless the planner is sending. If commands stop while armed (a Linux crash or stall), the cart brakes and the gate fault-latches (mode MRM, verdict DISARMED): every reply is "stop" until the operator re-arms, even for a freshly rebooted guest. A restarted gate also comes up DISARMED, with the cart restored from a simulated actuator register.
- **Feedback.** Each reply tells the planner why its request changed (`reason`: speed cap and/or zone), which constraint bound, how close it is (h), the direction it was pushed away from (the outward normal), and where QNX says the cart actually is.

## Load-bearing QNX 8.0 primitives

| QNX 8.0 primitive | Where in code | What breaks without it |
|---|---|---|
| Hypervisor 8.0 custom MMIO `vdev` (`vdev-velum.so`) | [`vdev-velum.c`](vdev-velum.c), [`run/demo/linux-velum.qvmconf`](run/demo/linux-velum.qvmconf) | Guest commands aren't trapped at the VM hardware boundary; a compromised Linux kernel could bypass a guest-side or network proxy. |
| Resource manager + `devctl()` + `10 ms` `TimerTimeout()` | [`velum-safetyd.c`](velum-safetyd.c), [`velum_gate.h`](velum_gate.h), [`vdev-velum.c`](vdev-velum.c) | Typed request/reply channel breaks, or a hung/killed gate wedges the guest instead of failing closed (`GATE_DOWN`, stop). |
| `SCHED_FIFO` priority 40 timer pulse (`MsgReceivePulse`) | [`velum-safetyd.c`](velum-safetyd.c) | 1 kHz braking and barrier re-filtering can be starved by guest traffic or `sshd` noise instead of preempting deterministically. |
| System Launch Monitor (`SLM`, `state="stateless"`) | [`run/demo/slm-secpol.custom`](run/demo/slm-secpol.custom), [`run/demo/slm.custom`](run/demo/slm.custom) | Cold boot-to-demo launch and automatic `15–19 ms` gate restart / post-panic guest relaunch stop working. |
| Enforcing `secpol` (`secpol_resmgr_attach`, `secpol_check_permission`, `mount_point`, RO `/system`) | [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt), [`velum-safetyd.c`](velum-safetyd.c), [`tools/secpol-check.sh`](tools/secpol-check.sh) | A root SSH login could arm the cart, spawn an impostor gate, plant its key on `operator`, or replace `velum-safetyd`. |
| Seqlock shared memory (`/dev/shmem/velum-telemetry`) | [`velum_telemetry.h`](velum_telemetry.h), [`velum-telemetry.c`](velum-telemetry.c) | Live cockpit observation either blocks the 1 kHz real-time loop with syscalls/locks or delivers torn frames. |
| `TraceEvent()` + `tracelogger` instrumented kernel | [`velum-safetyd.c`](velum-safetyd.c), [`tools/trace-excerpt.py`](tools/trace-excerpt.py), [`evidence/step7-trace-excerpt-2026-11-23.txt`](evidence/step7-trace-excerpt-2026-11-23.txt) | Kernel-level proof of `7.4 µs` operator `MsgSend` IPC and priority-40 `MRM` timer-pulse execution disappears. |

## Results (2026-11-23 to 11-28, nested x86 VM on AWS)
| Run | What happened | Evidence |
|---|---|---|
| Audit hardening (`step8b`) | Fresh-boot `tools/secpol-check.sh --disposable` passed **14/14 (`exit 0`)** with pinned QNX SSH host key. Live QNX checks verified: async `vdev` reconnect thread + checked `TimerTimeout`; off-loop lock-free logger (`27,857` ticks, `p50 1.2 µs` / `p99 4.6 µs` / `max 75.7 µs` compute, `log dropped 0`); seqlock actuator restore rejecting inside-zone `(1000,500)` and torn (`seq=7`) snapshots (refusing operator arm); live `62.76 ms` `dt_max` overrun (`SIGSTOP`/`SIGCONT`) latching MRM (`13.8 mm` stop) and failing `SAFETY RESULT`; clean disarm/timestamp before `VELUM_TIMING_CSV` output | [`step8b-audit-hardening`](evidence/step8b-audit-hardening-2026-11-28.log) |
| Enforcing QNX security policy | On a fresh boot of the secure image, only the `operator` login (UID 1007, its own key, read from read-only `/system`, public key only) can arm. A root login can't arm, switch to the operator's type, `su` to it, send cart commands, start an impostor gate, or swap the gate's binary or the operator's key (`/system` is read-only and can't be remounted). The guest drives; the cockpit runs every action under the policy | [`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), [`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log), [`step8a-secpol-operator`](evidence/step8a-secpol-operator-2026-11-24.log) |
| Boot-to-demo image (SLM) | From a cold boot, QNX's System Launch Monitor starts the gate (DISARMED) and the Linux guest, and nothing moves until the operator arms. In one take: the gate is killed while the cart moves (velum answers stop; SLM restarts the gate, which restores the cart, DISARMED), then the operator re-arms. Linux is crashed while passing the zone at ~149 mm/s: the cart stops in 22.0 mm and the gate fault-latches (MRM). SLM relaunches Linux, the cart stays held until re-armed, then it finishes at the bay | [`step6-boot-demo-final`](evidence/step6-boot-demo-final-2026-11-23.log) |
| Gate killed mid-route | velum fails closed (GATE_DOWN, stop) and reconnects; the restarted gate restores the cart and comes up DISARMED until re-armed | [`step6-gate-kill`](evidence/step6-gate-kill-2026-11-23.log) |
| AI drives | The neural-network planner reaches the bay in 7.91 guest-s (the hand-written rule: 7.85), with 1 zone refusal and 54.7 mm clearance. Linux is then crashed: the cart brakes and holds | [`step4-scenario-ai`](evidence/step4-scenario-ai-2026-11-23.log) |
| Faults injected | Over a serial side channel the QNX operator corrupts the goal (to the zone's centre), freezes the planner, and orders an attack (into the boundary at 2× speed). QNX refuses the corrupted approach. On the freeze at 148.5 mm/s beside the zone it brakes to a stop in 22.0 mm and resumes. It caps and projects the attack (and in another run stops an attack 25.7 mm short of the arena wall). The cart never entered the zone | [`step4-faults-final`](evidence/step4-faults-final-2026-11-23.log), [`step4-faults-rerun-attack-wall`](evidence/step4-faults-rerun-attack-wall-2026-11-23.log), [`step4-faults-corrupted-goal`](evidence/step4-faults-corrupted-goal-2026-11-23.log) |
| Crash mid-route | Linux is killed while the cart slides past the zone at 148.8 mm/s, 71.7 mm from its edge. MRM comes 150.5 ms after the last command; the cart stops in 22.1 mm (v²/2a) and holds 74.7 mm clear | [`step3b-scenario-crash`](evidence/step3b-scenario-crash-2026-11-23.log) |
| Feedback vs none | Hand-written feedback rule: 1 zone refusal, 65.3 mm clearance. Ignoring the corrections: 32% slower, 354 refusals, 1.5 mm. Exactly head-on, no feedback deadlocks (host simulation) | [`step3b-scenario-deliver`](evidence/step3b-scenario-deliver-2026-11-23.log), [`step3b-scenario-nofeedback`](evidence/step3b-scenario-nofeedback-2026-11-23.log) |
| Gate down | With `velum-safetyd` not running, every command is answered "stop" (`GATE_DOWN`) | [`step2-gate-down-run-b`](evidence/step2-gate-down-run-b-2026-11-23.log), [`step2-audit-gate-down-run-b2`](evidence/step2-audit-gate-down-run-b2-2026-11-23.log) |
| Safety property (host) | 1.14M steps of hostile commands (up to 2× v_max, aimed at the zones and past the walls), random update gaps up to 10 ms: min clearance 3.2 mm. A mutant without the gap margin breaches it | [`test_core.c`](test_core.c) |

## Comparison (step 5): VELUM vs a conventional stop-and-replan layer
[`bench.c`](bench.c) (host simulation on the same core; `cc -O2 bench.c -lm && ./a.out`, about 3 s) runs four controllers on five maps ([`velum_maps.h`](velum_maps.h)), 50 jittered starts each plus the exact head-on start. All four get the same information (the goal and the safety layer's replies, no map), the same limits and the same starts. **Stop-and-replan** uses the same planner rule but a conventional e-stop layer: an unsafe request brakes the cart to zero, it pauses 200 ms to replan, then resumes. Full table: [`evidence/step5-bench-run3-2026-11-23.md`](evidence/step5-bench-run3-2026-11-23.md). Times are the mean over runs that reached the bay; the full table also gives a mean with timeouts counted as 60 s.

| map | stop-and-replan | VELUM, no feedback | VELUM + feedback rule | VELUM + network |
|---|---|---|---|---|
| bay (demo) | 50/50, 13.72 s, 1 stop/run | 50/50, 14.99 s; head-on **deadlocks** | 50/50, 13.16 s, never stops | 50/50, 13.16 s, never stops |
| offset (tight pass) | **33/50**, 14.9 s stopped/run (30.70 s with timeouts) | 50/50, 13.35 s | 50/50, 15.73 s | 50/50, **12.79 s** |
| narrow (gap on route) | 50/50, 12.43 s | 50/50, 12.16 s | 50/50, 12.29 s | 50/50, 12.18 s |
| open | all 50/50, 12.14 s | | | |
| blocked (unreachable) | holds safely | holds safely | holds safely | holds safely |

What this shows, and what it doesn't:
- **No controller entered a zone in any of the 1,000 runs, including stop-and-replan.** With the same barrier, a conventional e-stop is also safe. VELUM's advantage is that **the machine keeps moving**: it never stops, it finishes the tight pass that stop-and-replan fails 17/50 times, and it's about 4% faster on the demo map.
- Feedback matters most head-on, where a planner ignoring corrections deadlocks. On the offset map, though, the hand-written feedback rule is slower than no feedback, while the network is fastest.
- On `blocked`, VELUM with no feedback or the network holds still at the margin, while the feedback rule and stop-and-replan keep searching. All are safe; neither behaviour is scored as better.
- Side flips (a slide reversing direction) never happened on these maps.
- The bay and offset maps were added after a first run ([`step5-bench-run1`](evidence/step5-bench-run1-2026-11-23.md), kept) in which the on-route narrow gap barely discriminated. Run 3 made the stop-and-replan baseline fairer: while stopped, the refusal is recomputed from the cart's current position, and a fresh decision is made the moment a stop clears. Its offset result didn't change (33/50, as in run 2). This is still one stop-and-replan implementation, and a single-machine simulation.

In QNX, end to end, the network threads the offset pass to the bay ([`step5-qnx-ai-offset`](evidence/step5-qnx-ai-offset-2026-11-23.log): 1 refusal, 49 mm clearance) and holds on the blocked map without entering a zone ([`step5-qnx-ai-blocked`](evidence/step5-qnx-ai-blocked-2026-11-23.log)).

**The small AI.** A neural network with 11 inputs, two hidden layers of 16 and 2 outputs (498 weights), trained in C by imitation with DAgger on simulated runs through the same safety filter ([`train_policy.c`](train_policy.c), about 10 s). On 200 held-out random maps it reaches 198/200 bays at the expert's speed. It makes about 8× more moves that QNX has to refuse (2.3% of commands, against 0.3% for the expert and 26% with no feedback), and QNX catches every one. It's untrusted by design.

Timing in the nested VM, as logged in the runs above: missed 1 ms updates (gap > 1.5 ms) range from 10 to 59 per 70 s in the step 3 and 4 scenario runs, but reached 719 in the 80 s faults run (with ssh injections running alongside). The max gap between updates was 2.2 to 5.5 ms in these runs (6.4 ms earlier). Max compute per tick is usually 25 to 90 µs, with one 1,074 µs tick in the faults run, likely VM preemption. None of this is a hardware claim. The guest's clock runs about 0.6× real time, so planner-printed times are guest times.

## Real QNX 8.0 traps we hit and fixed

- **`mkqnximage` default user password bypassed key-only arming.** Our `secpol` audit found `operator`/`operator` still accepted password SSH logins and armed the gate. Fixed by locking `Match User operator` to `AuthenticationMethods publickey`, disabling password/kbd-interactive auth, setting a random password, and pinning the operator key to read-only `/system/etc/ssh/authorized_keys.operator` ([`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), [`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log)).
- **`secpolgenerate` missed post-restart guest reconnect and dropped rules on hard VM stop.** Resolved by unioning two full policy rehearsals, adding two explicit `mount_point` lines in [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt), and gating builds on 14 automated checks in [`tools/secpol-check.sh`](tools/secpol-check.sh).
- **Nested `qvm` networking crash and `0xe0000000` MMIO collision.** At AWS Nitro → KVM → QNX `qvm` nesting depth, stock `qvm` crashes when a guest starts networking (`pci=off` + serial `ttyS1` fault channel resolved it), and `0xe0000000` collided in the x86 guest map (moved default to `0xc0000000` and made it configurable via `VELUM_BASE` / `velum.base=`).
- **Early rounding error and non-exact speed-cap projection (`step3-*`).** A rounding bug made the planner misread speed caps as zone refusals, and the first filter wasn't an exact Euclidean projection at `v_max`. Fixed both in [`velum_core.h`](velum_core.h), re-ran as `step3b`, and preserved the superseded `step3-*` logs in [`evidence/`](evidence/) as history.

## Files
- [`vdev-velum.c`](vdev-velum.c): the virtual device. The guest stages `CMD_VX/CMD_VY` and writes `COMMIT`; the vdev forwards the command to the gate and latches the full reply (register map at the top of the file).
- [`velum-safetyd.c`](velum-safetyd.c): the safety authority. It's a resource manager at `/dev/velum/gate` plus the 1 kHz control loop; it takes a map argument and prints separate SAFETY and CRASH verdicts.
- [`velum_core.h`](velum_core.h): the shared pure logic (2-D cart, zones, CBF filter, barrier, gate request type). [`velum_gate.h`](velum_gate.h) holds the devctl command; [`velum_plant.h`](velum_plant.h) defines the 4-callback QNX hardware plant adapter boundary.
- [`velum_guest.h`](velum_guest.h), [`velum-linux-test.c`](velum-linux-test.c), [`velum-linux-planner.c`](velum-linux-planner.c): the Linux-guest side (register map, gate check, loading-bay planner with `ai` / `feedback` / `nofeedback` modes and the ttyS1 fault channel).
- [`guest/`](guest/): drop-in Python MMIO client ([`velum_guest.py`](guest/velum_guest.py)) and ROS 2 `cmd_vel` bridge ([`velum_ros2_bridge.py`](guest/velum_ros2_bridge.py)) exposing `/velum/cmd_vel_safe` and structured `/velum/refusal` JSON across `vdev-velum`.
- [`velum_policy.h`](velum_policy.h), [`velum_policy_weights.h`](velum_policy_weights.h), [`train_policy.c`](train_policy.c): the planner's shared decision logic (features, expert rule, network), the generated weights, and the trainer (`cc -O2 train_policy.c -lm && ./a.out`).
- [`test_core.c`](test_core.c), [`tests/run_ci_tests.py`](tests/run_ci_tests.py), [`tests/verify_sandbox_equiv.c`](tests/verify_sandbox_equiv.c): host safety property self-check and automated CI suite ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)).
- [`velum_sim.h`](velum_sim.h), [`bench.c`](bench.c), [`velum_maps.h`](velum_maps.h): the shared host simulation (CBF and stop-and-replan safety layers), the comparison harness, and the maps it and `velum-safetyd` share.
- [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt): the security policy (recorded by secpolgenerate, plus two `mount_point` lines); [`run/demo/slm-secpol.custom`](run/demo/slm-secpol.custom): SLM config with policy types. [`tools/secpol-check.sh`](tools/secpol-check.sh), [`tools/velum-gate-probe.c`](tools/velum-gate-probe.c): policy checks.
- [`cockpit/`](cockpit/): live/replay view ([`server.py`](cockpit/server.py), [`index.html`](cockpit/index.html)), standalone side-by-side opener ([`compare.html`](cockpit/compare.html), [`opener-data.js`](cockpit/opener-data.js)), and interactive browser sandbox ([`sandbox.html`](cockpit/sandbox.html), [`sandbox-core.js`](cockpit/sandbox-core.js)).
- [`docs/SAFETY_CASE.md`](docs/SAFETY_CASE.md): hazard analysis and evidence traceability matrix (`H1`–`H7`, mapping verified VM proof vs. residual physical hardware requirements).
- [`velum_telemetry.h`](velum_telemetry.h), [`velum-telemetry.c`](velum-telemetry.c): telemetry block (seqlock) and its JSON-lines reader. [`tools/trace-excerpt.py`](tools/trace-excerpt.py): kernel-trace excerpt around VELUM's markers.
- [`run/`](run/): QEMU launcher ([`run-host.sh`](run/run-host.sh)), guest init ([`linux-initramfs-init.sh`](run/linux-initramfs-init.sh), `velum_scenario=ai|faults|recover|deliver|nofeedback|crash`), supervisors ([`velum-supervise.sh`](run/velum-supervise.sh), [`velum-guest-supervise.sh`](run/velum-guest-supervise.sh)), schedules ([`arm.txt`](run/arm.txt), [`faults.txt`](run/faults.txt), [`gatekill.txt`](run/gatekill.txt), [`recover.txt`](run/recover.txt)), [`demo/`](run/demo/) (boot image), qvm config ([`linux-velum.qvmconf`](run/linux-velum.qvmconf)), [`run-scenario.sh`](run/run-scenario.sh) (with an optional fault schedule, e.g. `run/faults.txt`).
- [`evidence/`](evidence/): logs from every run, oldest first (probe, Linux guest, control loop, steps 1 to 8b). `step3-*` is superseded by `step3b-*`.

## Build (x86-64 Linux host with QNX SDP 8.0 plus Hypervisor vdev.devel, e.g. `~/qnx800-hv`)
```bash
source ~/qnx800-hv/qnxsdp-env.sh
for a in x86_64 aarch64le; do
  qcc -Vgcc_nto$a -Wall -Wextra -Werror -shared -fPIC -o $a/vdev-velum.so vdev-velum.c
  qcc -Vgcc_nto$a -Wall -Wextra -Werror -o $a/velum-safetyd velum-safetyd.c -lm -lsecpol
  qcc -Vgcc_nto$a -Wall -Wextra -Werror -o $a/velum-telemetry velum-telemetry.c
done
gcc -O2 -static -Wall -Wextra -Werror -o velum-linux-test velum-linux-test.c
gcc -O2 -static -Wall -Wextra -Werror -o velum-linux-planner velum-linux-planner.c -lm
```

## Run (what produced the evidence)
1. Build a QNX host image with the hypervisor (`mkqnximage --type=qemu --arch=x86_64 --qvm=yes`) and boot it with [`run/run-host.sh`](run/run-host.sh). That uses QEMU/KVM with `-cpu host`, so the server needs nested virtualization.
2. Build a busybox initramfs containing the two Linux programs and [`run/linux-initramfs-init.sh`](run/linux-initramfs-init.sh) as `/init`. Use a stock x86-64 kernel (here Ubuntu 6.8).
3. [`run/run-scenario.sh`](run/run-scenario.sh) `<scenario> [seconds] [fault schedule]` copies the binaries, sets the scenario, starts `velum-safetyd`, boots the guest under qvm with [`run/linux-velum.qvmconf`](run/linux-velum.qvmconf), writes any scheduled faults to `/dev/ttyp1`, and saves both outputs. For example: `run/run-scenario.sh faults 80 run/faults.txt`.

## Telemetry and kernel trace
- **Telemetry.** Every tick, `velum-safetyd` publishes the cart, the planner's request, what the cart follows, mode, verdict, reason, h, normal, clearance, arm and fault, the age of the planner's last request (`req_age_ms`, so a dead planner's last request isn't shown as live), and the map's zones. They go into `/dev/shmem/velum-telemetry` ([`velum_telemetry.h`](velum_telemetry.h)). It's a seqlock over a memory-mapped block, so the 1 kHz loop does plain stores and no system calls. Max compute was 90.9 µs with it on, in line with earlier runs ([`step7-telemetry-only`](evidence/step7-telemetry-only-2026-11-23.log)). That run's max gap (5.94 ms) and jitter were higher than step 6's, which is nested-VM scheduling noise: compute, the part the loop controls, didn't change. `velum-telemetry [hz] [seconds]` prints it as JSON lines for the cockpit, which reads it over ssh. Each line says whether the gate is alive (`gate_up`: published within 50 ms); a killed gate shows `gate_up:false` within 50 ms instead of a frozen last frame. The file is world-readable for display; control stays on the owner-only operator node.
- **Kernel trace markers.** On state transitions only, never per tick, `velum-safetyd` emits `TraceEvent()` user events: gate up, restore, arm, disarm, TRACK, zone projection begins and ends, MRM, stopped. `tracelogger` records them alongside the kernel's own events, and [`tools/trace-excerpt.py`](tools/trace-excerpt.py) turns a `traceprinter` dump into one time-ordered timeline. For example, the operator's `echo arm` is a `MsgSend` from `sh`, the gate's resource manager receives it and reads `"arm"`, then the ARM marker fires, 7.4 µs from `sh`'s send to the marker. The MRM marker comes from the 1 kHz loop thread (priority 40), which then blocks in `MsgReceivePulse` for its next timer pulse ([`step7-trace-excerpt`](evidence/step7-trace-excerpt-2026-11-23.txt), [`step7-audit-trace-excerpt`](evidence/step7-audit-trace-excerpt-2026-11-24.txt)). Tracing itself costs loop time (instrumented-kernel logging: max compute 283.6 µs in the traced run), so it stays off outside of evidence runs.

## Cockpit
[`cockpit/`](cockpit/) is a live view of the run: the arena with Linux's request (dashed orange) against what QNX allows (green), one plain state (Driving, Steering clear, Standby, Emergency stop, Gate restarted, Gate offline), four numbers, and the Linux side as a plain-words log. The operator's controls sit under the arena, with keyboard shortcuts: **A** arm, **D** disarm, **K** kill the QNX gate, **C** crash Linux, **H** hijack the AI (press again to release).

```bash
# boot the demo image on the dev host (run/run-host.sh ~/vm/demo), pin its SSH host key once, then on your machine:
python3 cockpit/server.py --remote "ssh -i KEY ubuntu@DEV_HOST ssh -p 2222 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=~/.ssh/velum_known_hosts root@127.0.0.1"
# pass --allow-faults to enable the demo fault buttons (kill-gate, crash, hijack); open the #token=... URL it prints
# or, with no QNX at all, replay recorded telemetry (labelled REPLAY, controls off, no token needed):
python3 cockpit/server.py --replay evidence/step7-audit-telemetry-2026-11-24.jsonl.gz --speed 1.5
# open http://127.0.0.1:8077/ (omit --speed 1.5 for 1× real time; without --console, the right pane shows timestamped events from the recorded QNX telemetry)
```
The server uses only the Python standard library, binds to 127.0.0.1, requires same-origin + per-run operator token + CSRF session verification on live actions (with fault buttons gated behind `--allow-faults`), and runs only its fixed list of actions. Pins on the trail mark where Linux was lost (and at what speed), where the cart stopped (stopping distance and clearance, measured by the 1 kHz loop, not the browser), and where the gate restarted. When QNX trims a request, a wedge shows how far it bent the command and a bar marks its limit. A gate restart is too quick to see, so the cockpit holds a "Gate restarted" notice with the measured downtime: 15 ms from the old gate's last update to the new gate's first, which matches SLM's own log ([`step7-cockpit-gate-restart`](evidence/step7-cockpit-gate-restart-2026-11-24.log)).

## Opener: same start, two safety layers
[`cockpit/compare.html`](cockpit/compare.html) (open it directly) replays one offset-map start from the benchmark side by side, with the same planner (the hand-written rule) on both sides, so only the safety layer differs. Stop-and-replan tries the gap, then gets trapped in the pocket between the big zone and the top wall: 205 stops, never arrives in 60 s. VELUM arrives in 17.4 s. Both stay clear: closest approaches 47.5 mm (to the top wall) and 43.9 mm (to a zone). It plays in real time until VELUM arrives, then at ×4 (labelled). The data comes from [`tools/opener-traces.c`](tools/opener-traces.c), using the same simulator, maps and seeds as `bench.c` (`cc -O2 -I. -o opener-traces tools/opener-traces.c -lm && ./opener-traces 1`). All 17 stop-and-replan failures on that map end in the same pocket, and the same planner through VELUM reaches the bay from all 17 (17.3–25.8 s).

## QNX security policy
The boot-to-demo image can run under an enforcing QNX security policy ([`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt)). The QNX kernel and the policy, not VELUM's own code, decide who may do what:

| Who | May | Enforced by |
|---|---|---|
| `velum_gate_t` (velum-safetyd, started by SLM) | create a public channel and register `/dev/velum/gate` and `/dev/velum/operator` | kernel (`public_channel` + `allow_attach`); the impostor test is stopped at the first (`dispatch_create`) |
| `velum_guest_t` (the hypervisor process hosting Linux) | send cart commands (`velum:request`), nothing else | velum-safetyd asks the policy per message (`secpol_check_permission`) |
| the `operator` login (UID 1007, session type `user_operator_t`, its own SSH key, read by sshd only from the read-only system partition; public key only, random password) | arm and disarm (`velum:arm`); it owns `/dev/velum/operator`, per the policy's `mount_point` rule | the same check, plus the node's ownership |
| a root login (`user_root_t`) | none of the above: no connection to the gate, and no right to switch types | kernel |

Checked on a fresh boot ([`tools/secpol-check.sh`](tools/secpol-check.sh), [`step8a-secpol-operator`](evidence/step8a-secpol-operator-2026-11-24.log)):
- **Refused:**
  - a root login arming, switching to the operator's type, or sending a cart command ("Operation not permitted");
  - a root login starting an impostor gate;
  - the operator login sending a cart command (refused by velum-safetyd's own check, logged `DENIED`).
- **Accepted:** the operator login arming; the guest driving.
- **Hardening ([`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), 14 cases):**
  - the operator logging in with a password is refused ("Permission denied (publickey)"). Before this fix, mkqnximage's default password (the user name) worked and armed the gate;
  - root's `su operator` is refused;
  - root overwriting the gate's binary is refused ("Read-only file system"). SLM relaunches it as `velum_gate_t` from `/system/velum`, as it does the guest config.
- **Credentials ([`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log)), refused:**
  - root's key logging in as the operator;
  - the same after root plants its key in the operator's `/data` home ("Permission denied": sshd reads the operator's key only from `/system/etc/ssh/authorized_keys.operator`);
  - root rewriting that file ("Read-only file system");
  - root remounting `/system` writable (refused by the policy).
- **Cockpit rehearsal under the policy:** arm, hijack, release, kill the gate, arm after the gate restart, crash, arm after the reboot, disarm. All worked.

**How it was made.** QNX's `secpolgenerate` recorded the policy on a develop-mode image (`SECPOL=develop`) while only legitimate actions ran: the operator login arming, root doing maintenance (telemetry, faults, killing the gate). The final file is the union of two recordings, because the first missed the guest's reconnect after a gate restart (found by a rehearsal) and the second lost a few rules on a hard VM stop. Two lines are hand-added, both `mount_point`:
- the operator login owns the operator node;
- the gate node is open at the Unix layer, because who may reach it is decided by the kernel's channel rules.

To build an enforcing image: generate the operator's key (`ssh-keygen -t ed25519 -f ~/.ssh/velum_operator`), then run `SECPOL=secure POLICY=run/demo/velum-secpol.txt run/demo/build-demo-image.sh ...`. The cockpit for it: `--operator-remote "<ssh chain to ... -i ~/.ssh/velum_operator -o IdentitiesOnly=yes operator@...>"`. With no policy loaded (the dev-host runs), root is allowed as before.

**Limits:**
- The `/dev/shmem` files (the simulated actuator register, 0600 seqlock validated against scene bounds/zones on restore, and the telemetry block, 0644) are served by procnto, not by the gate. So the policy's channel rules don't cover them, they rely on UID permissions, and both services run as UID 0; a deployment would give each service its own UID and back actuator state with a hardware controller or dedicated `secpol`-isolated driver.
- Linux's kernel and initrd stay on `/data`, where a root login could replace them; the guest is untrusted by design, and the gate checks whatever it sends.
- The operator's private key sits on the dev host, unencrypted so the cockpit can use it. Whoever holds that file can arm, as with any SSH key; a deployment would keep it on a hardware token.
- Policy images are built with a private copy of mkqnximage (`~/.cache/velum-mkqnximage`) whose templates change two things:
  - the operator's `Match` block in `sshd_config` (its own key file, public key only);
  - a read-only mount of `/system`.

  mkqnximage has no snippet hook for either.

## Boot-to-demo image
[`run/demo/build-demo-image.sh`](run/demo/build-demo-image.sh) `<image dir> <x86_64 build dir> <linux guest dir>` builds a QNX 8.0 image in which SLM starts `velum-safetyd` and the Linux guest (`qvm-vmx`) at boot and restarts either if it dies ([`run/demo/slm.custom`](run/demo/slm.custom)). The vdev is installed in `/system/lib/dll`, and everything else in `/data/velum` (on `SECPOL` images, `velum-safetyd`, `linux-velum.qvmconf`, and the operator's SSH key live on read-only `/system`). Boot it with [`run/run-host.sh`](run/run-host.sh) `<image dir>`, then replay the recovery demo with [`run/demo/demo-sequence.sh`](run/demo/demo-sequence.sh). The guest kernel uses `panic=1 reboot=t`, so after a crash it reboots via a triple fault, qvm exits, and SLM relaunches it.

## From simulation to physical hardware
- **Trusted sensing and actuation on QNX ([`velum_plant.h`](velum_plant.h)).** On a real mobile robot or clinical delivery platform, safety-rated wheel/joint encoders, 2-D safety LiDAR/ToF scanners, and motor controllers (with a hardware brake-on-lost-heartbeat covering the 15–19 ms gate-restart window) attach directly to the QNX host, while Linux runs untrusted perception and high-level planning. Only the 4-callback plant adapter (`read_state`, `apply_velocity`, `engage_brake`, `heartbeat`) changes; `vdev-velum.so`, the 1 kHz CBF core, SLM supervision, and the enforcing `secpol` architecture remain unchanged.
- **Planner-agnostic boundary ([`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py), [`guest/velum_guest.py`](guest/velum_guest.py)).** The 498-weight DAgger network is a reproducible stand-in that runs statically in a nested guest without a GPU. Because safety is enforced at the Hypervisor MMIO register wall, any ROS 2 `cmd_vel` stack or Python/VLA planner inside Linux crosses the exact same QNX gate through [`guest/velum_guest.py`](guest/velum_guest.py) or [`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py).
- **Hazard & evidence traceability ([`docs/SAFETY_CASE.md`](docs/SAFETY_CASE.md)).** Maps hazards `H1`–`H7` to QNX 8.0 enforcement mechanisms, verified repository evidence, and explicit residual hardware requirements (without claiming safety certification).

## Known limits
- At this nesting depth (AWS Nitro → KVM → QNX qvm → guest), stock qvm crashes when a guest starts networking, with or without velum. Guests run without networking (`pci=off`, plus the clock options in the qvm config).
- The vdev defaults to `0xc0000000` (configurable via `VELUM_BASE` / `velum.base=`), because `0xe0000000` is taken in the x86 guest layout. In the dev-host `run-scenario.sh` setup the kernel and initrd load from `/dev/shmem`, because that host image's data partition is small; the boot-to-demo image loads them from `/data/velum`.
- Not yet run on ARM (the aarch64 builds compile with `-Werror`) or on real hardware, and there are no hardware timing claims.
- While the gate is down, the simulated cart simply holds its last position (restored with v = 0 after seqlock and scene-clearance checks). A real actuator needs an independent hardware watchdog / brake-on-lost-heartbeat covering the 15–19 ms restart window.
- The network imitates a hand-written rule, so it isn't smarter than the rule; it's the untrusted component QNX has to contain.
- The comparison table is host simulation on the same core (1 ms plant, 10 ms planner, fixed timing); the QNX runs are single runs in a noisy VM.
- Earlier evidence logs (before step 2) came from a 1-D clamp and a shared-memory version. One of them reported "40,000/40,000 steps", which didn't prove on-time execution; step 1 corrected that.
