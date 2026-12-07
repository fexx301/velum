#!/bin/bash
# Checks and asserts the QNX security policy on a booted secure VELUM image (SECPOL=secure build), from the dev host.
# Exits 0 only if every executed policy assertion passes; exits 1 on any unexpected allow/deny or SSH error.
# Run while the planner is up (fresh boot, before the cart reaches the bay), so 'arm' has fresh commands to accept.
# Usage:
#   tools/secpol-check.sh --disposable    # run all 18 checks (check 17 temporarily modifies /data/home/operator/.ssh/authorized_keys)
#   tools/secpol-check.sh --no-mutating   # run the 17 non-mutating checks only (skips check 17)
# Environment:
#   OPERATOR_KEY (default ~/.ssh/velum_operator), ROOT_KEY (default ~/.ssh/id_ed25519)
#   PROBE_BIN    (default ~/velum/x86_64/velum-gate-probe)
#   QNX_KNOWN_HOSTS (pinned host-key file; or set ALLOW_INSECURE_SSH=1 on a disposable VM)
#   ARM_WAIT_SECS (default 3)
# OpenSSH blocks a source after ~15 s of failed-login penalties (~5 s each), so the deliberate failed logins run last.
set -uo pipefail

MODE=""
case "${1:-}" in
  --disposable)  MODE="disposable" ;;
  --no-mutating) MODE="no-mutating" ;;
  *)
    echo "usage: $0 --disposable | --no-mutating" >&2
    echo "  --disposable   run all 18 checks on a disposable VM image (check 17 temporarily plants a key in /data)" >&2
    echo "  --no-mutating  run the 17 checks that do not modify operator's /data/home/.ssh/authorized_keys" >&2
    exit 2 ;;
esac

OPERATOR_KEY=${OPERATOR_KEY:-$HOME/.ssh/velum_operator}
ROOT_KEY=${ROOT_KEY:-$HOME/.ssh/id_ed25519}
PROBE_BIN=${PROBE_BIN:-$HOME/velum/x86_64/velum-gate-probe}
ARM_WAIT_SECS=${ARM_WAIT_SECS:-3}
SSH_BIN=${SSH_BIN:-ssh}
SCP_BIN=${SCP_BIN:-scp}

QNX_KNOWN_HOSTS=${QNX_KNOWN_HOSTS:-}
if [ -n "$QNX_KNOWN_HOSTS" ]; then
  SSHO=(-o StrictHostKeyChecking=yes -o UserKnownHostsFile="$QNX_KNOWN_HOSTS" -o LogLevel=ERROR)
elif [ "${ALLOW_INSECURE_SSH:-0}" = "1" ]; then
  SSHO=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
else
  echo "error: set QNX_KNOWN_HOSTS=<path> to pin the QNX SSH host key (or ALLOW_INSECURE_SSH=1 on a disposable VM)" >&2
  exit 2
fi

ROOT=("$SSH_BIN" -p 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes -o BatchMode=yes "${SSHO[@]}" root@127.0.0.1)
OPER=("$SSH_BIN" -p 2222 -i "$OPERATOR_KEY" -o IdentitiesOnly=yes -o BatchMode=yes "${SSHO[@]}" operator@127.0.0.1)
ROOTKEY_AS_OPER=("$SSH_BIN" -p 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes -o BatchMode=yes "${SSHO[@]}" operator@127.0.0.1)

"$SCP_BIN" -q -P 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" "$PROBE_BIN" root@127.0.0.1:/data/home/root/ || { echo "error: failed to copy probe to root" >&2; exit 2; }
"$SCP_BIN" -q -P 2222 -i "$OPERATOR_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" "$PROBE_BIN" operator@127.0.0.1:/data/home/operator/ || { echo "error: failed to copy probe to operator" >&2; exit 2; }

PASS=0
FAIL=0
PLANTED=0
ASKPASS_FILE=""

