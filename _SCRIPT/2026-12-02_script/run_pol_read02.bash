#!/usr/bin/env bash
# 2026-12-02: live demo of set POL + TH11 speed read-ahead (speed_read_time 0.2 s) with the simulator GUI.
# POL = 75.5 (2026-11-19). POL + read 0.2 s = 75.61 headless today vs 75.42 for POL in the same session (+0.2, within
# noise; wave 74.6 vs 73.8). Needs my_driver with the `speed_read_time` parameter (2026-12-02 or later).
#
# Usage (from the repo folder, after `thr`):
#   ./_SCRIPT/2026-12-02_script/run_pol_read02.bash               # GUI: pick a path in the window and click Start
#   ./_SCRIPT/2026-12-02_script/run_pol_read02.bash eval          # GUI evaluation, 3 runs x 4 paths: click "Start evaluation"
#   ./_SCRIPT/2026-12-02_script/run_pol_read02.bash eval 1        # same, 1 run per path
#   ./_SCRIPT/2026-12-02_script/run_pol_read02.bash wave          # GUI already set to that path (straight|wave|lane_change|circle)
#   READ=0 ./_SCRIPT/2026-12-02_script/run_pol_read02.bash eval   # same script, plain POL (read-ahead off) to compare
#
# Starts my_driver, opens the simulator, stops the driver when you close the window.
# Do not run it while another driver or sweep is running (two drivers would fight over the car).
WS="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
READ="${READ:-0.2}"

set +u
source "${ROS_SETUP:-/opt/ros/humble/setup.bash}"
source "$WS/install/setup.bash"

pkill -f "lib/my_driver/driver" 2>/dev/null
trap 'pkill -INT -f "lib/my_driver/driver" 2>/dev/null' EXIT

echo ">>> starting my_driver: set POL + speed_read_time $READ s (driver log: /tmp/demo_driver.log)"
ros2 run my_driver driver --ros-args \
  -p cruise_speed:=30.0 -p lat_accel:=40.0 -p brake_decel:=5.9 -p stop_aim:=1.5 \
  -p lookahead_base:=2.9 -p lookahead_gain:=0.06 -p ld_kappa:=11.6 -p ld_err:=1.5 -p control_hz:=100.0 \
  -p predict_time:=0.10 -p steer_tau:=0.10 -p steer_rate:=1.0 -p stop_damp:=5.0 \
  -p blend_lqr:=0.3 -p lqr_r:=3.0 -p ff_time:=0.10 -p bang_brake:=true \
  -p speed_read_time:="$READ" > /tmp/demo_driver.log 2>&1 &
sleep 2

case "${1:-}" in
  eval)
    echo ">>> opening the evaluation window: click 'Start evaluation'"
    "$WS/evaluate.bash" -n "${2:-3}"
    ;;
  straight|wave|lane_change|circle)
    echo ">>> opening the simulator on '$1': click Start"
    "$WS/run_sim.bash" path_shape:="$1"
    ;;
  *)
    echo ">>> opening the simulator: choose a path and click Start"
    "$WS/run_sim.bash"
    ;;
esac
