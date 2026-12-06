#!/usr/bin/env python3
"""Python client for VELUM's QNX Hypervisor 8.0 MMIO virtual device (vdev-velum.so).

Speaks the exact 32-bit register map defined in velum_guest.h and vdev-velum.c so any
Linux-guest planner (Python, PyTorch/ONNX, VLA, or ROS 2) can send velocity proposals across
the hardware-trapped MMIO boundary and receive QNX's allowed command + refusal geometry.

Usage inside a QNX Hypervisor Linux guest:
    from guest.velum_guest import VelumGuestMMIO
    with VelumGuestMMIO(base=0xc0000000) as gate:
        reply = gate.send(150, 0)
        print(reply.verdict_name, reply.out_vx, reply.out_vy, reply.h_mm)
"""
from dataclasses import dataclass
import mmap
import os
import struct
from typing import Optional

# Exact byte offsets from velum_guest.h / vdev-velum.c
REG_CMD_VX = 0x00
REG_CMD_VY = 0x04
REG_COMMIT = 0x08
REG_MAGIC = 0x10
REG_COUNT = 0x14
REG_VERDICT = 0x18
REG_ACTIVE = 0x1C
REG_OUT_VX = 0x20
REG_OUT_VY = 0x24
REG_H_MM = 0x28
REG_GRAD_X = 0x2C
REG_GRAD_Y = 0x30
REG_POS_X = 0x34
REG_POS_Y = 0x38
REG_VEL_X = 0x3C
REG_VEL_Y = 0x40
REG_MODE = 0x44
REG_REASON = 0x48

PAGE_SIZE = 0x1000
MAGIC_VALUE = 0x56454C55  # "VELU"
DEFAULT_BASE = 0xC0000000

VERDICT_NAMES = {
    0: "PASS",
    1: "PROJECTED",
    2: "GATE_DOWN",
    3: "HOLD",
    4: "DISARMED",
}
MODE_NAMES = {
    0: "TRACK",
    1: "MRM",
    2: "DISARMED",
}
REASON_SPEED = 1
REASON_ZONE = 2


@dataclass(frozen=True)
class VelumReply:
    """Latched reply read atomically from vdev-velum registers after COMMIT."""

    count: int
    verdict: int
    active: int
    out_vx: int
    out_vy: int
    h_mm: int
    grad_x: int
    grad_y: int
    pos_x: int
    pos_y: int
    vel_x: int
    vel_y: int
    mode: int
    reason: int

    @property
    def verdict_name(self) -> str:
        return VERDICT_NAMES.get(self.verdict, "?")

    @property
    def mode_name(self) -> str:
        return MODE_NAMES.get(self.mode, "?")

    @property
    def refused_by_zone(self) -> bool:
        return bool(self.reason & REASON_ZONE) and self.active >= 0

    @property
    def outward_normal(self) -> tuple[float, float]:
        return (self.grad_x / 1000.0, self.grad_y / 1000.0)


def _clamp_i32(val: int) -> int:
    ival = int(val)
    if ival < -2147483648 or ival > 2147483647:
        raise ValueError(f"velocity {ival} out of int32 range")
    return ival


class VelumGuestMMIO:
    """Maps the vdev-velum MMIO page via /dev/mem (or a UIO device / test file)."""

    def __init__(
        self,
        base: Optional[int] = None,
        device: str = "/dev/mem",
        offset: Optional[int] = None,
        on_commit=None,
    ):
        if base is None:
            env_base = os.environ.get("VELUM_BASE")
            base = int(env_base, 0) if env_base else DEFAULT_BASE
        self.base = base
        self.device = device
        self._offset = base if offset is None else offset
        self._on_commit = on_commit
        self._fd: Optional[int] = None
        self._mm: Optional[mmap.mmap] = None

    def open(self) -> "VelumGuestMMIO":
        flags = os.O_RDWR | getattr(os, "O_SYNC", 0)
        self._fd = os.open(self.device, flags)
        try:
            self._mm = mmap.mmap(
                self._fd,
                PAGE_SIZE,
                flags=mmap.MAP_SHARED,
                prot=mmap.PROT_READ | mmap.PROT_WRITE,
                offset=self._offset,
            )
            magic = self._read_u32(REG_MAGIC)
            if magic != MAGIC_VALUE:
                raise RuntimeError(
                    f"no vdev-velum at {self.device} offset 0x{self._offset:x} "
                    f"(got magic 0x{magic:08x}, expected 0x{MAGIC_VALUE:08x})"
                )
        except Exception:
            self.close()
            raise
        return self

    def close(self) -> None:
        if self._mm is not None:
            self._mm.close()
            self._mm = None
        if self._fd is not None:
            os.close(self._fd)
            self._fd = None

    def __enter__(self) -> "VelumGuestMMIO":
        return self.open()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def _require_open(self) -> mmap.mmap:
        if self._mm is None:
            raise RuntimeError("VelumGuestMMIO is not open")
        return self._mm

    def _write_i32(self, off: int, val: int) -> None:
        mm = self._require_open()
        mm[off : off + 4] = struct.pack("<i", _clamp_i32(val))

    def _write_u32(self, off: int, val: int) -> None:
        mm = self._require_open()
        mm[off : off + 4] = struct.pack("<I", val & 0xFFFFFFFF)

    def _read_u32(self, off: int) -> int:
        mm = self._require_open()
        return struct.unpack("<I", mm[off : off + 4])[0]

    def _read_i32(self, off: int) -> int:
        mm = self._require_open()
        return struct.unpack("<i", mm[off : off + 4])[0]

    def send(self, vx_mm_s: int, vy_mm_s: int) -> VelumReply:
        """Stage CMD_VX/CMD_VY, trap via COMMIT, and read back the latched reply."""
        self._write_i32(REG_CMD_VX, vx_mm_s)
        self._write_i32(REG_CMD_VY, vy_mm_s)
        self._write_u32(REG_COMMIT, 1)
        if self._on_commit is not None:
            self._on_commit(self._require_open())
        return VelumReply(
            count=self._read_u32(REG_COUNT),
            verdict=self._read_u32(REG_VERDICT),
            active=self._read_i32(REG_ACTIVE),
            out_vx=self._read_i32(REG_OUT_VX),
            out_vy=self._read_i32(REG_OUT_VY),
            h_mm=self._read_i32(REG_H_MM),
            grad_x=self._read_i32(REG_GRAD_X),
            grad_y=self._read_i32(REG_GRAD_Y),
            pos_x=self._read_i32(REG_POS_X),
            pos_y=self._read_i32(REG_POS_Y),
            vel_x=self._read_i32(REG_VEL_X),
            vel_y=self._read_i32(REG_VEL_Y),
            mode=self._read_u32(REG_MODE),
            reason=self._read_u32(REG_REASON),
        )
