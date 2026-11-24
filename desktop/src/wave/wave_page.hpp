/** @file wave_page.hpp
 *  @brief 波形页的录波加载和示波接口。
 */

#pragma once

#include <QString>
#include <QWidget>

#include <functional>
#include <memory>

class AppearanceTheme;
class QJsonObject;
class QSettings;

// 波形分析页：打开基线与候选录波，选择动作和可见通道，交由 WavePlot 叠加绘制。
class WavePage : public QWidget {
 public:
  /** settings 可为空。传入时须在波形页销毁前保持有效。 */
  explicit WavePage(QWidget* parent = nullptr, QSettings* settings = nullptr);
  ~WavePage() override;

  // 打开基线录波，替换当前基线并重建动作列表。
  // path 可以是 CSV 或试验目录。打开外部基线时会清除内置模型候选。
  // 打开失败时显示原因并返回 false，已有基线与候选保持不变。
  bool openBaseline(const QString& path);
  // 打开候选录波，按动作标签与采集序号叠加到已打开的基线。
  // path 可以是 CSV 或试验目录。没有基线或读取失败时显示原因并返回 false，保留当前波形。
  bool openCandidate(const QString& path);
  // 加载内置电机模型的两轮数据，作为基线与候选对照。
  // 任一资源无法载入时显示原因并返回 false，保留当前波形。
  bool openDemo();
  // 更新当前波形页的颜色，保留录波、动作和通道选择。
  void setAppearance(const AppearanceTheme& theme);
  // 由串口会话执行启停；只有收到开始应答后才调用 beginLive。
  void setLiveControls(std::function<void()> start, std::function<void()> stop);
  // 会话当前能否受理启停命令。串口繁忙期间禁用按钮。
  void setLiveAvailable(bool available);
  // 时基为有效的板上计数频率（Hz），decimation 为非零实际分频。扩展帧启用原始 ADC 通道。
  void beginLive(double tick_hz, unsigned decimation, bool include_adc = false);
  // 接收已校验的样本，其中 tick 和 cycle 为 32 位无符号计数，字段名与录波一致。
  void appendLiveSample(const QJsonObject& row);
  // 冻结上位机的最近样本供测量。非空 reason 会显示为停止原因。
  void endLive(const QString& reason);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  void setChartFullScreen(bool enabled);
  struct State;
  std::unique_ptr<State> state_;
};
