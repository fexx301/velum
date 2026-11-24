#!/usr/bin/env python3
"""VELUM cockpit server: streams QNX telemetry and the Linux guest console to the browser (SSE) and runs
whitelisted operator actions. Binds 127.0.0.1 only; standard library only.

Live, boot-to-demo image booted on the dev host (two ssh hops: Mac -> dev host -> QNX):
  cockpit/server.py --remote "ssh -i ~/.ssh/qnx-dev.pem ubuntu@HOST ssh -p 2222 -o StrictHostKeyChecking=no \
      -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1"
Secure image (QNX security policy): arm/disarm go through the operator login, with its own key:
  cockpit/server.py --remote "ssh ... ubuntu@HOST ssh -p 2222 ... root@127.0.0.1" \
      --operator-remote "ssh ... ubuntu@HOST ssh -p 2222 -i ~/.ssh/velum_operator -o IdentitiesOnly=yes ... operator@127.0.0.1"
Replay (no QNX needed; the page says REPLAY):
  cockpit/server.py --replay evidence/step7-audit-telemetry-2026-11-24.jsonl.gz [--console some-console.log]
Then open http://127.0.0.1:8077/
"""
import argparse
import atexit
import gzip
import http.server
import json
import os
import queue
import re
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
        for line in open(path, errors="replace"):
            line = CTRL.sub("", line.rstrip("\r\n"))
            if line:
                broadcast("con", line)
                time.sleep(1.0 / rate)
        time.sleep(2.0)


def make_handler(cfg):
    # On a secure image only the operator login may arm: arm/disarm go through --operator-remote (operator@...).
    ops = {
        "arm": "echo arm > /dev/velum/operator",
        "disarm": "echo disarm > /dev/velum/operator",
        "kill-gate": "slay -f velum-safetyd; [ $? -gt 0 ]",           # slay exits with the number it killed
        "crash": "echo crash > " + shlex.quote(cfg.pty),
        "freeze": "echo freeze > " + shlex.quote(cfg.pty),
        "resume": "echo resume > " + shlex.quote(cfg.pty),
        "attack": "echo attack > " + shlex.quote(cfg.pty),
    }

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body, ctype="application/json"):
            b = body.encode() if isinstance(body, str) else body
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(b)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            if self.path == "/":
                with open(os.path.join(HERE, "index.html"), "rb") as f:
                    return self.send(200, f.read(), "text/html; charset=utf-8")
            if self.path != "/events":
                return self.send(404, '{"error":"not found"}')
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            q = queue.Queue(maxsize=256)
            q.put(("cfg", json.dumps({"source": "replay" if cfg.replay else "live", "stale_ms": cfg.stale_ms})))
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
            name = self.path[len("/op/"):] if self.path.startswith("/op/") else None
            if name not in ops:                              # trust boundary: only the named actions run
                return self.send(404, '{"ok":false,"msg":"unknown action"}')
            if cfg.replay:
                return self.send(200, json.dumps({"ok": False, "msg": "replay: actions are disabled"}))
            try:
                remote = cfg.operator_remote if cfg.operator_remote and name in ("arm", "disarm") else cfg.remote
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
    ap.add_argument("--pty", default="/dev/ttyp1", help="QNX side of the guest's fault channel")
    ap.add_argument("--stale-ms", type=float, default=150.0, help="gate's stale_ms (requested arrow hides past it)")
    ap.add_argument("--operator-remote", help="secure image: ssh chain that logs in as the 'operator' user, for arm/disarm")
    ap.add_argument("--port", type=int, default=8077)
    cfg = ap.parse_args()
    if not cfg.remote and not cfg.replay:
        ap.error("give --remote (live) or --replay")
    if cfg.replay:
        threading.Thread(target=replay, args=(cfg.replay, cfg.speed), daemon=True).start()
        if cfg.console:
            threading.Thread(target=replay_console, args=(cfg.console, 12.0), daemon=True).start()
    else:
        threading.Thread(target=follow, args=(cfg.remote, cfg.tel_cmd, "tel"), daemon=True).start()
        threading.Thread(target=follow, args=(cfg.remote, cfg.console_cmd, "con"), daemon=True).start()
    atexit.register(stop_followers)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))                  # run atexit on kill too
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", cfg.port), make_handler(cfg))
    print("VELUM cockpit (%s): http://127.0.0.1:%d/" % ("replay" if cfg.replay else "live", cfg.port), flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
