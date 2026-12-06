#!/bin/bash
# Run the QNX hypervisor host image under QEMU/KVM with user-mode networking (ssh on localhost:2222).
# Optional argument: the mkqnximage directory to boot (default ~/vm/host; the boot-to-demo image is ~/vm/demo).
cd "${1:-$HOME/vm/host}"
exec qemu-system-x86_64 -pidfile output/qemu.pid -nographic -serial file:$HOME/vmlogs/host-console.log -monitor none \
  -m 4G -smp 2 -enable-kvm -cpu "${QEMU_CPU:-host}" \
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -kernel output/ifs.bin $(cat output/build/qemu_options 2>/dev/null)
