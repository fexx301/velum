#!/bin/bash
# Checks the QNX security policy on a booted secure VELUM image (SECPOL=secure build), from the dev host.
# Each case states what should happen; the script prints what QNX actually did. Run it while the planner is
# up (fresh boot, before the cart reaches the bay), so 'arm' has fresh commands to accept.
# Needs ~/velum/x86_64/velum-gate-probe (tools/velum-gate-probe.c) on the dev host, the 'operator' login (built
# into SECPOL images) and its own key OPERATOR_KEY (default ~/.ssh/velum_operator), which is not root's key
# ROOT_KEY (default ~/.ssh/id_ed25519).
# OpenSSH blocks a source after ~15 s of failed-login penalties (about 5 s each), so the three deliberate failed
# logins come at the end, after every case that needs a working login.
set -u
OPERATOR_KEY=${OPERATOR_KEY:-$HOME/.ssh/velum_operator}; ROOT_KEY=${ROOT_KEY:-$HOME/.ssh/id_ed25519}
SSHO=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
ROOT=(ssh -p 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" root@127.0.0.1)
OPER=(ssh -p 2222 -i "$OPERATOR_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" operator@127.0.0.1)
ROOTKEY_AS_OPER=(ssh -p 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes -o BatchMode=yes "${SSHO[@]}" operator@127.0.0.1)
scp -q -P 2222 -i "$ROOT_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" ~/velum/x86_64/velum-gate-probe root@127.0.0.1:/data/home/root/
scp -q -P 2222 -i "$OPERATOR_KEY" -o IdentitiesOnly=yes "${SSHO[@]}" ~/velum/x86_64/velum-gate-probe operator@127.0.0.1:/data/home/operator/
case_() { echo "### $1"; echo "    expect: $2"; shift 2; "$@" 2>&1 | sed 's/^/    got:    /'; }

"${ROOT[@]}" 'grep -E "security policy" /data/velum/velum-safetyd.log | tail -2'
case_ "1. a root login arms directly" "refused (no permission to reach the gate)" \
    "${ROOT[@]}" 'echo arm > /dev/velum/operator && echo accepted || echo "refused, exit $?"'
case_ "2. a root login takes the operator login's type" "refused (root may not switch types)" \
    "${ROOT[@]}" 'on -T user_operator_t /proc/boot/ksh -c "echo arm > /dev/velum/operator" && echo accepted || echo "refused, exit $?"'
case_ "3. a root login sends a cart command" "refused" "${ROOT[@]}" '/data/home/root/velum-gate-probe'
case_ "4. a root login starts a second gate (impostor)" "refused before it can serve /dev/velum/*" \
    "${ROOT[@]}" '/system/velum/velum-safetyd 3 150 150 500 bay 2>&1 | grep -v -E "^velum-safetyd: (restored|no QNX|QNX security)" | head -2'
case_ "5. the operator login sends a cart command" "refused by velum-safetyd's own policy check (velum:request)" \
    "${OPER[@]}" '/data/home/operator/velum-gate-probe'
case_ "6. the operator login arms" "accepted" \
    "${OPER[@]}" 'id; echo arm > /dev/velum/operator && echo accepted || echo "refused, exit $?"'
sleep 3
case_ "7. the guest still commands the cart" "telemetry shows TRACK and a moving cart" \
    "${ROOT[@]}" '/data/velum/velum-telemetry 10 0.3 | tail -1 | cut -c1-120'
case_ "8. root rewrites the operator's key file on /system" "refused (read-only file system)" \
    "${ROOT[@]}" 'echo x >> /system/etc/ssh/authorized_keys.operator && echo written || echo "refused, exit $?"'
case_ "9. root replaces the gate's binary, which SLM relaunches as velum_gate_t" "refused (read-only file system)" \
    "${ROOT[@]}" 'echo trojan > /system/velum/velum-safetyd && echo replaced || echo "refused, exit $?"'
case_ "10. root remounts /system writable" "refused" \
    "${ROOT[@]}" 'mount -u -w /system && echo remounted || echo "refused, exit $?"'
case_ "11. root su's to the operator" "refused (root may not switch to the operator's identity)" \
    "${ROOT[@]}" 'su operator -c "echo arm > /dev/velum/operator" </dev/null && echo accepted || echo "refused, exit $?"'
echo "### gate log (policy lines)"
"${ROOT[@]}" 'grep -E "DENIED|ARMED by" /data/velum/velum-safetyd.log | tail -4' | sed 's/^/    /'
# --- deliberate failed logins (last) ---
case_ "12. root's key logs in as the operator" "refused (the operator has its own key)" \
    "${ROOTKEY_AS_OPER[@]}" 'echo logged-in'
plant_then_login() {
    "${ROOT[@]}" 'mkdir -p /data/home/operator/.ssh && cp /data/home/operator/.ssh/authorized_keys /dev/shmem/ak.bak 2>/dev/null; cat /data/home/root/.ssh/authorized_keys >> /data/home/operator/.ssh/authorized_keys && echo "planted root key in /data/home/operator/.ssh/authorized_keys"'
    "${ROOTKEY_AS_OPER[@]}" 'echo logged-in'
    "${ROOT[@]}" 'if [ -f /dev/shmem/ak.bak ]; then mv /dev/shmem/ak.bak /data/home/operator/.ssh/authorized_keys; else rm -f /data/home/operator/.ssh/authorized_keys; fi; echo "planted key removed"'
}
case_ "13. root plants its key in the operator's home, then logs in as the operator" "planted, but the login is refused (sshd reads the operator's key only from /system)" \
    plant_then_login
askpass=$(mktemp); printf '#!/bin/sh\necho operator\n' > "$askpass"; chmod +x "$askpass"
case_ "14. the operator logs in with a password (mkqnximage's default would be the user name)" "refused: publickey only" \
    env SSH_ASKPASS="$askpass" SSH_ASKPASS_REQUIRE=force DISPLAY=x setsid -w ssh -p 2222 "${SSHO[@]}" -o PubkeyAuthentication=no \
        -o PreferredAuthentications=keyboard-interactive,password -o NumberOfPasswordPrompts=1 operator@127.0.0.1 'echo logged-in'
rm -f "$askpass"
