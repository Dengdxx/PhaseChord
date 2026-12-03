/** @file motor_profile_page.hpp
 *  @brief 嵌入主窗口工作区的电机手册资料档案页面。
 */
#pragma once

#include <QString>
#include <QWidget>
#include <memory>

class AppearanceTheme;
class QResizeEvent;
class QShowEvent;

namespace motor_profile {

/** 集中浏览与编辑本机手册原文，不持有设备连接，也不修改运行配置。
 *  由主窗口「电机档案」顶级页签按需创建并嵌入页面栈；
 *  读写失败显示原因并保留草稿；离开页签或关闭主窗口时若草稿未保存须确认。
 */
class MotorProfilePage final : public QWidget {
 public:
  MotorProfilePage(QString storage_file, const AppearanceTheme& appearance,
                   QWidget* parent = nullptr);
  ~MotorProfilePage() override;

  /** 同步主题配色，保留当前档案和未保存草稿。 */
  void setAppearance(const AppearanceTheme& appearance);
  /** 检查当前是否存在仍在阻塞操作的子模态对话框（如文件选择或确认框）。 */
  bool hasModalOperation() const;
  /** 离开页面或关闭窗口前提交活动单元格并处理未保存草稿确认。
   *  存在活动子模态窗、用户取消或保存失败时返回 false。
   */
  bool confirmLeave();
  /** 按当前窗口宽度与比例缩放重新计算左侧栏和字段栏布局。 */
  void updateResponsiveLayout();

 protected:
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};

}  // namespace motor_profile
