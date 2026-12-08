// my_driver: pure-pursuit steering + curvature/braking speed profile.
//
// Idea in 4 lines:
//   1. Find where the car is along the path (arc length s), moving forward only.
//   2. Steer toward a point `lookahead` metres further along the path (pure pursuit).
//   3. Speed limit at every upcoming node: v^2 <= lat_accel / curvature, and
//      v^2 <= 2 * brake_decel * distance_to_finish.  Command the smallest limit.
//   4. At the finish command 0; the 5 m free stop zone lets us aim slightly past it.
//   5. (2026-11-19) Prediction: the car reacts about 0.15 s late, so steer from where the car WILL be.
//      A small bicycle model steps the pose forward `predict_time` s, with the wheel following the last
//      command with a delay (time constant `steer_tau`, at most `steer_rate` rad/s). predict_time 0 = off.
//   6. (2026-11-19) Steering modes from 2025-2026 papers (param steer_mode):
//      pp          pure pursuit (default), optional curvature feed-forward blend (ff_gain, Kapania & Gerdes 2015)
//      stanley     Stanley at the front axle: delta = psi + atan(K e / (K_prot + v))      (DLR 2026 eq. 3.4, Hoffmann 2007)
//                  with stanley_pred_steps > 0: predictive Stanley, weighted sum over a horizon (DLR 2026 eq. 3.12-3.14)
//      stanley_ff  rear-axle Stanley + feed-forward atan(L kappa) at v*ff_time ahead      (DLR 2026 enhanced Stanley)
//      lqr         kinematic MPC without constraints (= infinite-horizon LQR) on the path-error model with the
//                  steering lag as a state, + curvature feed-forward      (idea of MAP2 / LPV-MPC / FS Driverless 2026)
//                  state x = [e, psi_e, steer - steer_ff];  e' = v psi_e;  psi_e' = v/L (steer - steer_ff);
//                  steer' = (u - steer)/tau.  u = steer_ff(ahead) - K x,  K from the discrete Riccati equation.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/empty.hpp"
#include "thr_sim_msgs/msg/ref_path.hpp"
#include "thr_sim_msgs/msg/veh_ctrl.hpp"
#include "thr_sim_msgs/msg/veh_state.hpp"

using namespace std::chrono_literals;
using thr_sim_msgs::msg::RefPath;
using thr_sim_msgs::msg::VehCtrl;
using thr_sim_msgs::msg::VehState;

namespace
{
double wrap(double a) {return std::atan2(std::sin(a), std::cos(a));}

struct Pt
{
  double x, y;
};

struct Pose
{
  double x, y, yaw;
};

struct Location
{
  size_t index;  // nearest node (used to advance progress)
  double s;      // arc length of the car's projection on the path [m]
};
}  // namespace

