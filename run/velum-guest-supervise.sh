#!/bin/sh
# Relaunches the Linux guest whenever qvm exits. With panic=1 reboot=t on the guest command line,
# a crashed guest reboots via a triple fault and qvm reports "Guest ... has been shut down" and exits;
# this brings it straight back. velum-safetyd keeps the gate DISARMED (latched) until the QNX operator
# re-arms, so a rebooted guest can't move the cart on its own. Stop it by killing the PID it records.
echo $$ > /dev/shmem/velum-guest-supervise.pid
n=0
while :; do
  n=$((n + 1))
  echo "guest supervisor: launching the Linux guest (boot $n)"
  LD_LIBRARY_PATH=/data/hypervisor:$LD_LIBRARY_PATH qvm @/dev/shmem/lv2.conf
  echo "guest supervisor: qvm exited (status $?), relaunching in 1 s"
  sleep 1
done
