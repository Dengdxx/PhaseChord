/** @file proportional_ui.hpp
 *  @brief 在原生 QWidget 树中统一缩放设计字体、布局和控件尺寸。
 */

#pragma once

#include <QObject>
#include <QString>
#include <memory>

class QWidget;

/** 以 1280×720 客户区为设计坐标，同步原生控件的比例度量。
 *  须在 GUI 线程完成根界面的设计设置后创建；root 须非空，控制器由 root 接管。
 *  根布局须使用 SetNoConstraint，避免设计尺寸的最小布局约束阻止窗口缩小。
 *  构造时为应用启用 QSS 字体/调色板传播，使未指定字号的控件继承根字体。
 *  首次捕获的设计值保持不变，后续动态创建的控件在构造完成后合并捕获。
 *  继承字体由 Qt 传播；Popup、ToolTip 子树交给当前样式计算，不再次缩放。
 *  动态控件显式字号若与父控件当前字号同单位且相等，按继承字号处理。
 *  复合控件可在首次捕获前设置 ownsProportionalMetrics=true：自身约束及字体
 *  仍参与缩放，其布局和子树则由控件在 updated
 * 后自行更新，内部事件不触发全树刷新。
 *  客户区为空时保留上次比例；不转换输入坐标，也不改变绘图后端或业务信号。
 *  连续 Resize 在停稳 80 ms 后合并更新；初始化、动态控件及显式 refresh 不等待。
 */
class ProportionalUi final : public QObject {
  Q_OBJECT

 public:
  explicit ProportionalUi(QWidget* root);
  ~ProportionalUi() override;

  /** 替换未缩放的设计 QSS，并将刷新请求合并到下一轮事件循环。
   *  仅换算 px 长度，其他单位及色值保持原样；须立即生效时显式调用 refresh。
   */
  void setStyleSheet(const QString& design_sheet);
  /** 同步补充捕获新对象并应用当前客户区比例；已捕获对象不得再写入新的设计度量。
   *  显式 resize 的 QDialog 仅首次应用或根比例变化时按设计尺寸缩放，
   *  同一比例下保留用户调整的尺寸；未指定尺寸的对话框随内容调整。
   */
  void refresh();
  /** 返回最近一次应用的比例；首次刷新前为 1。 */
  qreal factor() const;
  /** 返回所在原生控件树的比例，供布局断点换算逻辑宽度；未安装控制器时为 1。 */
  static qreal factorFor(const QWidget* widget);
  /** 从未缩放的设计 QSS 换算 px 长度；factor 须为有限正数，不保存或复用结果。
   */
  static QString scaledStyleSheet(const QString& design_sheet, qreal factor);

 signals:
  /** 度量发生更新后发出；比例、样式和对象均未变化时不发出。
   *  自管复合控件应从原始设计值计算，避免累计缩放。
   */
  void updated(qreal factor);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