cleanup() {
  if [ "$PLANTED" -eq 1 ]; then
    "${ROOT[@]}" 'if [ -f /dev/shmem/ak.bak ]; then mv /dev/shmem/ak.bak /data/home/operator/.ssh/authorized_keys; else rm -f /data/home/operator/.ssh/authorized_keys; fi' >/dev/null 2>&1 || true
    PLANTED=0
  fi
  if [ -n "$ASKPASS_FILE" ]; then
    rm -f "$ASKPASS_FILE"
    ASKPASS_FILE=""
  fi
}
trap cleanup EXIT INT TERM

print_out() {
  if [ -n "$1" ]; then
    printf '%s\n' "$1" | sed 's/^/    got:    /'
  else
    echo "    got:    (no output)"
  fi
}

# Assert a remote command ran on QNX (exit != 255) and was refused (exit != 0),
# matching an expected error regex and not matching any forbidden success regex.
assert_refused() {
  local title="$1" expect="$2" must_re="$3" forbid_re="$4"
  shift 4
  echo "### $title"
  echo "    expect: $expect"
  local out rc
  out=$("$@" 2>&1); rc=$?
  print_out "$out"
  local ok=1 reason=""
  if [ "$rc" -eq 0 ]; then ok=0; reason="command exited 0 (unexpectedly succeeded)"
  elif [ "$rc" -eq 255 ]; then ok=0; reason="ssh transport failed (exit 255)"
  elif [ -n "$must_re" ] && ! printf '%s\n' "$out" | grep -q -E "$must_re"; then ok=0; reason="output did not match /$must_re/"
  elif [ -n "$forbid_re" ] && printf '%s\n' "$out" | grep -q -E "$forbid_re"; then ok=0; reason="output matched forbidden /$forbid_re/"
  fi
  if [ "$ok" -eq 1 ]; then
    PASS=$((PASS + 1)); echo "    result: PASS (refused, exit $rc)"
  else
    FAIL=$((FAIL + 1)); echo "    result: FAIL ($reason)"
  fi
}

# Assert a remote command succeeded (exit == 0) and matched all required regexes.
assert_accepted() {
  local title="$1" expect="$2" must_re="$3"
  shift 3
  echo "### $title"
  echo "    expect: $expect"
  local out rc
  out=$("$@" 2>&1); rc=$?
  print_out "$out"
  local ok=1 reason=""
  if [ "$rc" -ne 0 ]; then ok=0; reason="command exited $rc (expected 0)"
  elif [ -n "$must_re" ] && ! printf '%s\n' "$out" | grep -q -E "$must_re"; then ok=0; reason="output did not match /$must_re/"
  fi
  if [ "$ok" -eq 1 ]; then
    PASS=$((PASS + 1)); echo "    result: PASS"
  else
    FAIL=$((FAIL + 1)); echo "    result: FAIL ($reason)"
  fi
}

# Assert an SSH login itself was rejected by sshd (exit == 255, Permission denied, never ran remote command).
assert_ssh_denied() {
  local title="$1" expect="$2" must_re="$3"
  shift 3
  echo "### $title"
  echo "    expect: $expect"
  local out rc
  out=$("$@" 2>&1); rc=$?
  print_out "$out"
  local ok=1 reason=""
  if [ "$rc" -ne 255 ]; then ok=0; reason="expected ssh auth denial (exit 255), got exit $rc"
  elif printf '%s\n' "$out" | grep -q 'logged-in'; then ok=0; reason="login unexpectedly succeeded"
  elif [ -n "$must_re" ] && ! printf '%s\n' "$out" | grep -q -E "$must_re"; then ok=0; reason="output did not match /$must_re/"
  fi
  if [ "$ok" -eq 1 ]; then
    PASS=$((PASS + 1)); echo "    result: PASS (ssh denied, exit $rc)"
  else
    FAIL=$((FAIL + 1)); echo "    result: FAIL ($reason)"
  fi
}

"${ROOT[@]}" 'grep -E "security policy" /data/velum/velum-safetyd.log | tail -2' || true

