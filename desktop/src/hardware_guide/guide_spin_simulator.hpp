/** @file guide_spin_simulator.hpp
 *  @brief 电机试转离线物理仿真器，独立管理仿真状态、定时器与分步数值积分。
 */

#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QString>
#include <QTimer>
#include <functional>
#include <mutex>

#include "hardware_guide/guide_spin_session.hpp"

namespace guide {

/** 离线电机试转物理仿真器，仅在主线程调用公共控制接口。
 *  外部通过 Callbacks 注入目标快照、参数读取及遥测/状态通知。
 */
class SpinSimulator final {
 public:
  static constexpr int kSamplePeriodMs = 200;
  static constexpr int kCurvePeriodMs = 20;

  struct Callbacks {
    std::function<bool()> isSimulated;
    std::function<SpinPhase()> phase;
    std::function<SpinTarget()> snapshotTarget;
    std::function<QJsonObject()> simParameters;
    std::function<void(const SpinTelemetry&)> publishTelemetry;
    std::function<void(SpinPhase, const QString&)> setPhase;
    std::function<void(const QString&, const QString&)> logEvent;
    std::function<void(bool)> setActive;
  };

  /** @param owner 定时器宿主对象，生命周期须长于本仿真器。
   *  @param mutex 与控制线程共享的目标/扰动互斥锁。
   */
  SpinSimulator(QObject* owner, std::mutex& mutex, Callbacks callbacks);

  void resetToIdle();
  void startRun(const SpinTarget& target);
  void beginRampStop(const QString& triggerReason);
  void emergencyStop(const QJsonObject& parameters);
  void stopTimer();
  void setRelativeGoal(double turns);
  void setPositionTurns(double turns);
  void triggerDisturbance(double torqueNm);

  SpinMode activeMode() const { return active_mode_; }
  SpinOuterLoop activeOuterLoop() const { return active_outer_loop_; }

 private:
  void step();
  void finishStop();

  std::mutex& mutex_;
  Callbacks callbacks_;
  QTimer timer_;
  QElapsedTimer clock_;
  QElapsedTimer stop_clock_;

  SpinMode active_mode_ = SpinMode::Current;
  SpinOuterLoop active_outer_loop_ = SpinOuterLoop::Position;
  double elapsed_sec_ = 0.0;
  int heartbeats_ = 0;
  int last_step_sign_ = 1;
  double iq_ = 0.0;
  double iq_ref_ = 0.0;
  double vq_ = 0.0;
  double speed_rps_ = 0.0;
  double ref_vel_rps_ = 0.0;
  double pos_turns_ = 0.0;
  double ref_origin_turns_ = 0.0;
  double ref_pos_turns_ = 0.0;
  double curve_ff_scale_ = 1.0;
  double pos_goal_turns_ = 0.0;
  double integral_nm_ = 0.0;
  double disturb_nm_ = 0.0;
  int disturb_ticks_ = 0;
  QString stop_reason_;
};

}  // namespace guide
