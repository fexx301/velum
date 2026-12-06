#!/bin/bash
# Builds the VELUM boot-to-demo QNX 8.0 image (x86_64, for QEMU/KVM with nested virtualization) on an x86-64
# Linux host with QNX SDP 8.0 + Hypervisor (e.g. ~/qnx800-hv). At boot, SLM starts velum-safetyd (DISARMED)
# and the Linux guest (network planner, 'recover' scenario), and restarts either if it dies. The operator arms
# with:  echo arm > /dev/velum/operator   (ssh root@<qnx>; port 2222 with run-host.sh's user networking).
# Usage: run/demo/build-demo-image.sh <image dir> <x86_64 build dir> <linux guest dir>
#   e.g. run/demo/build-demo-image.sh ~/vm/demo ~/velum/x86_64 ~/linuxguest
# QNX security policy (optional): SECPOL=develop records a policy while you exercise the demo (read it from
# /dev/secpolgenerate/policy); SECPOL=secure POLICY=<file> builds an image that enforces <file>. With SECPOL set,
# SLM starts velum-safetyd as velum_gate_t and the guest's qvm as velum_guest_t (slm-secpol.custom), and the image
# gets an 'operator' login (UID 1007) whose session type, user_operator_t, is the one the policy lets arm. Its key
# is OPERATOR_IDENT (default ~/.ssh/velum_operator.pub; a different key from root's), installed on the read-only
# system partition (/system/etc/ssh/authorized_keys.operator), and sshd takes the operator's key only from there.
set -euo pipefail
IMG=${1:?image dir}; BIN=${2:?dir with velum-safetyd, velum-telemetry and vdev-velum.so}; LG=${3:?dir with bzImage and initrd.cpio.gz}
HERE=$(cd "$(dirname "$0")" && pwd)
SECPOL=${SECPOL:-no}; POLICY=${POLICY:-none}
MKQ=mkqnximage
if [ "$SECPOL" != no ]; then
  # mkqnximage has no snippet hook for sshd_config (a second entry for it loses to the stock one), but it uses a
  # tool_dir next to its own script before the SDK's. So build with a private copy whose templates change two
  # things: sshd takes the operator's key only from the system partition, never from its /data home...
  PRIV=$HOME/.cache/velum-mkqnximage; rm -rf "$PRIV"; mkdir -p "$PRIV"
  set +u; source "${QNX_SDP_ENV:-$HOME/qnx800-hv/qnxsdp-env.sh}" >/dev/null; set -u
  cp "$(command -v mkqnximage)" "$PRIV/mkqnximage"
  cp -r "$(dirname "$(dirname "$QNX_HOST")")/common/mkqnximage" "$PRIV/tool_dir"   # QNX_HOST is host/linux/x86_64
  python3 - "$PRIV/tool_dir/inputs/system.build" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
start = s.index("etc/ssh/sshd_config={"); end = s.index("\n}", start)
s = s[:end] + ("\nDenyUsers velumgate"
               "\nMatch User operator\n\tAuthorizedKeysFile /system/etc/ssh/authorized_keys.operator"
               "\n\tAuthenticationMethods publickey\n\tKbdInteractiveAuthentication no\n\tPasswordAuthentication no") + s[end:]
open(p, "w").write(s)
PY
  grep -q "Match User operator" "$PRIV/tool_dir/inputs/system.build" || { echo "sshd_config template patch failed"; exit 1; }
  # ...and mount the system partition read-only, so a root login can't rewrite that key file (the policy already
  # refuses root's remount to read-write). Nothing writes /system at run time; all state is on /data.
  sed -i 's|mount -t qnx6 -o noatime __SYS_TRUST_OPT__ __SYSTEM_PART_QNX6__ /system|mount -t qnx6 -o noatime,ro __SYS_TRUST_OPT__ __SYSTEM_PART_QNX6__ /system|' "$PRIV/tool_dir/inputs/mount_fs.sh"
  [ "$(grep -c 'noatime,ro __SYS_TRUST_OPT__ __SYSTEM_PART_QNX6__ /system' "$PRIV/tool_dir/inputs/mount_fs.sh")" = 2 ] || { echo "mount_fs.sh patch failed"; exit 1; }
  MKQ="$PRIV/mkqnximage"
