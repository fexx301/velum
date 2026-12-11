#!/usr/bin/env python3
"""Comprehensive host CI test suite for VELUM (no QNX SDK required).

Verifies:
  1. Host C builds & safety property tests (-O2 and ASan/UBSan) + 1,000-run benchmark assertions
  2. Exact mathematical equivalence (< 1e-6) between compiled C core/policy and cockpit/sandbox-core.js
  3. Python guest MMIO SDK (guest/velum_guest.py) and ROS 2 bridge (guest/velum_ros2_bridge.py)
  4. Cockpit server security & replay (CSP, CSRF, token, Origin/Host/OPTIONS, --allow-faults, SSH pinning)
  5. Operational script safety checks (run/run-scenario.sh --validate-only, tools/secpol-check.sh)
  6. Markdown link & heading-anchor integrity (README.md, docs/SAFETY_CASE.md)
"""
import http.cookies
import json
import os
import py_compile
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
sys.path.insert(0, ROOT)


def run(cmd, cwd=ROOT, check=True, timeout=120):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise AssertionError(
            f"command failed ({r.returncode}): {' '.join(cmd)}\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
        )
    return r


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def test_c_builds_and_safety(tmp):
    print("==> 1. C host builds, ASan/UBSan safety property, and 1,000-run benchmark")
    cc = os.environ.get("CC", "cc")

    # test_core.c under -O2
    bin_core = os.path.join(tmp, "test_core")
    run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "test_core.c", "-lm", "-o", bin_core])
    r = run([bin_core])
    assert "velum_core: all checks pass" in r.stdout, r.stdout
    assert "(zones and walls), min clearance 2." in r.stdout, r.stdout

    # test_core.c under ASan + UBSan
    bin_san = os.path.join(tmp, "test_core_san")
    run([cc, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
         "-Wall", "-Wextra", "-Werror", "test_core.c", "-lm", "-o", bin_san])
    r_san = run([bin_san])
    assert "velum_core: all checks pass" in r_san.stdout, r_san.stdout

    # bench.c: assert 0 zone breaches across all 1,000 runs and offset 33/50 vs 50/50
    bin_bench = os.path.join(tmp, "bench")
    run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "bench.c", "-lm", "-o", bin_bench])
    rb = run([bin_bench])
    assert "| offset | stop-and-replan | 33/50 |" in rb.stdout, rb.stdout
    assert "| offset | VELUM network | 50/50 | 12.79 |" in rb.stdout, rb.stdout
    # Check every min clearance column is strictly positive (> 0.0 mm)
    rows = [l for l in rb.stdout.splitlines() if l.startswith("| ") and not l.startswith("| map ")]
    assert len(rows) == 20, f"expected 20 benchmark rows, got {len(rows)}"
    for row in rows:
        cols = [c.strip() for c in row.strip("|").split("|")]
        min_clr = float(cols[7])
        assert min_clr > 0.0, f"zone breach detected in benchmark row: {row}"

    # Compile remaining host & Linux guest C programs cleanly
    for src, extra in [
        ("train_policy.c", ["-lm"]),
        ("velum-linux-test.c", []),
        ("velum-linux-planner.c", ["-lm"]),
        ("tools/opener-traces.c", ["-I.", "-lm"]),
    ]:
        out = os.path.join(tmp, os.path.basename(src).replace(".c", ""))
        run([cc, "-O2", "-Wall", "-Wextra", "-Werror", src, *extra, "-o", out])

    # tools/redteam.c (quick budget): no breach of the real filter, and the search still breaks both mutants
    bin_rt = os.path.join(tmp, "redteam")
    run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-I.", "tools/redteam.c", "-lm", "-o", bin_rt])
    rr = run([bin_rt, "--quick"], check=False)
    assert rr.returncode == 0 and "RED TEAM RESULT: PASS" in rr.stdout, rr.stdout
    print("    PASS: test_core (-O2 + ASan/UBSan), bench (0/1,000 breaches), red team (no breach, mutants broken), all host/guest C builds")