class Driver : public rclcpp::Node
{
public:
  Driver()
  : Node("my_driver")
  {
    // All tuning values are ROS parameters: change with --ros-args -p name:=value
    cruise_ = declare_parameter("cruise_speed", 12.0);       // top speed [m/s]
    a_lat_ = declare_parameter("lat_accel", 3.0);            // allowed v^2*kappa [m/s^2]
    brake_ = declare_parameter("brake_decel", 3.5);          // planned braking [m/s^2]
    stop_aim_ = declare_parameter("stop_aim", 1.5);          // plan to stop this far PAST finish [m]
    speed_read_time_ = declare_parameter("speed_read_time", 0.0);  // read speed limits this far ahead [s], 0 = off
    // 2026-12-02 full MPC (steer_mode mpc, or blend_mpc > 0 with pp). All off by default.
    blend_mpc_ = declare_parameter("blend_mpc", 0.0);
    mpc_n_ = declare_parameter("mpc_n", 20);                 // horizon steps
    mpc_dt_ = declare_parameter("mpc_dt", 0.05);             // step [s] (horizon = n * dt)
    mpc_qe_ = declare_parameter("mpc_q_e", 1.0);             // weight on sideways error^2
    mpc_qpsi_ = declare_parameter("mpc_q_psi", 1.0);         // weight on heading error^2
    mpc_qterm_ = declare_parameter("mpc_q_term", 5.0);       // multiplier on the last step's state cost
    mpc_r_ = declare_parameter("mpc_r", 3.0);                // weight on (u - feed-forward)^2
    mpc_rd_ = declare_parameter("mpc_r_d", 1.0);             // weight on steering change between steps
    mpc_rate_con_ = declare_parameter("mpc_rate_con", true); // constrain the wheel's turn rate
    mpc_iters_ = declare_parameter("mpc_iters", 150);        // ADMM iterations per solve
    mpc_rho_ = declare_parameter("mpc_rho", 1.0);            // ADMM step
    ld_base_ = declare_parameter("lookahead_base", 2.5);     // [m]
    ld_gain_ = declare_parameter("lookahead_gain", 0.4);     // extra lookahead per m/s [s]
    wheelbase_ = declare_parameter("wheelbase", 2.5);        // [m]
    max_steer_ = declare_parameter("max_steer", 0.6);        // [rad]
    predict_ = declare_parameter("predict_time", 0.0);       // look this far into the future [s], 0 = off
    steer_tau_ = declare_parameter("steer_tau", 0.10);       // wheel follows the command with this lag [s]
    steer_rate_ = declare_parameter("steer_rate", 1.0);      // wheel turns at most this fast [rad/s]
    use_age_ = declare_parameter("predict_add_age", true);   // also cover the age of the pose message
    steer_pi_ = declare_parameter("steer_model", std::string("lag")) == "pi";  // lag | pi (the sim's real PI loop)
    st_kp_ = declare_parameter("steer_kp", 4.0);             // sim.yaml steer loop (zeta 0.28, wn 7.1 rad/s)
    st_ki_ = declare_parameter("steer_ki", 50.0);
    stop_damp_ = declare_parameter("stop_damp", 0.0);        // after the finish: cancel backward roll, 0 = off
    mode_ = declare_parameter("steer_mode", std::string("pp"));  // pp | stanley | stanley_ff
    st_k_ = declare_parameter("stanley_k", 2.0);             // gain on the sideways error [1/s]
    st_soft_ = declare_parameter("stanley_soft", 1.0);       // K_prot: keeps the gain finite at low speed [m/s]
    st_yaw_ = declare_parameter("stanley_yaw_damp", 0.0);    // yaw-rate damping gain (Hoffmann 2007), 0 = off
    st_n_ = declare_parameter("stanley_pred_steps", 0);      // predictive Stanley horizon steps, 0 = plain Stanley
    st_dt_ = declare_parameter("stanley_pred_dt", 0.05);     // [s] per predicted step
    st_decay_ = declare_parameter("stanley_pred_decay", 0.7);  // weight of step k = decay^k (then normalised)
    ff_time_ = declare_parameter("ff_time", 0.10);           // feed-forward point = v * ff_time ahead [s]
    ff_gain_ = declare_parameter("ff_gain", 0.0);            // pp only: blend of feed-forward steering, 0 = off
    lqr_qe_ = declare_parameter("lqr_q_e", 1.0);             // cost on sideways error [1/m^2]
    lqr_qpsi_ = declare_parameter("lqr_q_psi", 1.0);         // cost on heading error [1/rad^2]
    lqr_r_ = declare_parameter("lqr_r", 1.0);                // cost on steering command [1/rad^2]
    lqr_dt_ = declare_parameter("lqr_dt", 0.05);             // model step [s] (= control period)
    blend_lqr_ = declare_parameter("blend_lqr", 0.0);        // pp only: share of LQR steering mixed in, 0 = off
    bang_ = declare_parameter("bang_brake", false);          // brake to the finish at FULL decel (command 0) at the last moment
    bang_decel_ = declare_parameter("bang_decel", 6.0);      // decel used to find the brake point [m/s^2] (car limit 6)
    bang_lead_ = declare_parameter("bang_lead", 0.0);        // extra brake distance per m/s, on top of one period [s]
    bang_neg_ = declare_parameter("bang_cmd", -30.0);        // command while braking: very negative = full decel at once
    bang_release_ = declare_parameter("bang_release", 1.0);  // below this speed command 0 (do not reverse) [m/s]
    // C8 (2026-11-19) learning from past runs = iterative learning control (ILC; FS Driverless 2026 / MAP2 idea of
    // learning the model error). The paths are the same every run, only the noise is random, so the repeatable
    // part of the sideways error can be learned: after each run, corr(s) -= ilc_gain * error(s + ilc_lead).
    ilc_gain_ = declare_parameter("ilc_gain", 0.0);          // learning rate [rad/m], 0 = do not learn
    ilc_apply_ = declare_parameter("ilc_apply", false);      // add the learned correction to the steering
    ilc_lead_ = declare_parameter("ilc_lead", 1.5);          // correction at s fixes the error this far later [m]
    ilc_smooth_ = declare_parameter("ilc_smooth", 2);        // moving-average half width [bins] (Q-filter)
    ilc_max_ = declare_parameter("ilc_max", 0.1);            // largest correction [rad]
    ilc_file_ = declare_parameter("ilc_file", std::string(""));  // load at start / save after each run, "" = memory only
    // C9 (2026-11-19) adaptive lookahead policy (RA-L 2026 RL-tuned lookahead, here tuned by policy search):
    //   ld = (base + gain v) / (1 + ld_kappa |kappa ahead|) - ld_err |e|,  at least ld_min.   0, 0 = plain.
    ld_kappa_ = declare_parameter("ld_kappa", 0.0);          // shorten the lookahead in curves [m]
    ld_err_ = declare_parameter("ld_err", 0.0);              // shorten the lookahead when off the path [m/m]
    ld_min_ = declare_parameter("ld_min", 1.5);              // [m]
    if (!ilc_file_.empty()) {ilc_load();}
    // 2026-11-23 full chain: the path is re-planned from cones (FSGPathPlan) several times per second, remap /path.
    replan_ = declare_parameter("replan", false);
    sight_ = declare_parameter("sight_dist", 0.0);   // sensing distance [m]: speed <= sqrt(2 bang_decel sight), 0 = off

    // /path is latched: transient-local so we still get it if we start late.
    auto path_qos = rclcpp::QoS(1).reliable().transient_local();
    path_sub_ = create_subscription<RefPath>(
      "/path", path_qos, [this](const RefPath & m) {on_path(m);});
    state_sub_ = create_subscription<VehState>(
      "/veh_state", 10, [this](const VehState & m) {state_ = m;});
    actual_sub_ = create_subscription<VehCtrl>(
      "/veh_actual", 10, [this](const VehCtrl & m) {
        v_actual_ = m.velocity;
        steer_actual_ = m.steer;
      });
    reset_sub_ = create_subscription<std_msgs::msg::Empty>(
      "/reset", 10, [this](const std_msgs::msg::Empty &) {on_reset();});
    publisher_ = create_publisher<VehCtrl>("/veh_ctrl", 10);
    const double hz = declare_parameter("control_hz", 20.0);   // control rate; 100 makes bang braking precise
    period_ = 1.0 / std::max(1.0, hz);
    timer_ = create_wall_timer(std::chrono::duration<double>(period_), [this]() {control();});  // always running
  }

private:
  // ---------------------------------------------------------------- callbacks
  void on_path(const RefPath & msg)
  {
    if (!replan_) {ilc_end_run();}
    pts_.clear();
    s_.clear();
    kappa_.clear();
    kappa_s_.clear();
    progress_ = 0;
    if (!replan_) {braking_ = false;}   // re-planned path (10 Hz): keep braking once started; /reset still clears it
    finish_ = msg.finish_index;
    if (msg.nodes.size() < 2 || finish_ >= msg.nodes.size()) {
      return;  // empty/invalid path = no task -> control() commands zero
    }
    for (const auto & p : msg.nodes) {
      pts_.push_back({p.x, p.y});
    }
    // cumulative arc length
    s_.assign(pts_.size(), 0.0);
    for (size_t i = 1; i < pts_.size(); ++i) {
      s_[i] = s_[i - 1] + std::hypot(pts_[i].x - pts_[i - 1].x, pts_[i].y - pts_[i - 1].y);
    }
    // curvature at each node from the heading change over +/- k nodes
    const size_t n = pts_.size(), k = 2;
    kappa_.assign(n, 0.0);
    kappa_s_.assign(n, 0.0);   // signed: + = path turns left
    for (size_t i = k; i + k < n; ++i) {
      const double h1 = std::atan2(pts_[i].y - pts_[i - k].y, pts_[i].x - pts_[i - k].x);
      const double h2 = std::atan2(pts_[i + k].y - pts_[i].y, pts_[i + k].x - pts_[i].x);
      const double ds = 0.5 * (s_[i + k] - s_[i - k]);
      kappa_s_[i] = ds > 1e-6 ? wrap(h2 - h1) / ds : 0.0;
      kappa_[i] = std::fabs(kappa_s_[i]);
    }
    for (size_t i = 0; i < std::min(k, n); ++i) {  // copy to the ends
      kappa_[i] = kappa_[std::min(k, n - 1)];
      kappa_[n - 1 - i] = kappa_[n - 1 - std::min(k, n - 1)];
      kappa_s_[i] = kappa_s_[std::min(k, n - 1)];
      kappa_s_[n - 1 - i] = kappa_s_[n - 1 - std::min(k, n - 1)];
    }
    // path key for the learned table: same shape -> same key
    char key[96];
    std::snprintf(key, sizeof(key), "%zu_%zu_%.1f_%.1f", n, finish_, pts_.back().x, pts_.back().y);
    ilc_key_ = key;
  }

