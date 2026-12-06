#!/usr/bin/env python3
"""Drop-in ROS 2 cmd_vel bridge for VELUM's QNX Hypervisor 8.0 safety gate.

Subscribes to untrusted planner velocity proposals on `/cmd_vel_raw` (geometry_msgs/Twist, m/s),
forwards each command across the hardware-trapped MMIO boundary (`vdev-velum.so`) via
VelumGuestMMIO, and publishes:
  - `/velum/cmd_vel_safe` (geometry_msgs/Twist): the velocity QNX actually allows (m/s)
  - `/velum/refusal`      (std_msgs/String JSON): structured CBF refusal geometry (verdict,
    reason bits, binding constraint, barrier h_mm, outward normal, true cart pose & velocity)

Because safety is enforced on the QNX host across the MMIO register wall, Nav2, MoveIt, or a
VLA/LLM planner inside the Linux guest cannot bypass VELUM even if this node crashes or sends
malicious velocities (QNX fails closed via MRM after stale_ms).

Run inside a ROS 2 Linux guest under QNX Hypervisor 8.0:
    python3 guest/velum_ros2_bridge.py --base 0xc0000000
"""
import argparse
import json
import math
from typing import Any

try:
    from guest.velum_guest import (
        DEFAULT_BASE,
        REASON_SPEED,
        REASON_ZONE,
        VelumGuestMMIO,
        VelumReply,
    )
except ImportError:  # allow running directly as `python3 guest/velum_ros2_bridge.py`
    from velum_guest import (
        DEFAULT_BASE,
        REASON_SPEED,
        REASON_ZONE,
        VelumGuestMMIO,
        VelumReply,
    )


def twist_to_mm_s(linear_x_m_s: float, linear_y_m_s: float) -> tuple[int, int]:
    """Convert ROS 2 Twist linear velocities (m/s) to VELUM integer mm/s proposals."""
    if not (math.isfinite(linear_x_m_s) and math.isfinite(linear_y_m_s)):
        return (0, 0)
    return (int(round(linear_x_m_s * 1000.0)), int(round(linear_y_m_s * 1000.0)))


def reply_to_safe_m_s(reply: VelumReply) -> tuple[float, float]:
    """Convert QNX allowed velocity (mm/s) back to ROS 2 m/s."""
    return (reply.out_vx / 1000.0, reply.out_vy / 1000.0)


def reply_to_refusal_dict(reply: VelumReply) -> dict[str, Any]:
    """Serialize QNX's structured CBF feedback for downstream ROS 2 / AI planners."""
    nx, ny = reply.outward_normal
    reasons = []
    if reply.reason & REASON_SPEED:
        reasons.append("SPEED")
    if reply.reason & REASON_ZONE:
        reasons.append("ZONE")
    return {
        "count": reply.count,
        "verdict": reply.verdict_name,
        "mode": reply.mode_name,
        "reasons": reasons,
        "refused_by_zone": reply.refused_by_zone,
        "active_constraint": reply.active,
        "h_mm": reply.h_mm,
        "outward_normal": [nx, ny],
        "out_m_s": [reply.out_vx / 1000.0, reply.out_vy / 1000.0],
        "pos_m": [reply.pos_x / 1000.0, reply.pos_y / 1000.0],
        "vel_m_s": [reply.vel_x / 1000.0, reply.vel_y / 1000.0],
    }


def run_bridge_step(
    gate: VelumGuestMMIO, linear_x_m_s: float, linear_y_m_s: float
) -> tuple[tuple[float, float], dict[str, Any]]:
    """Forward one Twist proposal through vdev-velum and return (safe_m_s, refusal_dict)."""
    vx_mm, vy_mm = twist_to_mm_s(linear_x_m_s, linear_y_m_s)
    reply = gate.send(vx_mm, vy_mm)
    return reply_to_safe_m_s(reply), reply_to_refusal_dict(reply)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base", type=lambda s: int(s, 0), default=DEFAULT_BASE, help="vdev-velum MMIO base (default 0xc0000000)")
    ap.add_argument("--device", default="/dev/mem", help="MMIO device path (/dev/mem or /dev/uio0)")
    ap.add_argument("--in-topic", default="/cmd_vel_raw", help="Untrusted planner Twist topic")
    ap.add_argument("--out-topic", default="/velum/cmd_vel_safe", help="QNX-allowed Twist topic")
    ap.add_argument("--refusal-topic", default="/velum/refusal", help="Structured JSON refusal geometry topic")
    args = ap.parse_args()

    try:
        import rclpy
        from rclpy.node import Node
        from geometry_msgs.msg import Twist
        from std_msgs.msg import String
    except ImportError as exc:
        raise SystemExit(
            "ROS 2 Python packages (rclpy, geometry_msgs, std_msgs) are not installed in this environment.\n"
            "Run this script inside a ROS 2 Linux guest under QNX Hypervisor 8.0, or import "
            "run_bridge_step() / VelumGuestMMIO directly for non-ROS Python planners."
        ) from exc

    rclpy.init()
    gate = VelumGuestMMIO(base=args.base, device=args.device).open()

    class VelumBridgeNode(Node):
        def __init__(self) -> None:
            super().__init__("velum_ros2_bridge")
            self._pub_safe = self.create_publisher(Twist, args.out_topic, 10)
            self._pub_ref = self.create_publisher(String, args.refusal_topic, 10)
            self.create_subscription(Twist, args.in_topic, self._on_twist, 10)
            self.get_logger().info(
                f"VELUM ROS 2 bridge active: {args.in_topic} -> vdev 0x{args.base:x} -> {args.out_topic}"
            )

        def _on_twist(self, msg: Twist) -> None:
            (sx, sy), info = run_bridge_step(gate, msg.linear.x, msg.linear.y)
            safe = Twist()
            safe.linear.x = sx
            safe.linear.y = sy
            self._pub_safe.publish(safe)
            ref = String()
            ref.data = json.dumps(info)
            self._pub_ref.publish(ref)

    node = VelumBridgeNode()
    try:
        rclpy.spin(node)
    finally:
        node.destroy_node()
        gate.close()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
