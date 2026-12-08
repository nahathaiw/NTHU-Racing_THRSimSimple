# TH11 control stack on THRSim (2026-12-02, 2 runs per path)

Compare: my_driver set POL = 75.5 (75.53 re-run today).

## 2026-12-02_2009_stable_flag
```
params: -p stop_mode:=flag
path         runs score/100  track/40  time/40  stop/20   v_eq |stop err|  results
straight        2      49.1      39.0     10.2      0.0   7.62    12.20 m  stopped, stopped
wave            2      65.5      37.0      8.5     20.0   6.37     3.34 m  stopped, stopped
lane_change     2      47.8      38.5      9.4      0.0   7.02    14.19 m  stopped, stopped
circle          2      68.1      39.6      8.5     20.0   6.41     4.19 m  stopped, stopped
OVERALL         8      57.6
[INFO] [1796213461.652564736] [sim_ctrl]: Results written to /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2009_stable_flag/eval.json and /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2009_stable_flag/eval.png
[INFO] [sim_ctrl-2]: process has finished cleanly [pid 159868]
```

## 2026-12-02_2016_stable_profile
```
params: -p stop_mode:=profile
path         runs score/100  track/40  time/40  stop/20   v_eq |stop err|  results
straight        2      69.5      39.6      9.8     20.0   7.37     0.39 m  stopped, stopped
wave            2      65.1      37.4      7.7     20.0   5.78     0.44 m  stopped, stopped
lane_change     2      67.6      38.4      9.2     20.0   6.89     0.35 m  stopped, stopped
circle          2      67.6      39.5      8.1     20.0   6.09     0.40 m  stopped, stopped
OVERALL         8      67.4
[INFO] [1796213889.959461826] [sim_ctrl]: Results written to /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2016_stable_profile/eval.json and /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2016_stable_profile/eval.png
[INFO] [sim_ctrl-2]: process has finished cleanly [pid 160846]
```

## 2026-12-02_2018_normal_profile
```
params: -p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=12.0 -p max_accel:=24.0 -p max_decel:=6.0
path         runs score/100  track/40  time/40  stop/20   v_eq |stop err|  results
straight        2      71.7      38.9     12.8     20.0   9.58     0.93 m  stopped, stopped
wave            2      65.6      35.9      9.7     20.0   7.30     1.11 m  stopped, stopped
lane_change     2      71.1      38.1     13.0     20.0   9.77     1.12 m  stopped, stopped
circle          2      68.9      39.6      9.3     20.0   6.96     0.75 m  stopped, stopped
OVERALL         8      69.3
[INFO] [1796213994.167977911] [sim_ctrl]: Results written to /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2018_normal_profile/eval.json and /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2018_normal_profile/eval.png
[INFO] [sim_ctrl-2]: process has finished cleanly [pid 161205]
```

## 2026-12-02_2019_push_profile
```
params: -p stop_mode:=profile -p max_speed:=25.0 -p max_lateral_accel:=18.0 -p max_accel:=24.0 -p max_decel:=8.0
path         runs score/100  track/40  time/40  stop/20   v_eq |stop err|  results
straight        2      41.4      22.2     11.7      7.5   8.76     7.51 m  stopped, stopped
wave            2      62.9      32.4     10.5     20.0   7.87     1.84 m  stopped, stopped
lane_change     2      69.1      36.9     12.2     20.0   9.18     3.20 m  stopped, stopped
circle          2      72.1      38.9     13.2     20.0   9.89     1.46 m  stopped, stopped
OVERALL         8      61.4
[INFO] [1796214081.825814791] [sim_ctrl]: Results written to /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2019_push_profile/eval.json and /home/nahathai/NTHU_RACING/NTHU-Racing_THRSimSimple/_RESULTS/2026-12-02_eval-result/2026-12-02_2019_push_profile/eval.png
[INFO] [sim_ctrl-2]: process has finished cleanly [pid 161524]
```

