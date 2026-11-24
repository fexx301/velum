#!/bin/bash
# Checks the QNX security policy on a booted secure VELUM image (SECPOL=secure build), from the dev host.
# Each case states what should happen; the script prints what QNX actually did. Run it while the planner is
# up (fresh boot, before the cart reaches the bay), so 'arm' has fresh commands to accept.
# Needs ~/velum/x86_64/velum-gate-probe (tools/velum-gate-probe.c) on the dev host, the 'operator' login (built
# into SECPOL images) and its own key ~/.ssh/velum_operator, which is not root's key (~/.ssh/id_ed25519).
set -u
O=(-P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
ROOT=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
OPER=(ssh -p 2222 -i ~/.ssh/velum_operator -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR operator@127.0.0.1)
ROOTKEY_AS_OPER=(ssh -p 2222 -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR operator@127.0.0.1)
scp -q "${O[@]}" ~/velum/x86_64/velum-gate-probe root@127.0.0.1:/data/home/root/
scp -q "${O[@]}" -i ~/.ssh/velum_operator -o IdentitiesOnly=yes ~/velum/x86_64/velum-gate-probe operator@127.0.0.1:/data/home/operator/
case_() { echo "### $1"; echo "    expect: $2"; shift 2; "$@" 2>&1 | sed 's/^/    got:    /'; }

"${ROOT[@]}" 'grep -E "security policy" /data/velum/velum-safetyd.log | tail -2'
case_ "1. a root login arms directly" "refused (no permission to reach the gate)" \
    "${ROOT[@]}" 'echo arm > /dev/velum/operator && echo accepted || echo "refused, exit $?"'
case_ "2. a root login takes the operator login's type" "refused (root may not switch types)" \
    "${ROOT[@]}" 'on -T user_operator_t /proc/boot/ksh -c "echo arm > /dev/velum/operator" && echo accepted || echo "refused, exit $?"'
case_ "3. a root login sends a cart command" "refused" "${ROOT[@]}" '/data/home/root/velum-gate-probe'
case_ "4. a root login starts a second gate (impostor)" "refused before it can serve /dev/velum/*" \
    "${ROOT[@]}" '/data/velum/velum-safetyd 3 150 150 500 bay 2>&1 | grep -v -E "^velum-safetyd: (restored|no QNX|QNX security)" | head -2'
case_ "5. the operator login sends a cart command" "refused by velum-safetyd's own policy check (velum:request)" \
    "${OPER[@]}" '/data/home/operator/velum-gate-probe'
case_ "6. the operator login arms" "accepted" \
    "${OPER[@]}" 'id; echo arm > /dev/velum/operator && echo accepted || echo "refused, exit $?"'
sleep 3
case_ "7. the guest still commands the cart" "telemetry shows TRACK and a moving cart" \
    "${ROOT[@]}" '/data/velum/velum-telemetry 10 0.3 | tail -1 | cut -c1-120'
# 8 and 9 are deliberate failed logins; OpenSSH blocks a source after ~15 s of failure penalties (5 s each), so
# they come last among the login cases and stay at two.
case_ "8. root's key logs in as the operator" "refused (the operator has its own key)" \
    "${ROOTKEY_AS_OPER[@]}" 'echo logged-in'
plant_then_login() {
    "${ROOT[@]}" 'mkdir -p /data/home/operator/.ssh && cat /data/home/root/.ssh/authorized_keys >> /data/home/operator/.ssh/authorized_keys && echo "planted root key in /data/home/operator/.ssh/authorized_keys"'
    "${ROOTKEY_AS_OPER[@]}" 'echo logged-in'
}
case_ "9. root plants its key in the operator's home, then logs in as the operator" "planted, but the login is refused (sshd reads the operator's key only from /system)" \
    plant_then_login
case_ "10. root rewrites the operator's key file on /system" "refused (read-only filesystem)" \
    "${ROOT[@]}" 'echo x >> /system/etc/ssh/authorized_keys.operator && echo written || echo "refused, exit $?"'
case_ "11. root remounts /system writable" "refused" \
    "${ROOT[@]}" 'mount -u -w /system && echo remounted || echo "refused, exit $?"'
echo "### gate log (policy lines)"
"${ROOT[@]}" 'grep -E "DENIED|ARMED by" /data/velum/velum-safetyd.log | tail -4' | sed 's/^/    /'
