#!/bin/bash
# Run one VELUM scenario on the QNX host VM (booted with run-host.sh, ssh on localhost:2222).
# Usage (on the dev host):
#   run/run-scenario.sh [--validate-only] <ai|faults|recover|deliver|nofeedback|crash> [safetyd_seconds=70] [inject_file|-] [map=bay]
# Schedule file grammar (one action per line; blank lines and '#' comments ignored):
#   <seconds> op <arm|disarm>        write arm/disarm to /dev/velum/operator (retried while refused)
#   <seconds> gate kill              slay velum-safetyd
#   <seconds> tel <seconds>          record telemetry (20 Hz JSON lines)
#   <seconds> trace <seconds>        record kernel trace (tracelogger, wide)
#   <seconds> attack|freeze|resume|crash|goal <x> <y>
#                                    sent over stdin to the guest fault pty (/dev/ttypN)
# With no inject file, the default run/arm.txt arms the gate once the planner is up.
# Pin the QNX host key with QNX_KNOWN_HOSTS=~/.ssh/velum_known_hosts (or set ALLOW_INSECURE_SSH=1 on a disposable VM).
# Expects ~/velum/x86_64/{vdev-velum.so,velum-safetyd,velum-telemetry}, ~/linuxguest/{bzImage,initrd.cpio.gz,lv2.conf}.
# Writes ~/velum-runs/<scenario>-<map>-safetyd.out and -qvm.out (and <scenario>-safetyd.out for compatibility).
set -euo pipefail

VALIDATE_ONLY=0
if [ "${1:-}" = "--validate-only" ]; then
  VALIDATE_ONLY=1
  shift
fi

SCN=${1:?usage: run-scenario.sh [--validate-only] <ai|faults|recover|deliver|nofeedback|crash> [seconds=70] [inject_file|-] [map=bay]}
SECS=${2:-70}
INJECT=${3:-}
[ "$INJECT" = - ] && INJECT=
MAP=${4:-bay}
[ -z "$INJECT" ] && [ "${3:-}" != - ] && INJECT=$(dirname "$0")/arm.txt

# Validate CLI arguments strictly before touching any remote shell or sed pattern.
case "$SCN" in
  ai|faults|recover|deliver|nofeedback|crash) ;;
  *) echo "error: invalid scenario '$SCN' (expected ai|faults|recover|deliver|nofeedback|crash)" >&2; exit 2 ;;
esac
if [[ ! "$SECS" =~ ^[1-9][0-9]*$ ]]; then
  echo "error: safetyd_seconds must be a positive integer, got '$SECS'" >&2; exit 2
fi
case "$MAP" in
  open|bay|narrow|offset|blocked|dynamic) ;;
  *) echo "error: invalid map '$MAP' (expected open|bay|narrow|offset|blocked|dynamic)" >&2; exit 2 ;;
esac

# Parse and validate the entire schedule file as data before running anything remotely.
SCHED_AT=()
SCHED_KIND=()
SCHED_ARG=()
if [ -n "$INJECT" ]; then
  if [ ! -f "$INJECT" ] || [ ! -r "$INJECT" ]; then
    echo "error: schedule file not readable: '$INJECT'" >&2; exit 2
  fi
  lineno=0
  while IFS= read -r raw || [ -n "$raw" ]; do
    lineno=$((lineno + 1))
    line=${raw%$'\r'}
    # Trim leading/trailing horizontal whitespace
    line="${line#"${line%%[![:space:]]*}"}"
    line="${line%"${line##*[![:space:]]}"}"
    [ -z "$line" ] || [ "${line:0:1}" = "#" ] && continue

    # Split into whitespace-delimited tokens without glob expansion
    set -f
    read -r -a toks <<< "$line"
    set +f
    if [ "${#toks[@]}" -lt 2 ]; then
      echo "error: $INJECT:$lineno: expected '<seconds> <action>'" >&2; exit 2
    fi
    at="${toks[0]}"
    if [[ ! "$at" =~ ^[0-9]+(\.[0-9]+)?$ ]]; then
      echo "error: $INJECT:$lineno: invalid timestamp '$at'" >&2; exit 2
    fi

    verb="${toks[1]}"
    case "$verb" in
      op)
        if [ "${#toks[@]}" -ne 3 ] || [[ "${toks[2]}" != "arm" && "${toks[2]}" != "disarm" ]]; then
          echo "error: $INJECT:$lineno: expected 'op arm' or 'op disarm'" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("op"); SCHED_ARG+=("${toks[2]}") ;;
      gate)
        if [ "${#toks[@]}" -ne 3 ] || [ "${toks[2]}" != "kill" ]; then
          echo "error: $INJECT:$lineno: expected 'gate kill'" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("gate"); SCHED_ARG+=("kill") ;;
      tel)
        if [ "${#toks[@]}" -ne 3 ] || [[ ! "${toks[2]}" =~ ^[1-9][0-9]*(\.[0-9]+)?$ ]]; then
          echo "error: $INJECT:$lineno: expected 'tel <positive-seconds>'" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("tel"); SCHED_ARG+=("${toks[2]}") ;;
      trace)
        if [ "${#toks[@]}" -ne 3 ] || [[ ! "${toks[2]}" =~ ^[1-9][0-9]*$ ]]; then
          echo "error: $INJECT:$lineno: expected 'trace <positive-integer-seconds>'" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("trace"); SCHED_ARG+=("${toks[2]}") ;;
      attack|freeze|resume|crash)
        if [ "${#toks[@]}" -ne 2 ]; then
          echo "error: $INJECT:$lineno: unexpected arguments after '$verb'" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("fault"); SCHED_ARG+=("$verb") ;;
      goal)
        if [ "${#toks[@]}" -ne 4 ] || [[ ! "${toks[2]}" =~ ^-?[0-9]+(\.[0-9]+)?$ ]] || [[ ! "${toks[3]}" =~ ^-?[0-9]+(\.[0-9]+)?$ ]]; then
          echo "error: $INJECT:$lineno: expected 'goal <x> <y>' with numeric coordinates" >&2; exit 2
        fi
        SCHED_AT+=("$at"); SCHED_KIND+=("fault"); SCHED_ARG+=("goal ${toks[2]} ${toks[3]}") ;;
      *)
        echo "error: $INJECT:$lineno: unsupported schedule action '$verb'" >&2; exit 2 ;;
    esac
  done < "$INJECT"
