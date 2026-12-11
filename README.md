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

**[Verify instantly](#verify-instantly-no-qnx-sdk-required)** · **[QNX 8.0 primitives](#load-bearing-qnx-80-primitives)** · **[Architecture](#how-it-fits-together)** · **[Results](#results-2026-11-23-to-12-07-nested-x86-vm-on-aws)** · **[Security policy](#qnx-security-policy)** · **[Safety case](docs/SAFETY_CASE.md)** · **[Full details](docs/DETAILS.md)**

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
| Design | [An operator's whole shift](#a-shift-with-velum), from boot to incident report to re-arm; [operator cockpit](docs/DETAILS.md#cockpit); [browser sandbox](https://fexx301.github.io/velum/cockpit/sandbox.html); replays of live runs |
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
- **Operator authority (latched).** Only the QNX `operator` login (`UID 1007`) can write `/dev/velum/operator` (`arm`, `disarm`, `zone <idx> <radius_mm>`, `patrol on|off`), and arming is refused unless the planner is sending. If commands stop while armed (a Linux crash or stall), the cart brakes and the gate fault-latches (MRM): every reply is "stop" until the operator re-arms, even for a freshly rebooted guest. A restarted gate comes up DISARMED, with the cart restored from a validated seqlock actuator register ([modes and verdicts](docs/DETAILS.md#operator-authority-modes-and-verdicts)).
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
Live rows ran on QNX 8.0 in a nested x86 VM (no hardware timing claims); host rows are simulations on the same safety core. Every number and all 13 runs: [full results](docs/DETAILS.md#full-results).

| Run | Result | Evidence |
|---|---|---|
| Moving obstacle (live) | 33,984 ticks around a 65 mm/s patrolling zone: 0 dropped, compute p99 18.2 µs, min clearance 26.5 mm, reached the bay | [`step10-dynamic-timed`](evidence/step10-dynamic-timed-2026-12-07.log) |
| Security policy (live) | 18/18 fresh-boot checks: root can't arm, shrink a zone or kill `velum-safetyd`; the operator resizes zones live | [`step9-tier2-secpol-18`](evidence/step9-tier2-secpol-18-2026-12-06.log) |
| Boot-to-demo image (live) | Cold boot to DISARMED; gate killed mid-route and restored by SLM; Linux panic at ~149 mm/s stops the cart in 22.0 mm, held through the reboot until re-armed | [`step6-boot-demo-final`](evidence/step6-boot-demo-final-2026-11-23.log) |
| Faults injected (live) | Corrupted goal refused; planner frozen at 148.5 mm/s stops in 22.0 mm; a 2× attack is capped and projected; the zone is never entered | [`step4-faults-final`](evidence/step4-faults-final-2026-11-23.log) |
| Audit hardening (live) | 14/14 policy checks; a 62.76 ms loop overrun latches MRM (13.8 mm stop); torn or inside-zone actuator snapshots are refused | [`step8b-audit-hardening`](evidence/step8b-audit-hardening-2026-11-28.log) |
| AI drives (live) | The network reaches the bay in 7.91 guest-s (rule: 7.85) with 1 zone refusal; Linux is crashed and the cart brakes and holds | [`step4-scenario-ai`](evidence/step4-scenario-ai-2026-11-23.log) |
| Safety property (host) | 1.65M hostile steps (static + moving, update gaps up to 10 ms): 0 breaches, min clearance 2.07 mm | [`test_core.c`](test_core.c) |
| Red team (host) | 122,880 optimized attacks reach exactly the 1.500 mm margin, never past it; the same search breaches a filter that ignores obstacle motion | [`step11-redteam`](evidence/step11-redteam-2026-12-09.md) |
| Feedback ablation (host) | Trained without QNX's refusal, `h` and normal as inputs, the network is refused 2.5–5.3× as often on all 4 seeds | [`step11-feedback-ablation`](evidence/step11-feedback-ablation-2026-12-09.md) |

## Comparison (step 5): VELUM vs a conventional stop-and-replan layer
[`bench.c`](bench.c) (host simulation on the same core, about 3 s) runs four controllers on five maps ([`velum_maps.h`](velum_maps.h)), 50 jittered starts each plus the exact head-on start, all with the same information (the goal and the safety layer's replies, no map), limits and starts. **Stop-and-replan** puts the same planner rule behind a conventional e-stop: an unsafe request brakes the cart to zero, it pauses 200 ms to replan, then resumes. Times are the mean over runs that reached the bay. Full table: [`step10-bench-brakefirst`](evidence/step10-bench-brakefirst-2026-12-07.md) (pre-change record: [`step5-bench-run3`](evidence/step5-bench-run3-2026-11-23.md)).

| map | stop-and-replan | VELUM, no feedback | VELUM + feedback rule | VELUM + network |
|---|---|---|---|---|
| bay (demo) | 50/50, 13.72 s, 1 stop/run | 50/50, 15.75 s; head-on **deadlocks** | 50/50, 13.16 s, never stops | 50/50, 13.17 s, never stops |
| offset (tight pass) | **33/50**, 14.9 s stopped/run (30.70 s with timeouts) | 50/50, 13.49 s | 50/50, 15.40 s | 50/50, **12.79 s** |
| narrow (gap on route) | 50/50, 12.43 s | 50/50, 12.16 s | 50/50, 12.29 s | 50/50, 12.18 s |
| open | all 50/50, 12.14 s | | | |
| blocked (unreachable) | holds safely | holds safely | holds safely | holds safely |

What this shows, and what it doesn't:
- **No controller entered a zone in any of the 1,000 runs, including stop-and-replan.** With the same barrier, a conventional e-stop is also safe. VELUM's advantage is that **the machine keeps moving**: it never stops, it finishes the tight pass that stop-and-replan fails 17/50 times, and it's about 4% faster on the demo map.
- This is one stop-and-replan implementation, in a single-machine simulation. More observations and the run history: [comparison notes](docs/DETAILS.md#comparison-notes).

In QNX, end to end, the network threads the offset pass to the bay ([`step5-qnx-ai-offset`](evidence/step5-qnx-ai-offset-2026-11-23.log): 1 refusal, 49 mm clearance) and holds on the blocked map without entering a zone ([`step5-qnx-ai-blocked`](evidence/step5-qnx-ai-blocked-2026-11-23.log)).

**The small AI.** A neural network with 11 inputs, two hidden layers of 16 and 2 outputs (498 weights), trained in C by imitation with DAgger on simulated runs through the same safety filter ([`train_policy.c`](train_policy.c), about 10 s). On 200 held-out random maps it reaches 198/200 bays at the expert's speed. It makes about 8× more moves that QNX has to refuse (2.3% of commands, against 0.3% for the expert and 24% with no feedback), and QNX catches every one. It's untrusted by design. It uses QNX's feedback, not just has it: trained the same way with those inputs hidden, it is refused 2.5–5× as often ([`step11-feedback-ablation`](evidence/step11-feedback-ablation-2026-12-09.md)).

## Real QNX 8.0 traps we hit and fixed

- **Our own stress sweep found a breach in our filter.** Up to 1.6 mm inside a moving zone at 120 mm/s on a diagonal: the braking term assumed all of `a_max` braked along the normal, but swinging the sideways velocity used it up. A brake-first step (keep the tangential part, change only the normal part) fixed it; the sweep is now breach-free for any obstacle slower than the cart, and the live QNX runs were re-recorded on the fixed code (`step10`).
- **`mkqnximage` default user password bypassed key-only arming.** Our `secpol` audit found `operator`/`operator` still accepted password SSH logins and armed the gate. Fixed by locking `Match User operator` to `AuthenticationMethods publickey`, disabling password/kbd-interactive auth, setting a random password, and pinning the operator key to read-only `/system/etc/ssh/authorized_keys.operator` ([`step8a-secpol-hardening`](evidence/step8a-secpol-hardening-2026-11-24.log), [`step8a-secpol-credentials`](evidence/step8a-secpol-credentials-2026-11-24.log)).
- **`secpolgenerate` missed post-restart guest reconnect, and `SLM:waitfor` calls `stat()` through `io_open`.** Resolved by unioning policy rehearsals, adding explicit `mount_point` lines in [`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt), enforcing per-node `secpol` open checks only when `(_IO_FLAG_RD | _IO_FLAG_WR)` is requested (so `SLM:waitfor` metadata checks succeed while unauthorized `open()` fails with `EPERM`), and gating builds on 18 automated checks in [`tools/secpol-check.sh`](tools/secpol-check.sh).
- **QNX 8.0 `muon` `Shutdown[0] S/C/F=8/1/8` under `-cpu host` on Intel Sapphire Rapids.** On newer AWS `m7i-flex` (`Xeon Platinum 8488C`) hosts, passing `-cpu host` exposes Sapphire Rapids CPUID extensions that fault the QNX 8.0 microkernel early in boot; parameterizing `QEMU_CPU="Cascadelake-Server,+vmx"` in [`run/run-host.sh`](run/run-host.sh) restores clean 4 s boots with nested VMX intact.
- **Nested `qvm` networking crash and `0xe0000000` MMIO collision.** At AWS Nitro → KVM → QNX `qvm` nesting depth, stock `qvm` crashes when a guest starts networking (`pci=off` + serial `ttyS1` fault channel resolved it), and `0xe0000000` collided in the x86 guest map (moved default to `0xc0000000` and made it configurable via `VELUM_BASE` / `velum.base=`).
- **Early rounding error and non-exact speed-cap projection (`step3-*`).** A rounding bug made the planner misread speed caps as zone refusals, and the first filter wasn't an exact Euclidean projection at `v_max`. Fixed both in [`velum_core.h`](velum_core.h), re-ran as `step3b`, and preserved the superseded `step3-*` logs in [`evidence/`](evidence/) as history.

## Files
What every source file, script and evidence log is for: [`docs/DETAILS.md`](docs/DETAILS.md#files).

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

## QNX security policy
The boot-to-demo image runs under an enforcing QNX security policy ([`run/demo/velum-secpol.txt`](run/demo/velum-secpol.txt)) plus non-root service isolation (`velumgate`, UID `1008`, `DenyUsers velumgate` in `sshd_config`). The QNX kernel and the policy, not VELUM's own code, decide who may do what:

| Who | May | Enforced by |
|---|---|---|
| `velum_gate_t` (`velum-safetyd`, started by SLM, drops to non-root `UID 1008` + locks `procmgr_ability()`) | create a public channel, register `/dev/velum/{gate,operator,telemetry}`, own `1008:1008 0600` actuator shm, mint per-PID RO `SHM_ANON` `NOFD` telemetry handles | kernel (`public_channel` + `allow_attach` + locked abilities); an impostor gate fails both actuator ownership and `dispatch_create` (`Operation not permitted`) |
| `velum_guest_t` (the hypervisor process hosting Linux) | send cart commands (`velum:request`), nothing else | `velum-safetyd` checks `secpol_check_permission` on open & per message |
| the `operator` login (UID `1007`, session type `user_operator_t`, its own SSH key on read-only `/system`, publickey only, random password) | arm, disarm, resize zones, toggle patrol (`velum:arm`), and read telemetry (`velum:telemetry`); owns `/dev/velum/operator` via `mount_point` | kernel + `secpol_check_permission` + node ownership |
| a root login (`user_root_t`) | read-only `velum:telemetry` only: **no** gate/operator open, **no** type switch, **no** `su`, **no** `/system` write/remount, and **cannot kill `velum-safetyd`** | kernel + `secpol` + non-root `UID 1008` isolation |

Checked on a fresh boot: **18/18 PASS, `exit 0`** ([`tools/secpol-check.sh`](tools/secpol-check.sh), [`step9-tier2-secpol-18`](evidence/step9-tier2-secpol-18-2026-12-06.log)). A root login is refused when it tries to arm, shrink a zone, take the operator's type, `su`, send cart commands, start an impostor gate, write or remount `/system`, or kill `velum-safetyd` (`Operation not permitted`). The operator login arms and resizes zones live, and the Linux guest drives under the enforcing policy. The full list, how the policy was generated, how to build an enforcing image and its limits are in [`docs/DETAILS.md`](docs/DETAILS.md#qnx-security-policy-full-checks-construction-and-limits).

## Boot-to-demo image
[`run/demo/build-demo-image.sh`](run/demo/build-demo-image.sh) `<image dir> <x86_64 build dir> <linux guest dir>` builds a QNX 8.0 image in which SLM starts `velum-safetyd` and the Linux guest (`qvm-vmx`) at boot and restarts either if it dies ([`run/demo/slm.custom`](run/demo/slm.custom)). The vdev is installed in `/system/lib/dll`, and everything else in `/data/velum` (on `SECPOL` images, `velum-safetyd`, `linux-velum.qvmconf`, and the operator's SSH key live on read-only `/system`). Boot it with [`run/run-host.sh`](run/run-host.sh) `<image dir>`, then replay the recovery demo with [`run/demo/demo-sequence.sh`](run/demo/demo-sequence.sh). The guest kernel uses `panic=1 reboot=t`, so after a crash it reboots via a triple fault, qvm exits, and SLM relaunches it.

## Put VELUM in front of your robot

Three steps. The QNX side (`vdev-velum.so`, the 1 kHz filter, SLM, the security policy) stays as it is.

1. **Linux: point your planner at the gate.** Publish your planner's `geometry_msgs/Twist` on `/cmd_vel_raw` and run [`guest/velum_ros2_bridge.py`](guest/velum_ros2_bridge.py) in the guest. Each command crosses `vdev-velum.so`; the bridge publishes what QNX allowed on `/velum/cmd_vel_safe` and why on `/velum/refusal` (JSON: verdict, reasons, binding constraint, `h`, outward normal, true pose). Not on ROS 2? [`guest/velum_guest.py`](guest/velum_guest.py) is the same boundary as a Python class.
2. **Site: describe your keep-out zones.** Zones are circles (centre, radius, optional velocity) inside the arena walls, defined in [`velum_maps.h`](velum_maps.h) and picked by `velum-safetyd`'s `map` argument. On shift, the operator resizes a zone live with `echo "zone 0 180" > /dev/velum/operator`; the security policy lets only the operator login do that.
3. **Hardware: wire the four plant callbacks.** [`velum_plant.h`](velum_plant.h) defines `read_state`, `apply_velocity`, `engage_brake` and `heartbeat`, all bounded and called from the 1 kHz loop. Today `velum-safetyd` drives a simulated cart in-process; routing it through these callbacks to safety-rated encoders, scanners, motor controllers and a brake-on-lost-heartbeat is the first hardware step.

## Known limits
- At this nesting depth (AWS Nitro → KVM → QNX qvm → guest), stock qvm crashes when a guest starts networking, with or without velum. Guests run without networking (`pci=off`, plus the clock options in the qvm config).
- The vdev defaults to `0xc0000000` (configurable via `VELUM_BASE` / `velum.base=`), because `0xe0000000` is taken in the x86 guest layout. In the dev-host `run-scenario.sh` setup the kernel and initrd load from `/dev/shmem`, because that host image's data partition is small; the boot-to-demo image loads them from `/data/velum`.
- Not yet run on ARM (the aarch64 builds compile with `-Werror`) or on real hardware. QNX timing comes from single runs in a noisy nested VM ([missed updates, gaps and outliers](docs/DETAILS.md#timing-in-the-nested-vm)); none of it is a hardware claim.
- While the gate is down, the simulated cart simply holds its last position (restored with v = 0 after seqlock and scene-clearance checks). A real actuator needs an independent hardware watchdog / brake-on-lost-heartbeat covering the 15–19 ms restart window.
- Moving obstacles assume QNX knows the zone's position and velocity exactly, and that the obstacle is slower than the cart (a faster one can't be escaped).
- The network imitates a hand-written rule, so it isn't smarter than the rule; it's the untrusted component QNX has to contain.
- The comparison table is host simulation on the same core (1 ms plant, 10 ms planner, fixed timing); the QNX runs are single runs in a noisy VM.
- Earlier evidence logs (before step 2) came from a 1-D clamp and a shared-memory version. One of them reported "40,000/40,000 steps", which didn't prove on-time execution; step 1 corrected that.


## More detail

[`docs/DETAILS.md`](docs/DETAILS.md) holds the reference material: the [full results table](docs/DETAILS.md#full-results), [comparison notes](docs/DETAILS.md#comparison-notes), [operator modes and verdicts](docs/DETAILS.md#operator-authority-modes-and-verdicts), the [file map](docs/DETAILS.md#files), [telemetry and kernel trace](docs/DETAILS.md#telemetry-and-kernel-trace), the [cockpit](docs/DETAILS.md#cockpit), the [side-by-side opener](docs/DETAILS.md#opener-same-start-two-safety-layers), every [security-policy check](docs/DETAILS.md#qnx-security-policy-full-checks-construction-and-limits) and the [path to physical hardware](docs/DETAILS.md#from-simulation-to-physical-hardware). [`docs/SAFETY_CASE.md`](docs/SAFETY_CASE.md) maps hazards H1–H7 to the evidence.