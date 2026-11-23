#!/bin/bash
# Replays the recovery demo on a booted VELUM demo image (run/demo/build-demo-image.sh, booted with
# run/run-host.sh <image dir>): arm; kill the gate while the cart moves (velum fails closed, SLM restarts the
# gate DISARMED with the cart restored); re-arm; crash Linux mid-route (MRM, fault-latched; SLM relaunches the
# guest, held); re-arm; reach the bay. Run on the dev host.
set -u
Q=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
"${Q[@]}" 'n=0; while [ $n -lt 60 ] && ! grep -q "planner (ai)" /data/velum/guest-console.log 2>/dev/null; do n=$((n+1)); sleep 2; done'
rearm() {  # retry while the gate refuses (no fresh commands yet); report honestly
  if "${Q[@]}" 'n=0; while [ $n -lt 30 ]; do echo arm > /dev/velum/operator 2>/dev/null && exit 0; n=$((n+1)); sleep 1; done; exit 1'; then
    echo "[demo] operator armed ($1)"; else echo "[demo] arm REFUSED for 30 s ($1)"; fi
}
rearm "start"; sleep 3
"${Q[@]}" 'slay -f velum-safetyd'; echo "[demo] gate killed while the cart is moving (SLM restarts it, DISARMED)"; sleep 4
rearm "after the gate restart"; sleep 3
"${Q[@]}" 'echo crash > /dev/ttyp1' && echo "[demo] Linux crash injected mid-route (fault channel)"; sleep 30
rearm "after Linux came back"; sleep 25
echo "===== velum-safetyd log"; "${Q[@]}" 'cat /data/velum/velum-safetyd.log'
echo "===== guest console"; "${Q[@]}" 'cat /data/velum/guest-console.log'
echo "===== SLM (slog2)"; "${Q[@]}" 'slog2info 2>/dev/null | grep -E "velum-(safetyd|guest)"'
