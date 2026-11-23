#!/bin/bash
# Run one VELUM scenario on the QNX host VM (booted with run-host.sh, ssh on localhost:2222).
# Usage (on the dev host): run/run-scenario.sh <deliver|nofeedback|crash> [safetyd_seconds=70]
# Expects ~/velum/x86_64/{vdev-velum.so,velum-safetyd}, ~/linuxguest/{bzImage,initrd.cpio.gz,lv2.conf}.
# Writes ~/velum-runs/<scenario>-safetyd.out and <scenario>-qvm.out.
set -euo pipefail
SCN=${1:?scenario}; SECS=${2:-70}
Q=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
H=(-P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
mkdir -p ~/velum-runs
sed "s/velum_scenario=[a-z]*/velum_scenario=$SCN/" ~/linuxguest/lv2.conf > /tmp/lv2-$SCN.conf
"${Q[@]}" "slay -f qvm-vmx velum-safetyd 2>/dev/null; n=0; while pidin -f an | grep -q -E 'qvm-vmx|velum-safetyd' && [ \$n -lt 300 ]; do n=\$((n+1)); sleep 0.2; done; rm -f /dev/shmem/*.out; true"
# Copy binaries only if they changed: a dying qvm can keep the old .so mapped (busy) for a while.
for f in vdev-velum.so velum-safetyd; do
  if [ "$(cksum < ~/velum/x86_64/$f)" != "$("${Q[@]}" "cksum < /data/hypervisor/$f 2>/dev/null")" ]; then
    scp -q "${H[@]}" ~/velum/x86_64/$f root@127.0.0.1:/data/hypervisor/
  fi
done
scp -q "${H[@]}" ~/linuxguest/bzImage ~/linuxguest/initrd.cpio.gz root@127.0.0.1:/dev/shmem/
scp -q "${H[@]}" /tmp/lv2-$SCN.conf root@127.0.0.1:/dev/shmem/lv2.conf
"${Q[@]}" "cd /dev/shmem; (nohup /data/hypervisor/velum-safetyd $SECS 150 150 500 > sd.out 2>&1 &); sleep 2;
  (LD_LIBRARY_PATH=/data/hypervisor:\$LD_LIBRARY_PATH nohup qvm @/dev/shmem/lv2.conf > qvm.out 2>&1 &);
  n=0; while [ \$n -lt $((SECS / 3 + 20)) ] && ! grep -q 'CRASH RESULT' sd.out; do n=\$((n+1)); sleep 3; done; slay -f qvm-vmx 2>/dev/null; true"
"${Q[@]}" "cat /dev/shmem/sd.out" > ~/velum-runs/$SCN-safetyd.out
"${Q[@]}" "tr -d '\r' < /dev/shmem/qvm.out" > ~/velum-runs/$SCN-qvm.out
grep -E 'MRM:|resumed|SUMMARY|RESULT' ~/velum-runs/$SCN-safetyd.out
grep -E 'scenario|LINUX RESULT|planner: (REACHED|done)|CRASHING|Kernel panic - not' ~/velum-runs/$SCN-qvm.out | cut -c1-150
