/** @file hardware_guide_page.hpp
 *  @brief 工作台的离线硬件测试引导页。
 */

#pragma once

#include <QScrollArea>
#include <memory>

class HardwareGuidePage : public QScrollArea {
 public:
  /** 创建引导页并核对工程板图与焊盘映射；资源或测点无效时在页内显示原因。 */
  explicit HardwareGuidePage(QWidget* parent = nullptr);
  ~HardwareGuidePage() override;

  /** 跳到当前项目的最终落点，供截图使用。引导未载入时返回 false。 */
  bool showFinalFrame();

 protected:
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
