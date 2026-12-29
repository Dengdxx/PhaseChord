/** @file appearance_model.hpp
 *  @brief 响应式主题管理器与外观编辑器 QML 视图模型。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QJSEngine>
#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantList>
#include <array>
#include <functional>

#include "appearance.hpp"
#include "wave/gpu_wave_plot_item.hpp"

/** @brief 暴露完整语义颜色令牌的响应式主题对象，供所有 QML 组件绑定。 */
class ThemeManager final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")
  Q_PROPERTY(bool isDefault READ isDefault NOTIFY changed)
  Q_PROPERTY(bool isDark READ isDark NOTIFY changed)

  Q_PROPERTY(QColor background READ background NOTIFY changed)
  Q_PROPERTY(QColor surface READ surface NOTIFY changed)
  Q_PROPERTY(QColor text READ text NOTIFY changed)
  Q_PROPERTY(QColor accent READ accent NOTIFY changed)

  Q_PROPERTY(QColor bannerBackground READ bannerBackground NOTIFY changed)
  Q_PROPERTY(QColor headerSurface READ headerSurface NOTIFY changed)
  Q_PROPERTY(QColor insetSurface READ insetSurface NOTIFY changed)
  Q_PROPERTY(QColor subtleBackground READ subtleBackground NOTIFY changed)
  Q_PROPERTY(QColor summaryBackground READ summaryBackground NOTIFY changed)
  Q_PROPERTY(QColor detailBackground READ detailBackground NOTIFY changed)
  Q_PROPERTY(QColor alternateSurface READ alternateSurface NOTIFY changed)
  Q_PROPERTY(QColor plotCanvas READ plotCanvas NOTIFY changed)
  Q_PROPERTY(QColor plotGrid READ plotGrid NOTIFY changed)
  Q_PROPERTY(QColor disabledSurface READ disabledSurface NOTIFY changed)

  Q_PROPERTY(QColor frameBorderColor READ frameBorderColor NOTIFY changed)
  Q_PROPERTY(QColor bannerLine READ bannerLine NOTIFY changed)
  Q_PROPERTY(QColor panelLine READ panelLine NOTIFY changed)
  Q_PROPERTY(QColor rowLine READ rowLine NOTIFY changed)
  Q_PROPERTY(QColor divider READ divider NOTIFY changed)
  Q_PROPERTY(QColor controlLine READ controlLine NOTIFY changed)
  Q_PROPERTY(QColor controlHoverLine READ controlHoverLine NOTIFY changed)
  Q_PROPERTY(QColor focusColor READ focusColor NOTIFY changed)
  Q_PROPERTY(QColor disabledLine READ disabledLine NOTIFY changed)
  Q_PROPERTY(QColor waveSourceLine READ waveSourceLine NOTIFY changed)

  Q_PROPERTY(QColor titleText READ titleText NOTIFY changed)
  Q_PROPERTY(QColor headingText READ headingText NOTIFY changed)
  Q_PROPERTY(QColor brandText READ brandText NOTIFY changed)
  Q_PROPERTY(QColor bannerMuted READ bannerMuted NOTIFY changed)
  Q_PROPERTY(QColor activeTabText READ activeTabText NOTIFY changed)
  Q_PROPERTY(QColor controlText READ controlText NOTIFY changed)
  Q_PROPERTY(QColor mutedText READ mutedText NOTIFY changed)
  Q_PROPERTY(QColor disabledText READ disabledText NOTIFY changed)
  Q_PROPERTY(QColor summaryText READ summaryText NOTIFY changed)
  Q_PROPERTY(QColor summaryCount READ summaryCount NOTIFY changed)
  Q_PROPERTY(QColor summaryMuted READ summaryMuted NOTIFY changed)
  Q_PROPERTY(QColor detailText READ detailText NOTIFY changed)
  Q_PROPERTY(QColor fieldText READ fieldText NOTIFY changed)
  Q_PROPERTY(QColor protocolText READ protocolText NOTIFY changed)
  Q_PROPERTY(QColor waveSourceText READ waveSourceText NOTIFY changed)
  Q_PROPERTY(QColor selectionText READ selectionText NOTIFY changed)
  Q_PROPERTY(QColor tableSelectionText READ tableSelectionText NOTIFY changed)
  Q_PROPERTY(QColor onPrimary READ onPrimary NOTIFY changed)
  Q_PROPERTY(QColor panelText READ panelText NOTIFY changed)
  Q_PROPERTY(QColor panelMuted READ panelMuted NOTIFY changed)

  Q_PROPERTY(QColor primary READ primary NOTIFY changed)
  Q_PROPERTY(QColor primaryHover READ primaryHover NOTIFY changed)
  Q_PROPERTY(QColor primaryOutline READ primaryOutline NOTIFY changed)
  Q_PROPERTY(QColor accentLine READ accentLine NOTIFY changed)
  Q_PROPERTY(QColor accentPanelText READ accentPanelText NOTIFY changed)
  Q_PROPERTY(QColor tabHover READ tabHover NOTIFY changed)
  Q_PROPERTY(QColor controlHover READ controlHover NOTIFY changed)
  Q_PROPERTY(QColor controlPressed READ controlPressed NOTIFY changed)
  Q_PROPERTY(QColor selectionBackground READ selectionBackground NOTIFY changed)
  Q_PROPERTY(QColor tableSelection READ tableSelection NOTIFY changed)

  Q_PROPERTY(QColor statusSuccessBg READ statusSuccessBg NOTIFY changed)
  Q_PROPERTY(QColor statusSuccessInk READ statusSuccessInk NOTIFY changed)
  Q_PROPERTY(QColor statusWarningBg READ statusWarningBg NOTIFY changed)
  Q_PROPERTY(QColor statusWarningBorder READ statusWarningBorder NOTIFY changed)
  Q_PROPERTY(QColor statusWarningInk READ statusWarningInk NOTIFY changed)
  Q_PROPERTY(QColor statusDangerBg READ statusDangerBg NOTIFY changed)
  Q_PROPERTY(QColor statusDangerBorder READ statusDangerBorder NOTIFY changed)
  Q_PROPERTY(QColor statusDangerInk READ statusDangerInk NOTIFY changed)

 public:
  explicit ThemeManager(QObject* parent = nullptr);

  /** 返回注册给 QML 单例 PcTheme 的全局主题实例（仅由应用创建和持有）。 */
  static ThemeManager* globalInstance();
  /** 指定全局主题实例，须在加载 QML 引擎前调用，传 nullptr 清除绑定。 */
  static void setGlobalInstance(ThemeManager* instance);

  const AppearanceTheme& theme() const { return theme_; }
  /** 仅在配色覆盖项实际变化时更新主题并发出 changed 信号。 */
  void setTheme(const AppearanceTheme& theme);

  bool isDefault() const { return theme_.isDefault(); }
  bool isDark() const { return theme_.isDark(); }

  QColor background() const { return theme_.background(); }
  QColor surface() const { return theme_.surface(); }
  QColor text() const { return theme_.text(); }
  QColor accent() const { return theme_.accent(); }
  QColor bannerBackground() const { return theme_.bannerBackground(); }
  QColor headerSurface() const { return theme_.headerSurface(); }
  QColor insetSurface() const { return theme_.insetSurface(); }
  QColor subtleBackground() const { return theme_.subtleBackground(); }
  QColor summaryBackground() const { return theme_.summaryBackground(); }
  QColor detailBackground() const { return theme_.detailBackground(); }
  QColor alternateSurface() const { return theme_.alternateSurface(); }
  QColor plotCanvas() const { return theme_.plotCanvas(); }
  QColor plotGrid() const { return theme_.plotGrid(); }
  QColor disabledSurface() const { return theme_.disabledSurface(); }
  QColor frameBorderColor() const { return theme_.frameBorderColor(); }
  QColor bannerLine() const { return theme_.bannerLine(); }
  QColor panelLine() const { return theme_.panelLine(); }
  QColor rowLine() const { return theme_.rowLine(); }
  QColor divider() const { return theme_.divider(); }
  QColor controlLine() const { return theme_.controlLine(); }
  QColor controlHoverLine() const { return theme_.controlHoverLine(); }
  QColor focusColor() const { return theme_.focusColor(); }
  QColor disabledLine() const { return theme_.disabledLine(); }
  QColor waveSourceLine() const { return theme_.waveSourceLine(); }
  QColor titleText() const { return theme_.titleText(); }
  QColor headingText() const { return theme_.headingText(); }
  QColor brandText() const { return theme_.brandText(); }
  QColor bannerMuted() const { return theme_.bannerMuted(); }
  QColor activeTabText() const { return theme_.activeTabText(); }
  QColor controlText() const { return theme_.controlText(); }
  QColor mutedText() const { return theme_.mutedText(); }
  QColor disabledText() const { return theme_.disabledText(); }
  QColor summaryText() const { return theme_.summaryText(); }
  QColor summaryCount() const { return theme_.summaryCount(); }
  QColor summaryMuted() const { return theme_.summaryMuted(); }
  QColor detailText() const { return theme_.detailText(); }
  QColor fieldText() const { return theme_.fieldText(); }
  QColor protocolText() const { return theme_.protocolText(); }
  QColor waveSourceText() const { return theme_.waveSourceText(); }
  QColor selectionText() const { return theme_.selectionText(); }
  QColor tableSelectionText() const { return theme_.tableSelectionText(); }
  QColor onPrimary() const { return theme_.onPrimary(); }
  QColor panelText() const { return theme_.panelText(); }
  QColor panelMuted() const { return theme_.panelMuted(); }
  QColor primary() const { return theme_.primary(); }
  QColor primaryHover() const { return theme_.primaryHover(); }
  QColor primaryOutline() const { return theme_.primaryOutline(); }
  QColor accentLine() const { return theme_.accentLine(); }
  QColor accentPanelText() const { return theme_.accentPanelText(); }
  QColor tabHover() const { return theme_.tabHover(); }
  QColor controlHover() const { return theme_.controlHover(); }
  QColor controlPressed() const { return theme_.controlPressed(); }
  QColor selectionBackground() const { return theme_.selectionBackground(); }
  QColor tableSelection() const { return theme_.tableSelection(); }
  QColor statusSuccessBg() const { return theme_.statusSuccessBg(); }
  QColor statusSuccessInk() const { return theme_.statusSuccessInk(); }
  QColor statusWarningBg() const { return theme_.statusWarningBg(); }
  QColor statusWarningBorder() const { return theme_.statusWarningBorder(); }
  QColor statusWarningInk() const { return theme_.statusWarningInk(); }
  QColor statusDangerBg() const { return theme_.statusDangerBg(); }
  QColor statusDangerBorder() const { return theme_.statusDangerBorder(); }
  QColor statusDangerInk() const { return theme_.statusDangerInk(); }

  Q_INVOKABLE QColor channelColor(int index) const {
    return AppearanceTheme::plotChannelColor(index);
  }
  Q_INVOKABLE double contrastRatio(const QColor& a, const QColor& b) const {
    return AppearanceTheme::contrastRatio(a, b);
  }
  /** 格式化数值输入框显示文本；非有限值返回空字符串。 */
  Q_INVOKABLE QString formatSpinNumber(double value, int decimals,
                                       bool naturalDecimals) const;
  /** 将数值钳位到 [minVal, maxVal] 并按 decimals 四舍五入。 */
  Q_INVOKABLE double clampAndRoundSpin(double value, double minVal,
                                       double maxVal, int decimals) const;

 signals:
  void changed();

 private:
  AppearanceTheme theme_;
};

