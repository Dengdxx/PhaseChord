/** @file appearance_page.hpp
 *  @brief 工作台外观设置页及其配色编辑接口。
 */

#pragma once

#include <QWidget>
#include <array>
#include <functional>
#include <optional>

#include "appearance.hpp"

class AppearanceColorPicker;
class ElidedLabel;
class QBoxLayout;
class QComboBox;
class QFrame;
class QKeyEvent;
class QLineEdit;
class QPushButton;
class QResizeEvent;
class QTableWidget;
class QwtPlot;
class QwtPlotCurve;
class QwtPlotGrid;

// 在工作台内编辑本机配色。切换页面时保留草稿，应用后更新撤销的基准。
// apply 返回 false 时保留草稿并显示保存失败提示。
class AppearancePage : public QWidget {
 public:
  AppearancePage(const AppearanceOverrides& saved,
                 std::function<bool(const AppearanceOverrides&)> apply,
                 QWidget* parent = nullptr);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  class PaletteStrip;

  struct Field {
    QString label;
    const char* name;
    QColor AppearanceOverrides::*override_color;
    QColor (AppearanceTheme::*color)() const;
    QFrame* row = nullptr;
    QPushButton* swatch = nullptr;
    QLineEdit* input = nullptr;
  };

  QFrame* BuildForm();
  QWidget* BuildPreview();
  void SetDraft(const AppearanceOverrides& colors);
  void ResetDraft(const AppearanceOverrides& colors);
  void SelectColor(int index);
  AppearanceHarmony CurrentHarmony() const;
  void UpdateHarmonyControls();
  void UpdatePageStyle();
  void UpdateLayout();
  void RefreshPreview();
  void UpdatePreviewTheme(const AppearanceTheme& theme);

  const std::function<bool(const AppearanceOverrides&)> apply_;
  AppearanceOverrides saved_;
  AppearanceOverrides draft_;
  std::optional<AppearanceOverrides> preview_colors_;
  QColor swatch_outline_;
  std::array<Field, 4> fields_;
  QBoxLayout* panels_;
  QFrame* editor_;
  QComboBox* harmony_;
  QPushButton* link_hues_;
  AppearanceColorPicker* color_picker_;
  PaletteStrip* palette_strip_;
  QWidget* preview_;
  QTableWidget* sample_status_;
  QwtPlot* sample_plot_;
  QwtPlotGrid* sample_grid_;
  QwtPlotCurve* sample_curve_;
  ElidedLabel* feedback_;
  QPushButton* restore_button_;
  QPushButton* undo_button_;
  QPushButton* apply_button_;
};
