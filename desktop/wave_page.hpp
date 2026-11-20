#pragma once

#include <QString>
#include <QWidget>

#include <memory>

class AppearanceTheme;

// 波形分析页：打开基线与候选录波，选择动作和可见通道，交由 WavePlot 叠加绘制。
class WavePage : public QWidget {
 public:
  explicit WavePage(QWidget* parent = nullptr);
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

 private:
  struct State;
  std::unique_ptr<State> state_;
};