/** @brief 将应用持有的 ThemeManager 实例暴露为 QML 单例 PcTheme。 */
struct PcThemeForeign {
  Q_GADGET
  QML_FOREIGN(ThemeManager)
  QML_SINGLETON
  QML_NAMED_ELEMENT(PcTheme)

 public:
  static ThemeManager* create(QQmlEngine*, QJSEngine*) {
    auto* inst = ThemeManager::globalInstance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
  }
};

/** @brief 外观编辑页与色轮、色阶、对比度检验的状态模型。 */
class AppearanceEditorModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")
  Q_PROPERTY(QStringList roleLabels READ roleLabels CONSTANT)
  Q_PROPERTY(QStringList roleHexes READ roleHexes NOTIFY stateChanged)
  Q_PROPERTY(QVariantList roleColors READ roleColors NOTIFY stateChanged)
  Q_PROPERTY(int activeRole READ activeRole NOTIFY stateChanged)
  Q_PROPERTY(QString activeRoleLabel READ activeRoleLabel NOTIFY stateChanged)
  Q_PROPERTY(int harmonyMode READ harmonyMode NOTIFY stateChanged)
  Q_PROPERTY(QStringList harmonyLabels READ harmonyLabels CONSTANT)
  Q_PROPERTY(bool linkHues READ linkHues NOTIFY stateChanged)
  Q_PROPERTY(int hueAnchor READ hueAnchor NOTIFY stateChanged)
  Q_PROPERTY(QVariantList toneColors READ toneColors NOTIFY stateChanged)
  Q_PROPERTY(int selectedTone READ selectedTone NOTIFY stateChanged)
  Q_PROPERTY(int activeHue READ activeHue NOTIFY stateChanged)
  Q_PROPERTY(int activeSaturation READ activeSaturation NOTIFY stateChanged)
  Q_PROPERTY(int activeValue READ activeValue NOTIFY stateChanged)
  Q_PROPERTY(bool verdictOk READ verdictOk NOTIFY stateChanged)
  Q_PROPERTY(QString verdictText READ verdictText NOTIFY stateChanged)
  Q_PROPERTY(QString verdictDetail READ verdictDetail NOTIFY stateChanged)
  Q_PROPERTY(QString feedback READ feedback NOTIFY stateChanged)
  Q_PROPERTY(bool canApply READ canApply NOTIFY stateChanged)
  Q_PROPERTY(bool canUndo READ canUndo NOTIFY stateChanged)
  Q_PROPERTY(bool canReset READ canReset NOTIFY stateChanged)
  Q_PROPERTY(ThemeManager* previewTheme READ previewTheme CONSTANT)
  Q_PROPERTY(WavePlotController* previewPlot READ previewPlot CONSTANT)

 public:
  enum HarmonyMode {
    Custom = 0,
    Analogous = 1,
    Monochromatic = 2,
    Triad = 3,
    Complementary = 4,
    SplitComplementary = 5,
    DoubleSplitComplementary = 6,
    Square = 7,
    Compound = 8,
    Shades = 9,
  };
  Q_ENUM(HarmonyMode)

  static constexpr int kRoleCount = 4;
  static constexpr int kToneCount = 7;
  static constexpr int kOriginalTone = 3;

  /** @param initial 已保存的初始配色覆盖值。
   *  @param apply_callback 应用并持久化时触发；返回 false
   * 时保留草稿并提示失败。
   */
  AppearanceEditorModel(
      const AppearanceOverrides& initial,
      std::function<bool(const AppearanceOverrides&)> apply_callback,
      QObject* parent = nullptr);

  void setSavedOverrides(const AppearanceOverrides& saved);
  const AppearanceOverrides& draft() const { return draft_; }
  const AppearanceOverrides& saved() const { return saved_; }

  QStringList roleLabels() const;
  QStringList roleHexes() const;
  QVariantList roleColors() const;
  int activeRole() const { return active_role_; }
  QString activeRoleLabel() const;
  int harmonyMode() const { return harmony_mode_; }
  QStringList harmonyLabels() const;
  bool linkHues() const { return link_hues_; }
  int hueAnchor() const { return harmony_mode_ == 0 ? -1 : 3; }
  QVariantList toneColors() const;
  int selectedTone() const { return tone_ramps_[active_role_].selected; }
  /** 选中颜色的色相，0..359。灰色没有色相，沿用上一次的值。 */
  int activeHue() const;
  /** 选中颜色的饱和度和明度，0..255。 */
  int activeSaturation() const;
  int activeValue() const;
  /** 这套颜色能不能用：结论、依据，以及是否通过。 */
  bool verdictOk() const { return feedback_.isEmpty(); }
  QString verdictText() const;
  QString verdictDetail() const { return verdict_detail_; }
  QString feedback() const { return feedback_; }
  bool canApply() const { return can_apply_; }
  bool canUndo() const { return can_undo_; }
  bool canReset() const { return can_reset_; }
  ThemeManager* previewTheme() { return &preview_theme_; }
  WavePlotController* previewPlot() { return &preview_plot_; }

  Q_INVOKABLE void selectRole(int index);
  Q_INVOKABLE void setRoleHex(int index, const QString& text);
  Q_INVOKABLE void normalizeRoleHex(int index);
  Q_INVOKABLE void applyWheelColors(const QVariantList& colors,
                                    bool harmony_rotation);
  Q_INVOKABLE void setActiveHue(int degrees);
  Q_INVOKABLE void setActiveSaturation(int saturation);
  Q_INVOKABLE void setActiveValue(int value);
  Q_INVOKABLE void selectTone(int step_index);
  Q_INVOKABLE void setHarmonyMode(int index);
  Q_INVOKABLE void setLinkHues(bool linked);
  Q_INVOKABLE void randomize();
  Q_INVOKABLE void resetDefault();
  Q_INVOKABLE void undo();
  Q_INVOKABLE bool apply();

 signals:
  void stateChanged();

 private:
  struct ToneRamp {
    QColor base;
    int selected = kOriginalTone;
  };

  /** 滑块的位置。单靠 RGB 反推会在灰色和黑色处丢掉色相与饱和度。 */
  struct Hsv {
    float hue = 0.0f;
    float saturation = 0.0f;
    float value = 0.0f;

    QColor color() const {
      return QColor::fromRgb(QColor::fromHsvF(hue, saturation, value).rgb());
    }
  };

  void setActiveHsv(const Hsv& hsv);
  void syncHsv(int index, const QColor& color);
  static QColor toneStepColor(const QColor& base, int step_index);
  void resetToneRamp(int index);
  void loadOverridesToDraft(const AppearanceOverrides& overrides,
                            bool reset_harmony);
  void refreshState(bool sync_hexes);

  AppearanceOverrides saved_;
  AppearanceOverrides draft_;
  ThemeManager preview_theme_;
  WavePlotController preview_plot_;
  int active_role_ = 3;
  int harmony_mode_ = 0;
  bool link_hues_ = false;
  std::array<ToneRamp, kRoleCount> tone_ramps_;
  std::array<QString, kRoleCount> role_hex_;
  std::array<Hsv, kRoleCount> role_hsv_;
  QString verdict_detail_;
  QString feedback_;
  bool can_apply_ = false;
  bool can_undo_ = false;
  bool can_reset_ = false;
  std::function<bool(const AppearanceOverrides&)> apply_callback_;
};
