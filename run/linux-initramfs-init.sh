#!/bin/busybox sh
# Linux-guest init: sanity-check velum, stream planner commands, then crash the kernel mid-stream.
/bin/busybox --install -s /bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null
echo "---> LINUX GUEST UP: $(uname -sr)"
/bin/velum-linux-test 0xc0000000 100
echo "---> LINUX TEST EXIT $?"
/bin/velum-linux-planner 30 0xc0000000 250 &
sleep 6
echo "---> CRASHING THE LINUX KERNEL NOW, PLANNER STILL STREAMING (sysrq c)"
echo 1 > /proc/sys/kernel/sysrq
echo c > /proc/sysrq-trigger
