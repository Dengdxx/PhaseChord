/** @file appearance.hpp
 *  @brief 工作台配色覆盖项、语义主题色彩解析和设置存取接口。
 */

#pragma once

#include <QColor>
#include <QString>

class QSettings;

/** 只保存用户覆盖的四项基准色。无效 QColor 表示使用该角色默认值。 */
struct AppearanceOverrides {
  QColor background;
  QColor surface;
  QColor text;
  QColor accent;

  bool operator==(const AppearanceOverrides& other) const;
};

/** @brief 解析工作台浅/深及自定义主题的完整语义色板。
 *  @note 所有前景与文字色均基于 WCAG 2.x 对对应背景做 >= 4.5:1 可辨度校验。
 */
class AppearanceTheme {
 public:
  explicit AppearanceTheme(const AppearanceOverrides& overrides = {});

  const AppearanceOverrides& overrides() const { return overrides_; }
  bool isDefault() const;
  bool isDark() const;

  // 四项基础色角色
  QColor background() const;
  QColor surface() const;
  QColor text() const;
  QColor accent() const;

  // 表面层次色
  QColor bannerBackground() const;
  QColor headerSurface() const;
  QColor insetSurface() const;
  QColor subtleBackground() const;
  QColor summaryBackground() const;
  QColor detailBackground() const;
  QColor alternateSurface() const;
  QColor plotCanvas() const;
  QColor plotGrid() const;
  QColor disabledSurface() const;

  // 边框与分割线
  QColor frameBorderColor() const;
  QColor bannerLine() const;
  QColor panelLine() const;
  QColor rowLine() const;
  QColor divider() const;
  QColor controlLine() const;
  QColor controlHoverLine() const;
  QColor focusColor() const;
  QColor disabledLine() const;
  QColor waveSourceLine() const;

  // 文本色
  QColor titleText() const;
  QColor headingText() const;
  QColor brandText() const;
  QColor bannerMuted() const;
  QColor activeTabText() const;
  QColor controlText() const;
  QColor mutedText() const;
  QColor disabledText() const;
  QColor summaryText() const;
  QColor summaryCount() const;
  QColor summaryMuted() const;
  QColor detailText() const;
  QColor fieldText() const;
  QColor protocolText() const;
  QColor waveSourceText() const;
  QColor selectionText() const;
  QColor selectionText(const QColor& default_color) const;
  QColor tableSelectionText() const;
  QColor onPrimary() const;
  QColor panelText() const;
  QColor panelText(const QColor& default_color) const;
  QColor panelMuted() const;
  QColor panelMuted(const QColor& default_color) const;

  // 交互与强调色
  QColor primary() const;
  QColor primaryHover() const;
  QColor primaryOutline() const;
  QColor accentLine() const;
  QColor accentPanelText() const;
  QColor tabHover() const;
  QColor controlHover() const;
  QColor controlPressed() const;
  QColor selectionBackground() const;
  QColor tableSelection() const;

  // 语义状态色
  QColor statusSuccessBg() const;
  QColor statusSuccessInk() const;
  QColor statusWarningBg() const;
  QColor statusWarningBorder() const;
  QColor statusWarningInk() const;
  QColor statusDangerBg() const;
  QColor statusDangerBorder() const;
  QColor statusDangerInk() const;

  /** 保留默认色相，必要时调整明度以满足与 background 的对比度要求。 */
  QColor semanticInk(const QColor& default_color, const QColor& background,
                     double ratio = 4.5) const;
  /** 基于当前面板表面混合生成语义状态底色。 */
  QColor semanticBackground(const QColor& default_color,
                            const QColor& surface) const;
  /** 返回共享波形/图例色板颜色，color_index 须为非负索引。 */
  static QColor plotChannelColor(int color_index);
  /** 计算两种不透明颜色之间的 WCAG 相对亮度对比度。 */
  static double contrastRatio(const QColor& first, const QColor& second);

  /** 基础文字与窗口或面板背景不可读时返回中文提示，空字符串表示通过。 */
  QString contrastError() const;

 private:
  enum class Kind;
  QColor roleColor(Kind kind, const QColor& original) const;

  AppearanceOverrides overrides_;
};

enum class AppearanceHarmony {
  Custom,
  Analogous,
  Monochromatic,
  Triad,
  Complementary,
  SplitComplementary,
  DoubleSplitComplementary,
  Square,
  Compound,
  Shades
};

/** 以强调色为基准生成配色草稿，保留窗口背景明暗倾向；Custom 返回原草稿。 */
AppearanceOverrides makeHarmonyPalette(const AppearanceTheme& draft,
                                       AppearanceHarmony harmony);
/** 随机旋转基准色相，同时保留当前和谐规则与窗口明暗倾向。 */
AppearanceOverrides randomAppearancePalette(const AppearanceTheme& draft,
                                            AppearanceHarmony harmony);

/** 解析 #RRGGBB 格式色值，格式无效时返回无效 QColor。 */
QColor parseAppearanceColor(QStringView value);
/** 从 QSettings 读取配色；无效键忽略，组合不可读时整体回退为默认主题。 */
AppearanceOverrides loadAppearance(QSettings& settings);
/** 保存配色到 QSettings 并同步；对比度不足或写入失败时返回 false。 */
bool saveAppearance(QSettings& settings, const AppearanceOverrides& overrides);
