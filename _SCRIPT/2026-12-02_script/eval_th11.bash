#!/usr/bin/env bash
# 2026-12-02: evaluate the TH11 control stack (th11_driver) on THRSim, headless.
# Usage: eval_th11.bash NAME RUNS [ros params...]   e.g. eval_th11.bash stable_flag 2 -p stop_mode:=flag
set -u
WS="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NAME=$1; RUNS=$2; shift 2
OUT="$WS/_RESULTS/2026-12-02_eval-result/$(date +%Y-%m-%d_%H%M)_$NAME"
mkdir -p "$OUT"
set +u; source "${ROS_SETUP:-/opt/ros/humble/setup.bash}"; source "$WS/install/setup.bash"; set -u
export ROS_DOMAIN_ID=${ROS_DOMAIN_ID:-61}
echo "params: $*" > "$OUT/params.txt"
ros2 run th11_driver driver --ros-args "$@" > "$OUT/driver.log" 2>&1 &
DRV=$!
sleep 2
"$WS/evaluate.bash" --headless -n "$RUNS" -o "$OUT/eval.json" > "$OUT/sim.log" 2>&1
pkill -TERM -P $DRV 2>/dev/null; kill -TERM $DRV 2>/dev/null; wait $DRV 2>/dev/null
grep -A7 "path         runs" "$OUT/sim.log" | sed 's/^\[sim_ctrl-2\] //' | tee "$OUT/summary.txt"
