#!/bin/bash
# Builds the VELUM boot-to-demo QNX 8.0 image (x86_64, for QEMU/KVM with nested virtualization) on an x86-64
# Linux host with QNX SDP 8.0 + Hypervisor (e.g. ~/qnx800-hv). At boot, SLM starts velum-safetyd (DISARMED)
# and the Linux guest (network planner, 'recover' scenario), and restarts either if it dies. The operator arms
# with:  echo arm > /dev/velum/operator   (ssh root@<qnx>; port 2222 with run-host.sh's user networking).
# Usage: run/demo/build-demo-image.sh <image dir> <x86_64 build dir> <linux guest dir>
#   e.g. run/demo/build-demo-image.sh ~/vm/demo ~/velum/x86_64 ~/linuxguest
set -euo pipefail
IMG=${1:?image dir}; BIN=${2:?dir with velum-safetyd, velum-telemetry and vdev-velum.so}; LG=${3:?dir with bzImage and initrd.cpio.gz}
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$IMG"; cd "$IMG"
set +u; source "${QNX_SDP_ENV:-$HOME/qnx800-hv/qnxsdp-env.sh}" >/dev/null; set -u
# Initialise first: mkqnximage refuses a non-empty directory that isn't already an image.
[ -d local ] || mkqnximage --type=qemu --arch=x86_64 --qvm=yes --slm=yes --data-size=64 --noprompt \
    --ssh-ident="${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}" --ram=4G --cpu=2 >/dev/null
STAGE=$IMG/velum-files; mkdir -p "$STAGE"
cp "$BIN/velum-safetyd" "$BIN/velum-telemetry" "$BIN/vdev-velum.so" "$LG/bzImage" "$LG/initrd.cpio.gz" "$HERE/linux-velum.qvmconf" "$STAGE/"
cp "$HERE/slm.custom" local/snippets/slm.custom
cat > local/snippets/data_files.custom <<DATA
# VELUM files, baked into the data partition (/data/velum)
[uid=0 gid=0 dperms=755 type=dir] velum
[perms=755] velum/velum-safetyd=$STAGE/velum-safetyd
[perms=755] velum/velum-telemetry=$STAGE/velum-telemetry
[perms=644] velum/bzImage=$STAGE/bzImage
[perms=644] velum/initrd.cpio.gz=$STAGE/initrd.cpio.gz
[perms=644] velum/linux-velum.qvmconf=$STAGE/linux-velum.qvmconf
DATA
# The vdev goes where qvm's stock vdevs live (/system/lib/dll), so qvm finds it without environment tweaks.
cat > local/snippets/system_files.custom <<SYS
# VELUM vdev
[perms=644] lib/dll/vdev-velum.so=$STAGE/vdev-velum.so
SYS
mkqnximage --type=qemu --arch=x86_64 --qvm=yes --slm=yes --data-size=64 --build --noprompt \
    --ssh-ident="${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}" --ram=4G --cpu=2
echo "built: $IMG/output/ifs.bin + $IMG/output/disk-qemu.vmdk (boot with run/run-host.sh pointed at $IMG)"
