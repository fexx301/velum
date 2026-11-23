#!/bin/bash
# Run one VELUM scenario on the QNX host VM (booted with run-host.sh, ssh on localhost:2222).
# Usage (on the dev host): run/run-scenario.sh <ai|faults|deliver|nofeedback|crash> [safetyd_seconds=70] [inject_file|-] [map=bay]
# inject_file lines: <seconds after the guest starts> <command>. 'op <arm|disarm>' goes to the operator node
# /dev/velum/operator (retried while the gate refuses to arm); 'gate <kill>' slays velum-safetyd; anything else is
# written to the fault channel's pty slave (/dev/ttypN, rotated per run) on the QNX host, i.e. the guest's ttyS1. With no inject file, the default
# run/arm.txt arms the gate once the planner is up. 'tel <secs>' records the telemetry block (20 Hz JSON lines) and
# 'trace <secs>' a kernel trace (tracelogger, wide); both are copied to ~/velum-runs/<scenario>-telemetry.jsonl / .kev.
# Expects ~/velum/x86_64/{vdev-velum.so,velum-safetyd}, ~/linuxguest/{bzImage,initrd.cpio.gz,lv2.conf}.
# Writes ~/velum-runs/<scenario>-<map>-safetyd.out and -qvm.out (and <scenario>-safetyd.out for compatibility).
set -euo pipefail
SCN=${1:?scenario}; SECS=${2:-70}; INJECT=${3:-}; [ "$INJECT" = - ] && INJECT=; MAP=${4:-bay}
[ -z "$INJECT" ] && INJECT=$(dirname "$0")/arm.txt
Q=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
H=(-P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
mkdir -p ~/velum-runs; rm -f ~/velum-runs/$SCN-inject.log
# Rotate the fault-channel pty per run (ptyp1..ptyp7): a killed qvm can leave its pty busy for a while.
PTYN=$(( ( $(cat ~/.velum-pty 2>/dev/null || echo 0) % 7 ) + 1 )); echo $PTYN > ~/.velum-pty
sed -e "s/velum_scenario=[a-z]*/velum_scenario=$SCN/" -e "s#hostdev /dev/ptyp[0-9]#hostdev /dev/ptyp$PTYN#" ~/linuxguest/lv2.conf > /tmp/lv2-$SCN.conf
"${Q[@]}" "kill \$(cat /dev/shmem/velum-supervise.pid /dev/shmem/velum-guest-supervise.pid 2>/dev/null) 2>/dev/null; rm -f /dev/shmem/velum-actuator /dev/shmem/velum-telemetry /dev/shmem/velum.kev /dev/shmem/telemetry.jsonl /dev/shmem/sd.out; slay -f qvm-vmx velum-safetyd 2>/dev/null; n=0; while pidin -f an | grep -q -E 'qvm-vmx|velum-safetyd' && [ \$n -lt 300 ]; do n=\$((n+1)); sleep 0.2; done; rm -f /dev/shmem/*.out; true"
# Copy binaries only if they changed: a dying qvm can keep the old .so mapped (busy) for a while.
for f in vdev-velum.so velum-safetyd velum-telemetry; do
  if [ "$(cksum < ~/velum/x86_64/$f)" != "$("${Q[@]}" "cat /data/hypervisor/$f 2>/dev/null | cksum")" ]; then
    scp -q "${H[@]}" ~/velum/x86_64/$f root@127.0.0.1:/data/hypervisor/
  fi
done
scp -q "${H[@]}" ~/linuxguest/bzImage ~/linuxguest/initrd.cpio.gz root@127.0.0.1:/dev/shmem/
scp -q "${H[@]}" "$(dirname "$0")/velum-supervise.sh" "$(dirname "$0")/velum-guest-supervise.sh" root@127.0.0.1:/data/hypervisor/
scp -q "${H[@]}" /tmp/lv2-$SCN.conf root@127.0.0.1:/dev/shmem/lv2.conf
"${Q[@]}" "cd /dev/shmem; (nohup sh /data/hypervisor/velum-supervise.sh $SECS 150 150 500 $MAP >> sd.out 2>&1 &); sleep 2;
  (nohup sh /data/hypervisor/velum-guest-supervise.sh > qvm.out 2>&1 &)"
T0=$(date +%s.%N)
sleep 3
if "${Q[@]}" "grep -q -E 'lv2.conf:[0-9]+\\] (Unable|Cannot|Error)' /dev/shmem/qvm.out" < /dev/null; then   # qvm's own config errors only
  echo "ERROR: qvm did not start:"; "${Q[@]}" "head -5 /dev/shmem/qvm.out" < /dev/null; exit 1
fi
if [ -n "$INJECT" ]; then
  while read -r at cmd; do   # the ssh below gets /dev/null as stdin, or it would consume this file
    [ -z "$at" ] || [ "${at:0:1}" = "#" ] && continue
    while [ "$(echo "$(date +%s.%N) - $T0 < $at" | bc)" = 1 ]; do sleep 0.1; done
    case "$cmd" in
      op\ *) ok=0; for try in $(seq 1 40); do
                if "${Q[@]}" "echo ${cmd#op } > /dev/velum/operator" < /dev/null 2>/dev/null; then ok=1; break; fi; sleep 0.5; done
              echo "[inject +${at}s] operator: ${cmd#op } ($([ $ok = 1 ] && echo accepted || echo REFUSED), try $try)" | tee -a ~/velum-runs/$SCN-inject.log ;;
      gate\ kill) "${Q[@]}" "slay -f velum-safetyd" < /dev/null || true; echo "[inject +${at}s] gate killed (slay velum-safetyd)" | tee -a ~/velum-runs/$SCN-inject.log ;;
      tel\ *) "${Q[@]}" "(nohup /data/hypervisor/velum-telemetry 20 ${cmd#tel } > /dev/shmem/telemetry.jsonl 2>&1 &)" < /dev/null
              echo "[inject +${at}s] telemetry recording ${cmd#tel } s" | tee -a ~/velum-runs/$SCN-inject.log ;;
      trace\ *) "${Q[@]}" "(nohup tracelogger -w -b 1024 -s ${cmd#trace } -f /dev/shmem/velum.kev > /dev/shmem/tracelogger.log 2>&1 &)" < /dev/null
              echo "[inject +${at}s] kernel trace ${cmd#trace } s (tracelogger)" | tee -a ~/velum-runs/$SCN-inject.log ;;
      *) "${Q[@]}" "echo '$cmd' > /dev/ttyp$PTYN" < /dev/null && echo "[inject +${at}s] $cmd" | tee -a ~/velum-runs/$SCN-inject.log ;;
    esac
  done < "$INJECT"
