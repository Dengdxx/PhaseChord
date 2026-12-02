/** @file motor_profile_dialog.hpp
 *  @brief 独立管理本机电机手册档案的非模态窗口。
 */
#pragma once

#include <QDialog>
#include <QString>
#include <memory>

class AppearanceTheme;
class QCloseEvent;
class QResizeEvent;

namespace motor_profile {

/** 编辑本机手册原文，不持有设备连接，也不修改运行配置。
 *  调用方须在 GUI 线程提供资料库文件路径，通过 show 非模态显示。
 *  主窗口应无 parent 独立持有此窗口，避免参与主界面比例缩放。
 *  读写失败显示原因并保留草稿；关闭时取消保存确认会拒绝关闭。
 */
class MotorProfileDialog final : public QDialog {
 public:
  MotorProfileDialog(QString storage_file, const AppearanceTheme& appearance,
                     QWidget* parent = nullptr);
  ~MotorProfileDialog() override;

  /** 同步配色，保留当前档案和未保存草稿。 */
  void setAppearance(const AppearanceTheme& appearance);
  /** 按关闭按钮相同的保存确认流程处理 Esc。 */
  void reject() override;

 protected:
  void closeEvent(QCloseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};

}  // namespace motor_profile
