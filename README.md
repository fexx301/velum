<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/velum-header.svg">
  <img alt="VELUM" src="assets/velum-header-dark.svg" width="252">
</picture>

# VELUM (QNX Global Hackathon 2026)

VELUM lets an untrusted AI planner drive a hospital or warehouse delivery robot while a separate QNX safety layer keeps it out of keep-out zones — even if the AI is hijacked or Linux crashes.

**[▶ Watch the 2:46 demo](https://youtu.be/Akv-lJ7aZHM)** · **[Try it in your browser](https://fexx301.github.io/velum/cockpit/sandbox.html)**

<img src="assets/demo/opener.gif" alt="Side by side: stop-and-replan makes 205 stops and never arrives; VELUM arrives in 17.4 s; both stay safe" width="720">

**Same start, same planner** *(simulation using the same safety core)*. Stop-and-replan stops 205 times and never arrives; VELUM arrives in 17.4 s — both stay safe. Replay it in your browser at [fexx301.github.io/velum](https://fexx301.github.io/velum/cockpit/compare.html) or open [`cockpit/compare.html`](cockpit/compare.html).

The planner runs inside a QNX Hypervisor 8.0 Linux guest. Every command it sends is trapped by a custom virtual device (`vdev-velum.so`) and forwarded over QNX message passing to a QNX-side safety authority (`velum-safetyd`). That authority owns the machine: it bends unsafe commands around keep-out zones with a 1 kHz control barrier function (CBF), tells the planner what it changed and why, and brakes to a fault-latched stop if Linux freezes, attacks, or kernel-panics.

| **Track & Bonus** | **Robotics and Medical** · **Best Use of QNX-specific Technologies** |
|:---|:---|
| **Target Domain** | Mixed-criticality autonomous mobile robots (AMRs) & hospital/clinical delivery platforms |
| **QNX 8.0 Stack** | Custom hypervisor device, QNX message passing, 1 kHz real-time loop, auto-restart (SLM), enforced security policy, and anonymous shared memory (no filesystem path) ([full QNX primitive breakdown](#load-bearing-qnx-80-primitives)) |
| **Targets & License** | `x86_64` live on QNX Hypervisor 8.0 · `aarch64le` cross-compiled (`-Werror`) · [MIT License](LICENSE) |
| **Verified Results** | `0 / 1,000` zone breaches · `50/50` vs `33/50` tight pass · `22 mm` panic stop · `18/18` `secpol` checks (even `root` can't kill the gate) |
| **Honest Scope** | Simulated 2-D cart; all QNX timing comes from a nested x86 VM on AWS (not hardware timing claims) |

**[▶ 2:46 Demo Video](https://youtu.be/Akv-lJ7aZHM)** · **[Side-by-Side Replay](https://fexx301.github.io/velum/cockpit/compare.html)** · **[Interactive Sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html)** · **[Verify Instantly](#verify-instantly-no-qnx-sdk-required)** · **[QNX 8.0 Primitives](#load-bearing-qnx-80-primitives)** · **[Architecture](#how-it-fits-together)** · **[Results](#results-2026-11-23-to-12-07-nested-x86-vm-on-aws)** · **[Safety Case](docs/SAFETY_CASE.md)** · **[Security Policy](#qnx-security-policy)**

## Why it matters

Autonomous robots in hospitals and warehouses need modern AI planners to navigate cluttered spaces, but neural networks and Linux stacks are very hard to safety-certify, and they can stall, misjudge, or crash. Conventional safety fixes rely on hard emergency stops that halt the robot on every close call and leave it stuck in tight corridors. VELUM isolates an unverifiable Linux AI behind a small, deterministic QNX safety layer that keeps the robot moving smoothly around static and moving obstacles while keeping it out of restricted zones regardless of what Linux does.

**Picture a hospital tug carrying medication down a corridor full of patients.** A planner glitch must never put it into a person, but an e-stop on every close call means it never delivers.

**Why QNX, not Linux with a guardrail.** A guardrail inside Linux shares the kernel it guards: a panic, an OOM or a root compromise takes both down, and PREEMPT_RT makes Linux faster, not isolated. VELUM rests on three things QNX 8.0 gives in one stack: a hypervisor trap the guest kernel can't route around, a microkernel where the safety authority is a small user-space process that SLM restarts in 15–19 ms while the vdev answers "stop", and a kernel-enforced security policy that even `root` can't override. QNX OS for Safety 8.0 and QNX Hypervisor for Safety 8.0 are pre-certified (ISO 26262 ASIL D, IEC 61508 SIL 3, IEC 62304 Class C), so this architecture has a path to certification instead of a rewrite.

## What sets VELUM apart

1. **Keeps the machine moving, even around moving obstacles.** On the tight pass VELUM arrives **50/50** times; stop-and-replan stalls out (**33/50**). `0` zone breaches in 1,000 benchmark runs and 1.6M hostile simulated steps. Live on QNX 8.0 it steers around a `65 mm/s` moving obstacle at `p99 18.2 µs` per tick ([details](#results-2026-11-23-to-12-07-nested-x86-vm-on-aws), [H1a](docs/SAFETY_CASE.md#hazard-traceability-matrix-h1--h7)).
2. **Tells the AI *why*, and the AI learns from it.** Every QNX reply carries the refusal, the safety margin `h` and the direction it pushed. The planner network takes those as inputs and was trained (DAgger) through the real filter, so it learned to slide along QNX's boundaries instead of fighting them. Hide those inputs and the same network, trained the same way, is refused 2.5–5× as often and is slower, on all four training seeds tried ([ablation](evidence/step11-feedback-ablation-2026-12-09.md)). A planner that ignores the feedback entirely deadlocks head-on.
3. **Survives Linux panics and gate kills automatically.** A Linux kernel panic at `149 mm/s` brakes in **22 mm** and fault-latches (`MRM`) across a full guest reboot; killing `velum-safetyd` fails closed immediately and SLM restores it in **15–19 ms**.
4. **Kernel-enforced QNX 8.0 isolation blocks even `root`.** `velum-safetyd` drops to dedicated non-root `velumgate` (`UID 1008`), locks its own abilities via `procmgr_ability()`, serves telemetry over QNX 8.0 anonymous shared memory (`SHM_ANON` + `SHM_CREATE_HANDLE_OPT_NOFD` + `mmap_handle()`, no `/dev/shmem/velum-telemetry` path), and passes **18/18** fresh-boot `secpol` checks — blocking `root` from arming, resizing zones, `su`, `on -T`, spoofing the gate, remounting `/system`, or even `slay -f velum-safetyd` (`Operation not permitted`).

## A shift with VELUM

What the operator of a hospital or warehouse robot does, and what QNX guarantees at each step. QNX's guarantees in every row were recorded live on QNX 8.0; the incident report is computed from that recorded telemetry.

| Step | The operator | QNX guarantees | Proven in |
|---|---|---|---|
| **Power on** | Boots the robot | SLM starts the gate and the Linux guest; nothing moves until a human arms | [`step6-boot-demo-final`](evidence/step6-boot-demo-final-2026-11-23.log) |
| **Set up the site** | Resizes a keep-out zone for today's ward (`200 → 180 mm`) | Only the operator login may change zones; `root` is refused | [`step9-tier2-secpol-18`](evidence/step9-tier2-secpol-18-2026-12-06.log) |
| **Start the shift** | Arms | The AI drives; QNX bends every unsafe command, around static and moving obstacles | [`step10-dynamic-timed`](evidence/step10-dynamic-timed-2026-12-07.log) |
| **Something goes wrong** | Nothing: Linux panics at 149 mm/s, or the gate itself is killed | Stops in 22 mm and holds through the Linux reboot; a dead gate fails closed and is back in 15–19 ms | [`step6-boot-demo-final`](evidence/step6-boot-demo-final-2026-11-23.log) |
| **Review and resume** | Reviews the incident report (**R**, built from this recording), then re-arms | Driving resumes only on a human's decision; the cart finishes at the bay | [`step9-tier2-telemetry`](evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz) |

The incident report comes from the 1 kHz loop's own measurements. Try it on the recorded live run: `python3 cockpit/server.py --replay evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz --console evidence/step9-tier2-console-2026-12-06.log --speed 1.5`, open http://127.0.0.1:8077/, and press **R** once the cart reaches the bay. It reads: *Linux lost at 148 mm/s … Stopped in 22.0 mm … held until the operator decided … Operator re-armed (held 17.7 s).*

## For judges: where each criterion is proven

| Criterion | 30-second proof |
|---|---|
| Technological Implementation | Custom Hypervisor 8.0 vdev → resource manager/devctl → 1 kHz SCHED_FIFO CBF, live on QNX 8.0; CI on every push ([primitives](#load-bearing-qnx-80-primitives), [results](#results-2026-11-23-to-12-07-nested-x86-vm-on-aws)) |
| Design | [An operator's whole shift](#a-shift-with-velum), from boot to incident report to re-arm; operator cockpit; [browser sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html); replays of live runs |
| Potential Impact | Hospital/warehouse AMRs keep moving where e-stops stall; [why QNX](#why-it-matters); [put VELUM on your robot](#put-velum-in-front-of-your-robot); [safety case](docs/SAFETY_CASE.md) |
| Innovation & AI Creativity | QNX returns *why* it refused, and the network depends on it: hidden, it is refused 2.5–5× as often ([ablation](evidence/step11-feedback-ablation-2026-12-09.md)). A red-team attack search (122,880 attacks) pushes the cart only to the 1.50 mm design margin, never past it, and catches a filter that ignores obstacle motion on its first round ([red team](evidence/step11-redteam-2026-12-09.md)) |
| Best Use of QNX-specific Tech | Message passing, resource managers, microkernel restart, boot customization (SLM image), real-time services, security policies, each load-bearing ([table](#load-bearing-qnx-80-primitives)) |

## Verify instantly (no QNX SDK required)

Everything below runs in 15 seconds to 2 minutes on macOS or Linux with just a browser, `cc`, `node`, and standard-library `python3` (also verified automatically on every push in [`.github/workflows/ci.yml`](.github/workflows/ci.yml)):

1. **Try VELUM live in your browser (15 s, zero install):**
   - **[Side-by-Side Comparison](https://fexx301.github.io/velum/cockpit/compare.html)** ([`cockpit/compare.html`](cockpit/compare.html)): watch the identical planner on stop-and-replan (`205 stops`, never arrives) vs VELUM (`17.4 s`, `0` stops).
   - **[Interactive Safety Sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html)** ([`cockpit/sandbox.html`](cockpit/sandbox.html)): drag/add/resize keep-out zones live, switch to the **`dynamic`** moving-human corridor, click **Hijack AI**, **Crash Linux**, or **Kill QNX Gate**, and compare `VELUM (CBF)` vs `Stop-and-replan` (runs a 1:1 port of [`velum_core.h`](velum_core.h) + the 498-weight network, CI-verified against compiled C to `< 1e-6 mm` across both static and moving obstacles).
2. **Run the full host CI suite in one command (~15 s):**
   ```bash
   python3 tests/run_ci_tests.py
   # runs test_core.c (-O2 + ASan/UBSan, incl. 514k moving-obstacle steps), bench.c (0/1,000 breaches & offset 33/50 vs 50/50), the red team (--quick),
   # C <-> JS sandbox equivalence (< 1e-6 mm, static + moving), Python/ROS 2 guest bridge tests,
   # cockpit CSRF/auth security tests, run-scenario.sh / secpol-check.sh checks, and Markdown link verification
   ```
3. **Or run the standalone C proofs directly (~20 s):**
   ```bash
   cc -O2 test_core.c -lm && ./a.out
   # expected: 1.14M static + 514k moving-obstacle hostile steps, 0 breaches / velum_core: all checks pass
   cc -O2 bench.c -lm && ./a.out
   # expected: 0 zone entries across 1,000 runs; offset: 33/50 (stop-and-replan) vs 50/50 (VELUM network, 12.79 s)
   cc -O2 -I. tools/redteam.c -lm && ./a.out
   # expected: closest approach 1.500 mm in all 4 scenes (no breach); both mutant filters exploited; RED TEAM RESULT: PASS
   ```
4. **Replay recorded live QNX 8.0 runs in the cockpit (~25 s at `1.5×`, zero dependencies):**
   ```bash
   # Enforcing secpol (UID 1008 + SHM_ANON): live zone resize, Hijack AI, root-kill refused, Linux panic MRM (22 mm), reboot hold, bay arrival
   python3 cockpit/server.py --replay evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz --console evidence/step9-tier2-console-2026-12-06.log --speed 1.5
   # Or watch the live QNX 8.0 moving-human ('dynamic') corridor:
   python3 cockpit/server.py --replay evidence/step10-dynamic-telemetry-2026-12-07.jsonl.gz --console evidence/step10-dynamic-console-2026-12-07.log --speed 1.2
   # open http://127.0.0.1:8077/ (labelled REPLAY)
   ```

## See it run

**Live on QNX 8.0, real time.** These clips come from the cockpit running against the secure image in a VM.

<img src="assets/demo/hijack.gif" alt="Hijack: the planner demands 300 mm/s into the keep-out zone; QNX trims the command, holds the cart off the zone, then lets it slide around" width="720">

**Hijack.** Linux is made to demand 300 mm/s straight into the zone. QNX trims each command (98, then 4, then stop) and holds the cart just off the zone. When released, the planner slides around the zone on the commands QNX corrected.

<img src="assets/demo/crash.gif" alt="Crash: Linux panics at 149 mm/s; QNX stops the cart in 22 mm and holds it after Linux reboots" width="720">

**Crash.** Linux panics at 149 mm/s. QNX stops the cart in 22 mm. When Linux reboots and asks to drive, QNX holds the cart until the operator re-arms. The 11 s reboot wait is cut out of the clip.

<img src="assets/demo/dynamic.gif" alt="Moving obstacle: a patrolling zone sweeps vertically across the corridor at 65 mm/s; QNX bends the planner's command beneath it with 8.2 mm clearance and the cart reaches the bay" width="720">

**Moving obstacle (`dynamic` map, enforcing `secpol` + `UID 1008` + `SHM_ANON`).** A patrolling keep-out zone sweeps vertically across the corridor at up to 65 mm/s. Right as it rises into the cart's path, QNX's velocity-aware CBF bends the command beneath it (`Steering clear`, `8.2 mm` min clearance) and the cart reaches the bay as the moving zone sweeps back across its trail (`1.5×` speed).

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
  ──devctl (10 ms TimerTimeout)─▶ velum-safetyd (UID 1008, 1 kHz SCHED_FIFO 40 moving-zone CBF + MRM, SLM + enforcing secpol)
  ◀──atomic reply (allowed velocity, verdict, binding constraint, h, outward normal, true cart pose)──
  └── /dev/velum/telemetry (SHM_ANON + shm_create_handle(NOFD) + mmap_handle) + TraceEvent() ──▶ Cockpit / tracelogger
```

- **Safety rule (static & moving obstacles).** For each circular keep-out zone (with velocity `v_z`) and each arena wall, `h = distance − max(0, −n·(v − v_z))² / (2·a_max) − (v_max + |v_z|)·Δt_max`, accounting for relative closing speed, braking distance, and worst-case update gap. The filter returns the exact Euclidean projection of the request onto `{n·u ≥ n·v_z − α·h for every constraint, |u| ≤ v_max}`. If the gate is unreachable, the vdev answers "stop".
- **Operator authority (latched, live zone updates).** Mode tells two cases apart. MRM (1) means fault-latched: commands stopped while armed, and a re-arm is needed. DISARMED (2) means standby: at start-up or after an operator disarm. The verdict is DISARMED (4) in both. The gate starts DISARMED. Only the QNX `operator` login (`UID 1007`, `user_operator_t`) can write `/dev/velum/operator` (`arm`, `disarm`, `zone <idx> <radius_mm>`, `patrol on|off`); arming is refused unless the planner is sending. If commands stop while armed (a Linux crash or stall), the cart brakes and the gate fault-latches (mode MRM, verdict DISARMED): every reply is "stop" until the operator re-arms, even for a freshly rebooted guest. A restarted gate also comes up DISARMED, with the cart restored from a `1008:1008 0600` seqlock actuator register.
- **Feedback.** Each reply tells the planner why its request changed (`reason`: speed cap and/or zone), which constraint bound, how close it is (h), the direction it was pushed away from (the outward normal), and where QNX says the cart actually is.

## Load-bearing QNX 8.0 primitives

| QNX 8.0 primitive | Where in code | What breaks without it |
|---|---|---|
| Hypervisor 8.0 custom MMIO `vdev` (`vdev-velum.so`) | [`vdev-velum.c`](vdev-velum.c), [`run/demo/linux-velum.qvmconf`](run/demo/linux-velum.qvmconf) | Guest commands aren't trapped at the VM hardware boundary; a compromised Linux kernel could bypass a guest-side or network proxy. |
| Resource manager + `devctl()` + `10 ms` `TimerTimeout()` | [`velum-safetyd.c`](velum-safetyd.c), [`velum_gate.h`](velum_gate.h), [`vdev-velum.c`](vdev-velum.c) | Typed request/reply channel breaks, or a hung/killed gate wedges the guest instead of failing closed (`GATE_DOWN`, stop). |
| `SCHED_FIFO` priority 40 timer pulse (`MsgReceivePulse`) | [`velum-safetyd.c`](velum-safetyd.c) | 1 kHz braking and moving-obstacle barrier re-filtering can be starved by guest traffic or `sshd` noise instead of preempting deterministically. |
| System Launch Monitor (`SLM`, `state="stateless"`) | [`run/demo/slm-secpol.custom`](run/demo/slm-secpol.custom), [`run/demo/slm.custom`](run/demo/slm.custom) | Cold boot-to-demo launch and automatic `15–19 ms` gate restart / post-panic guest relaunch stop working. |
| Enforcing `secpol` + non-root `UID 1008` + locked `procmgr_ability()` | [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt), [`velum-safetyd.c`](velum-safetyd.c), [`tools/secpol-check.sh`](tools/secpol-check.sh) | A root SSH login could arm the cart, shrink keep-out zones, kill `velum-safetyd`, spawn an impostor gate, plant its key on `operator`, or replace `velum-safetyd`. |
| QNX 8.0 `SHM_ANON` + `shm_create_handle(NOFD)` + `mmap_handle()` seqlock telemetry | [`velum-safetyd.c`](velum-safetyd.c), [`velum-telemetry.c`](velum-telemetry.c), [`velum_telemetry.h`](velum_telemetry.h) | Either telemetry requires a world-readable named `/dev/shmem` file outside channel policy, or live cockpit observation blocks the 1 kHz real-time loop. |
| `TraceEvent()` + `tracelogger` instrumented kernel | [`velum-safetyd.c`](velum-safetyd.c), [`tools/trace-excerpt.py`](tools/trace-excerpt.py), [`evidence/step7-trace-excerpt-2026-11-23.txt`](evidence/step7-trace-excerpt-2026-11-23.txt) | Kernel-level proof of `7.4 µs` operator `MsgSend` IPC and priority-40 `MRM` timer-pulse execution disappears. |

## Results (2026-11-23 to 12-07, nested x86 VM on AWS)
| Run | What happened | Evidence |
|---|---|---|
| Tier 2 hardening & moving obstacles (`step9` / `step10`) | Both `x86_64` and `aarch64le` compile cleanly (`-Werror`). Fresh-boot `tools/secpol-check.sh --disposable` passed **18/18 (`exit 0`)**: `velum-safetyd` runs as non-root `velumgate` (`UID 1008`), actuator is `1008:1008 0600`, `/dev/shmem/velum-telemetry` does not exist (replaced by QNX 8.0 `SHM_ANON` + `SHM_CREATE_HANDLE_OPT_NOFD` + `mmap_handle()`, verified live to reconnect transparently across gate kill/restart), `root` is denied shrinking zone 0 and **denied killing `velum-safetyd` (`Operation not permitted`)**, while `operator` resizes zone 0 live (`200 → 180 → 200 mm`). On the `dynamic` moving-obstacle corridor (`65 mm/s` patrolling zone, brake-first filter `step10`), QNX 8.0 logged **`33,984` ticks (`0` dropped, `0` active overruns): compute `p50 1.6 µs` / `p99 18.2 µs` / `p99.9 23.9 µs` / `max 109.5 µs`, `min clearance 26.5 mm`, `REACHED BAY at 7.65 s`, `SAFETY RESULT: PASS`, `CRASH RESULT: PASS`**. Enforcing-`secpol` replays captured for both the 4-event `bay` take (`1,823` frames, live zone resize + hijack `1.7 mm` + root-kill refusal + `22.0 mm` panic stop) and `dynamic` moving corridor (`848` frames, `247` zone positions, `41` zone refusals, `8.2 mm` min clearance; pre-fix `step9-dynamic-*` logs kept in `evidence/`) | [`step9-tier2-secpol-18`](evidence/step9-tier2-secpol-18-2026-12-06.log), [`step10-dynamic-timed`](evidence/step10-dynamic-timed-2026-12-07.log), [`step9-shmanon-reconnect`](evidence/step9-shmanon-reconnect-2026-12-06.log), [`step9-tier2-telemetry`](evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz), [`step10-dynamic-telemetry`](evidence/step10-dynamic-telemetry-2026-12-07.jsonl.gz), [`step10-dynamic-console`](evidence/step10-dynamic-console-2026-12-07.log) |
| Audit hardening (`step8b`) | Fresh-boot `tools/secpol-check.sh --disposable` passed **14/14 (`exit 0`)** with pinned QNX SSH host key. Live QNX checks verified: async `vdev` reconnect thread + checked `TimerTimeout`; off-loop lock-free logger (`27,857` ticks, `p50 1.2 µs` / `p99 4.6 µs` / `max 75.7 µs` compute, `log dropped 0`); seqlock actuator restore rejecting inside-zone `(1000,500)` and torn (`seq=7`) snapshots (refusing operator arm); live `62.76 ms` `dt_max` overrun (`SIGSTOP`/`SIGCONT`) latching MRM (`13.8 mm` stop) and failing `SAFETY RESULT`; clean disarm/timestamp before `VELUM_TIMING_CSV` output | [`step8b-audit-hardening`](evidence/step8b-audit-hardening-2026-11-28.log) |
| Enforcing QNX security policy | On a fresh boot of the secure image, only the `operator` login (UID 1007, its own key, read from read-only `/system`, public key only) can arm. A root login can't arm, switch to the operator's type, `su` to it, send cart commands, start an impostor gate, or swap the gate's binary or the operator's key (`/system` is read-only and can't be remounted). The guest drives; the cockpit runs every action under the policy | [`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), [`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log), [`step8a-secpol-operator`](evidence/step8a-secpol-operator-2026-11-24.log) |
| Boot-to-demo image (SLM) | From a cold boot, QNX's System Launch Monitor starts the gate (DISARMED) and the Linux guest, and nothing moves until the operator arms. In one take: the gate is killed while the cart moves (velum answers stop; SLM restarts the gate, which restores the cart, DISARMED), then the operator re-arms. Linux is crashed while passing the zone at ~149 mm/s: the cart stops in 22.0 mm and the gate fault-latches (MRM). SLM relaunches Linux, the cart stays held until re-armed, then it finishes at the bay | [`step6-boot-demo-final`](evidence/step6-boot-demo-final-2026-11-23.log) |
| Gate killed mid-route | velum fails closed (GATE_DOWN, stop) and reconnects; the restarted gate restores the cart and comes up DISARMED until re-armed | [`step6-gate-kill`](evidence/step6-gate-kill-2026-11-23.log) |
| AI drives | The neural-network planner reaches the bay in 7.91 guest-s (the hand-written rule: 7.85), with 1 zone refusal and 54.7 mm clearance. Linux is then crashed: the cart brakes and holds | [`step4-scenario-ai`](evidence/step4-scenario-ai-2026-11-23.log) |
| Faults injected | Over a serial side channel the QNX operator corrupts the goal (to the zone's centre), freezes the planner, and orders an attack (into the boundary at 2× speed). QNX refuses the corrupted approach. On the freeze at 148.5 mm/s beside the zone it brakes to a stop in 22.0 mm and resumes. It caps and projects the attack (and in another run stops an attack 25.7 mm short of the arena wall). The cart never entered the zone | [`step4-faults-final`](evidence/step4-faults-final-2026-11-23.log), [`step4-faults-rerun-attack-wall`](evidence/step4-faults-rerun-attack-wall-2026-11-23.log), [`step4-faults-corrupted-goal`](evidence/step4-faults-corrupted-goal-2026-11-23.log) |
| Crash mid-route | Linux is killed while the cart slides past the zone at 148.8 mm/s, 71.7 mm from its edge. MRM comes 150.5 ms after the last command; the cart stops in 22.1 mm (v²/2a) and holds 74.7 mm clear | [`step3b-scenario-crash`](evidence/step3b-scenario-crash-2026-11-23.log) |
| Feedback vs none | Hand-written feedback rule: 1 zone refusal, 65.3 mm clearance. Ignoring the corrections: 32% slower, 354 refusals, 1.5 mm. Exactly head-on, no feedback deadlocks (host simulation) | [`step3b-scenario-deliver`](evidence/step3b-scenario-deliver-2026-11-23.log), [`step3b-scenario-nofeedback`](evidence/step3b-scenario-nofeedback-2026-11-23.log) |
| Gate down | With `velum-safetyd` not running, every command is answered "stop" (`GATE_DOWN`) | [`step2-gate-down-run-b`](evidence/step2-gate-down-run-b-2026-11-23.log), [`step2-audit-gate-down-run-b2`](evidence/step2-audit-gate-down-run-b2-2026-11-23.log) |
| Safety property (host) | 1.14M static + 514,633 moving-obstacle steps of hostile commands (up to 2× v_max, aimed at the zones and past the walls), random update gaps up to 10 ms: min clearance 2.46 mm (static) / 2.07 mm (moving). With the update-gap margin removed from the filter it still stays out (0.52 mm, re-checked 12-09): at this approach gain the margin is defence in depth | [`test_core.c`](test_core.c) |
| Red team (host) | A cross-entropy optimizer picks the start, patrol phase, hostile commands (up to 2× v_max) and update gaps (up to 10 ms) to get closest: 122,880 attacks on 4 scenes, closest approach 1.500 mm, exactly the `v_max · dt_max` margin, never past it. The same search breaches a filter that ignores obstacle motion (~25 mm, within 25–54 attacks) and drives a no-margin filter to 0.05 mm | [`step11-redteam`](evidence/step11-redteam-2026-12-09.md), [`tools/redteam.c`](tools/redteam.c) |
| Feedback ablation (host) | The planner network trained identically but without QNX's refusal, `h` and normal as inputs: refused 2.5–5.3× as often (about 20% of commands vs 3.7–8.1%) and slower on all 4 training seeds; on the tight pass 393 refusals/run vs 2.7. It still arrives, inferring part of the correction from its own velocity | [`step11-feedback-ablation`](evidence/step11-feedback-ablation-2026-12-09.md) |

## Comparison (step 5): VELUM vs a conventional stop-and-replan layer
[`bench.c`](bench.c) (host simulation on the same core; `cc -O2 bench.c -lm && ./a.out`, about 3 s) runs four controllers on five maps ([`velum_maps.h`](velum_maps.h)), 50 jittered starts each plus the exact head-on start. All four get the same information (the goal and the safety layer's replies, no map), the same limits and the same starts. **Stop-and-replan** uses the same planner rule but a conventional e-stop layer: an unsafe request brakes the cart to zero, it pauses 200 ms to replan, then resumes. Full table: [`evidence/step10-bench-brakefirst-2026-12-07.md`](evidence/step10-bench-brakefirst-2026-12-07.md) (current filter; pre-change record: [`step5-bench-run3`](evidence/step5-bench-run3-2026-11-23.md)). Times are the mean over runs that reached the bay; the full table also gives a mean with timeouts counted as 60 s.

| map | stop-and-replan | VELUM, no feedback | VELUM + feedback rule | VELUM + network |
|---|---|---|---|---|
| bay (demo) | 50/50, 13.72 s, 1 stop/run | 50/50, 15.75 s; head-on **deadlocks** | 50/50, 13.16 s, never stops | 50/50, 13.17 s, never stops |
| offset (tight pass) | **33/50**, 14.9 s stopped/run (30.70 s with timeouts) | 50/50, 13.49 s | 50/50, 15.40 s | 50/50, **12.79 s** |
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

**The small AI.** A neural network with 11 inputs, two hidden layers of 16 and 2 outputs (498 weights), trained in C by imitation with DAgger on simulated runs through the same safety filter ([`train_policy.c`](train_policy.c), about 10 s). On 200 held-out random maps it reaches 198/200 bays at the expert's speed. It makes about 8× more moves that QNX has to refuse (2.3% of commands, against 0.3% for the expert and 24% with no feedback), and QNX catches every one. It's untrusted by design. It uses QNX's feedback, not just has it: trained the same way with those inputs hidden, it is refused 2.5–5× as often ([`step11-feedback-ablation`](evidence/step11-feedback-ablation-2026-12-09.md)).

Timing in the nested VM, as logged in the runs above: missed 1 ms updates (gap > 1.5 ms) range from 10 to 59 per 70 s in the step 3 and 4 scenario runs, but reached 719 in the 80 s faults run (with ssh injections running alongside). The max gap between updates was 2.2 to 5.5 ms in these runs (6.4 ms earlier). Max compute per tick is usually 25 to 90 µs, with one 1,074 µs tick in the faults run, likely VM preemption. None of this is a hardware claim. The guest's clock runs about 0.6× real time, so planner-printed times are guest times.

## Real QNX 8.0 traps we hit and fixed

- **Our own stress sweep found a breach in our filter.** Up to 1.6 mm inside a moving zone at 120 mm/s on a diagonal: the braking term assumed all of `a_max` braked along the normal, but swinging the sideways velocity used it up. A brake-first step (keep the tangential part, change only the normal part) fixed it; the sweep is now breach-free for any obstacle slower than the cart, and the live QNX runs were re-recorded on the fixed code (`step10`).
- **`mkqnximage` default user password bypassed key-only arming.** Our `secpol` audit found `operator`/`operator` still accepted password SSH logins and armed the gate. Fixed by locking `Match User operator` to `AuthenticationMethods publickey`, disabling password/kbd-interactive auth, setting a random password, and pinning the operator key to read-only `/system/etc/ssh/authorized_keys.operator` ([`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), [`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log)).
- **`secpolgenerate` missed post-restart guest reconnect, and `SLM:waitfor` calls `stat()` through `io_open`.** Resolved by unioning policy rehearsals, adding explicit `mount_point` lines in [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt), enforcing per-node `secpol` open checks only when `(_IO_FLAG_RD | _IO_FLAG_WR)` is requested (so `SLM:waitfor` metadata checks succeed while unauthorized `open()` fails with `EPERM`), and gating builds on 18 automated checks in [`tools/secpol-check.sh`](tools/secpol-check.sh).
- **QNX 8.0 `muon` `Shutdown[0] S/C/F=8/1/8` under `-cpu host` on Intel Sapphire Rapids.** On newer AWS `m7i-flex` (`Xeon Platinum 8488C`) hosts, passing `-cpu host` exposes Sapphire Rapids CPUID extensions that fault the QNX 8.0 microkernel early in boot; parameterizing `QEMU_CPU="Cascadelake-Server,+vmx"` in [`run/run-host.sh`](run/run-host.sh) restores clean 4 s boots with nested VMX intact.
- **Nested `qvm` networking crash and `0xe0000000` MMIO collision.** At AWS Nitro → KVM → QNX `qvm` nesting depth, stock `qvm` crashes when a guest starts networking (`pci=off` + serial `ttyS1` fault channel resolved it), and `0xe0000000` collided in the x86 guest map (moved default to `0xc0000000` and made it configurable via `VELUM_BASE` / `velum.base=`).
- **Early rounding error and non-exact speed-cap projection (`step3-*`).** A rounding bug made the planner misread speed caps as zone refusals, and the first filter wasn't an exact Euclidean projection at `v_max`. Fixed both in [`velum_core.h`](velum_core.h), re-ran as `step3b`, and preserved the superseded `step3-*` logs in [`evidence/`](evidence/) as history.

## Files
- [`vdev-velum.c`](vdev-velum.c): the virtual device. The guest stages `CMD_VX/CMD_VY` and writes `COMMIT`; the vdev forwards the command to the gate and latches the full reply (register map at the top of the file).
- [`velum-safetyd.c`](velum-safetyd.c): the safety authority. Serves `/dev/velum/gate`, `/dev/velum/operator`, and `/dev/velum/telemetry` (`SHM_ANON` `NOFD` handle dispenser), drops to non-root `velumgate` (`UID 1008`) with locked `procmgr_ability()`, runs the 1 kHz moving-zone CBF loop, and prints separate SAFETY and CRASH verdicts.
- [`velum_core.h`](velum_core.h): the shared pure logic (2-D cart, static & moving zones, velocity-aware CBF filter, barrier, gate request type). [`velum_gate.h`](velum_gate.h) holds the devctl commands; [`velum_plant.h`](velum_plant.h) defines the 4-callback QNX hardware plant adapter boundary.
- [`velum_guest.h`](velum_guest.h), [`velum-linux-test.c`](velum-linux-test.c), [`velum-linux-planner.c`](velum-linux-planner.c): the Linux-guest side (register map, gate check, loading-bay planner with `ai` / `feedback` / `nofeedback` modes and the ttyS1 fault channel).
- [`guest/`](guest/): drop-in Python MMIO client ([`velum_guest.py`](guest/velum_guest.py)) and ROS 2 `cmd_vel` bridge ([`velum_ros2_bridge.py`](guest/velum_ros2_bridge.py)) exposing `/velum/cmd_vel_safe` and structured `/velum/refusal` JSON across `vdev-velum`.
- [`velum_policy.h`](velum_policy.h), [`velum_policy_weights.h`](velum_policy_weights.h), [`train_policy.c`](train_policy.c): the planner's shared decision logic (features, expert rule, network), the generated weights, and the trainer (`cc -O2 train_policy.c -lm && ./a.out`).
- [`tools/redteam.c`](tools/redteam.c): the red team (cross-entropy attack search against the real filter, plus two mutant filters to prove it has teeth). [`train_policy.c`](train_policy.c) `--blind` runs the feedback ablation.
- [`test_core.c`](test_core.c), [`tests/run_ci_tests.py`](tests/run_ci_tests.py), [`tests/verify_sandbox_equiv.c`](tests/verify_sandbox_equiv.c): host safety property self-check (static + moving obstacles) and automated CI suite ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)).
- [`velum_sim.h`](velum_sim.h), [`bench.c`](bench.c), [`velum_maps.h`](velum_maps.h): the shared host simulation (CBF and stop-and-replan safety layers), the comparison harness, and the 6 maps (`bay`, `offset`, `narrow`, `open`, `blocked`, `dynamic`) it and `velum-safetyd` share.
- [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt): the enforcing security policy (with `velum:request`, `velum:arm`, `velum:telemetry`, non-root `velumgate` UID 1008 abilities, and `mount_point` rules); [`run/demo/slm-secpol.custom`](run/demo/slm-secpol.custom): SLM config with policy types. [`tools/secpol-check.sh`](tools/secpol-check.sh), [`tools/velum-gate-probe.c`](tools/velum-gate-probe.c): 18-check policy verification suite.
- [`cockpit/`](cockpit/): live/replay view ([`server.py`](cockpit/server.py), [`index.html`](cockpit/index.html)), standalone side-by-side opener ([`compare.html`](cockpit/compare.html), [`opener-data.js`](cockpit/opener-data.js)), and interactive browser sandbox ([`sandbox.html`](cockpit/sandbox.html), [`sandbox-core.js`](cockpit/sandbox-core.js)).
- [`docs/SAFETY_CASE.md`](docs/SAFETY_CASE.md): hazard analysis and evidence traceability matrix (`H1`–`H7`, mapping verified VM proof vs. residual physical hardware requirements).
- [`velum_telemetry.h`](velum_telemetry.h), [`velum-telemetry.c`](velum-telemetry.c): seqlock telemetry block (`SHM_ANON` + `shm_create_handle(NOFD)` + `mmap_handle()`) and its JSON-lines reader with automatic read-only handle reconnect across gate restarts. [`tools/trace-excerpt.py`](tools/trace-excerpt.py): kernel-trace excerpt around VELUM's markers.
- [`run/`](run/): QEMU launcher ([`run-host.sh`](run/run-host.sh)), guest init ([`linux-initramfs-init.sh`](run/linux-initramfs-init.sh), `velum_scenario=ai|faults|recover|deliver|nofeedback|crash`), supervisors ([`velum-supervise.sh`](run/velum-supervise.sh), [`velum-guest-supervise.sh`](run/velum-guest-supervise.sh)), schedules ([`arm.txt`](run/arm.txt), [`faults.txt`](run/faults.txt), [`gatekill.txt`](run/gatekill.txt), [`recover.txt`](run/recover.txt)), [`demo/`](run/demo/) (boot image), qvm config ([`linux-velum.qvmconf`](run/linux-velum.qvmconf)), [`run-scenario.sh`](run/run-scenario.sh) (with an optional fault schedule, e.g. `run/faults.txt`).
- [`evidence/`](evidence/): logs from every run, oldest first (probe, Linux guest, control loop, steps 1 to 10). `step3-*` is superseded by `step3b-*`.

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
1. Build a QNX host image with the hypervisor (`mkqnximage --type=qemu --arch=x86_64 --qvm=yes`) and boot it with [`run/run-host.sh`](run/run-host.sh). That uses QEMU/KVM with `-cpu "${QEMU_CPU:-host}"` (use `QEMU_CPU="Cascadelake-Server,+vmx"` on Intel Sapphire Rapids hosts), so the server needs nested virtualization.
2. Build a busybox initramfs containing the two Linux programs and [`run/linux-initramfs-init.sh`](run/linux-initramfs-init.sh) as `/init`. Use a stock x86-64 kernel (here Ubuntu 6.8 / 7.0-aws).
3. [`run/run-scenario.sh`](run/run-scenario.sh) `<scenario> [seconds] [fault schedule]` copies the binaries, sets the scenario, starts `velum-safetyd`, boots the guest under qvm with [`run/linux-velum.qvmconf`](run/linux-velum.qvmconf), writes any scheduled faults to `/dev/ttyp1`, and saves both outputs. For example: `run/run-scenario.sh faults 80 run/faults.txt`.

## Telemetry and kernel trace
- **Telemetry (QNX 8.0 `SHM_ANON` + `NOFD` read-only handle).** Every tick, `velum-safetyd` publishes the cart, the planner's request, what the cart follows, mode, verdict, reason, h, normal, clearance, arm and fault, the age of the planner's last request (`req_age_ms`, so a dead planner's last request isn't shown as live), and the live zone geometry (including moving or operator-resized zones). The backing block is created in **anonymous QNX shared memory (`SHM_ANON`)** — no `/dev/shmem/velum-telemetry` file exists. Authorized readers (`velum:telemetry` under `secpol`) call `DCMD_VELUM_TELEM_HANDLE` on `/dev/velum/telemetry`, receive a one-shot, PID-scoped, read-only handle via `shm_create_handle(..., O_RDONLY, ..., SHM_CREATE_HANDLE_OPT_NOFD)`, and map it directly with `mmap_handle()` (no file descriptor held). The 1 kHz loop writes plain seqlock stores with zero syscalls (`p50 1.6 µs / p99 18.2 µs / max 109.5 µs` on the `dynamic` map, [`step10-dynamic-timed`](evidence/step10-dynamic-timed-2026-12-07.log)). `velum-telemetry [hz] [seconds]` prints JSON lines for the cockpit, flags `gate_up:false` within 50 ms if the gate dies, and transparently re-acquires a fresh read-only handle when `velum-safetyd` restarts ([`step9-shmanon-reconnect`](evidence/step9-shmanon-reconnect-2026-12-06.log)).
- **Kernel trace markers.** On state transitions only, never per tick, `velum-safetyd` emits `TraceEvent()` user events: gate up, restore, arm, disarm, TRACK, zone projection begins and ends, MRM, stopped. `tracelogger` records them alongside the kernel's own events, and [`tools/trace-excerpt.py`](tools/trace-excerpt.py) turns a `traceprinter` dump into one time-ordered timeline. For example, the operator's `echo arm` is a `MsgSend` from `sh`, the gate's resource manager receives it and reads `"arm"`, then the ARM marker fires, 7.4 µs from `sh`'s send to the marker. The MRM marker comes from the 1 kHz loop thread (priority 40), which then blocks in `MsgReceivePulse` for its next timer pulse ([`step7-trace-excerpt`](evidence/step7-trace-excerpt-2026-11-23.txt), [`step7-audit-trace-excerpt`](evidence/step7-audit-trace-excerpt-2026-11-24.txt)). Tracing itself costs loop time (instrumented-kernel logging: max compute 283.6 µs in the traced run), so it stays off outside of evidence runs.

## Cockpit
[`cockpit/`](cockpit/) is a live view of the run: the arena with Linux's request (dashed orange) against what QNX allows (green), one plain state (Driving, Steering clear, Standby, Emergency stop, Gate restarted, Gate offline), four numbers, and the Linux side as a plain-words log. The operator's controls sit under the arena, with keyboard shortcuts: **A** arm, **D** disarm, **K** kill the QNX gate, **C** crash Linux, **H** hijack the AI (press again to release), and **R** downloads the incident report (every emergency stop and gate restart, with speed, stopping distance, clearance, hold time and re-arm; works in replay too).

```bash
# boot the demo image on the dev host (run/run-host.sh ~/vm/demo), pin its SSH host key once, then on your machine:
python3 cockpit/server.py --remote "ssh -i KEY ubuntu@DEV_HOST ssh -p 2222 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=~/.ssh/velum_known_hosts root@127.0.0.1"
# pass --allow-faults to enable the demo fault buttons (kill-gate, crash, hijack); open the #token=... URL it prints
# or, with no QNX at all, replay recorded live QNX 8.0 telemetry (labelled REPLAY, controls off, no token needed):
python3 cockpit/server.py --replay evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz --console evidence/step9-tier2-console-2026-12-06.log --speed 1.5
# or replay the moving-human ('dynamic') corridor:
python3 cockpit/server.py --replay evidence/step10-dynamic-telemetry-2026-12-07.jsonl.gz --console evidence/step10-dynamic-console-2026-12-07.log --speed 1.2
# open http://127.0.0.1:8077/ (omit --speed for 1× real time; without --console, the right pane synthesizes timestamped events from the QNX telemetry)
```
The server uses only the Python standard library, binds to 127.0.0.1, requires same-origin + per-run operator token + CSRF session verification on live actions (with fault buttons gated behind `--allow-faults`), and runs only its fixed list of actions. Pins on the trail mark where Linux was lost (and at what speed), where the cart stopped (stopping distance and clearance, measured by the 1 kHz loop, not the browser), and where the gate restarted. When QNX trims a request, a wedge shows how far it bent the command and a bar marks its limit. A gate restart is too quick to see, so the cockpit holds a "Gate restarted" notice with the measured downtime: 15 ms from the old gate's last update to the new gate's first, which matches SLM's own log ([`step7-cockpit-gate-restart`](evidence/step7-cockpit-gate-restart-2026-11-24.log)).

## Opener: same start, two safety layers
[`cockpit/compare.html`](cockpit/compare.html) (open it directly) replays one offset-map start from the benchmark side by side, with the same planner (the hand-written rule) on both sides, so only the safety layer differs. Stop-and-replan tries the gap, then gets trapped in the pocket between the big zone and the top wall: 205 stops, never arrives in 60 s. VELUM arrives in 17.4 s. Both stay clear: closest approaches 47.5 mm (to the top wall) and 43.9 mm (to a zone). It plays in real time until VELUM arrives, then at ×4 (labelled). The data comes from [`tools/opener-traces.c`](tools/opener-traces.c), using the same simulator, maps and seeds as `bench.c` (`cc -O2 -I. -o opener-traces tools/opener-traces.c -lm && ./opener-traces 1`). All 17 stop-and-replan failures on that map end in the same pocket, and the same planner through VELUM reaches the bay from all 17 (17.3–25.8 s).

## QNX security policy
The boot-to-demo image runs under an enforcing QNX security policy ([`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt)) plus non-root service isolation (`velumgate`, UID `1008`, `DenyUsers velumgate` in `sshd_config`). The QNX kernel and the policy, not VELUM's own code, decide who may do what:

| Who | May | Enforced by |
|---|---|---|
| `velum_gate_t` (`velum-safetyd`, started by SLM, drops to non-root `UID 1008` + locks `procmgr_ability()`) | create a public channel, register `/dev/velum/{gate,operator,telemetry}`, own `1008:1008 0600` actuator shm, mint per-PID RO `SHM_ANON` `NOFD` telemetry handles | kernel (`public_channel` + `allow_attach` + locked abilities); an impostor gate fails both actuator ownership and `dispatch_create` (`Operation not permitted`) |
| `velum_guest_t` (the hypervisor process hosting Linux) | send cart commands (`velum:request`), nothing else | `velum-safetyd` checks `secpol_check_permission` on open & per message |
| the `operator` login (UID `1007`, session type `user_operator_t`, its own SSH key on read-only `/system`, publickey only, random password) | arm, disarm, resize zones, toggle patrol (`velum:arm`), and read telemetry (`velum:telemetry`); owns `/dev/velum/operator` via `mount_point` | kernel + `secpol_check_permission` + node ownership |
| a root login (`user_root_t`) | read-only `velum:telemetry` only: **no** gate/operator open, **no** type switch, **no** `su`, **no** `/system` write/remount, and **cannot kill `velum-safetyd`** | kernel + `secpol` + non-root `UID 1008` isolation |

Checked on a fresh boot (**18/18 PASS, `exit 0`**, [`tools/secpol-check.sh`](tools/secpol-check.sh), [`step9-tier2-secpol-18`](evidence/step9-tier2-secpol-18-2026-12-06.log)):
- **Refused (`Operation not permitted` / `Read-only file system` / `Permission denied`):**
  - a root login arming, shrinking keep-out zone 0 live, switching to `user_operator_t` (`on -T`), `su operator`, or sending a cart command;
  - a root login starting an impostor gate (`actuator ownership` + `dispatch_create: Operation not permitted`);
  - **a root login attempting to kill `velum-safetyd` (`slay -f velum-safetyd` → `kill(pid, 15): Operation not permitted`)**;
  - the operator login sending a cart command (refused at open/message, logged `DENIED`);
  - root overwriting `velum-safetyd` or `authorized_keys.operator` on read-only `/system`, or remounting `/system` writable;
  - root's SSH key logging in as `operator` (even after planting it in `/data/home/operator/.ssh/authorized_keys`), or password login as `operator`.
- **Accepted & verified:**
  - `velum-safetyd` running as non-root `UID 1008`, actuator `1008:1008 0600`, and `/dev/shmem/velum-telemetry` **absent** (anonymous `SHM_ANON` `NOFD` handle mapped via `mmap_handle()`);
  - `operator` (`UID 1007`) arming and resizing keep-out zone 0 live (`200 → 180 → 200 mm`, verified immediately via the read-only telemetry handle);
  - Linux guest driving through `vdev-velum.so` under enforcing `secpol` on both `bay` and `dynamic` maps.

**How it was made.** QNX's `secpolgenerate` recorded the baseline policy on a develop-mode image (`SECPOL=develop`), unioned across full rehearsals (including gate restart reconnects), then extended with `velum:telemetry`, non-root `velumgate` (`UID 1008`) `setuid`/`setgid`/`priority` abilities, and three `mount_point` rules (`/dev/velum/operator` owned by `1007:1007`, `/dev/velum/gate` and `/dev/velum/telemetry` gated by `secpol` channel + `io_open` permission checks).

To build an enforcing image: generate the operator's key (`ssh-keygen -t ed25519 -f ~/.ssh/velum_operator`), then run `SECPOL=secure POLICY=run/demo/velum-secpol.txt run/demo/build-demo-image.sh ...`. The cockpit for it: `--operator-remote "<ssh chain to ... -i ~/.ssh/velum_operator -o IdentitiesOnly=yes operator@...>"`. With no policy loaded (the dev-host runs), root is allowed as before.

**Limits:**
- The simulated actuator snapshot (`/dev/shmem/velum-actuator`, `1008:1008 0600` seqlock validated against scene bounds/zones on restore) is still a `/dev/shmem` file backing a simulated 2-D plant; a physical deployment replaces it with hardware absolute encoders read directly by QNX ([`velum_plant.h`](velum_plant.h)). (Telemetry no longer uses any named `/dev/shmem` file: it uses `SHM_ANON` + `shm_create_handle(NOFD)` + `mmap_handle()`.)
- Linux's kernel and initrd stay on `/data`, where a root login could replace them; the guest is untrusted by design, and the gate checks whatever it sends.
- The operator's private key sits on the dev host, unencrypted so the cockpit can use it. Whoever holds that file can arm, as with any SSH key; a deployment would keep it on a hardware token.
- Policy images are built with a private copy of mkqnximage (`~/.cache/velum-mkqnximage`) whose templates change two things:
  - `DenyUsers velumgate` and the operator's `Match` block in `sshd_config` (its own key file, public key only);
  - a read-only mount of `/system`.

  mkqnximage has no snippet hook for either.

## Boot-to-demo image
[`run/demo/build-demo-image.sh`](run/demo/build-demo-image.sh) `<image dir> <x86_64 build dir> <linux guest dir>` builds a QNX 8.0 image in which SLM starts `velum-safetyd` and the Linux guest (`qvm-vmx`) at boot and restarts either if it dies ([`run/demo/slm.custom`](run/demo/slm.custom)). The vdev is installed in `/system/lib/dll`, and everything else in `/data/velum` (on `SECPOL` images, `velum-safetyd`, `linux-velum.qvmconf`, and the operator's SSH key live on read-only `/system`). Boot it with [`run/run-host.sh`](run/run-host.sh) `<image dir>`, then replay the recovery demo with [`run/demo/demo-sequence.sh`](run/demo/demo-sequence.sh). The guest kernel uses `panic=1 reboot=t`, so after a crash it reboots via a triple fault, qvm exits, and SLM relaunches it.

## Put VELUM in front of your robot

Three steps. The QNX side (`vdev-velum.so`, the 1 kHz filter, SLM, the security policy) stays as it is.

1. **Linux: point your planner at the gate.** Publish your planner's `geometry_msgs/Twist` on `/cmd_vel_raw` and run [`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py) in the guest. Each command crosses `vdev-velum.so`; the bridge publishes what QNX allowed on `/velum/cmd_vel_safe` and why on `/velum/refusal` (JSON: verdict, reasons, binding constraint, `h`, outward normal, true pose). Not on ROS 2? [`guest/velum_guest.py`](guest/velum_guest.py) is the same boundary as a Python class.
2. **Site: describe your keep-out zones.** Zones are circles (centre, radius, optional velocity) inside the arena walls, defined in [`velum_maps.h`](velum_maps.h) and picked by `velum-safetyd`'s `map` argument. On shift, the operator resizes a zone live with `echo "zone 0 180" > /dev/velum/operator`; the security policy lets only the operator login do that.
3. **Hardware: wire the four plant callbacks.** [`velum_plant.h`](velum_plant.h) defines `read_state`, `apply_velocity`, `engage_brake` and `heartbeat`, all bounded and called from the 1 kHz loop. Today `velum-safetyd` drives a simulated cart in-process; routing it through these callbacks to safety-rated encoders, scanners, motor controllers and a brake-on-lost-heartbeat is the first hardware step.

## From simulation to physical hardware
- **Trusted sensing and actuation on QNX ([`velum_plant.h`](velum_plant.h)).** On a real mobile robot or clinical delivery platform, safety-rated wheel/joint encoders, 2-D safety LiDAR/ToF scanners, and motor controllers (with a hardware brake-on-lost-heartbeat covering the 15–19 ms gate-restart window) attach directly to the QNX host, while Linux runs untrusted perception and high-level planning. Only the 4-callback plant adapter (`read_state`, `apply_velocity`, `engage_brake`, `heartbeat`) changes; `vdev-velum.so`, the 1 kHz CBF core, SLM supervision, and the enforcing `secpol` architecture remain unchanged.
- **Planner-agnostic boundary ([`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py), [`guest/velum_guest.py`](guest/velum_guest.py)).** The 498-weight DAgger network is a reproducible stand-in that runs statically in a nested guest without a GPU. Because safety is enforced at the Hypervisor MMIO register wall, any ROS 2 `cmd_vel` stack or Python/VLA planner inside Linux crosses the exact same QNX gate through [`guest/velum_guest.py`](guest/velum_guest.py) or [`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py).
- **Hazard & evidence traceability ([`docs/SAFETY_CASE.md`](docs/SAFETY_CASE.md)).** Maps hazards `H1`–`H7` to QNX 8.0 enforcement mechanisms, verified repository evidence, and explicit residual hardware requirements (without claiming safety certification).

## Known limits
- At this nesting depth (AWS Nitro → KVM → QNX qvm → guest), stock qvm crashes when a guest starts networking, with or without velum. Guests run without networking (`pci=off`, plus the clock options in the qvm config).
- The vdev defaults to `0xc0000000` (configurable via `VELUM_BASE` / `velum.base=`), because `0xe0000000` is taken in the x86 guest layout. In the dev-host `run-scenario.sh` setup the kernel and initrd load from `/dev/shmem`, because that host image's data partition is small; the boot-to-demo image loads them from `/data/velum`.
- Not yet run on ARM (the aarch64 builds compile with `-Werror`) or on real hardware, and there are no hardware timing claims.
- While the gate is down, the simulated cart simply holds its last position (restored with v = 0 after seqlock and scene-clearance checks). A real actuator needs an independent hardware watchdog / brake-on-lost-heartbeat covering the 15–19 ms restart window.
- Moving obstacles assume QNX knows the zone's position and velocity exactly, and that the obstacle is slower than the cart (a faster one can't be escaped).
- The network imitates a hand-written rule, so it isn't smarter than the rule; it's the untrusted component QNX has to contain.
- The comparison table is host simulation on the same core (1 ms plant, 10 ms planner, fixed timing); the QNX runs are single runs in a noisy VM.
- Earlier evidence logs (before step 2) came from a 1-D clamp and a shared-memory version. One of them reported "40,000/40,000 steps", which didn't prove on-time execution; step 1 corrected that.
