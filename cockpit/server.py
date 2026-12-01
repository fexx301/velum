#!/usr/bin/env python3
"""VELUM cockpit server: streams QNX telemetry and the Linux guest console to the browser (SSE) and runs
whitelisted operator actions. Binds 127.0.0.1 only; standard library only.

Live, boot-to-demo image booted on the dev host (pin the QNX SSH host key in known_hosts first):
  cockpit/server.py --remote "ssh -i ~/.ssh/qnx-dev.pem ubuntu@HOST ssh -p 2222 -o StrictHostKeyChecking=yes \
      -o UserKnownHostsFile=~/.ssh/velum_known_hosts -o LogLevel=ERROR root@127.0.0.1"
Secure image (QNX security policy): arm/disarm go through the operator login, with its own key:
  cockpit/server.py --remote "ssh ... ubuntu@HOST ssh -p 2222 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=~/.ssh/velum_known_hosts root@127.0.0.1" \
      --operator-remote "ssh ... ubuntu@HOST ssh -p 2222 -i ~/.ssh/velum_operator -o IdentitiesOnly=yes -o StrictHostKeyChecking=yes -o UserKnownHostsFile=~/.ssh/velum_known_hosts operator@127.0.0.1"
Fault-injection demo buttons (kill-gate, crash, hijack) are disabled by default; pass --allow-faults to enable.
Live mode prints a one-time tokenized URL (http://127.0.0.1:8077/#token=...) required to authenticate POST /op/*.
Replay (no QNX needed; actions disabled; no token required):
  cockpit/server.py --replay evidence/step7-audit-telemetry-2026-11-24.jsonl.gz [--console some-console.log]
Then open http://127.0.0.1:8077/
"""
import argparse
import atexit
import gzip
import hmac
import http.cookies
import http.server
import json
import os
import queue
import re
import secrets
import shlex
import signal
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
clients, clients_lock = set(), threading.Lock()
backlog = []                                    # recent console lines for clients that connect later
procs = set()                                   # remote followers: ended on exit, so QNX isn't left running them
CTRL = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|[\x00-\x08\x0b-\x1f\x7f]")
PTY_RE = re.compile(r"^/dev/ttyp[0-9]+$")
INSECURE_SSH_RE = re.compile(
    r"(?:StrictHostKeyChecking(?:\s*=\s*|\s+)(?:no|off)|UserKnownHostsFile(?:\s*=\s*|\s+)/dev/null)",
    re.IGNORECASE,
)
OPERATOR_OPS = frozenset({"arm", "disarm"})
FAULT_OPS = frozenset({"kill-gate", "crash", "freeze", "resume", "attack"})


def broadcast(kind, data):
    if kind == "con":
        backlog.append(data)
        del backlog[:-200]
    with clients_lock:
        for q in list(clients):
            try:
                q.put_nowait((kind, data))
            except queue.Full:                      # a stalled tab: drop its oldest, keep the newest
                try:
                    q.get_nowait()
                    q.put_nowait((kind, data))
                except (queue.Empty, queue.Full):
                    pass


def remote_argv(remote, cmd):
    """argv running cmd on QNX through `remote` (one or more chained ssh). Each hop after the first re-parses
    the command in a shell, so it is quoted once per extra hop."""
    argv = shlex.split(os.path.expanduser(remote))
    for _ in range(sum(1 for a in argv if os.path.basename(a) == "ssh") - 1):
        cmd = shlex.quote(cmd)
    return argv + [cmd]


def check_ssh_pinning(label, remote, allow_insecure):
    if not remote:
        return
    if INSECURE_SSH_RE.search(remote):
        if allow_insecure:
            print(
                f"warning: {label} disables SSH host-key verification (--allow-insecure-ssh set)",
                file=sys.stderr,
                flush=True,
            )
        else:
            raise SystemExit(
                f"error: {label} disables SSH host-key checking (StrictHostKeyChecking=no or /dev/null known_hosts). "
                "Pin the QNX host key in a known_hosts file (StrictHostKeyChecking=yes) or pass --allow-insecure-ssh for disposable VMs."
            )


