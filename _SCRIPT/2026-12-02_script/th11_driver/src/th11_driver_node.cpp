// 2026-12-02 test: drive THRSim with the TH11-Driverless control stack.
//
// Uses TH11's own code, unchanged, straight from ~/NTHU_RACING/TH11-Driverless/src:
//   profiler/speed_profile.hpp   computeSpeedProfile()  (curve limit + forward accel pass + backward brake pass)
//   control/bicycle_model.hpp    predictPoseBicycle(), steerFromCurvature()
//   control/util.hpp             findLookaheadPoint(), curvatureToTarget()
// and mirrors control_lookahead_node.cpp's profileCallback() step by step.
//
// Left out on purpose: the profiler's curvature minimisation (OSQP, +-0.5 m corridor). THRSim scores the distance
// to the exact path, so moving the line would only cost tracking points; this test follows the given centre line.
//
// What replaces TH11's other nodes:
//   path_plan + mapping + odom  -> /path and /veh_state from THRSim (exact)
//   /sensor_can/carbase_vel, /sensor_can/steer -> /veh_actual (actual speed and wheel angle)
//   finish_line_detector /finish -> "car has passed nodes[finish_index]"
//   tv_node (wheel PI + CAN)   -> THRSim's own speed and steering loops (/veh_ctrl)
//
// stop_mode:
//   flag    = as on the car: the profile looks horizon_m ahead (path does not end at the finish), last node capped at
//             end_of_path_speed; speed command 0 once the finish is passed.
//   profile = the profile ends at the finish node with speed 0 (the car brakes to stop on the finish).
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/empty.hpp"
#include "thr_sim_msgs/msg/ref_path.hpp"
#include "thr_sim_msgs/msg/veh_ctrl.hpp"
#include "thr_sim_msgs/msg/veh_state.hpp"

#include "profiler/params.hpp"
#include "profiler/speed_profile.hpp"
#include "control/bicycle_model.hpp"
#include "control/predict_pose.hpp"
#include "control/util.hpp"

using thr_sim_msgs::msg::RefPath;
using thr_sim_msgs::msg::VehCtrl;
using thr_sim_msgs::msg::VehState;

class Th11Driver : public rclcpp::Node {
public:
  Th11Driver() : Node("th11_driver") {
    // control_lookahead.yaml (autox)
    wheelbase_ = declare_parameter("wheelbase", 2.5);  // THRSim car (TH11 car: 1.53)
    ld_min_ = declare_parameter("lookahead_dist_min", 1.0);
    ld_max_ = declare_parameter("lookahead_dist_max", 5.0);
    ld_gain_ = declare_parameter("lookahead_gain", 0.4);
    speed_predict_ = declare_parameter("speed_predict_time_s", 0.2);
    max_steer_ = declare_parameter("max_steer_angle", 0.385);
    predict_time_ = declare_parameter("predict_time_s", 0.15);
    steer_alpha_ = declare_parameter("steer_filter_alpha", 1.0);
    speed_alpha_ = declare_parameter("speed_filter_alpha", 0.3);
    // profiler_autox.yaml, "stable" preset
    pp_.step_size = 0.5;
    pp_.max_speed = declare_parameter("max_speed", 15.0);
    pp_.max_lateral_accel = declare_parameter("max_lateral_accel", 8.0);
    pp_.max_accel = declare_parameter("max_accel", 12.0);
    pp_.max_decel = declare_parameter("max_decel", 4.0);
    pp_.end_of_path_speed = declare_parameter("end_of_path_speed", 4.0);
    min_node_dist_ = declare_parameter("min_node_distance", 2.0);
    // test-harness options
    stop_mode_ = declare_parameter("stop_mode", std::string("flag"));
    horizon_m_ = declare_parameter("horizon_m", 30.0);
    const double hz = declare_parameter("control_hz", 20.0);  // TH11 PROFILE_TRIGGER_HZ
    // Ideas from my_driver (POL) to try on top of TH11; defaults = TH11 unchanged.
    ld_mode_ = declare_parameter("ld_mode", std::string("th11"));  // th11 | pol
    pol_base_ = declare_parameter("pol_base", 2.9);
    pol_gain_ = declare_parameter("pol_gain", 0.06);
    pol_kappa_ = declare_parameter("pol_kappa", 11.6);
    pol_err_ = declare_parameter("pol_err", 1.5);
    pol_min_ = declare_parameter("pol_min", 1.5);
    pred_mode_ = declare_parameter("pred_mode", std::string("th11"));  // th11 | lag
    steer_tau_ = declare_parameter("steer_tau", 0.10);
    steer_rate_ = declare_parameter("steer_rate", 1.0);

    auto qos = rclcpp::QoS(1).reliable().transient_local();
    path_sub_ = create_subscription<RefPath>("/path", qos, [this](const RefPath& m) { onPath(m); });
    state_sub_ = create_subscription<VehState>("/veh_state", 10, [this](const VehState& m) { state_ = m; have_state_ = true; });
    actual_sub_ = create_subscription<VehCtrl>("/veh_actual", 10, [this](const VehCtrl& m) { speed_ = m.velocity; steer_ = m.steer; });
    reset_sub_ = create_subscription<std_msgs::msg::Empty>("/reset", 10, [this](const std_msgs::msg::Empty&) { onReset(); });
    pub_ = create_publisher<VehCtrl>("/veh_ctrl", 10);
    timer_ = create_wall_timer(std::chrono::duration<double>(1.0 / hz), [this] { step(); });
    RCLCPP_INFO(get_logger(), "TH11 stack on THRSim: stop_mode=%s max_speed=%.1f lat=%.1f acc=%.1f dec=%.1f",
                stop_mode_.c_str(), pp_.max_speed, pp_.max_lateral_accel, pp_.max_accel, pp_.max_decel);
  }

private:
  void onPath(const RefPath& m) {
    px_.clear(); py_.clear();
    for (auto& n : m.nodes) { px_.push_back(n.x); py_.push_back(n.y); }
    finish_ = std::min<size_t>(m.finish_index, px_.empty() ? 0 : px_.size() - 1);
    onReset();
  }
  void onReset() {  // control_lookahead resetCallback + finish_line_detector lap reset
    have_state_ = false; idx_ = 0; finished_ = false;
    target_speed_pre_ = 0.0; target_steer_pre_ = 0.0; speed_ = 0.0; steer_ = 0.0;
  }
  void publish(double v, double d) {
    VehCtrl c; c.header.stamp = now(); c.velocity = v; c.steer = d; pub_->publish(c);
  }