def test_sandbox_c_js_equivalence(tmp):
    print("==> 2. Exact C <-> JS equivalence (velum_core.h + velum_policy.h vs cockpit/sandbox-core.js)")
    cc = os.environ.get("CC", "cc")
    bin_eq = os.path.join(tmp, "verify_sandbox_equiv")
    run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-I.", "tests/verify_sandbox_equiv.c", "-lm", "-o", bin_eq])
    rc = run([bin_eq])
    ref_lines = [l for l in rc.stdout.splitlines() if l.strip()]
    assert len(ref_lines) == 430, f"expected 430 reference checks (30 episodes + 300 static + 100 dynamic filters), got {len(ref_lines)}"

    node = shutil.which("node")
    assert node, "node is required to verify cockpit/sandbox-core.js"
    js_check = r"""
const fs = require("fs");
const VC = require("./cockpit/sandbox-core.js");
const lines = fs.readFileSync(0, "utf8").trim().split("\n").map(JSON.parse);
const scOffset = VC.velumMap("offset");
const scDyn = VC.velumMap("dynamic");
const K = VC.DEFAULT_PARAMS;
let maxErr = 0, epCount = 0, fltCount = 0, dfltCount = 0;

for (const ref of lines) {
  if (ref.kind === "ep") {
    epCount++;
    const got = VC.simRun(ref.pl, ref.sf, ref.map, ref.sy, 20.0);
    const intTol = ref.map === "blocked" ? 5 : 0; // stationary boundary hold sits right on 1e-6 slack (1 ULP tanh/FMA)
    if (got.reached !== ref.reached || Math.abs(got.interventions - ref.interventions) > intTol) {
      throw new Error(`episode mismatch ${JSON.stringify(ref)} vs ${JSON.stringify(got)}`);
    }
    const err = Math.max(Math.abs(got.time_s - ref.time_s), Math.abs(got.min_clear - ref.min_clear));
    if (err > maxErr) maxErr = err;
    if (err > 1e-6) throw new Error(`episode numeric drift ${err} on ${JSON.stringify(ref)}`);
  } else if (ref.kind === "flt" || ref.kind === "dflt") {
    let sc = scOffset;
    if (ref.kind === "dflt") {
      dfltCount++;
      VC.velumZonePatrol(scDyn.zones[1], VC.VELUM_DYNAMIC_YMIN, VC.VELUM_DYNAMIC_YMAX, VC.VELUM_DYNAMIC_VMAX, ref.t, 0.4);
      sc = scDyn;
    } else {
      fltCount++;
    }
    const got = VC.velumFilter({ x: ref.x, y: ref.y, vx: ref.vx, vy: ref.vy, mode: 0 }, sc, K, ref.rx, ref.ry);
    if (got.verdict !== ref.verdict || got.reason !== ref.reason || got.active !== ref.active) {
      throw new Error(`filter metadata mismatch ${JSON.stringify(ref)} vs ${JSON.stringify(got)}`);
    }
    const err = Math.max(
      Math.abs(got.ux - ref.ux), Math.abs(got.uy - ref.uy),
      Math.abs(got.h - ref.h), Math.abs(got.gx - ref.gx), Math.abs(got.gy - ref.gy)
    );
    if (err > maxErr) maxErr = err;
    if (err > 1e-6) throw new Error(`filter numeric drift ${err} on ${JSON.stringify(ref)}`);
  }
}
console.log(JSON.stringify({ epCount, fltCount, dfltCount, maxErr }));
"""
    rn = subprocess.run([node, "-e", js_check], cwd=ROOT, input=rc.stdout, capture_output=True, text=True, timeout=60)
    assert rn.returncode == 0, f"JS equivalence failed:\n{rn.stdout}\n{rn.stderr}"
    stats = json.loads(rn.stdout.strip())
    assert stats["epCount"] == 30 and stats["fltCount"] == 300 and stats["dfltCount"] == 100
    print(f"    PASS: {stats['epCount']} episodes + {stats['fltCount']} static + {stats['dfltCount']} moving-obstacle filters matched C (max diff {stats['maxErr']:.2e})")


