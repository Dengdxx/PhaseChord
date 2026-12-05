/** @file appearance.hpp
 *  @brief 工作台配色覆盖项、主题角色和设置接口。
 */

#pragma once

#include <QColor>
#include <QString>

class QSettings;

// 只保存用户覆盖的颜色。无效 QColor 表示使用该项的默认值。
struct AppearanceOverrides {
  QColor background;
  QColor surface;
  QColor text;
  QColor accent;

  bool operator==(const AppearanceOverrides& other) const;
};

// 解析工作台控件和自绘内容的颜色。默认主题复用现有各角色的原色值。
class AppearanceTheme {
 public:
  explicit AppearanceTheme(const AppearanceOverrides& overrides = {});

  const AppearanceOverrides& overrides() const { return overrides_; }
  QColor background() const;
  QColor surface() const;
  QColor text() const;
  QColor accent() const;
  // 供顶栏的自绘控件使用，与工作台样式表的底色一致。
  QColor bannerBackground() const;
  // 工作台外框使用与顶栏分隔线相同的颜色。
  QColor frameBorderColor() const;
  QColor summaryBackground() const;
  QColor detailBackground() const;
  QColor plotCanvas() const;
  QColor plotGrid() const;
  QColor panelText(const QColor& default_color) const;
  QColor panelMuted(const QColor& default_color) const;
  QColor selectionBackground() const;
  QColor selectionText(const QColor& default_color) const;

  // 语义色保留原有色相。自定义主题下必要时调亮或调暗，使其与实际底色可辨。
  QColor semanticInk(const QColor& default_color, const QColor& background, double ratio = 4.5) const;
  QColor semanticBackground(const QColor& default_color, const QColor& surface) const;
  // 浅底区块与三档语义状态配色（在自定义与中等灰度主题下保持 >= 4.5:1 文字对比度）。
  QColor subtleBackground() const;
  QColor statusSuccessBg() const;
  QColor statusSuccessInk() const;
  QColor statusWarningBg() const;
  QColor statusWarningBorder() const;
  QColor statusWarningInk() const;
  QColor statusDangerBg() const;
  QColor statusDangerBorder() const;
  QColor statusDangerInk() const;
  // 计算两种不透明颜色间的 WCAG 相对亮度对比度。
  static double contrastRatio(const QColor& first, const QColor& second);

  // 用已解析的颜色展开 Qt 资源中的工作台样式表。
  QString styleSheet() const;
  // 展开外观预览中的通用控件规则，复用工作台样式表中的对应声明。
  QString previewStyleSheet() const;
  // 基础文字与背景不可读时返回提示，空字符串表示可应用。
  QString contrastError() const;

 private:
  enum class Kind;
  QColor roleColor(Kind kind, const QColor& original) const;
  QString resolveStyleSheet(QString sheet) const;
  bool isDefault() const;

  AppearanceOverrides overrides_;
};

enum class AppearanceHarmony {
  Custom, Analogous, Monochromatic, Triad, Complementary, SplitComplementary,
  DoubleSplitComplementary, Square, Compound, Shades
};

// 以强调色为基准生成配色草稿，保留窗口背景的明暗倾向。自定义规则返回原草稿。
AppearanceOverrides makeHarmonyPalette(const AppearanceTheme& draft, AppearanceHarmony harmony);
// 随机更换基准色相，同时保留当前规则和窗口背景的明暗倾向。
AppearanceOverrides randomAppearancePalette(const AppearanceTheme& draft, AppearanceHarmony harmony);

// 解析 #RRGGBB 色值，格式无效时返回无效 QColor。
QColor parseAppearanceColor(QStringView value);
// 从指定设置读取配色。无效值取默认值，不可读的配色组合整体恢复为默认主题。
AppearanceOverrides loadAppearance(QSettings& settings);
// 更新指定设置里的配色覆盖值并同步。若同步失败，返回 false。
bool saveAppearance(QSettings& settings, const AppearanceOverrides& overrides);
