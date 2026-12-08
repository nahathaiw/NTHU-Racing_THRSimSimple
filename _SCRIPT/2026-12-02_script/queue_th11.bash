#!/usr/bin/env bash
# Waits for the running TH11 tests, then runs the "normal" and "push" presets and writes one summary file.
WS="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"; cd "$WS"
while pgrep -f "eval_th11.bash (stable)" >/dev/null; do sleep 10; done
S=_SCRIPT/2026-12-02_script/eval_th11.bash
$S normal_profile 2 -p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=12.0 -p max_accel:=24.0 -p max_decel:=6.0
$S push_profile   2 -p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=18.0 -p max_accel:=24.0 -p max_decel:=8.0
R=_RESULTS/2026-12-02_eval-result; F=$R/SUMMARY.md
{ echo "# TH11 control stack on THRSim (2026-12-02, 2 runs per path)"; echo
  echo "Compare: my_driver set POL = 75.5 (75.53 re-run today)."; echo
  for d in $(ls -d $R/*/ | sort); do echo "## $(basename $d)"; echo '```'; cat $d/params.txt; cat $d/summary.txt; echo '```'; echo; done
} > "$F"
echo "summary written to $F"