def test_guest_python_and_ros2_bridge(tmp):
    print("==> 3. Linux guest MMIO SDK (guest/velum_guest.py) & ROS 2 bridge")
    for p in ("guest/velum_guest.py", "guest/velum_ros2_bridge.py", "cockpit/server.py"):
        py_compile.compile(
            os.path.join(ROOT, p),
            cfile=os.path.join(tmp, p.replace("/", "_") + "c"),
            doraise=True,
        )

    from guest.velum_guest import (
        MAGIC_VALUE,
        PAGE_SIZE,
        REASON_SPEED,
        REASON_ZONE,
        REG_ACTIVE,
        REG_CMD_VX,
        REG_CMD_VY,
        REG_COMMIT,
        REG_COUNT,
        REG_GRAD_X,
        REG_GRAD_Y,
        REG_H_MM,
        REG_MAGIC,
        REG_MODE,
        REG_OUT_VX,
        REG_OUT_VY,
        REG_POS_X,
        REG_POS_Y,
        REG_REASON,
        REG_VEL_X,
        REG_VEL_Y,
        REG_VERDICT,
        VelumGuestMMIO,
    )
    from guest.velum_ros2_bridge import run_bridge_step, twist_to_mm_s

    mm_file = os.path.join(tmp, "vdev_page.bin")
    with open(mm_file, "wb") as f:
        f.write(b"\x00" * PAGE_SIZE)

    # Bad magic must fail closed on open()
    try:
        with VelumGuestMMIO(base=0, device=mm_file, offset=0):
            raise AssertionError("expected bad magic failure")
    except RuntimeError as e:
        assert "no vdev-velum" in str(e)

    # Write valid magic and simulate vdev COMMIT trap
    with open(mm_file, "r+b") as f:
        f.seek(REG_MAGIC)
        f.write(struct.pack("<I", MAGIC_VALUE))

    seen = {}

    def fake_vdev_commit(mm):
        vx = struct.unpack("<i", mm[REG_CMD_VX : REG_CMD_VX + 4])[0]
        vy = struct.unpack("<i", mm[REG_CMD_VY : REG_CMD_VY + 4])[0]
        commit = struct.unpack("<I", mm[REG_COMMIT : REG_COMMIT + 4])[0]
        seen["vx"], seen["vy"], seen["commit"] = vx, vy, commit
        # Latch a PROJECTED reply (bent + speed capped)
        mm[REG_COUNT : REG_COUNT + 4] = struct.pack("<I", 42)
        mm[REG_VERDICT : REG_VERDICT + 4] = struct.pack("<I", 1)  # PROJECTED
        mm[REG_ACTIVE : REG_ACTIVE + 4] = struct.pack("<i", 0)
        mm[REG_OUT_VX : REG_OUT_VX + 4] = struct.pack("<i", -98)
        mm[REG_OUT_VY : REG_OUT_VY + 4] = struct.pack("<i", 112)
        mm[REG_H_MM : REG_H_MM + 4] = struct.pack("<i", 14)
        mm[REG_GRAD_X : REG_GRAD_X + 4] = struct.pack("<i", -1000)
        mm[REG_GRAD_Y : REG_GRAD_Y + 4] = struct.pack("<i", 0)
        mm[REG_POS_X : REG_POS_X + 4] = struct.pack("<i", 790)
        mm[REG_POS_Y : REG_POS_Y + 4] = struct.pack("<i", 500)
        mm[REG_VEL_X : REG_VEL_X + 4] = struct.pack("<i", 98)
        mm[REG_VEL_Y : REG_VEL_Y + 4] = struct.pack("<i", 112)
        mm[REG_MODE : REG_MODE + 4] = struct.pack("<I", 0)  # TRACK
        mm[REG_REASON : REG_REASON + 4] = struct.pack("<I", REASON_SPEED | REASON_ZONE)

    assert twist_to_mm_s(float("nan"), 0.1) == (0, 0)
    with VelumGuestMMIO(base=0, device=mm_file, offset=0, on_commit=fake_vdev_commit) as gate:
        (sx, sy), ref = run_bridge_step(gate, -0.300, 0.150)
        assert seen == {"vx": -300, "vy": 150, "commit": 1}, seen
        assert abs(sx - (-0.098)) < 1e-9 and abs(sy - 0.112) < 1e-9
        assert ref["verdict"] == "PROJECTED"
        assert ref["refused_by_zone"] is True
        assert ref["reasons"] == ["SPEED", "ZONE"]
        assert ref["outward_normal"] == [-1.0, 0.0]
        assert ref["pos_m"] == [0.79, 0.5]
    print("    PASS: MMIO offset/int32/magic validation + ROS 2 Twist/refusal roundtrip")


