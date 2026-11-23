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
  CONF=/dev/shmem/lv2.conf
  if [ $n -gt 1 ]; then  # after a reboot every scenario runs as 'recover' (planner, then idle): no crash loops
    sed 's/velum_scenario=[a-z]*/velum_scenario=recover/' /dev/shmem/lv2.conf > /dev/shmem/lv2-reboot.conf
    CONF=/dev/shmem/lv2-reboot.conf
  fi
  LD_LIBRARY_PATH=/data/hypervisor:$LD_LIBRARY_PATH qvm @$CONF
  echo "guest supervisor: qvm exited (status $?), relaunching in 1 s"
  sleep 1
done
