#!/usr/bin/env bash
# 2026-12-02: which my_driver (POL) ideas improve the TH11 control stack? 3 runs per path each.
WS="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"; cd "$WS"
S=_SCRIPT/2026-12-02_script/eval_th11.bash
NORMAL="-p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=12.0 -p max_accel:=24.0 -p max_decel:=6.0"
PUSH6="-p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=18.0 -p max_accel:=24.0 -p max_decel:=6.0"
$S i0_normal_baseline   3 $NORMAL
$S i1_normal_ldmax10    3 $NORMAL -p lookahead_dist_max:=10.0
$S i2_normal_pol_ld     3 $NORMAL -p ld_mode:=pol
$S i3_normal_lag_pred   3 $NORMAL -p pred_mode:=lag -p predict_time_s:=0.10
$S i4_normal_pol_both   3 $NORMAL -p ld_mode:=pol -p pred_mode:=lag -p predict_time_s:=0.10
$S i5_push_brake6       3 $PUSH6
$S i6_push_brake6_pol   3 $PUSH6 -p ld_mode:=pol -p pred_mode:=lag -p predict_time_s:=0.10
echo ALL DONE
