#!/usr/bin/env bash
# 2026-12-02: evaluate my_driver set POL (+ extra params) headless. Usage: eval_pol.bash NAME RUNS [extra -p ...]
set -u
WS="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NAME=$1; RUNS=$2; shift 2
OUT="$WS/_RESULTS/2026-12-02_eval-result/$(date +%Y-%m-%d_%H%M)_$NAME"; mkdir -p "$OUT"
set +u; source "${ROS_SETUP:-/opt/ros/humble/setup.bash}"; source "$WS/install/setup.bash"; set -u
export ROS_DOMAIN_ID=${ROS_DOMAIN_ID:-62}
POL=(-p cruise_speed:=30.0 -p lat_accel:=40.0 -p brake_decel:=5.9 -p stop_aim:=1.5
  -p lookahead_base:=2.9 -p lookahead_gain:=0.06 -p ld_kappa:=11.6 -p ld_err:=1.5 -p control_hz:=100.0
  -p predict_time:=0.10 -p steer_tau:=0.10 -p steer_rate:=1.0 -p stop_damp:=5.0
  -p blend_lqr:=0.3 -p lqr_r:=3.0 -p ff_time:=0.10 -p bang_brake:=true)
echo "POL + $*" > "$OUT/params.txt"
ros2 run my_driver driver --ros-args "${POL[@]}" "$@" > "$OUT/driver.log" 2>&1 &
DRV=$!; sleep 2
"$WS/evaluate.bash" --headless -n "$RUNS" -o "$OUT/eval.json" > "$OUT/sim.log" 2>&1
pkill -TERM -P $DRV 2>/dev/null; kill -TERM $DRV 2>/dev/null; wait $DRV 2>/dev/null
grep -A7 "path         runs" "$OUT/sim.log" | sed 's/^\[sim_ctrl-2\] //' | tee "$OUT/summary.txt"
