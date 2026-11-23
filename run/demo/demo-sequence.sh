#!/bin/bash
# Replays the recovery demo on a booted VELUM demo image (run/demo/build-demo-image.sh, booted with
# run/run-host.sh <image dir>): arm, crash Linux mid-route, SLM brings the guest back (held DISARMED),
# re-arm, reach the bay, kill the gate, SLM restarts it (cart restored, DISARMED). Run on the dev host.
set -u
Q=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
"${Q[@]}" 'n=0; while [ $n -lt 60 ] && ! grep -q "planner (ai)" /data/velum/guest-console.log 2>/dev/null; do n=$((n+1)); sleep 2; done'
"${Q[@]}" 'echo arm > /dev/velum/operator' && echo "[demo] operator armed"; sleep 5
"${Q[@]}" 'echo crash > /dev/ttyp1' && echo "[demo] Linux crash injected (fault channel)"; sleep 30
if "${Q[@]}" 'n=0; while [ $n -lt 20 ]; do echo arm > /dev/velum/operator 2>/dev/null && exit 0; n=$((n+1)); sleep 1; done; exit 1'; then
  echo "[demo] operator re-armed after the guest came back"
else
  echo "[demo] re-arm REFUSED for 20 s (no fresh commands from the guest)"
fi
sleep 25
"${Q[@]}" 'slay -f velum-safetyd' ; echo "[demo] gate killed (slay velum-safetyd)"; sleep 6
echo "===== velum-safetyd log"; "${Q[@]}" 'cat /data/velum/velum-safetyd.log'
echo "===== guest console"; "${Q[@]}" 'cat /data/velum/guest-console.log'
echo "===== SLM (slog2)"; "${Q[@]}" 'slog2info 2>/dev/null | grep -E "velum-(safetyd|guest)"'
