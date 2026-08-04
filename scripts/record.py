"""
@file record.py
@brief ROS2 bag recording helper for FleetOps

Records all FleetOps-related ROS2 topics to a bag file.

Usage:
    # Record to default directory (fleetops_<timestamp>)
    ros2 run fleetops record

    # Record to custom directory
    ros2 run fleetops record --bag my_demo_session

    # Record with compression
    ros2 run fleetops record --compress

Requires: rosbag2 (already installed in ROS2 Jazzy)
"""

import argparse
import subprocess
import sys
from datetime import datetime


def main():
    parser = argparse.ArgumentParser(
        description="FleetOps — ROS2 bag recording helper"
    )
    parser.add_argument(
        "--bag", "-b",
        default=f"fleetops_{datetime.now().strftime('%Y%m%d_%H%M%S')}",
        help="Output bag directory name"
    )
    parser.add_argument(
        "--compress", "-c",
        action="store_true",
        help="Enable ZSTD compression"
    )
    parser.add_argument(
        "--duration", "-d",
        type=int,
        default=0,
        help="Recording duration in seconds (0 = unlimited)"
    )
    args = parser.parse_args()

    # Build ros2 bag record command
    cmd = [
        "ros2", "bag", "record",
        "-o", args.bag,
        # FleetOps topics
        "/odom",
        "/scan",
        "/battery",
        "/cmd_vel",
        "/goal_pose",
    ]

    if args.compress:
        cmd.extend(["--compression-mode", "file",
                    "--compression-format", "zstd"])
    if args.duration > 0:
        cmd.extend(["--duration", str(args.duration)])

    topics_str = ", ".join(cmd[4:])
    print(f"╔══════════════════════════════════════════╗")
    print(f"║  FleetOps — ROS2 Bag Recording          ║")
    print(f"║  Topics: {topics_str:<30}║")
    print(f"║  Output: {args.bag:<33}║")
    if args.compress:
        print(f"║  Compression: ZSTD                      ║")
    print(f"╚══════════════════════════════════════════╝")
    print()
    print(f"Recording... Press Ctrl+C to stop.\n")

    try:
        subprocess.run(cmd, check=True)
    except subprocess.CalledProcessError as e:
        print(f"Record failed: {e}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\nRecording stopped.")
        sys.exit(0)


if __name__ == "__main__":
    main()
