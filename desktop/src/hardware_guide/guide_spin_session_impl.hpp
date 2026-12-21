/** @file guide_spin_session_impl.hpp
 *  @brief SpinController 内部共享常量、协议辅助函数声明与 Impl 定义。
 */

#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QMetaMethod>
#include <QThread>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "cli/cli.hpp"
#include "communication/stream_wire.h"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/guide_spin_simulator.hpp"

namespace guide::spin_session_detail {

inline constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
inline constexpr int kSamplePeriodMs = 200;
static_assert(STREAM_DEFAULT_HZ == 200);
inline constexpr int kStreamPumpMaxMs = 15;
inline constexpr int kHeartbeatIntervalMs = 75;
inline constexpr int kRunCommandTimeoutMs = 250;
inline constexpr int kIdleCommandTimeoutMs = 500;
inline constexpr int kSaveCommandTimeoutMs = 5000;
inline constexpr int kStopConfirmDeadlineMs = 1500;

QString ReasonMessage(const QString& reason);
double ParamOr(const QJsonObject& params, const QString& key, double fallback);
double ComputeOpenLoopMaxVoltage(const QJsonObject& params);
double ComputeOpenLoopElecHz(const SpinTarget& target, int signOverride);
bool IsStoppedStatus(const bench::Row& row);
QString FormatCommandError(const QString& prefix, const bench::Row& reply);
QString ModeActionName(const SpinTarget& target);
QString FormatImpedanceCommand(const SpinImpedanceTarget& imp, int stepSign);
SpinImpedanceFeedback ParseImpedanceReply(const bench::Row& reply,
                                          int commandTimeoutMs,
                                          int elapsedSinceRenewMs, double kt,
                                          double fallbackIqRef);
QString FormatTargetCommand(const SpinTarget& target, int stepSign,
                            bool cascade,
                            std::optional<double> explicitMove = std::nullopt);
void PopulateOuterReferences(SpinTelemetry& t, bool encoderValid,
                             bool hasMotion, bool referenceValid,
                             double refVelRps, double posErrTurns,
                             bool directCascadeVelocity, int stepSign,
                             const SpinTarget& target);
SpinTelemetry TelemetryFromStatus(const bench::Row& status,
                                  const bench::Row& motion, double timeSec,
                                  double elapsedSec, int heartbeatCount,
                                  int lastHbAgoMs, int stepSign,
                                  const SpinTarget& target);
SpinTelemetry TelemetryFromStream(const StreamSample& sample, double timeSec,
                                  double elapsedSec, int heartbeatCount,
                                  int lastHbAgoMs, int stepSign,
                                  const SpinTarget& target, int rateHz);
bool TryEmergencyStop(bench::Console* console);
bool ConfirmStopped(bench::Console& console, int deadlineMs,
                    const std::function<void(const bench::Row&)>& onStatus,
                    const std::atomic_bool* emergencyRequested = nullptr);
bool ConfirmAfterRejectedStop(
    bench::Console& console,
    const std::function<void(const bench::Row&)>& onStatus);

}  // namespace guide::spin_session_detail

namespace guide {

struct RealSpinPreflight;
struct RealSpinRunState;

struct SpinController::Impl {
  explicit Impl(SpinController* owner);
  ~Impl();

  void shutdownWorker();
  std::shared_ptr<bench::EmergencyStopRequest> currentEstop() const;
  std::shared_ptr<std::atomic_bool> currentCancel() const;
  static void attachShortTaskControls(
      bench::Console& console,
      const std::shared_ptr<bench::EmergencyStopRequest>& estop,
      const std::shared_ptr<std::atomic_bool>& cancel);

  void setPhase(SpinPhase next, const QString& detail = {});
  void enqueueTelemetry(SpinTelemetry tel);
  void drainTelemetryQueue();
  void publishTelemetryOnMainThread(const SpinTelemetry& tel);
  void setActive(bool next);
  SpinTarget snapshotTarget() const;
  bool startWorker(
      std::function<void(std::shared_ptr<bench::EmergencyStopRequest>,
                         std::shared_ptr<std::atomic_bool>)>
          body);
  void verifyParameterDevice(bench::Console& console,
                             const QString& expectedUid);
  void runRealSpin(const SpinTarget& initialTarget,
                   const ConsoleFactory& factory,
                   const std::shared_ptr<bench::EmergencyStopRequest>& estop);
  void publishStatusSample(RealSpinRunState& run, const bench::Row& st,
                           const bench::Row& motion, int lastHbAgo,
                           int stepSign, const SpinTarget& tgt);
  void publishImpedanceSample(RealSpinRunState& run,
                              const RealSpinPreflight& pre,
                              const bench::Row& impReply, int elapsedMs);
  void startStreamIfSupported(bench::Console& console,
                              const RealSpinPreflight& pre,
                              RealSpinRunState& run);
  void finishRealSpinStop(
      bench::Console& console,
      const std::shared_ptr<bench::EmergencyStopRequest>& estop,
      const RealSpinPreflight& pre, RealSpinRunState& run, bool& armedOrRunning,
      bool& uncertain, bool& hadError, SpinPhase& finalPhase,
      QString& finalMessage);

  SpinController* q;
  mutable std::mutex mutex;
  SpinPhase phase = SpinPhase::Idle;
  bool simulated = true;
  bool simCalibrated = true;
  QJsonObject simParameters;
  SpinTarget target;
  bool pendingTargetUpdate = false;
  bool pendingStreamRateUpdate = false;
  std::deque<double> pendingMoves;
  QList<SpinTelemetry> telemetryQueue;
  bool telemetryDrainQueued = false;

  QThread* worker = nullptr;
  std::shared_ptr<bench::EmergencyStopRequest> activeEstop;
  std::shared_ptr<std::atomic_bool> activeCancel;
  bool activeEmitted = false;
  std::atomic_bool shutdownRequested{false};
  std::atomic_bool stopRequested{false};
  std::atomic_bool estopRequested{false};

  SpinSimulator simulator;
};

}  // namespace guide