fi

if [ "$VALIDATE_ONLY" -eq 1 ]; then
  echo "OK: scenario=$SCN secs=$SECS map=$MAP schedule_events=${#SCHED_AT[@]}"
  exit 0
fi

# Pin the QNX SSH host key unless explicitly running against a disposable VM with ALLOW_INSECURE_SSH=1.
QNX_KNOWN_HOSTS=${QNX_KNOWN_HOSTS:-}
if [ -n "$QNX_KNOWN_HOSTS" ]; then
  SSHO=(-o StrictHostKeyChecking=yes -o UserKnownHostsFile="$QNX_KNOWN_HOSTS" -o LogLevel=ERROR)
elif [ "${ALLOW_INSECURE_SSH:-0}" = "1" ]; then
  SSHO=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
else
  echo "error: set QNX_KNOWN_HOSTS=<path> to pin the QNX SSH host key (or ALLOW_INSECURE_SSH=1 for a disposable VM)" >&2
  exit 2
fi

Q=(ssh -p 2222 "${SSHO[@]}" root@127.0.0.1)
H=(-P 2222 "${SSHO[@]}")
mkdir -p ~/velum-runs; rm -f "$HOME/velum-runs/$SCN-inject.log"
# Rotate the fault-channel pty per run (ptyp1..ptyp7): a killed qvm can leave its pty busy for a while.
PTYN=$(( ( $(cat ~/.velum-pty 2>/dev/null || echo 0) % 7 ) + 1 )); echo "$PTYN" > ~/.velum-pty
sed -e "s/velum_scenario=[a-z]*/velum_scenario=$SCN/" -e "s#hostdev /dev/ptyp[0-9]#hostdev /dev/ptyp$PTYN#" ~/linuxguest/lv2.conf > "/tmp/lv2-$SCN.conf"
"${Q[@]}" "kill \$(cat /dev/shmem/velum-supervise.pid /dev/shmem/velum-guest-supervise.pid 2>/dev/null) 2>/dev/null; rm -f /dev/shmem/velum-actuator /dev/shmem/velum-telemetry /dev/shmem/velum.kev /dev/shmem/telemetry.jsonl /dev/shmem/sd.out; slay -f qvm-vmx velum-safetyd 2>/dev/null; n=0; while pidin -f an | grep -q -E 'qvm-vmx|velum-safetyd' && [ \$n -lt 300 ]; do n=\$((n+1)); sleep 0.2; done; rm -f /dev/shmem/*.out; true"
# Copy binaries only if they changed: a dying qvm can keep the old .so mapped (busy) for a while.
for f in vdev-velum.so velum-safetyd velum-telemetry; do
  if [ "$(cksum < "$HOME/velum/x86_64/$f")" != "$("${Q[@]}" "cat /data/hypervisor/$f 2>/dev/null | cksum")" ]; then
    scp -q "${H[@]}" "$HOME/velum/x86_64/$f" root@127.0.0.1:/data/hypervisor/
  fi