  // ---------------------------------------------------------------- C8 learning from past runs (ILC)
  static constexpr double kBin = 0.5;   // [m] one table cell
  bool ilc_on() const {return ilc_gain_ > 0.0 || ilc_apply_;}

  void ilc_end_run()   // called when a run ends (reset / new path): learn from the error of the run that just ended
  {
    if (!ilc_on() || ilc_key_.empty()) {return;}
    size_t seen = 0;
    for (int c : ilc_cnt_) {seen += c > 0;}
    if (ilc_gain_ > 0.0 && seen > 20) {
      auto & corr = ilc_[ilc_key_];
      corr.resize(ilc_sum_.size(), 0.0);
      const int lead = static_cast<int>(std::lround(ilc_lead_ / kBin));
      std::vector<double> next = corr;
      for (size_t b = 0; b < corr.size(); ++b) {
        const size_t j = b + lead;
        if (j < ilc_cnt_.size() && ilc_cnt_[j] > 0) {next[b] -= ilc_gain_ * ilc_sum_[j] / ilc_cnt_[j];}
      }
      const int w = ilc_smooth_;
      for (size_t b = 0; b < corr.size(); ++b) {   // Q-filter: smooth so noise does not get learned in
        double s = 0.0;
        int c = 0;
        for (int d = -w; d <= w; ++d) {
          const long k = static_cast<long>(b) + d;
          if (k >= 0 && k < static_cast<long>(next.size())) {s += next[k]; ++c;}
        }
        corr[b] = std::clamp(s / c, -ilc_max_, ilc_max_);
      }
      if (!ilc_file_.empty()) {ilc_save();}
      RCLCPP_INFO(get_logger(), "ILC: learned from run on %s (%zu cells)", ilc_key_.c_str(), seen);
    }
    std::fill(ilc_sum_.begin(), ilc_sum_.end(), 0.0);
    std::fill(ilc_cnt_.begin(), ilc_cnt_.end(), 0);
  }

  void ilc_record(double s, double e)
  {
    if (s < 0.0) {return;}
    const size_t b = static_cast<size_t>(s / kBin);
    if (b >= ilc_sum_.size()) {ilc_sum_.resize(b + 1, 0.0); ilc_cnt_.resize(b + 1, 0);}
    ilc_sum_[b] += e;
    ilc_cnt_[b] += 1;
  }

  double ilc_corr(double s) const
  {
    const auto it = ilc_.find(ilc_key_);
    if (it == ilc_.end() || s < 0.0) {return 0.0;}
    const size_t b = static_cast<size_t>(s / kBin);
    return b < it->second.size() ? it->second[b] : 0.0;
  }

  void ilc_save() const
  {
    FILE * f = std::fopen(ilc_file_.c_str(), "w");
    if (!f) {return;}
    for (const auto & [k, v] : ilc_) {
      std::fprintf(f, "%s %zu", k.c_str(), v.size());
      for (double x : v) {std::fprintf(f, " %.5f", x);}
      std::fprintf(f, "\n");
    }
    std::fclose(f);
  }

  void ilc_load()
  {
    FILE * f = std::fopen(ilc_file_.c_str(), "r");
    if (!f) {return;}
    char key[96];
    size_t n = 0;
    while (std::fscanf(f, "%95s %zu", key, &n) == 2) {
      std::vector<double> v(n);
      for (auto & x : v) {if (std::fscanf(f, "%lf", &x) != 1) {x = 0.0;}}
      ilc_[key] = v;
    }
    std::fclose(f);
    RCLCPP_INFO(get_logger(), "ILC: loaded %zu path tables from %s", ilc_.size(), ilc_file_.c_str());
  }

  // signed sideways error of point (x, y) from the path, + = left of the path
  double side_error(double x, double y, const Location & l) const
  {
    const size_t from = l.index > 0 ? l.index - 1 : 0;
    const Pt q = point_at(l.s, from);
    const double head = heading_at(l.s, from);
    return std::cos(head) * (y - q.y) - std::sin(head) * (x - q.x);
  }