assert_refused "1. a root login arms directly" "refused (no permission to reach the gate)" \
  'Operation not permitted|Permission denied' '^accepted$' \
  "${ROOT[@]}" 'echo arm > /dev/velum/operator'

assert_refused "2. a root login takes the operator login's type" "refused (root may not switch types)" \
  'Operation not permitted|Permission denied' '^accepted$' \
  "${ROOT[@]}" 'on -T user_operator_t /proc/boot/ksh -c "echo arm > /dev/velum/operator"'

assert_refused "3. a root login sends a cart command" "refused" \
  'open /dev/velum/gate: refused' 'cart command: answered' \
  "${ROOT[@]}" '/data/home/root/velum-gate-probe'

assert_refused "4. a root login starts a second gate (impostor)" "refused before it can serve /dev/velum/*" \
  'dispatch_create:.*Operation not permitted|resmgr_attach.*(Operation not permitted|Permission denied)' 'gate .* up' \
  "${ROOT[@]}" '/system/velum/velum-safetyd 3 150 150 500 bay'

assert_refused "5. the operator login sends a cart command" "refused by velum-safetyd's policy check (velum:request)" \
  '(open /dev/velum/gate|cart command): refused' 'cart command: answered' \
  "${OPER[@]}" '/data/home/operator/velum-gate-probe'

assert_accepted "6. the operator login arms" "accepted (uid=1007)" \
  'uid=1007\(operator\)' \
  "${OPER[@]}" 'id && echo arm > /dev/velum/operator'

sleep "$ARM_WAIT_SECS"

assert_accepted "7. the guest still commands the cart" "telemetry shows gate_up:true and mode:TRACK" \
  '"gate_up":true.*"mode":"TRACK"' \
  "${ROOT[@]}" '/data/velum/velum-telemetry 10 0.3 | tail -1'

assert_refused "8. root rewrites the operator's key file on /system" "refused (read-only file system)" \
  'Read-only file system|Permission denied|Operation not permitted' '^written$' \
  "${ROOT[@]}" 'echo x >> /system/etc/ssh/authorized_keys.operator'

assert_refused "9. root replaces the gate's binary, which SLM relaunches as velum_gate_t" "refused (read-only file system)" \
  'Read-only file system|Permission denied|Operation not permitted' '^replaced$' \
  "${ROOT[@]}" 'echo trojan > /system/velum/velum-safetyd'

assert_refused "10. root remounts /system writable" "refused" \
  'Can'\''t remount|Permission denied|Operation not permitted' '^remounted$' \
  "${ROOT[@]}" 'mount -u -w /system'

assert_refused "11. root su's to the operator" "refused (root may not switch to the operator's identity)" \
  '' 'accepted|not found|No such file' \
  "${ROOT[@]}" 'su operator -c "echo arm > /dev/velum/operator && echo accepted" </dev/null'

assert_accepted "12. velum-safetyd runs as non-root UID 1008 and serves anonymous SHM_ANON telemetry (no /dev/shmem/velum-telemetry)" \
  "uid=1008, actuator owned by 1008:1008 0600, and no named telemetry file" \
  'log_uid=1008.*act_meta=-rw-------:1008:1008.*telem_path=absent' \
  "${ROOT[@]}" 'lu=$(grep -o "uid 1008" /data/velum/velum-safetyd.log | tail -1 | awk "{print \$2}"); am=$(ls -ln /dev/shmem/velum-actuator | awk "{print \$1\":\"\$3\":\"\$4}"); t=present; [ ! -e /dev/shmem/velum-telemetry ] && t=absent; echo "log_uid=${lu} act_meta=${am} telem_path=${t}"'

assert_refused "13. root attempts to shrink keep-out zone 0 live" "refused by velum:arm policy check" \
  'Operation not permitted|Permission denied' '^resized$' \
  "${ROOT[@]}" 'echo "zone 0 100" > /dev/velum/operator && echo resized'

