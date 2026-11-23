#!/bin/sh
# Runs velum-safetyd and restarts it if it dies from a signal (a stand-in for SLM until the
# boot image). Arguments are passed through. A normal exit (end of the run) is not restarted.
while :; do
  /data/hypervisor/velum-safetyd "$@"
  rc=$?
  [ $rc -ge 128 ] || break
  echo "supervisor: velum-safetyd died (status $rc), restarting"
  sleep 0.2
done