  void step() {
    if (px_.size() < 3 || !have_state_) { publish(0.0, 0.0); return; }

    // Progress along the path (forward-only search), stands in for finish_line_detector.
    size_t best = idx_; double bd = 1e18;
    for (size_t i = idx_; i < std::min(px_.size(), idx_ + 40); i++) {
      double d = std::hypot(px_[i] - state_.x, py_[i] - state_.y);
      if (d < bd) { bd = d; best = i; }
    }
    idx_ = best;
    if (idx_ >= finish_) finished_ = true;

    // publishProfileTrigger(): predicted pose 0.15 s ahead (predict_bicycle_weight 1.0 = bicycle model only).
    control::Pose2D cur{state_.x, state_.y, state_.yaw};
    control::Pose2D pred = control::predictPoseBicycle(cur, speed_, steer_, wheelbase_, predict_time_);
    if (pred_mode_ == "lag") {  // my_driver: the wheel follows the last command with lag steer_tau, at most steer_rate
      pred = cur;
      double st = steer_;
      const double h = 0.005;
      for (double tt = 0.0; tt < predict_time_ - 1e-9; tt += h) {
        const double hh = std::min(h, predict_time_ - tt);
        const double want = (target_steer_pre_ - st) * hh / std::max(steer_tau_, 1e-3);
        st += std::clamp(want, -steer_rate_ * hh, steer_rate_ * hh);
        pred.x += speed_ * std::cos(pred.yaw) * hh;
        pred.y += speed_ * std::sin(pred.yaw) * hh;
        pred.yaw += speed_ / wheelbase_ * std::tan(st) * hh;
      }
    }

    // Profiler input: predicted car pose first, then path nodes ahead of it (>= min_node_distance away).
    size_t pi = idx_; bd = 1e18;
    for (size_t i = idx_; i < std::min(px_.size(), idx_ + 40); i++) {
      double d = std::hypot(px_[i] - pred.x, py_[i] - pred.y);
      if (d < bd) { bd = d; pi = i; }
    }
    size_t end = px_.size() - 1;
    if (stop_mode_ == "profile") end = finish_;
    else end = std::min(end, pi + static_cast<size_t>(horizon_m_ / pp_.step_size));

    std::vector<double> x{pred.x}, y{pred.y};
    for (size_t i = pi; i <= end; i++) {
      double dx = px_[i] - pred.x, dy = py_[i] - pred.y;
      double lon = dx * std::cos(pred.yaw) + dy * std::sin(pred.yaw);
      if (std::hypot(dx, dy) < min_node_dist_ || lon <= 0.0) continue;
      // resample the gap from the car to the first node at step_size (TH11 uses a spline here)
      if (x.size() == 1) {
        double gap = std::hypot(dx, dy);
        int k = static_cast<int>(gap / pp_.step_size);
        for (int j = 1; j < k; j++) { x.push_back(pred.x + dx * j / k); y.push_back(pred.y + dy * j / k); }
      }
      x.push_back(px_[i]); y.push_back(py_[i]);
    }
    if (x.size() < 3) { publish(finished_ ? 0.0 : target_speed_pre_, target_steer_pre_); return; }

    // Curvature per node (3-point; TH11 takes it from its spline).
    std::vector<double> kappa(x.size(), 0.0);
    for (size_t i = 1; i + 1 < x.size(); i++) {
      double ax = x[i] - x[i - 1], ay = y[i] - y[i - 1], bx = x[i + 1] - x[i], by = y[i + 1] - y[i];
      double cx = x[i + 1] - x[i - 1], cy = y[i + 1] - y[i - 1];
      double den = std::hypot(ax, ay) * std::hypot(bx, by) * std::hypot(cx, cy);
      kappa[i] = den > 1e-9 ? 2.0 * (ax * by - ay * bx) / den : 0.0;
    }
    kappa.front() = kappa[1]; kappa.back() = kappa[kappa.size() - 2];

    ProfilerParams p = pp_;
    if (stop_mode_ == "profile") p.end_of_path_speed = 0.0;
    std::vector<double> vel;
    computeSpeedProfile(kappa, pp_.step_size, speed_, p, vel);  // TH11 code

    // control_lookahead_node::profileCallback(), steps 2-6.
    const double c = std::cos(pred.yaw), s = std::sin(pred.yaw);
    std::vector<control::LocalPoint> local;
    for (size_t i = 0; i < x.size(); i++) {
      double dx = x[i] - pred.x, dy = y[i] - pred.y;
      local.push_back({dx * c + dy * s, -dx * s + dy * c, vel[i]});
    }
    auto st = control::findLookaheadPoint(local, speed_ * speed_predict_);
    double target_speed = st.speed * speed_alpha_ + target_speed_pre_ * (1.0 - speed_alpha_);
    target_speed_pre_ = target_speed;

    double ld = std::clamp(ld_gain_ * speed_, ld_min_, ld_max_);
    if (ld_mode_ == "pol") {  // my_driver C9: ld = (base + gain v) / (1 + k |kappa max ahead|) - c |e|
      ld = pol_base_ + pol_gain_ * std::fabs(speed_);
      double kmax = 0.0, sacc = 0.0;
      for (size_t i = 1; i < x.size() && sacc <= ld; i++) {
        sacc += std::hypot(x[i] - x[i - 1], y[i] - y[i - 1]);
        kmax = std::max(kmax, std::fabs(kappa[i]));
      }
      // sideways error of the predicted pose to the path segment pi -> pi+1
      double e = 0.0;
      if (pi + 1 < px_.size()) {
        double sx = px_[pi + 1] - px_[pi], sy = py_[pi + 1] - py_[pi], sl = std::hypot(sx, sy);
        if (sl > 1e-9) e = ((pred.x - px_[pi]) * sy - (pred.y - py_[pi]) * sx) / sl;
      }
      ld = std::clamp(ld / (1.0 + pol_kappa_ * kmax) - pol_err_ * std::fabs(e), pol_min_, 15.0);
    }
    auto t = control::findLookaheadPoint(local, ld);
    double steer = control::steerFromCurvature(control::curvatureToTarget(t.x, t.y), wheelbase_);
    steer = std::clamp(steer, -max_steer_, max_steer_);
    double steer_f = steer * steer_alpha_ + target_steer_pre_ * (1.0 - steer_alpha_);
    target_steer_pre_ = steer_f;

    publish(finished_ ? 0.0 : target_speed, steer_f);  // publishCarState(): speed 0 after /finish
  }

  // params
  double wheelbase_, ld_min_, ld_max_, ld_gain_, speed_predict_, max_steer_, predict_time_, steer_alpha_, speed_alpha_;
  double min_node_dist_, horizon_m_;
  std::string stop_mode_, ld_mode_, pred_mode_;
  double pol_base_, pol_gain_, pol_kappa_, pol_err_, pol_min_, steer_tau_, steer_rate_;
  ProfilerParams pp_;
  // state
  std::vector<double> px_, py_;
  size_t finish_ = 0, idx_ = 0;
  VehState state_; bool have_state_ = false; bool finished_ = false;
  double speed_ = 0.0, steer_ = 0.0, target_speed_pre_ = 0.0, target_steer_pre_ = 0.0;
  rclcpp::Subscription<RefPath>::SharedPtr path_sub_;
  rclcpp::Subscription<VehState>::SharedPtr state_sub_;
  rclcpp::Subscription<VehCtrl>::SharedPtr actual_sub_;
  rclcpp::Subscription<std_msgs::msg::Empty>::SharedPtr reset_sub_;
  rclcpp::Publisher<VehCtrl>::SharedPtr pub_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<Th11Driver>());
  rclcpp::shutdown();
  return 0;
}