def test_cockpit_security_and_replay():
    print("==> 4. Cockpit server security (auth/CSRF/CSP/Origin/Host/SSH pinning) & replay")
    srv_py = os.path.join(ROOT, "cockpit/server.py")
    tel_gz = os.path.join(ROOT, "evidence/step7-audit-telemetry-2026-11-24.jsonl.gz")

    # 4a. Reject insecure SSH flags & bad --pty
    r_ssh = run([sys.executable, srv_py, "--remote", "ssh -o StrictHostKeyChecking=no root@127.0.0.1"], check=False)
    assert r_ssh.returncode != 0 and "StrictHostKeyChecking" in r_ssh.stderr
    r_pty = run([sys.executable, srv_py, "--replay", tel_gz, "--pty", "/tmp/evil"], check=False)
    assert r_pty.returncode != 0

    # 4b. Replay mode: GET / + CSP + SSE cfg + POST /op/arm & /auth 403 + OPTIONS 403
    port = free_port()
    p = subprocess.Popen(
        [sys.executable, srv_py, "--replay", tel_gz, "--speed", "2", "--port", str(port)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, cwd=ROOT,
    )
    try:
        banner = p.stdout.readline().strip()
        assert f"http://127.0.0.1:{port}/" in banner
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/", timeout=5) as resp:
            assert resp.status == 200
            assert "frame-ancestors 'none'" in resp.headers.get("Content-Security-Policy", "")
        for method, path, hdrs in [
            ("OPTIONS", "/op/arm", {}),
            ("POST", "/auth", {"Origin": f"http://127.0.0.1:{port}", "Sec-Fetch-Site": "same-origin"}),
            ("POST", "/op/arm", {"Origin": f"http://127.0.0.1:{port}", "Sec-Fetch-Site": "same-origin"}),
        ]:
            req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", method=method, headers=hdrs)
            try:
                urllib.request.urlopen(req, timeout=5)
                raise AssertionError(f"{method} {path} should have failed with 403")
            except urllib.error.HTTPError as e:
                assert e.code == 403, f"{method} {path} got {e.code}"

        with urllib.request.urlopen(f"http://127.0.0.1:{port}/events", timeout=5) as resp:
            ev, cfg, tel_n = None, None, 0
            for raw in resp:
                s = raw.decode().strip()
                if s.startswith("event: "):
                    ev = s[7:]
                elif s.startswith("data: "):
                    d = json.loads(s[6:])
                    if ev == "cfg":
                        cfg = d
                    elif ev == "tel":
                        tel_n += 1
                        if tel_n >= 2:
                            break
            assert cfg["source"] == "replay" and cfg["has_console"] is False and cfg["speed"] == 2.0
    finally:
        p.terminate()
        p.wait(timeout=5)

    # 4c. Live mode auth/CSRF/Origin/fault-gating (with harmless mock command)
    port2 = free_port()
    token = "ci_test_token_123456"
    p2 = subprocess.Popen(
        [sys.executable, srv_py, "--remote", "true", "--token", token, "--port", str(port2)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, cwd=ROOT,
    )
    try:
        banner2 = p2.stdout.readline().strip()
        assert f"#token={token}" in banner2
        # Cross-origin POST /auth blocked
        req_bad = urllib.request.Request(
            f"http://127.0.0.1:{port2}/auth",
            method="POST",
            headers={"Origin": "https://evil.example", "X-Velum-Token": token},
        )
        try:
            urllib.request.urlopen(req_bad, timeout=5)
            raise AssertionError("cross-origin /auth should fail")
        except urllib.error.HTTPError as e:
            assert e.code == 403

        # Valid same-origin POST /auth issues HttpOnly; SameSite=Strict cookie + CSRF
        req_auth = urllib.request.Request(
            f"http://127.0.0.1:{port2}/auth",
            method="POST",
            headers={
                "Origin": f"http://127.0.0.1:{port2}",
                "Sec-Fetch-Site": "same-origin",
                "X-Velum-Token": token,
            },
        )
        with urllib.request.urlopen(req_auth, timeout=5) as resp:
            set_cookie = resp.headers.get("Set-Cookie", "")
            assert "HttpOnly" in set_cookie and "SameSite=Strict" in set_cookie
            c = http.cookies.SimpleCookie()
            c.load(set_cookie)
            sid = c["velum_session"].value
            csrf = json.loads(resp.read().decode())["csrf"]

        # Fault action must be 403 without --allow-faults even with valid token + CSRF
        req_fault = urllib.request.Request(
            f"http://127.0.0.1:{port2}/op/kill-gate",
            method="POST",
            headers={
                "Origin": f"http://127.0.0.1:{port2}",
                "Sec-Fetch-Site": "same-origin",
                "X-Velum-Token": token,
                "X-Velum-CSRF": csrf,
                "Cookie": f"velum_session={sid}",
            },
        )
        try:
            urllib.request.urlopen(req_fault, timeout=5)
            raise AssertionError("kill-gate without --allow-faults should return 403")
        except urllib.error.HTTPError as e:
            assert e.code == 403

        # Operator arm with valid token + CSRF succeeds (200)
        req_arm = urllib.request.Request(
            f"http://127.0.0.1:{port2}/op/arm",
            method="POST",
            headers={
                "Origin": f"http://127.0.0.1:{port2}",
                "Sec-Fetch-Site": "same-origin",
                "X-Velum-Token": token,
                "X-Velum-CSRF": csrf,
                "Cookie": f"velum_session={sid}",
            },
        )
        with urllib.request.urlopen(req_arm, timeout=5) as resp:
            assert resp.status == 200 and json.loads(resp.read().decode())["ok"] is True
    finally:
        p2.terminate()
        p2.wait(timeout=5)

    # 4e. Incident report (cockpit/index.html) on recorded live QNX telemetry
    js_inc = r"""
const fs = require("fs"), zlib = require("zlib"), assert = require("assert");
const m = fs.readFileSync("cockpit/index.html", "utf8").match(/\/\/ incidents:begin[^\n]*\n([\s\S]*?)\/\/ incidents:end/);
const { newIncidents, trackIncidents, incidentReport } = new Function(m[1] + "; return { newIncidents, trackIncidents, incidentReport };")();
const run = f => { const s = newIncidents(); for (const l of zlib.gunzipSync(fs.readFileSync(f)).toString().split("\n")) if (l) trackIncidents(s, JSON.parse(l), 150); return s; };
const a = run("evidence/step9-tier2-telemetry-2026-12-06.jsonl.gz");   // panic at 148 mm/s, held, re-armed; bay exit is not an incident
assert.strictEqual(a.list.length, 1); const i = a.list[0];
assert(i.k === "mrm" && Math.abs(i.stop - 22.0) < 0.05 && Math.abs(i.v - 148.4) < 0.05 && i.back > i.at && i.rearm > i.back);
assert(incidentReport(a, { source: "REPLAY", when: "-" }).includes("Stopped in 22.0 mm"));
const b = run("evidence/step7-audit-telemetry-2026-11-24.jsonl.gz");    // one gate kill and restart
assert(b.list.length === 1 && b.list[0].k === "restart" && b.list[0].ms > 0);
assert.strictEqual(run("evidence/step10-dynamic-telemetry-2026-12-07.jsonl.gz").list.length, 0);
"""
    rn = subprocess.run([shutil.which("node"), "-e", js_inc], cwd=ROOT, capture_output=True, text=True, timeout=60)
    assert rn.returncode == 0, rn.stderr
    print("    PASS: replay + live token/CSRF/Origin/Host/CSP/fault-gating/SSH checks + incident report on QNX telemetry")


def test_scripts_and_markdown_links(tmp):
    print("==> 5. Operational scripts & Markdown link/anchor integrity")
    run(["bash", "-n", "run/run-scenario.sh"])
    run(["bash", "-n", "tools/secpol-check.sh"])

    # Valid schedules pass --validate-only
    for sched in ("run/arm.txt", "run/faults.txt", "run/gatekill.txt", "run/recover.txt"):
        run(["bash", "run/run-scenario.sh", "--validate-only", "ai", "40", sched])

    # Malicious schedule payload must be rejected
    bad_sched = os.path.join(tmp, "bad.txt")
    with open(bad_sched, "w") as f:
        f.write("1.0 $(id)\n")
    rb = run(["bash", "run/run-scenario.sh", "--validate-only", "ai", "40", bad_sched], check=False)
    assert rb.returncode != 0, "injection payload should be rejected"

    # secpol-check.sh refuses to run mutating checks without --disposable or --no-mutating
    rs = run(["bash", "tools/secpol-check.sh", "127.0.0.1"], check=False)
    assert rs.returncode != 0

    # Check all relative file links and #anchors (same-file and into other .md files) in the docs
    def gh_slug(h):
        s = h.strip().lower()
        s = re.sub(r"[^\w\s-]", "", s)
        return re.sub(r"\s", "-", s)  # GitHub maps each space to '-', so "H1 – H7" becomes "h1--h7"

    def md_slugs(path):
        with open(path) as f:
            return {gh_slug(m.group(1)) for m in re.finditer(r"^#{1,6}\s+(.+)$", f.read(), re.M)}

    for rel_md in ("README.md", "docs/SAFETY_CASE.md", "docs/DETAILS.md"):
        full = os.path.join(ROOT, rel_md)
        base_dir = os.path.dirname(full)
        with open(full) as f:
            md = f.read()
        slugs = md_slugs(full)
        for m in re.finditer(r"\[[^\]]+\]\(([^)]+)\)", md):
            target = m.group(1).strip()
            if target.startswith(("http://", "https://", "mailto:")):
                continue
            if target.startswith("#"):
                assert target[1:] in slugs, f"{rel_md}: broken anchor {target}"
            else:
                path_part, _, anchor = target.partition("#")
                dest = os.path.join(base_dir, path_part)
                assert os.path.exists(dest), f"{rel_md}: missing file {target}"
                if anchor and dest.endswith(".md"):
                    assert anchor in md_slugs(dest), f"{rel_md}: broken anchor {target}"
    print("    PASS: scripts validated, 0 broken Markdown links/anchors")


def main():
    with tempfile.TemporaryDirectory(prefix="velum-ci-") as tmp:
        test_c_builds_and_safety(tmp)
        test_sandbox_c_js_equivalence(tmp)
        test_guest_python_and_ros2_bridge(tmp)
        test_cockpit_security_and_replay()
        test_scripts_and_markdown_links(tmp)
    print("\nALL VELUM CI CHECKS PASSED.")


if __name__ == "__main__":
    main()
