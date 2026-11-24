#!/bin/bash
# Checks the QNX security policy on a booted secure VELUM image (SECPOL=secure build), from the dev host.
# Each case states what should happen; the script prints what QNX actually did. Run it while the planner is
# up (fresh boot, before the cart reaches the bay), so 'arm' has fresh commands to accept.
# Needs ~/velum/x86_64/velum-gate-probe (tools/velum-gate-probe.c) on the dev host.
set -u
Q=(ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
scp -q -P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
    ~/velum/x86_64/velum-gate-probe root@127.0.0.1:/data/home/root/
OP='on -T velum_operator_t /proc/boot/ksh -c'
run() { echo "### $1"; echo "    expect: $2"; "${Q[@]}" "$3" 2>&1 | sed 's/^/    got:    /'; }

"${Q[@]}" 'grep -E "security policy" /data/velum/velum-safetyd.log | tail -1'
run "1. a root login arms directly" "refused (no permission to reach the gate)" \
    'echo arm > /dev/velum/operator && echo accepted || echo "refused, exit $?"'
run "2. a root login sends a cart command" "refused" '/data/home/root/velum-gate-probe'
run "3. a root login starts a second gate (impostor)" "refused before it can serve /dev/velum/*" \
    '/data/velum/velum-safetyd 3 150 150 500 bay 2>&1 | grep -v -E "^velum-safetyd: (restored|no QNX|QNX security)" | head -2'
run "4. the operator role sends a cart command" "refused by velum-safetyd's own policy check (velum:request)" \
    "on -T velum_operator_t /data/home/root/velum-gate-probe"
run "5. the operator role arms" "accepted" "$OP 'echo arm > /dev/velum/operator' && echo accepted || echo \"refused, exit \$?\""
sleep 3
run "6. the guest still commands the cart" "telemetry shows TRACK and a moving cart" \
    '/data/velum/velum-telemetry 10 0.3 | tail -1 | cut -c1-120'
echo "### gate log (policy lines)"
"${Q[@]}" 'grep -E "DENIED|ARMED by" /data/velum/velum-safetyd.log | tail -5' | sed 's/^/    /'