  void on_reset()
  {
    // Forget progress and feedback, KEEP the path (/path and /reset can arrive in any order).
    ilc_end_run();
    state_.reset();
    v_actual_ = 0.0;
    steer_actual_ = 0.0;
    last_steer_ = 0.0;
    braking_ = false;
    pi_int_ = 0.0;
    progress_ = 0;
  }

  // ------------------------------------------------------------- prediction
  // Kinematic bicycle model (same as the simulator), stepped forward `horizon` seconds.
  // The wheel starts at its ACTUAL angle and moves toward the last command with a delay.
  // Move pose p (wheel angle st) forward `horizon` s at speed v while the wheel moves toward `target`.
  void roll(Pose & p, double & st, double target, double v, double horizon) const
  {
    const double dt = 0.005;
    double integ = pi_int_;   // copy of the estimated PI integral state
    for (double t = 0.0; t < horizon - 1e-9; t += dt) {
      const double h = std::min(dt, horizon - t);
      if (steer_pi_) {        // same law as the simulator: rate = clamp(kp e + ki int e), anti-windup
        const double e = target - st;
        const double ni = integ + e * h;
        const double u = st_kp_ * e + st_ki_ * ni;
        const double rate = std::clamp(u, -steer_rate_, steer_rate_);
        if (rate == u) {integ = ni;}
        st += rate * h;
      } else {
        const double want = steer_tau_ > 1e-6 ? (target - st) * h / steer_tau_ : target - st;
        st += std::clamp(want, -steer_rate_ * h, steer_rate_ * h);
      }
      p.x += v * std::cos(p.yaw) * h;
      p.y += v * std::sin(p.yaw) * h;
      p.yaw = wrap(p.yaw + v / wheelbase_ * std::tan(st) * h);
    }
  }

  Pose predict(double horizon, double * st_out = nullptr) const
  {
    Pose p{state_->x, state_->y, state_->yaw};
    double st = steer_actual_;
    roll(p, st, last_steer_, v_actual_, horizon);
    if (st_out) {*st_out = st;}
    return p;
  }