def follow(remote, cmd, kind):
    """Run a remote streaming command forever, broadcasting each line; restart it if ssh drops."""
    while True:
        p = subprocess.Popen(remote_argv(remote, cmd), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                             stdin=subprocess.DEVNULL, text=True, errors="replace")
        procs.add(p)
        for line in p.stdout:
            line = CTRL.sub("", line.rstrip("\r\n"))
            if line:
                broadcast(kind, line)
        p.wait()
        procs.discard(p)
        time.sleep(1.0)


def stop_followers():
    for p in list(procs):
        p.terminate()                               # ssh closes, so the remote reader gets EOF/SIGPIPE and exits


def replay(path, speed):
    opener = gzip.open if path.endswith(".gz") else open
    while True:
        with opener(path, "rt") as f:
            rows = [l.strip() for l in f if l.strip()]
        prev = None
        for line in rows:
            t = json.loads(line).get("t")
            if prev is not None and t is not None:
                time.sleep(max(0.0, min(1.0, (t - prev) / speed)))
            prev = t
            broadcast("tel", line)
        time.sleep(2.0)


def replay_console(path, rate):
    while True:
        with open(path, errors="replace") as f:
            for line in f:
                line = CTRL.sub("", line.rstrip("\r\n"))
                if line:
                    broadcast("con", line)
                    time.sleep(1.0 / rate)
        time.sleep(2.0)