fi
SEC_OPTS=(--secpol="$SECPOL")
# The operator (UID 1007) and non-root gate service user velumgate (UID 1008) both get discarded random passwords;
# sshd accepts only operator's key on /system and denies SSH logins for velumgate completely.
[ "$SECPOL" != no ] && SEC_OPTS+=(--users=root:qnxuser:user1:user2:user3:user4:user5:user6:operator/$(head -c 48 /dev/urandom | base64 | tr -dc A-Za-z0-9 | head -c 32):velumgate/$(head -c 48 /dev/urandom | base64 | tr -dc A-Za-z0-9 | head -c 32))
[ "$POLICY" != none ] && SEC_OPTS+=(--policy="$(cd "$(dirname "$POLICY")" && pwd)/$(basename "$POLICY")")
mkdir -p "$IMG"; cd "$IMG"
set +u; source "${QNX_SDP_ENV:-$HOME/qnx800-hv/qnxsdp-env.sh}" >/dev/null; set -u
# Initialise first: mkqnximage refuses a non-empty directory that isn't already an image.
[ -d local ] || "$MKQ" --type=qemu --arch=x86_64 --qvm=yes --slm=yes --data-size=64 --noprompt "${SEC_OPTS[@]}" \
    --ssh-ident="${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}" --ram=4G --cpu=2 >/dev/null
STAGE=$IMG/velum-files; mkdir -p "$STAGE"
cp "$BIN/velum-safetyd" "$BIN/velum-telemetry" "$BIN/vdev-velum.so" "$LG/bzImage" "$LG/initrd.cpio.gz" "$HERE/linux-velum.qvmconf" "$STAGE/"
if [ "$SECPOL" = no ]; then cp "$HERE/slm.custom" local/snippets/slm.custom; else cp "$HERE/slm-secpol.custom" local/snippets/slm.custom; fi
cat > local/snippets/data_files.custom <<DATA
# VELUM files, baked into the data partition (/data/velum)
[uid=0 gid=0 dperms=755 type=dir] velum
[perms=755] velum/velum-safetyd=$STAGE/velum-safetyd
[perms=755] velum/velum-telemetry=$STAGE/velum-telemetry
[perms=644] velum/bzImage=$STAGE/bzImage
[perms=644] velum/initrd.cpio.gz=$STAGE/initrd.cpio.gz
[perms=644] velum/linux-velum.qvmconf=$STAGE/linux-velum.qvmconf
DATA
OPERATOR_IDENT=${OPERATOR_IDENT:-$HOME/.ssh/velum_operator.pub}
# The vdev goes where qvm's stock vdevs live (/system/lib/dll), so qvm finds it without environment tweaks.
cat > local/snippets/system_files.custom <<SYS
# VELUM vdev
[perms=644] lib/dll/vdev-velum.so=$STAGE/vdev-velum.so
SYS
# Policy images: the operator's key lives on the read-only system partition, root-owned, and sshd reads the
# operator's key only from there (the Match block patched into the sshd_config template above), never from the
# writable /data home. The gate's binary and the guest config go on /system too, so a root login can't swap the
# program SLM relaunches as velum_gate_t.
if [ "$SECPOL" != no ]; then
  [ -f "$OPERATOR_IDENT" ] || { echo "missing operator key $OPERATOR_IDENT (ssh-keygen -t ed25519 -f ${OPERATOR_IDENT%.pub})"; exit 1; }
  cmp -s "$OPERATOR_IDENT" "${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}" && { echo "the operator key must differ from root's"; exit 1; }
  cp "$OPERATOR_IDENT" "$STAGE/authorized_keys.operator"
  cat >> local/snippets/system_files.custom <<SYS
[uid=0 gid=0 perms=444] etc/ssh/authorized_keys.operator=$STAGE/authorized_keys.operator
[uid=0 gid=0 dperms=755 type=dir] velum
[uid=0 gid=0 perms=755] velum/velum-safetyd=$STAGE/velum-safetyd
[uid=0 gid=0 perms=644] velum/linux-velum.qvmconf=$STAGE/linux-velum.qvmconf
SYS
fi
"$MKQ" --type=qemu --arch=x86_64 --qvm=yes --slm=yes --data-size=64 --build --noprompt "${SEC_OPTS[@]}" \
    --ssh-ident="${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}" --ram=4G --cpu=2
echo "built: $IMG/output/ifs.bin + $IMG/output/disk-qemu.vmdk (boot with run/run-host.sh pointed at $IMG)"