done
scp -q "${H[@]}" ~/linuxguest/bzImage ~/linuxguest/initrd.cpio.gz root@127.0.0.1:/dev/shmem/
scp -q "${H[@]}" "$(dirname "$0")/velum-supervise.sh" "$(dirname "$0")/velum-guest-supervise.sh" root@127.0.0.1:/data/hypervisor/
scp -q "${H[@]}" "/tmp/lv2-$SCN.conf" root@127.0.0.1:/dev/shmem/lv2.conf
"${Q[@]}" "cd /dev/shmem; (nohup sh /data/hypervisor/velum-supervise.sh $SECS 150 150 500 $MAP >> sd.out 2>&1 &); sleep 2;
  (nohup sh /data/hypervisor/velum-guest-supervise.sh > qvm.out 2>&1 &)"
T0=$(date +%s.%N)
sleep 3
if "${Q[@]}" "grep -q -E 'lv2.conf:[0-9]+\\] (Unable|Cannot|Error)' /dev/shmem/qvm.out" < /dev/null; then   # qvm's own config errors only
  echo "ERROR: qvm did not start:"; "${Q[@]}" "head -5 /dev/shmem/qvm.out" < /dev/null; exit 1
fi

wait_until() {
  local target="$1"
  while awk -v now="$(date +%s.%N)" -v t0="$T0" -v at="$target" 'BEGIN { exit !(now - t0 < at) }'; do
    sleep 0.1
  done
}

for idx in "${!SCHED_AT[@]}"; do
  at="${SCHED_AT[$idx]}"
  kind="${SCHED_KIND[$idx]}"
  arg="${SCHED_ARG[$idx]}"
  wait_until "$at"
  case "$kind" in
    op)
      ok=0
      for try in $(seq 1 40); do
        if printf '%s\n' "$arg" | "${Q[@]}" "cat > /dev/velum/operator" 2>/dev/null; then ok=1; break; fi
        sleep 0.5
      done
      echo "[inject +${at}s] operator: $arg ($([ "$ok" = 1 ] && echo accepted || echo REFUSED), try $try)" | tee -a "$HOME/velum-runs/$SCN-inject.log" ;;
    gate)
      "${Q[@]}" "slay -f velum-safetyd" < /dev/null || true
      echo "[inject +${at}s] gate killed (slay velum-safetyd)" | tee -a "$HOME/velum-runs/$SCN-inject.log" ;;
    tel)
      "${Q[@]}" "(nohup /data/hypervisor/velum-telemetry 20 $arg > /dev/shmem/telemetry.jsonl 2>&1 &)" < /dev/null
      echo "[inject +${at}s] telemetry recording $arg s" | tee -a "$HOME/velum-runs/$SCN-inject.log" ;;
    trace)
      "${Q[@]}" "(nohup tracelogger -w -b 1024 -s $arg -f /dev/shmem/velum.kev > /dev/shmem/tracelogger.log 2>&1 &)" < /dev/null
      echo "[inject +${at}s] kernel trace $arg s (tracelogger)" | tee -a "$HOME/velum-runs/$SCN-inject.log" ;;
    fault)
      printf '%s\n' "$arg" | "${Q[@]}" "cat > /dev/ttyp$PTYN" && echo "[inject +${at}s] $arg" | tee -a "$HOME/velum-runs/$SCN-inject.log" ;;
  esac
done

"${Q[@]}" "cd /dev/shmem; n=0; while [ \$n -lt $((SECS / 3 + 20)) ] && ! grep -q 'CRASH RESULT' sd.out; do n=\$((n+1)); sleep 3; done; kill \$(cat /dev/shmem/velum-guest-supervise.pid 2>/dev/null) 2>/dev/null; slay -f qvm-vmx qvm 2>/dev/null; true"
"${Q[@]}" "cat /dev/shmem/sd.out" > "$HOME/velum-runs/$SCN-safetyd.out"
"${Q[@]}" "tr -d '\r' < /dev/shmem/qvm.out" > "$HOME/velum-runs/$SCN-qvm.out"
rm -f "$HOME/velum-runs/$SCN-telemetry.jsonl" "$HOME/velum-runs/$SCN.kev"
scp -q "${H[@]}" root@127.0.0.1:/dev/shmem/telemetry.jsonl "$HOME/velum-runs/$SCN-telemetry.jsonl" 2>/dev/null || true
scp -q "${H[@]}" root@127.0.0.1:/dev/shmem/velum.kev "$HOME/velum-runs/$SCN.kev" 2>/dev/null || true
cp "$HOME/velum-runs/$SCN-safetyd.out" "$HOME/velum-runs/$SCN-$MAP-safetyd.out"
cp "$HOME/velum-runs/$SCN-qvm.out" "$HOME/velum-runs/$SCN-$MAP-qvm.out"
grep -E 'MRM:|resumed|SUMMARY|RESULT' "$HOME/velum-runs/$SCN-safetyd.out"
grep -E 'scenario|LINUX RESULT|planner: (REACHED|done)|CRASHING|Kernel panic - not' "$HOME/velum-runs/$SCN-qvm.out" | cut -c1-150