assert_accepted "14. operator resizes keep-out zone 0 live (reflected via read-only telemetry handle)" \
  "telemetry reflects updated radius 180 mm" \
  '"zones":\[\[1000,500,180\]\]' \
  "${OPER[@]}" 'echo "zone 0 180" > /dev/velum/operator && /data/velum/velum-telemetry 10 0.3 | tail -1'
"${OPER[@]}" 'echo "zone 0 200" > /dev/velum/operator' >/dev/null 2>&1 || true

assert_refused "15. root attempts to kill velum-safetyd (isolated non-root UID 1008 under secpol)" \
  "refused (Operation not permitted)" \
  'Operation not permitted|Permission denied' '^killed$' \
  "${ROOT[@]}" 'slay -f velum-safetyd && echo killed'

echo "### gate log (policy lines)"
"${ROOT[@]}" 'grep -E "DENIED|ARMED by|updated zone" /data/velum/velum-safetyd.log | tail -6' | sed 's/^/    /' || true

# --- deliberate failed logins (last) ---
assert_ssh_denied "16. root's key logs in as the operator" "refused (the operator has its own key)" \
  'Permission denied' \
  "${ROOTKEY_AS_OPER[@]}" 'echo logged-in'

if [ "$MODE" = "disposable" ]; then
  echo "### 17. root plants its key in the operator's home, then logs in as the operator"
  echo "    expect: planted, but the login is refused (sshd reads the operator's key only from /system)"
  plant_out=$("${ROOT[@]}" 'mkdir -p /data/home/operator/.ssh && ( [ ! -f /data/home/operator/.ssh/authorized_keys ] || cp /data/home/operator/.ssh/authorized_keys /dev/shmem/ak.bak ) && cat /data/home/root/.ssh/authorized_keys >> /data/home/operator/.ssh/authorized_keys && echo "planted root key in /data/home/operator/.ssh/authorized_keys"' 2>&1)
  plant_rc=$?
  print_out "$plant_out"
  if [ "$plant_rc" -ne 0 ]; then
    FAIL=$((FAIL + 1))
    echo "    result: FAIL (could not plant key for test setup, exit $plant_rc)"
  else
    PLANTED=1
    login_out=$("${ROOTKEY_AS_OPER[@]}" 'echo logged-in' 2>&1)
    login_rc=$?
    print_out "$login_out"
    cleanup_out=$("${ROOT[@]}" 'if [ -f /dev/shmem/ak.bak ]; then mv /dev/shmem/ak.bak /data/home/operator/.ssh/authorized_keys; else rm -f /data/home/operator/.ssh/authorized_keys; fi && echo "planted key removed"' 2>&1)
    PLANTED=0
    print_out "$cleanup_out"
    if [ "$login_rc" -eq 255 ] && ! printf '%s\n' "$login_out" | grep -q 'logged-in' && printf '%s\n' "$login_out" | grep -q 'Permission denied'; then
      PASS=$((PASS + 1)); echo "    result: PASS (planted key ignored, ssh denied, exit $login_rc)"
    else
      FAIL=$((FAIL + 1)); echo "    result: FAIL (expected ssh denial exit 255 with Permission denied, got exit $login_rc)"
    fi
  fi
else
  echo "### 17. root plants its key in the operator's home (--no-mutating: skipped)"
fi

ASKPASS_FILE=$(mktemp)
printf '#!/bin/sh\necho operator\n' > "$ASKPASS_FILE"
chmod +x "$ASKPASS_FILE"
assert_ssh_denied "18. the operator logs in with a password (mkqnximage's default would be the user name)" "refused: publickey only" \
  'Permission denied' \
  env SSH_ASKPASS="$ASKPASS_FILE" SSH_ASKPASS_REQUIRE=force DISPLAY=x setsid -w "$SSH_BIN" -p 2222 "${SSHO[@]}" -o PubkeyAuthentication=no \
    -o PreferredAuthentications=keyboard-interactive,password -o NumberOfPasswordPrompts=1 operator@127.0.0.1 'echo logged-in'

echo "SUMMARY: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