def make_handler(cfg, auth_token):
    # On a secure image only the operator login may arm: arm/disarm go through --operator-remote (operator@...).
    ops = {
        "arm": "printf 'arm\\n' > /dev/velum/operator",
        "disarm": "printf 'disarm\\n' > /dev/velum/operator",
        "kill-gate": "slay -f velum-safetyd; [ $? -gt 0 ]",           # slay exits with the number it killed
        "crash": "printf 'crash\\n' > " + shlex.quote(cfg.pty),
        "freeze": "printf 'freeze\\n' > " + shlex.quote(cfg.pty),
        "resume": "printf 'resume\\n' > " + shlex.quote(cfg.pty),
        "attack": "printf 'attack\\n' > " + shlex.quote(cfg.pty),
    }
    allowed_hosts = {f"127.0.0.1:{cfg.port}", f"localhost:{cfg.port}"}
    allowed_origins = {f"http://127.0.0.1:{cfg.port}", f"http://localhost:{cfg.port}"}
    if cfg.port == 80:
        allowed_hosts |= {"127.0.0.1", "localhost"}
        allowed_origins |= {"http://127.0.0.1", "http://localhost"}

    sessions = {}
    sessions_lock = threading.Lock()

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body, ctype="application/json", extra_headers=None):
            b = body.encode() if isinstance(body, str) else body
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(b)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("X-Frame-Options", "DENY")
            self.send_header("Referrer-Policy", "no-referrer")
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            self.wfile.write(b)

        def check_host(self):
            host = (self.headers.get("Host") or "").strip().lower()
            return host in allowed_hosts

        def check_same_origin(self):
            if not self.check_host():
                return False
            origin = (self.headers.get("Origin") or "").strip().lower()
            if origin not in allowed_origins:
                return False
            sfs = (self.headers.get("Sec-Fetch-Site") or "").strip().lower()
            if sfs and sfs != "same-origin":
                return False
            return True

        def check_token(self):
            if not auth_token:
                return False
            given = self.headers.get("X-Velum-Token") or ""
            return bool(given) and hmac.compare_digest(given, auth_token)

        def session_csrf(self):
            raw = self.headers.get("Cookie") or ""
            if not raw:
                return None
            c = http.cookies.SimpleCookie()
            try:
                c.load(raw)
            except http.cookies.CookieError:
                return None
            morsel = c.get("velum_session")
            if not morsel:
                return None
            with sessions_lock:
                return sessions.get(morsel.value)

        def do_OPTIONS(self):
            self.send(403, '{"ok":false,"msg":"cross-origin requests are not allowed"}')

        def do_GET(self):
            if not self.check_host():
                return self.send(403, '{"ok":false,"msg":"forbidden host"}')
            if self.path == "/":
                with open(os.path.join(HERE, "index.html"), "rb") as f:
                    return self.send(
                        200,
                        f.read(),
                        "text/html; charset=utf-8",
                        extra_headers={
                            "Content-Security-Policy": (
                                "default-src 'self'; script-src 'unsafe-inline'; "
                                "style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'"
                            )
                        },
                    )
            if self.path != "/events":
                return self.send(404, '{"error":"not found"}')
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            q = queue.Queue(maxsize=256)
            q.put((
                "cfg",
                json.dumps({
                    "source": "replay" if cfg.replay else "live",
                    "stale_ms": cfg.stale_ms,
                    "allow_faults": bool(cfg.allow_faults),
                    "auth_required": not bool(cfg.replay),
                    "has_console": bool(cfg.console) if cfg.replay else True,
                    "speed": cfg.speed if cfg.replay else 1.0,
                }),
            ))
            for line in list(backlog):
                q.put(("con", line))
            with clients_lock:
                clients.add(q)
            try:
                while True:
                    try:
                        kind, data = q.get(timeout=10)
                        self.wfile.write(("event: %s\ndata: %s\n\n" % (kind, data)).encode())
                    except queue.Empty:
                        self.wfile.write(b": ping\n\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            finally:
                with clients_lock:
                    clients.discard(q)

        def do_POST(self):
            if not self.check_same_origin():
                return self.send(403, '{"ok":false,"msg":"forbidden origin or host"}')

            if self.path == "/auth":
                if cfg.replay:
                    return self.send(403, '{"ok":false,"msg":"replay: authentication is disabled"}')
                if not self.check_token():
                    return self.send(401, '{"ok":false,"msg":"operator token required"}')
                sid = secrets.token_urlsafe(24)
                csrf = secrets.token_urlsafe(24)
                with sessions_lock:
                    if len(sessions) >= 32:
                        sessions.pop(next(iter(sessions)))
                    sessions[sid] = csrf
                return self.send(
                    200,
                    json.dumps({"ok": True, "csrf": csrf, "allow_faults": bool(cfg.allow_faults)}),
                    extra_headers={
                        "Set-Cookie": f"velum_session={sid}; HttpOnly; SameSite=Strict; Path=/"
                    },
                )

            name = self.path[len("/op/"):] if self.path.startswith("/op/") else None
            if name not in ops:                              # trust boundary: only the named actions run
                return self.send(404, '{"ok":false,"msg":"unknown action"}')
            if cfg.replay:
                return self.send(403, json.dumps({"ok": False, "msg": "replay: actions are disabled"}))
            if not self.check_token():
                return self.send(401, '{"ok":false,"msg":"operator authentication required"}')
            expected_csrf = self.session_csrf()
            given_csrf = self.headers.get("X-Velum-CSRF") or ""
            if not expected_csrf or not given_csrf or not hmac.compare_digest(given_csrf, expected_csrf):
                return self.send(403, '{"ok":false,"msg":"invalid or missing CSRF token"}')
            if name in FAULT_OPS and not cfg.allow_faults:
                return self.send(
                    403,
                    json.dumps({"ok": False, "msg": "fault controls disabled (restart with --allow-faults)"}),
                )

            try:
                remote = cfg.operator_remote if cfg.operator_remote and name in OPERATOR_OPS else cfg.remote
                r = subprocess.run(remote_argv(remote, ops[name]), capture_output=True, text=True, timeout=15)
                ok = r.returncode == 0
                err = r.stderr.strip()
                if ok:
                    msg = "done"
                elif r.returncode == 255:                   # ssh itself failed
                    msg = "no connection to QNX" + (": " + err[:100] if err else "")
                elif name == "arm" and r.returncode == 1 and not err:
                    msg = "refused: Linux isn't sending yet"  # the gate's EAGAIN: QNX's sh prints nothing, exits 1
                else:
                    msg = (err or "failed (exit %d)" % r.returncode)[:120]
            except subprocess.TimeoutExpired:
                ok, msg = False, "timed out"
            self.send(200, json.dumps({"ok": ok, "msg": msg}))

    return H


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--remote", help="ssh command (chain) that runs a command on the QNX host")
    ap.add_argument("--replay", help="telemetry .jsonl or .jsonl.gz to replay instead of a live QNX")
    ap.add_argument("--console", help="console text to replay alongside (replay mode)")
    ap.add_argument("--speed", type=float, default=1.0, help="replay speed")
    ap.add_argument("--tel-cmd", default="/data/velum/velum-telemetry 30", help="remote telemetry reader")
    # QNX's tail -f needs xnotify, which the demo image's /data filesystem lacks: poll the size and print what's new.
    follow_log = ("f=/data/velum/guest-console.log; while [ ! -f $f ]; do sleep 0.5; done; "   # SLM creates it at boot
                  # start at the latest boot's banner, so earlier boots' lines never show; else the last 6 KB
                  "n=$(grep -b 'LINUX GUEST UP' $f | tail -1 | cut -d: -f1); "
                  "[ -z \"$n\" ] && n=$(( $(wc -c < $f) - 6000 )); [ $n -lt 0 ] && n=0; "
                  "while :; do s=$(wc -c < $f); [ $s -lt $n ] && n=0; "
                  "if [ $s -gt $n ]; then dd if=$f ibs=1 obs=4096 skip=$n count=$((s - n)) 2>/dev/null; n=$s; fi; sleep 0.2; done")
    ap.add_argument("--console-cmd", default=follow_log, help="remote console follower")
    ap.add_argument("--pty", default="/dev/ttyp1", help="QNX side of the guest's fault channel (/dev/ttypN)")
    ap.add_argument("--stale-ms", type=float, default=150.0, help="gate's stale_ms (requested arrow hides past it)")
    ap.add_argument("--operator-remote", help="secure image: ssh chain that logs in as the 'operator' user, for arm/disarm")
    ap.add_argument("--token", default=os.environ.get("VELUM_COCKPIT_TOKEN"), help="operator auth token for live mode (default: random per run)")
    ap.add_argument("--allow-faults", action="store_true", help="enable demo fault controls (kill-gate, crash, hijack) in live mode")
    ap.add_argument("--allow-insecure-ssh", action="store_true", help="allow StrictHostKeyChecking=no / /dev/null known_hosts on disposable VMs")
    ap.add_argument("--port", type=int, default=8077)
    cfg = ap.parse_args()
    if not cfg.remote and not cfg.replay:
        ap.error("give --remote (live) or --replay")
    if not PTY_RE.match(cfg.pty):
        ap.error("--pty must match /dev/ttyp<N>")
    if not cfg.replay:
        check_ssh_pinning("--remote", cfg.remote, cfg.allow_insecure_ssh)
        check_ssh_pinning("--operator-remote", cfg.operator_remote, cfg.allow_insecure_ssh)

    auth_token = None if cfg.replay else (cfg.token or secrets.token_urlsafe(24))
    if cfg.replay:
        threading.Thread(target=replay, args=(cfg.replay, cfg.speed), daemon=True).start()
        if cfg.console:
            threading.Thread(target=replay_console, args=(cfg.console, 12.0), daemon=True).start()
    else:
        threading.Thread(target=follow, args=(cfg.remote, cfg.tel_cmd, "tel"), daemon=True).start()
        threading.Thread(target=follow, args=(cfg.remote, cfg.console_cmd, "con"), daemon=True).start()
    atexit.register(stop_followers)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))                  # run atexit on kill too
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", cfg.port), make_handler(cfg, auth_token))
    if cfg.replay:
        print("VELUM cockpit (replay): http://127.0.0.1:%d/" % cfg.port, flush=True)
    else:
        mode = "faults enabled" if cfg.allow_faults else "faults disabled"
        print("VELUM cockpit (live, %s): http://127.0.0.1:%d/#token=%s" % (mode, cfg.port, auth_token), flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
