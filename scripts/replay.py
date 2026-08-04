#!/usr/bin/env python3
"""
@file replay.py
@brief Replay rosbag data through FleetOps for dashboard visualization.

Allows testing the FleetOps dashboard with real recorded sensor data
without needing a robot or Webots.

Usage:
    # Record a session first (requires a running robot/Webots):
    ros2 run fleetops record --bag my_session

    # Replay through FleetOps dashboard:
    # Terminal 1:
    ros2 bag play my_session --loop
    # Terminal 2:
    ./build/fleetops/fleetops   # or ros2 run fleetops fleetops
    # → Open http://localhost:8080

    # Or use this script for one-shot replay with auto-exit:
    python3 scripts/replay.py my_session --speed 2.0

Resume:
  "Developed a rosbag replay pipeline for testing the full robot dashboard
   with real recorded sensor data, proving end-to-end data proficiency."
"""

import argparse
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(
        description="FleetOps — rosbag replay pipeline"
    )
    parser.add_argument(
        "bag_path",
        help="Path to rosbag directory (e.g., my_session/)"
    )
    parser.add_argument(
        "--speed", "-s",
        type=float,
        default=1.0,
        help="Replay speed multiplier (default: 1.0)"
    )
    parser.add_argument(
        "--loop", "-l",
        action="store_true",
        help="Loop playback continuously"
    )
    args = parser.parse_args()

    cmd = ["ros2", "bag", "play", args.bag_path,
           "--rate", str(args.speed)]
    if args.loop:
        cmd.append("--loop")

    print(f"Replaying {args.bag_path} at {args.speed}x speed...")
    print(f"Start FleetOps in another terminal: ros2 run fleetops fleetops")
    print(f"Then open http://localhost:8080\n")

    try:
        subprocess.run(cmd, check=True)
    except subprocess.CalledProcessError as e:
        print(f"Replay failed: {e}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\nReplay stopped.")
        sys.exit(0)


if __name__ == "__main__":
    main()