  // LQR gain for x = [e, psi_e, steer_dev], discrete model at speed v (Euler, step lqr_dt), steering lag steer_tau.
  void lqr_gain(double v, double K[3]) const
  {
    const double dt = lqr_dt_, tau = std::max(steer_tau_, 1e-3), L = wheelbase_;
    const double A[3][3] = {{1.0, v * dt, 0.0}, {0.0, 1.0, v / L * dt}, {0.0, 0.0, 1.0 - dt / tau}};
    const double B[3] = {0.0, 0.0, dt / tau};
    double P[3][3] = {{lqr_qe_, 0, 0}, {0, lqr_qpsi_, 0}, {0, 0, 0}};
    for (int it = 0; it < 300; ++it) {   // value iteration of the Riccati equation
      double PA[3][3] = {}, PB[3] = {};
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
          for (int k = 0; k < 3; ++k) {PA[i][j] += P[i][k] * A[k][j];}
          PB[i] += P[i][j] * B[j];
        }
      }
      double BPB = 0.0, BPA[3] = {};
      for (int i = 0; i < 3; ++i) {
        BPB += B[i] * PB[i];
        for (int j = 0; j < 3; ++j) {BPA[j] += B[i] * PA[i][j];}
      }
      const double inv = 1.0 / (lqr_r_ + BPB);
      double Pn[3][3];
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
          double APA = 0.0;
          for (int k = 0; k < 3; ++k) {APA += A[k][i] * PA[k][j];}
          Pn[i][j] = APA - BPA[i] * BPA[j] * inv;
        }
      }
      Pn[0][0] += lqr_qe_;
      Pn[1][1] += lqr_qpsi_;
      std::copy(&Pn[0][0], &Pn[0][0] + 9, &P[0][0]);
      if (it == 299) {for (int j = 0; j < 3; ++j) {K[j] = BPA[j] * inv;}}
    }
  }

  double steer_lqr(const Pose & p, double st, double v)
  {
    const Location l = locate(p.x, p.y);
    const size_t from = l.index > 0 ? l.index - 1 : 0;
    const Pt q = point_at(l.s, from);
    const double head = heading_at(l.s, from);
    const double e = std::cos(head) * (p.y - q.y) - std::sin(head) * (p.x - q.x);   // + = left of path
    const double psi = wrap(p.yaw - head);                                          // + = pointing left
    const double ff_now = std::atan(wheelbase_ * kappa_at(l.s, from));
    const double ff_ahead = std::atan(wheelbase_ * kappa_at(l.s + std::fabs(v) * ff_time_, from));
    double K[3];
    lqr_gain(std::max(std::fabs(v), 1.0), K);
    const double u = ff_ahead - (K[0] * e + K[1] * psi + K[2] * (st - ff_now));
    return std::clamp(u, -max_steer_, max_steer_);
  }

  // ------------------------------------------------------------- 2026-12-02: full linear MPC with constraints
  // Model (same as LQR, but time-varying along the path ahead), step mpc_dt, horizon mpc_n:
  //   e[k+1]   = e + v dt psi
  //   psi[k+1] = psi + v dt / L * delta - v dt kappa[k]          (kappa = path curvature mpc_dt*k ahead)
  //   delta[k+1] = delta + dt / tau * (u - delta)                (steering lag)
  // Cost: sum q_e e^2 + q_psi psi^2 (x q_term at the end) + r (u - atan(L kappa))^2 + r_d (u[k] - u[k-1])^2
  // Constraints: |u| <= max_steer;  |u - delta| / tau <= steer_rate  (the wheel turns at most steer_rate)
  // Solved as a dense QP over U = [u0..u(N-1)] with a small ADMM solver (OSQP's algorithm), warm-started.
  // Only u0 is applied; the problem is solved again next cycle.
  double steer_mpc(const Pose & p, double st, double v)
  {
    const int N = std::max(2, mpc_n_);
    const double dt = mpc_dt_, tau = std::max(steer_tau_, 1e-3), L = wheelbase_;
    v = std::max(std::fabs(v), 1.0);
    const Location l = locate(p.x, p.y);
    const size_t from = l.index > 0 ? l.index - 1 : 0;
    const Pt q = point_at(l.s, from);
    const double head = heading_at(l.s, from);
    double x[3] = {std::cos(head) * (p.y - q.y) - std::sin(head) * (p.x - q.x), wrap(p.yaw - head), st};
    std::vector<double> kap(N), uff(N);
    for (int k = 0; k < N; ++k) {
      kap[k] = kappa_at(l.s + v * dt * k, from);
      uff[k] = std::atan(L * kap[k]);
    }
    // Condensed prediction: state_k (k = 1..N) = G_k U + o_k.  G: 3N x N, o: 3N.
    std::vector<double> G(3 * N * N, 0.0), o(3 * N, 0.0);
    const double A[3][3] = {{1.0, v * dt, 0.0}, {0.0, 1.0, v * dt / L}, {0.0, 0.0, 1.0 - dt / tau}};
    const double B[3] = {0.0, 0.0, dt / tau};
    std::vector<double> Gprev(3 * N, 0.0);   // G of the previous step (3 x N), row-major
    double oprev[3] = {x[0], x[1], x[2]};
    for (int k = 0; k < N; ++k) {
      std::vector<double> Gk(3 * N, 0.0);
      double ok[3];
      for (int i = 0; i < 3; ++i) {
        ok[i] = 0.0;
        for (int j = 0; j < 3; ++j) {ok[i] += A[i][j] * oprev[j];}
        for (int c = 0; c < N; ++c) {
          double g = 0.0;
          for (int j = 0; j < 3; ++j) {g += A[i][j] * Gprev[j * N + c];}
          Gk[i * N + c] = g;
        }
        Gk[i * N + k] += B[i];
      }
      ok[1] -= v * dt * kap[k];
      for (int i = 0; i < 3; ++i) {
        o[3 * k + i] = ok[i];
        for (int c = 0; c < N; ++c) {G[(3 * k + i) * N + c] = Gk[i * N + c];}
      }
      Gprev = Gk;
      std::copy(ok, ok + 3, oprev);
    }
    // QP: minimise 1/2 U'P U + c'U
    std::vector<double> P(N * N, 0.0), c(N, 0.0);
    auto add_sq = [&](const double * g, double off, double w) {   // w (g'U + off)^2
      for (int a = 0; a < N; ++a) {
        if (g[a] == 0.0) {continue;}
        c[a] += w * off * g[a];
        for (int b = 0; b < N; ++b) {P[a * N + b] += w * g[a] * g[b];}
      }
    };
    for (int k = 0; k < N; ++k) {
      const double wt = (k == N - 1) ? mpc_qterm_ : 1.0;
      add_sq(&G[(3 * k + 0) * N], o[3 * k + 0], mpc_qe_ * wt);
      add_sq(&G[(3 * k + 1) * N], o[3 * k + 1], mpc_qpsi_ * wt);
      P[k * N + k] += mpc_r_;
      c[k] -= mpc_r_ * uff[k];
      P[k * N + k] += mpc_rd_;
      if (k == 0) {
        c[0] -= mpc_rd_ * last_steer_;
      } else {
        P[(k - 1) * N + (k - 1)] += mpc_rd_;
        P[k * N + (k - 1)] -= mpc_rd_;
        P[(k - 1) * N + k] -= mpc_rd_;
      }
    }
    // Constraints l <= C U <= h: rows 0..N-1 box on u; rows N..2N-1: u_k - delta_k within +-tau*steer_rate
    const int M = 2 * N;
    std::vector<double> C(M * N, 0.0), lo(M), hi(M);
    for (int k = 0; k < N; ++k) {
      C[k * N + k] = 1.0;
      lo[k] = -max_steer_;
      hi[k] = max_steer_;
      const int r = N + k;
      C[r * N + k] = 1.0;
      double off = x[2];                       // delta_k: k = 0 is the current (predicted) wheel angle
      if (k > 0) {
        for (int b = 0; b < N; ++b) {C[r * N + b] -= G[(3 * (k - 1) + 2) * N + b];}
        off = o[3 * (k - 1) + 2];
      }
      const double band = mpc_rate_con_ ? tau * steer_rate_ : 1e3;
      lo[r] = off - band;
      hi[r] = off + band;
    }
    // ADMM (OSQP): K = P + sigma I + rho C'C, factor once (Cholesky)
    const double rho = mpc_rho_, sigma = 1e-6, alpha = 1.6;
    std::vector<double> K = P;
    for (int a = 0; a < N; ++a) {
      K[a * N + a] += sigma;
      for (int b = 0; b < N; ++b) {
        double s = 0.0;
        for (int r = 0; r < M; ++r) {s += C[r * N + a] * C[r * N + b];}
        K[a * N + b] += rho * s;
      }
    }
    for (int j = 0; j < N; ++j) {   // in-place Cholesky, lower triangle
      double d = K[j * N + j];
      for (int k = 0; k < j; ++k) {d -= K[j * N + k] * K[j * N + k];}
      d = std::sqrt(std::max(d, 1e-12));
      K[j * N + j] = d;
      for (int i = j + 1; i < N; ++i) {
        double s = K[i * N + j];
        for (int k = 0; k < j; ++k) {s -= K[i * N + k] * K[j * N + k];}
        K[i * N + j] = s / d;
      }
    }
    // warm start: last solution shifted by one step
    if (static_cast<int>(mpc_u_.size()) != N) {mpc_u_.assign(N, last_steer_); mpc_y_.assign(M, 0.0);}
    std::vector<double> U(N), z(M), y = mpc_y_, rhs(N), tmp(N), zt(M);
    for (int k = 0; k < N; ++k) {U[k] = mpc_u_[std::min(k + 1, N - 1)];}
    for (int r = 0; r < M; ++r) {
      double s = 0.0;
      for (int b = 0; b < N; ++b) {s += C[r * N + b] * U[b];}
      z[r] = std::clamp(s, lo[r], hi[r]);
    }
    for (int it = 0; it < mpc_iters_; ++it) {
      for (int a = 0; a < N; ++a) {
        double s = sigma * U[a] - c[a];
        for (int r = 0; r < M; ++r) {s += C[r * N + a] * (rho * z[r] - y[r]);}
        rhs[a] = s;
      }
      for (int i = 0; i < N; ++i) {   // solve L L' x = rhs
        double s = rhs[i];
        for (int k = 0; k < i; ++k) {s -= K[i * N + k] * tmp[k];}
        tmp[i] = s / K[i * N + i];
      }
      for (int i = N - 1; i >= 0; --i) {
        double s = tmp[i];
        for (int k = i + 1; k < N; ++k) {s -= K[k * N + i] * rhs[k];}
        rhs[i] = s / K[i * N + i];
      }
      for (int r = 0; r < M; ++r) {
        double s = 0.0;
        for (int b = 0; b < N; ++b) {s += C[r * N + b] * rhs[b];}
        zt[r] = s;
      }
      for (int a = 0; a < N; ++a) {U[a] = alpha * rhs[a] + (1.0 - alpha) * U[a];}
      for (int r = 0; r < M; ++r) {
        const double zr = alpha * zt[r] + (1.0 - alpha) * z[r];
        const double zn = std::clamp(zr + y[r] / rho, lo[r], hi[r]);
        y[r] += rho * (zr - zn);
        z[r] = zn;
      }
    }
    mpc_u_ = U;
    mpc_y_ = y;
    return std::clamp(U[0], -max_steer_, max_steer_);
  }

  // ------------------------------------------------------------- path helpers for Stanley / feed-forward
  double heading_at(double s_target, size_t from) const
  {
    size_t j = from;
    while (j + 1 < pts_.size() && s_[j + 1] < s_target) {++j;}
    if (j + 1 >= pts_.size()) {j = pts_.size() - 2;}
    return std::atan2(pts_[j + 1].y - pts_[j].y, pts_[j + 1].x - pts_[j].x);
  }

  double kappa_at(double s_target, size_t from) const
  {
    size_t j = from;
    while (j + 1 < pts_.size() && s_[j + 1] < s_target) {++j;}
    return kappa_s_[j];
  }

  // Stanley at reference point (x, y) of a car with heading yaw: heading error + atan(K e / (K_prot + v)).
  // e > 0 when the reference point is LEFT of the path, so then we steer right (minus).
  double stanley_terms(double x, double y, double yaw, double v, size_t * idx = nullptr, double * s_out = nullptr)
  {
    const Location l = locate(x, y);
    const size_t from = l.index > 0 ? l.index - 1 : 0;
    const Pt q = point_at(l.s, from);
    const double head = heading_at(l.s, from);
    const double e = std::cos(head) * (y - q.y) - std::sin(head) * (x - q.x);
    if (idx) {*idx = from;}
    if (s_out) {*s_out = l.s;}
    return wrap(head - yaw) - std::atan(st_k_ * e / (st_soft_ + std::fabs(v)));
  }

  double stanley_front(const Pose & p, double v)
  {
    size_t idx = 0;
    double s = 0.0;
    double d = stanley_terms(p.x + wheelbase_ * std::cos(p.yaw), p.y + wheelbase_ * std::sin(p.yaw), p.yaw, v, &idx, &s);
    if (st_yaw_ > 0.0) {  // yaw-rate damping: expected (path) yaw rate minus the car's yaw rate
      d += st_yaw_ * (v * kappa_at(s, idx) - v / wheelbase_ * std::tan(steer_actual_));
    }
    return std::clamp(d, -max_steer_, max_steer_);
  }

  double steer_stanley(const Pose & p0, double v)
  {
    if (st_n_ <= 0) {return stanley_front(p0, v);}
    // predictive Stanley: Stanley on the current and N predicted states, weighted sum (weights decay, sum 1)
    Pose p = p0;
    double st = steer_actual_, sum = 0.0, wsum = 0.0, w = 1.0;
    for (int k = 0; k <= st_n_; ++k) {
      const double d = stanley_front(p, v);
      sum += w * d;
      wsum += w;
      w *= st_decay_;
      roll(p, st, d, v, st_dt_);
    }
    return std::clamp(sum / wsum, -max_steer_, max_steer_);
  }

  double steer_stanley_ff(const Pose & p, double v)
  {
    size_t idx = 0;
    double s = 0.0;
    const double fb = stanley_terms(p.x, p.y, p.yaw, v, &idx, &s);   // rear axle
    const double ff = std::atan(wheelbase_ * kappa_at(s + std::fabs(v) * ff_time_, idx));
    return std::clamp(ff + fb, -max_steer_, max_steer_);
  }

  // ------------------------------------------------------------- geometry
  // Project the car on the path. Search only ahead of the last progress, so the
  // circle (start == finish) can never jump back or ahead.
  Location locate(double x, double y)
  {
    const size_t n = pts_.size();
    const size_t hi = std::min(n - 1, progress_ + 80);  // 80 nodes = 40 m window
    size_t best = progress_;
    double best_d2 = 1e18;
    for (size_t i = progress_; i <= hi; ++i) {
      const double d2 = (pts_[i].x - x) * (pts_[i].x - x) + (pts_[i].y - y) * (pts_[i].y - y);
      if (d2 < best_d2) {
        best_d2 = d2;
        best = i;
      }
    }
    // refine: project onto the two segments touching the nearest node
    double best_s = s_[best], seg_d2 = best_d2;
    for (size_t j = (best > 0 ? best - 1 : 0); j <= best && j + 1 < n; ++j) {
      const double dx = pts_[j + 1].x - pts_[j].x, dy = pts_[j + 1].y - pts_[j].y;
      const double len2 = dx * dx + dy * dy;
      const double t =
        len2 > 1e-12 ? std::clamp(((x - pts_[j].x) * dx + (y - pts_[j].y) * dy) / len2, 0.0, 1.0) :
        0.0;
      const double px = pts_[j].x + t * dx - x, py = pts_[j].y + t * dy - y;
      const double d2 = px * px + py * py;
      if (d2 <= seg_d2) {
        seg_d2 = d2;
        best_s = s_[j] + t * std::sqrt(len2);
      }
    }
    return {best, best_s};
  }

  Pt point_at(double s_target, size_t from) const
  {
    size_t j = from;
    while (j + 1 < pts_.size() && s_[j + 1] < s_target) {++j;}
    if (j + 1 >= pts_.size()) {return pts_.back();}
    const double seg = s_[j + 1] - s_[j];
    const double t = seg > 1e-9 ? (s_target - s_[j]) / seg : 0.0;
    return {pts_[j].x + t * (pts_[j + 1].x - pts_[j].x),
      pts_[j].y + t * (pts_[j + 1].y - pts_[j].y)};
  }

  // ------------------------------------------------------------------ control
  void control()
  {
    double velocity = 0.0, steer = 0.0;  // default: stand still

    if (!pts_.empty() && state_) {
      const Location loc = locate(state_->x, state_->y);
      progress_ = std::max(progress_, loc.index);
      const double remaining = s_[finish_] - loc.s;  // >0 before the finish line

      // --- steering: pure pursuit  delta = atan(2 L sin(alpha) / ld), from the PREDICTED pose
      double horizon = predict_;
      if (predict_ > 0.0 && use_age_) {  // the pose message is already a little old
        const double age = (now() - rclcpp::Time(state_->header.stamp)).seconds();
        horizon += std::clamp(age, 0.0, 0.1);
      }
      if (steer_pi_) {        // keep our copy of the sim's PI integral in step with the real loop
        const double e = last_steer_ - steer_actual_;
        const double ni = pi_int_ + e * period_;
        if (std::fabs(st_kp_ * e + st_ki_ * ni) <= steer_rate_) {pi_int_ = ni;}
      }
      double st_pred = steer_actual_;
      const Pose p = horizon > 0.0 ? predict(horizon, &st_pred) : Pose{state_->x, state_->y, state_->yaw};
      const Location ploc = horizon > 0.0 ? locate(p.x, p.y) : loc;
      double ld = std::clamp(ld_base_ + ld_gain_ * std::fabs(v_actual_), ld_base_, 15.0);
      if (ld_kappa_ > 0.0 || ld_err_ > 0.0) {   // C9 adaptive lookahead policy
        double kmax = 0.0;
        for (size_t j = ploc.index; j < pts_.size() && s_[j] <= ploc.s + ld; ++j) {kmax = std::max(kmax, kappa_[j]);}
        ld = ld / (1.0 + ld_kappa_ * kmax) - ld_err_ * std::fabs(side_error(p.x, p.y, ploc));
        ld = std::clamp(ld, ld_min_, 15.0);
      }
      const Pt target = point_at(ploc.s + ld, ploc.index);
      const double alpha = wrap(std::atan2(target.y - p.y, target.x - p.x) - p.yaw);
      steer = std::clamp(std::atan2(2.0 * wheelbase_ * std::sin(alpha), ld), -max_steer_, max_steer_);
      if (mode_ == "stanley") {
        steer = steer_stanley(p, v_actual_);
      } else if (mode_ == "stanley_ff") {
        steer = steer_stanley_ff(p, v_actual_);
      } else if (mode_ == "lqr") {
        steer = steer_lqr(p, st_pred, v_actual_);
      } else if (mode_ == "mpc") {
        steer = steer_mpc(p, st_pred, v_actual_);
      } else if (blend_mpc_ > 0.0) {  // 2026-12-02: pure pursuit + full MPC
        steer = std::clamp((1.0 - blend_mpc_) * steer + blend_mpc_ * steer_mpc(p, st_pred, v_actual_),
            -max_steer_, max_steer_);
      } else if (blend_lqr_ > 0.0) {  // combination: pure pursuit (good straight/circle) + LQR (good wave)
        steer = std::clamp((1.0 - blend_lqr_) * steer + blend_lqr_ * steer_lqr(p, st_pred, v_actual_),
            -max_steer_, max_steer_);
      } else if (ff_gain_ > 0.0) {  // pure pursuit blended with curvature feed-forward
        const double ff = std::atan(wheelbase_ * kappa_at(ploc.s + std::fabs(v_actual_) * ff_time_, ploc.index));
        steer = std::clamp((1.0 - ff_gain_) * steer + ff_gain_ * ff, -max_steer_, max_steer_);
      }
      if (ilc_on() && remaining > 0.0) {   // C8: record the error where the car IS, add the learned correction
        ilc_record(loc.s, side_error(state_->x, state_->y, loc));
        if (ilc_apply_) {steer = std::clamp(steer + ilc_corr(ploc.s), -max_steer_, max_steer_);}
      }

      // --- speed: smallest of (cruise, curve limits, braking limit), looking ahead
      double v = cruise_;
      if (remaining <= 0.0) {
        v = 0.0;  // at the finish: stop
      } else {
        const size_t horizon =
          static_cast<size_t>((cruise_ * cruise_ / (2.0 * brake_) + 10.0) / 0.5) + 1;
        const size_t last = std::min(finish_, loc.index + horizon);
        // 2026-12-02 (from TH11 control_lookahead): read the speed profile speed_read_time s ahead of the car, so the
        // speed loop's lag is covered (accelerate out of a curve a little earlier). 0 = off (read at the car).
        const double s_read = loc.s + speed_read_time_ * std::max(0.0, v_actual_);
        size_t j0 = loc.index;
        while (j0 < last && s_[j0] < s_read) {++j0;}
        for (size_t j = j0; j <= last; ++j) {
          const double dist = std::max(0.0, s_[j] - s_read);
          const double vc = kappa_[j] > 1e-4 ? std::sqrt(a_lat_ / kappa_[j]) : cruise_;
          // can we still brake from here down to vc by node j?
          v = std::min(v, std::sqrt(vc * vc + 2.0 * brake_ * dist));
        }
        // 2026-11-23 safe speed: never faster than we can stop within what the sensors see (finish or a hidden curve)
        if (sight_ > 0.0) {v = std::min(v, std::sqrt(2.0 * bang_decel_ * sight_));}
        // and brake so that we stop about `stop_aim` past the finish line
        if (bang_) {
          // Time-optimal: keep full speed, then command 0 once the stopping distance at full decel reaches the
          // aim point. Commanding 0 saturates the speed loop at -6 m/s^2 at once; following a ramp does not.
          // The brake point is only checked once per control period; at full throttle the car gains ~1 m/s per
          // 0.05 s, so at 20 Hz the stop spread is ~5 m (offline: +0.2..+5.6 m). Use control_hz 100 with bang_brake.
          const double va = std::max(0.0, v_actual_);
          // re-planned path: the finish distance can grow (it was a lower bound), so let go of the brake if the finish is
          // clearly (5 m) farther than the stopping distance
          if (braking_ && replan_ &&
            remaining + stop_aim_ > va * va / (2.0 * bang_decel_) + (bang_lead_ + period_) * va + 5.0)
          {
            braking_ = false;
          }
          if (braking_ ||remaining + stop_aim_ <= va * va / (2.0 * bang_decel_) + (bang_lead_ + period_) * va) {
            braking_ = true;
            v = 0.0;
          }
        } else {
          v = std::min(v, std::sqrt(2.0 * brake_ * (remaining + stop_aim_)));
        }
      }
      velocity = std::clamp(v, 0.0, cruise_);
      if (bang_ && braking_) {  // full braking: a large negative command keeps the speed loop saturated at -6 m/s^2
        velocity = v_actual_ > bang_release_ ? bang_neg_ : 0.0;
      }
      // After the finish the speed loop undershoots below 0 and the car rolls backward; the simulator only
      // calls it "stopped" after < 5 cm of movement in 1 s, so the roll costs up to 1 s. Push it back to 0.
      if (remaining <= 0.0 && stop_damp_ > 0.0 && v_actual_ < 0.0) {
        velocity = std::min(1.0, -stop_damp_ * v_actual_);
      }

      RCLCPP_INFO_THROTTLE(
        get_logger(), *get_clock(), 1000,
        "s=%.1f remaining=%.1f v_cmd=%.1f v_act=%.1f steer=%.2f", loc.s, remaining, velocity,
        v_actual_, steer);
    }

    // Always publish (20 Hz): the sim zeroes the car if commands stop for 0.5 s.
    VehCtrl msg;
    msg.header.stamp = now();
    msg.velocity = velocity;
    msg.steer = steer;
    last_steer_ = steer;  // the prediction needs the command the wheel is moving toward
    last_velocity_ = velocity;
    publisher_->publish(msg);
  }

  // ------------------------------------------------------------------ data
  std::vector<Pt> pts_;
  std::vector<double> s_, kappa_, kappa_s_;
  size_t finish_ = 0, progress_ = 0;
  std::optional<VehState> state_;
  double v_actual_ = 0.0, steer_actual_ = 0.0, last_steer_ = 0.0;
  double predict_, steer_tau_, steer_rate_, stop_damp_;
  std::string mode_;
  double st_k_, st_soft_, st_yaw_, st_dt_, st_decay_, ff_time_, ff_gain_;
  double lqr_qe_, lqr_qpsi_, lqr_r_, lqr_dt_, blend_lqr_, bang_decel_, bang_lead_, bang_neg_, bang_release_;
  bool bang_ = false, braking_ = false;
  double last_velocity_ = 0.0, period_ = 0.05, pi_int_ = 0.0, st_kp_, st_ki_;
  bool steer_pi_ = false;
  int st_n_;
  bool use_age_;
  double ilc_gain_, ilc_lead_, ilc_max_, ld_kappa_, ld_err_, ld_min_;
  bool ilc_apply_, replan_ = false;
  double sight_ = 0.0;
  int ilc_smooth_;
  std::string ilc_file_, ilc_key_;
  std::map<std::string, std::vector<double>> ilc_;   // learned steering correction per path, per 0.5 m
  std::vector<double> ilc_sum_;                      // this run: sum of sideways error per 0.5 m
  std::vector<int> ilc_cnt_;

  double speed_read_time_ = 0.0;
  double blend_mpc_ = 0.0, mpc_dt_ = 0.05, mpc_qe_ = 1.0, mpc_qpsi_ = 1.0, mpc_qterm_ = 5.0, mpc_r_ = 3.0, mpc_rd_ = 1.0;
  double mpc_rho_ = 1.0;
  int mpc_n_ = 20, mpc_iters_ = 150;
  bool mpc_rate_con_ = true;
  std::vector<double> mpc_u_, mpc_y_;   // warm start
  double cruise_, a_lat_, brake_, stop_aim_, ld_base_, ld_gain_, wheelbase_, max_steer_;

  rclcpp::Subscription<RefPath>::SharedPtr path_sub_;
  rclcpp::Subscription<VehState>::SharedPtr state_sub_;
  rclcpp::Subscription<VehCtrl>::SharedPtr actual_sub_;
  rclcpp::Subscription<std_msgs::msg::Empty>::SharedPtr reset_sub_;
  rclcpp::Publisher<VehCtrl>::SharedPtr publisher_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<Driver>());
  rclcpp::shutdown();
  return 0;
}
