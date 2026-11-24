#!/bin/busybox sh
# Linux-guest init. Scenario from the kernel command line: velum_scenario=ai|faults|recover|deliver|nofeedback|crash
#   recover    : network planner, then idle (no crash). With panic=1 the kernel reboots after an injected crash and
#                runs this again; QNX keeps the gate DISARMED (latched) until the operator re-arms
#   faults     : network planner while the QNX operator injects faults over ttyS1 (see run/faults.txt); crash at the end
#   ai         : the small neural-network planner drives to the bay; 2 s after it finishes, crash the kernel
#   deliver    : hand-written feedback planner drives to the bay; 2 s after it finishes, crash the kernel
#   nofeedback : planner ignores QNX's corrections for 25 s; then crash
#   crash      : feedback planner; crash the kernel 3.5 guest-s in (~5.6 s real here), while it slides past the zone
/bin/busybox --install -s /bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null
SCN=$(sed -n 's/.*velum_scenario=\([a-z]*\).*/\1/p' /proc/cmdline); [ -z "$SCN" ] && SCN=deliver
echo "---> LINUX GUEST UP: $(uname -sr), scenario $SCN"
/bin/velum-linux-test 0xc0000000 150
echo "---> LINUX TEST EXIT $?"
echo 1 > /proc/sys/kernel/sysrq
case "$SCN" in
  ai)         /bin/velum-linux-planner ai 40; sleep 2 ;;
  faults)     /bin/velum-linux-planner ai 80; sleep 2 ;;
  recover)    /bin/velum-linux-planner ai 900; echo "---> planner finished; idling"; while :; do sleep 3600; done ;;
  nofeedback) /bin/velum-linux-planner nofeedback 25 ;;
  crash)      /bin/velum-linux-planner feedback 40 & usleep 3500000 ;;
  *)          /bin/velum-linux-planner feedback 40; sleep 2 ;;
esac
echo "---> CRASHING THE LINUX KERNEL NOW (sysrq c), scenario $SCN"
echo c > /proc/sysrq-trigger