fi
"${Q[@]}" "cd /dev/shmem; n=0; while [ \$n -lt $((SECS / 3 + 20)) ] && ! grep -q 'CRASH RESULT' sd.out; do n=\$((n+1)); sleep 3; done; kill \$(cat /dev/shmem/velum-guest-supervise.pid 2>/dev/null) 2>/dev/null; slay -f qvm-vmx qvm 2>/dev/null; true"
"${Q[@]}" "cat /dev/shmem/sd.out" > ~/velum-runs/$SCN-safetyd.out
"${Q[@]}" "tr -d '\r' < /dev/shmem/qvm.out" > ~/velum-runs/$SCN-qvm.out
rm -f ~/velum-runs/$SCN-telemetry.jsonl ~/velum-runs/$SCN.kev
scp -q "${H[@]}" root@127.0.0.1:/dev/shmem/telemetry.jsonl ~/velum-runs/$SCN-telemetry.jsonl 2>/dev/null || true
scp -q "${H[@]}" root@127.0.0.1:/dev/shmem/velum.kev ~/velum-runs/$SCN.kev 2>/dev/null || true
cp ~/velum-runs/$SCN-safetyd.out ~/velum-runs/$SCN-$MAP-safetyd.out; cp ~/velum-runs/$SCN-qvm.out ~/velum-runs/$SCN-$MAP-qvm.out
grep -E 'MRM:|resumed|SUMMARY|RESULT' ~/velum-runs/$SCN-safetyd.out
grep -E 'scenario|LINUX RESULT|planner: (REACHED|done)|CRASHING|Kernel panic - not' ~/velum-runs/$SCN-qvm.out | cut -c1-150
