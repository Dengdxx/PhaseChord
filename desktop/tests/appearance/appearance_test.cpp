/** @file appearance_test.cpp
 *  @brief 验证工作台配色设置、配色方案和外观页交互。
 */

#include "appearance/appearance.hpp"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSlider>
#include <QStringList>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "appearance/appearance_page.hpp"

using namespace Qt::StringLiterals;

namespace {
void Require(bool condition, const char* message) {
  if (!condition) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

template<typename Widget>
Widget* Child(QWidget& owner, const QString& name) {
  auto* child = owner.findChild<Widget*>(name);
  Require(child != nullptr, "missing appearance control");
  return child;
}

void CheckStyles() {
  const AppearanceTheme defaults;
  const auto original = defaults.styleSheet();
  Require(!original.isEmpty() && !original.contains(u'@'), "resolve default stylesheet resources");
  Require(original.contains(u"background: #ba5332; border-color: #ba5332; color: white;"_s), "default primary button");
  Require(original.contains(u"border-bottom-color: #d97757;"_s), "default selected tab");
  Require(original.contains(u"url(:/art/chevron.xpm)"_s) && original.contains(u"url(:/art/check.xpm)"_s),
          "default icons");

  AppearanceOverrides accent;
  accent.accent = QColor("#2863cc");
  const AppearanceTheme accent_only(accent);
  Require(accent_only.styleSheet().contains(u"background: #2863cc; border-color: #2863cc;"_s), "accent override");
  Require(accent_only.plotCanvas() == defaults.plotCanvas() && accent_only.plotGrid() == defaults.plotGrid(),
          "accent override leaves plot paper and grid colors intact");

  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"), QColor("#eceff4"), QColor("#8ab8ef")});
  const auto custom = dark.styleSheet();
  Require(!custom.contains(u'@') && custom.contains(u"QComboBox QAbstractItemView"_s), "resolve custom overlay styles");
  Require(custom.contains(u"url(:/art/chevron-light.xpm)"_s) && custom.contains(u"url(:/art/check-light.xpm)"_s),
          "light icons on a dark panel");

  QWidget root;
  root.setObjectName(u"root"_s);
  root.setAttribute(Qt::WA_StyledBackground);
  root.resize(80, 40);
  QLineEdit field(&root);
  field.setFocusPolicy(Qt::NoFocus);
  field.resize(64, 24);
  field.move(8, 8);
  root.setStyleSheet(original);
  root.show();
  const auto pixel = [&root] { return root.grab().toImage().pixelColor(3, 3); };
  const auto field_pixel = [&field] { return field.grab().toImage().pixelColor(10, 10); };
  const auto default_field_color = field_pixel();
  Require(pixel() == defaults.background(), "paint default window background");
  root.setStyleSheet(custom);
  Require(pixel() == dark.background() && field_pixel() == dark.surface(), "paint custom window and field backgrounds");
  root.setStyleSheet(original);
  Require(pixel() == defaults.background() && field_pixel() == default_field_color,
          "restore window and clear custom-only field styles");
  root.setStyleSheet(custom);
  Require(pixel() == dark.background() && field_pixel() == dark.surface(), "reapply custom window and field styles");
}

void CheckSettings() {
  QTemporaryDir directory;
  Require(directory.isValid(), "create isolated settings directory");
  const auto path = directory.filePath(u"appearance.ini"_s);
  QSettings settings(path, QSettings::IniFormat);
  Require(loadAppearance(settings) == AppearanceOverrides{}, "start with built-in colors");
  settings.setValue(u"other/value"_s, 42);

  AppearanceOverrides chosen;
  chosen.accent = QColor("#2863cc");
  Require(saveAppearance(settings, chosen) && QFileInfo::exists(path), "write valid overrides to disk");
  QSettings reloaded(path, QSettings::IniFormat);
  Require(loadAppearance(reloaded) == chosen, "read saved overrides from a new settings instance");
  Require(reloaded.allKeys().size() == 2 && reloaded.contains(u"appearance/accent"_s) &&
              reloaded.contains(u"other/value"_s), "store only changed colors");

  AppearanceOverrides bad_combination = chosen;
  bad_combination.background = AppearanceTheme{}.text();
  Require(!saveAppearance(reloaded, bad_combination) && loadAppearance(reloaded) == chosen,
          "reject unreadable save without replacing stored colors");

  reloaded.setValue(u"appearance/background"_s, u"#11223344"_s);
  Require(loadAppearance(reloaded) == chosen, "ignore malformed stored color");
  reloaded.setValue(u"appearance/background"_s, bad_combination.background.name());
  Require(loadAppearance(reloaded) == AppearanceOverrides{}, "restore readable defaults for conflicting stored colors");

  Require(saveAppearance(reloaded, {}), "save restored defaults");
  Require(!reloaded.contains(u"appearance/accent"_s) && !reloaded.contains(u"appearance/background"_s) &&
              reloaded.value(u"other/value"_s).toInt() == 42,
          "clear only appearance overrides");
}

void CheckHarmonies() {
  struct Rule {
    AppearanceHarmony harmony;
    std::array<int, 3> offsets;
  };
  constexpr Rule rules[] = {
      {AppearanceHarmony::Analogous, {-30, 30, -30}},
      {AppearanceHarmony::Monochromatic, {0, 0, 0}},
      {AppearanceHarmony::Triad, {120, 240, 120}},
      {AppearanceHarmony::Complementary, {180, 180, 180}},
      {AppearanceHarmony::SplitComplementary, {150, 210, 150}},
      {AppearanceHarmony::DoubleSplitComplementary, {180, 30, 210}},
      {AppearanceHarmony::Square, {90, 180, 270}},
      {AppearanceHarmony::Compound, {180, 160, 30}},
      {AppearanceHarmony::Shades, {0, 0, 0}},
  };
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"), QColor("#eceff4"), QColor("#8ab8ef")});
  for (const auto& seed : {AppearanceTheme{}, dark}) {
    Require(makeHarmonyPalette(seed, AppearanceHarmony::Custom) == seed.overrides(), "custom keeps the current palette");
    for (const auto& rule : rules) {
      const AppearanceTheme themed(makeHarmonyPalette(seed, rule.harmony));
      Require(themed.contrastError().isEmpty() && themed.accent() == seed.accent() &&
                  (themed.background().lightness() < 128) == (seed.background().lightness() < 128),
              "each harmony keeps the accent and produces a readable palette in the current mode");
      const std::array roles{themed.background(), themed.surface(), themed.text()};
      for (std::size_t i = 0; i < roles.size(); ++i) {
        const int hue = roles[i].hslHue();
        const int delta = hue - seed.accent().hslHue() - rule.offsets[i];
        Require(hue >= 0 && std::abs(std::remainder(delta, 360.0)) <= 12.0,
                "each generated role follows the selected hue relation within RGB rounding");
      }
      if (rule.harmony == AppearanceHarmony::Shades) {
        Require(std::all_of(roles.cbegin(), roles.cend(), [&seed](const QColor& role) {
                  return std::abs(role.hslSaturationF() - seed.accent().hslSaturationF()) <= 0.08;
                }),
                "shades share the accent saturation within RGB rounding");
      }
    }
  }
  for (int hue = 0; hue < 360; ++hue) {
    const AppearanceTheme seed({{}, {}, {}, QColor::fromHsl(hue, 145, 100)});
    const auto palette = makeHarmonyPalette(seed, AppearanceHarmony::Analogous);
    const auto displayed = parseAppearanceColor(palette.surface.name());
    const int delta = displayed.hslHue() - seed.accent().hslHue() - 30;
    Require(displayed.hslHue() >= 0 && std::abs(std::remainder(delta, 360.0)) <= 12.0,
            "light preset panel retains its hue relation after writing it as HEX");
  }
}

void SendMouse(QWidget& target, QEvent::Type type, const QPointF& position,
               Qt::MouseButton button, Qt::MouseButtons buttons) {
  QMouseEvent event(type, position, target.mapToGlobal(position), button, buttons, Qt::NoModifier);
  QApplication::sendEvent(&target, &event);
}

void SendKey(QWidget& target, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
  QKeyEvent event(QEvent::KeyPress, key, modifiers);
  QApplication::sendEvent(&target, &event);
}

void CheckWheel() {
  const AppearanceOverrides saved{QColor("#102040"), QColor("#173b29"), QColor("#ffe1a5"), QColor("#2863cc")};
  int writes = 0;
  AppearancePage page(saved, [&](const AppearanceOverrides&) { ++writes; return true; });
  const std::array fields{Child<QLineEdit>(page, u"appearanceBackground"_s),
                          Child<QLineEdit>(page, u"appearanceSurface"_s),
                          Child<QLineEdit>(page, u"appearanceText"_s),
                          Child<QLineEdit>(page, u"appearanceAccent"_s)};
  const auto current = [&fields] {
    std::array<QColor, 4> colors;
    std::transform(fields.cbegin(), fields.cend(), colors.begin(), [](const auto* input) {
      return parseAppearanceColor(input->text());
    });
    return colors;
  };
  page.show();
  QApplication::processEvents();
  auto* wheel = Child<QWidget>(page, u"appearanceWheel"_s);
  auto* value = Child<QSlider>(page, u"appearanceValue"_s);
  auto* linked = Child<QPushButton>(page, u"appearanceLinkHues"_s);
  const auto swatches = page.findChildren<QPushButton*>(u"appearanceSwatch"_s);
  Require(wheel->isVisible() && !wheel->isWindow() && swatches.size() == fields.size() && !linked->isChecked(),
          "show one shared wheel with four roles and independent hues by default");
  swatches.back()->click();
  Require(swatches.back()->isChecked() &&
              std::count_if(swatches.cbegin(), swatches.cend(), [](const auto* swatch) { return swatch->isChecked(); }) == 1,
          "a swatch selects a single role on the wheel");
  const auto initial = current();
  const QPointF press(wheel->width() * 0.75, wheel->height() * 0.34);
  const QPointF drag(wheel->width() * 0.71, wheel->height() * 0.66);
  SendMouse(*wheel, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
  const auto pressed = current();
  SendMouse(*wheel, QEvent::MouseMove, drag, Qt::NoButton, Qt::LeftButton);
  SendMouse(*wheel, QEvent::MouseButtonRelease, drag, Qt::LeftButton, Qt::NoButton);
  const auto adjusted = current();
  Require(pressed.back() != initial.back() && adjusted.back() != pressed.back() && adjusted.back().isValid() &&
              std::equal(initial.cbegin(), initial.cend() - 1, adjusted.cbegin()) &&
              Child<QWidget>(page, u"root"_s)->styleSheet().contains(u"background: %1;"_s.arg(adjusted.back().name())),
          "independent drag updates the selected role and its live preview");

  swatches.front()->click();
  Require(value->value() == adjusted.front().value(), "switching roles loads the selected brightness");
  value->setValue(value->value() + 23);
  const auto brighter = current();
  Require(swatches.front()->isChecked() && !swatches.back()->isChecked() &&
              brighter.front().value() == value->value() && brighter.front() != adjusted.front() &&
              std::equal(brighter.cbegin() + 1, brighter.cend(), adjusted.cbegin() + 1),
          "brightness edits apply only to the selected role");

  linked->click();
  SendKey(*wheel, Qt::Key_Right, Qt::ShiftModifier);
  const auto rotated = current();
  const auto hue_delta = [](const QColor& before, const QColor& after) {
    return std::remainder((after.hsvHueF() - before.hsvHueF()) * 360.0, 360.0);
  };
  const double rotation = hue_delta(brighter.front(), rotated.front());
  Require(linked->isChecked() && std::abs(rotation) >= 10.0, "keyboard adjusts the linked hues");
  for (std::size_t i = 0; i < rotated.size(); ++i) {
    Require(rotated[i] != brighter[i] && std::abs(hue_delta(brighter[i], rotated[i]) - rotation) < 3.0 &&
                std::abs(rotated[i].saturation() - brighter[i].saturation()) <= 5 &&
                std::abs(rotated[i].value() - brighter[i].value()) <= 1,
            "linked rotation preserves all roles' saturation and brightness within RGB rounding");
  }

  auto* tone_strip = Child<QWidget>(page, u"appearanceTones"_s);
  std::array<QPushButton*, 7> tones;
  for (int index = 0; index < static_cast<int>(tones.size()); ++index) {
    auto* tone = Child<QPushButton>(*tone_strip, u"appearanceTone%1"_s.arg(index));
    tones[index] = tone;
    const QRect geometry(tone->mapTo(tone_strip, QPoint{}), tone->size());
    Require(tone->isVisible() && tone_strip->rect().contains(geometry), "all seven tone shortcuts fit within the strip");
  }
  tones.front()->click();
  const auto lighter = current();
  Require(lighter.front().value() > rotated.front().value() &&
              std::equal(lighter.cbegin() + 1, lighter.cend(), rotated.cbegin() + 1),
          "selecting a lighter tone changes only the active role with linkage on");
  tones.back()->click();
  const auto darker = current();
  Require(darker.front().value() < rotated.front().value() &&
              std::equal(darker.cbegin() + 1, darker.cend(), rotated.cbegin() + 1),
          "darker tones use the same anchor without moving the other colors");
  swatches.back()->click();
  Require(tones[3]->isChecked(), "a different role keeps its own tone selection");
  swatches.front()->click();
  Require(tones.back()->isChecked() && current() == darker, "switching back restores the role's selected tone");
  tones[3]->click();
  Require(current() == rotated, "middle tone restores the anchor after switching roles");

  Require(writes == 0, "color wheel edits stay in the draft until Apply");
  SendKey(*wheel, Qt::Key_Escape);
  Require(page.isVisible() && current() == initial && writes == 0,
          "Escape reverts all palette changes without leaving the page or writing");
}

void CheckPage() {
  AppearanceOverrides saved;
  saved.accent = QColor("#2863cc");
  int writes = 0;
  AppearanceOverrides committed;
  AppearancePage page(saved, [&](const AppearanceOverrides& values) {
    ++writes;
    if (writes == 1) { return false; }
    committed = values;
    return true;
  });
  QPushButton* apply = nullptr;
  for (auto* button : page.findChildren<QPushButton*>()) {
    if (button->property("appearanceApply").toBool()) { apply = button; break; }
  }
  auto* undo = Child<QPushButton>(page, u"appearanceUndo"_s);
  auto* reset = Child<QPushButton>(page, u"appearanceReset"_s);
  auto* accent = Child<QLineEdit>(page, u"appearanceAccent"_s);
  auto* background = Child<QLineEdit>(page, u"appearanceBackground"_s);
  auto* feedback = Child<QLabel>(page, u"appearanceFeedback"_s);
  // 从两列都能完整显示的高度开始，验证预览随窗口增高。
  page.resize(1120, 720);
  page.show();
  QApplication::processEvents();
  Require(apply != nullptr && !apply->isEnabled() && !undo->isEnabled(), "no actions before a draft change");

  auto* picker = Child<QWidget>(page, u"appearanceColorPicker"_s);
  auto* editor = picker->parentWidget();
  auto* palette_strip = Child<QWidget>(page, u"appearancePaletteStrip"_s);
  auto* preview = Child<QWidget>(page, u"root"_s);
  const auto bottom = [&page](const QWidget* widget) { return widget->mapTo(&page, QPoint(0, widget->height())).y(); };
  Require(editor->isAncestorOf(apply), "Apply belongs to the color editor");
  Require(palette_strip->isVisible() && editor->isAncestorOf(palette_strip) &&
              palette_strip->mapTo(&page, QPoint{}).y() >= bottom(picker),
          "the palette strip is visible below the color picker");
  const int action_gap = apply->mapTo(&page, QPoint{}).y() - bottom(palette_strip);
  Require(action_gap >= 0 && action_gap <= 2 * apply->height(), "Apply sits close below the palette strip");
  Require(bottom(editor) == bottom(preview), "the editor and preview bottoms align in the wide layout");

  auto* canvas = Child<QWidget>(page, u"appearancePlotCanvas"_s);
  const int original_height = canvas->height();
  page.resize(page.width(), page.height() + 120);
  QApplication::processEvents();
  Require(canvas->height() >= original_height + 90, "the preview plot grows with a tall window");
  Require(bottom(editor) == bottom(preview), "the editor and preview stay aligned when the window grows");

  auto* random = Child<QPushButton>(page, u"appearanceRandom"_s);
  auto* surface = Child<QLineEdit>(page, u"appearanceSurface"_s);
  auto* text = Child<QLineEdit>(page, u"appearanceText"_s);
  const auto read_draft = [&] {
    return AppearanceOverrides{parseAppearanceColor(background->text()), parseAppearanceColor(surface->text()),
                               parseAppearanceColor(text->text()), parseAppearanceColor(accent->text())};
  };
  const auto saved_colors = read_draft();
  auto* harmony = Child<QComboBox>(page, u"appearanceHarmony"_s);
  auto* linked = Child<QPushButton>(page, u"appearanceLinkHues"_s);
  const int custom = static_cast<int>(AppearanceHarmony::Custom);
  const int complementary = static_cast<int>(AppearanceHarmony::Complementary);
  const auto follows_complementary = [](const AppearanceOverrides& colors) {
    for (const auto& color : {colors.background, colors.surface, colors.text}) {
      const int delta = color.hslHue() - colors.accent.hslHue();
      if (std::abs(std::abs(std::remainder(delta, 360.0)) - 180.0) > 12.0) { return false; }
    }
    return true;
  };
  Require(harmony->isVisible() && harmony->currentIndex() == custom &&
              harmony->count() == static_cast<int>(AppearanceHarmony::Shades) + 1,
          "show all harmony presets with Custom selected initially");
  Require(linked->isVisible(), "the hue link switch is visible in Custom");
  linked->click();
  harmony->setCurrentIndex(complementary);
  const auto styled = read_draft();
  Require(styled.background != saved_colors.background && styled.accent == saved_colors.accent &&
              apply->isEnabled() && undo->isEnabled() && writes == 0 &&
              preview->styleSheet().contains(u"background: %1;"_s.arg(styled.background.name())),
          "choosing a harmony previews a draft around the current accent without writing");
  auto* wheel = Child<QWidget>(*picker, u"appearanceWheel"_s);
  const auto drag_wheel = [wheel] {
    const QPointF press(wheel->width() * 0.75, wheel->height() * 0.34);
    const QPointF drag(wheel->width() * 0.71, wheel->height() * 0.66);
    SendMouse(*wheel, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
    SendMouse(*wheel, QEvent::MouseMove, drag, Qt::NoButton, Qt::LeftButton);
    SendMouse(*wheel, QEvent::MouseButtonRelease, drag, Qt::LeftButton, Qt::NoButton);
  };
  drag_wheel();
  const auto adjusted = read_draft();
  Require(harmony->currentIndex() == complementary && adjusted.accent.hslHue() != styled.accent.hslHue() &&
              adjusted.background != styled.background && follows_complementary(adjusted) && writes == 0,
          "turning the accent on the wheel retains the selected harmony");
  const std::array before_turn{styled.background, styled.surface, styled.text, styled.accent};
  const std::array after_turn{adjusted.background, adjusted.surface, adjusted.text, adjusted.accent};
  for (std::size_t i = 0; i < before_turn.size(); ++i) {
    Require(std::abs(before_turn[i].saturation() - after_turn[i].saturation()) <= 5 &&
                std::abs(before_turn[i].value() - after_turn[i].value()) <= 1,
            "rotating a preset keeps each role's saturation and brightness within RGB rounding");
  }
  Require(!linked->isVisible(), "a preset hides the Custom hue link switch");
  random->click();
  const auto randomized = read_draft();
  Require(harmony->currentIndex() == complementary && randomized.accent.hslHue() != adjusted.accent.hslHue() &&
              follows_complementary(randomized) &&
              apply->isEnabled() && writes == 0,
          "randomizing after an accent edit preserves the selected color rule");
  accent->setText(u"#3B7750"_s);
  Require(harmony->currentIndex() == custom && read_draft().accent == QColor("#3b7750") &&
              read_draft().background == randomized.background && linked->isVisible() && linked->isChecked() && writes == 0,
          "editing a generated color switches to Custom without changing the other roles");
  harmony->setCurrentIndex(complementary);
  const auto before_background_drag = read_draft();
  page.findChildren<QPushButton*>(u"appearanceSwatch"_s).front()->click();
  drag_wheel();
  const auto after_background_drag = read_draft();
  Require(harmony->currentIndex() == custom && linked->isVisible() && linked->isChecked() &&
              after_background_drag.background != before_background_drag.background &&
              after_background_drag.surface == before_background_drag.surface &&
              after_background_drag.text == before_background_drag.text &&
              after_background_drag.accent == before_background_drag.accent && writes == 0,
          "dragging a supporting color only edits that role for the whole gesture before returning to Custom");
  harmony->setCurrentIndex(complementary);
  undo->click();
  Require(harmony->currentIndex() == custom && read_draft() == saved_colors && !apply->isEnabled() && writes == 0,
          "undo returns to the saved palette and clears the harmony selection");

  for (const auto& initial : {saved_colors.background, QColor("#141a22")}) {
    background->setText(initial.name());
    random->click();
    const auto first = read_draft();
    Require(first.background.isValid() && first.surface.isValid() && first.text.isValid() && first.accent.isValid() &&
                first.background != initial && (first.background.lightness() < 128) == (initial.lightness() < 128) &&
                apply->isEnabled() && undo->isEnabled() && writes == 0 &&
                Child<QWidget>(page, u"root"_s)->styleSheet().contains(u"background: %1;"_s.arg(first.background.name())),
            "random palette previews an applicable draft in the current light or dark mode without writing");
    random->click();
    Require(read_draft().background != first.background && apply->isEnabled() && writes == 0,
            "successive random palettes stay applicable and change the background");
    undo->click();
    Require(read_draft() == saved_colors && !apply->isEnabled() && !undo->isEnabled() && writes == 0,
            "undo random palettes restores all four saved colors without writing");
  }

  reset->click();
  Require(accent->text() == u"#D97757"_s && apply->isEnabled() && undo->isEnabled() && writes == 0,
          "reset stages default colors without writing");
  undo->click();
  Require(accent->text() == u"#2863CC"_s && !apply->isEnabled() && !undo->isEnabled() && writes == 0,
          "undo restores the last applied palette without writing");

  const auto action_positions = [&] {
    return std::array{undo->mapTo(&page, QPoint{}),
                      apply->mapTo(&page, QPoint{})};
  };
  const auto before_validation = action_positions();
  accent->setText(u"#bad"_s);
  QApplication::processEvents();
  Require(action_positions() == before_validation && feedback->isVisible() &&
              feedback->toolTip().contains(u"#RRGGBB"_s) &&
              feedback->accessibleDescription() == feedback->toolTip(),
          "invalid hex keeps theme actions fixed and provides the full "
          "validation text");
  Require(!apply->isEnabled() && undo->isEnabled(), "invalid hex cannot be applied and can be reverted");
  accent->setText(u"#3B7750"_s);
  background->setText(u"#141413"_s);
  Require(!apply->isEnabled(), "unreadable pair cannot be applied");
  background->setText(u"#FAF9F5"_s);
  Require(apply->isEnabled(), "corrected draft can be applied");
  apply->click();
  Require(page.isVisible() && feedback->isVisible() && !feedback->text().isEmpty() && undo->isEnabled(),
          "failed save leaves the draft open with feedback");
  apply->click();
  Require(
      writes == 2 && page.isVisible() &&
          committed.accent == QColor("#3b7750") &&
          !committed.background.isValid() && !feedback->isVisible() &&
          !apply->isEnabled() && !undo->isEnabled(),
      "successful apply commits the edited override and keeps the page open");
  reset->click();
  undo->click();
  Require(accent->text() == u"#3B7750"_s && !apply->isEnabled() && writes == 2,
          "undo after apply restores the new baseline");
}

void CheckResponsivePage() {
  AppearanceOverrides saved;
  saved.accent = QColor("#2863cc");
  const AppearanceTheme active(saved);
  QWidget root;
  root.setAttribute(Qt::WA_DontShowOnScreen);
  root.resize(1280, 720);
  auto* layout = new QVBoxLayout(&root);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSizeConstraint(QLayout::SetNoConstraint);
  int writes = 0;
  auto* page = new AppearancePage(
      saved,
      [&](const AppearanceOverrides&) {
        ++writes;
        return true;
      },
      &root);
  layout->addWidget(page);
  root.setStyleSheet(active.styleSheet());
  const auto settle = [] {
    for (int pass = 0; pass < 8; ++pass) {
      QApplication::sendPostedEvents();
      QApplication::processEvents();
    }
  };
  root.show();
  settle();
  auto* undo = Child<QPushButton>(*page, u"appearanceUndo"_s);
  auto* accent = Child<QLineEdit>(*page, u"appearanceAccent"_s);
  auto* editor = Child<QWidget>(*page, u"card"_s);
  auto* preview = Child<QWidget>(*page, u"root"_s);
  auto* preview_button = Child<QPushButton>(*preview, u"primary"_s);
  const int design_height = undo->sizeHint().height();
  const int preview_design_height = preview_button->sizeHint().height();
  Require(undo->font().pixelSize() == 16 &&
              preview_button->font().pixelSize() == 16,
          "appearance controls start with their real design font size");
  Require(
      preview->mapTo(page, QPoint{}).x() > editor->mapTo(page, QPoint{}).x(),
      "wide appearance page arranges preview beside the editor");

  accent->setText(u"#3B7750"_s);
  root.resize(640, 480);
  settle();
  Require(undo->font().pixelSize() == 16 &&
              preview_button->font().pixelSize() == 16,
          "appearance page and draft preview keep fixed 16px fonts");
  Require(undo->sizeHint().height() == design_height &&
              preview_button->sizeHint().height() == preview_design_height,
          "appearance page and preview preserve logical button dimensions");
  Require(preview->mapTo(page, QPoint{}).y() >=
              editor->mapTo(page, editor->rect().bottomLeft()).y(),
          "narrow appearance page stacks preview below editor");
  Require(
      preview_button->palette().color(QPalette::Button) == QColor("#3b7750") &&
          accent->text() == u"#3B7750"_s && writes == 0,
      "responsive layout must retain the unsaved preview palette");

  accent->setText(u"#3861B2"_s);
  settle();
  Require(preview_button->font().pixelSize() == 16 &&
              preview_button->palette().color(QPalette::Button) ==
                  QColor("#3861b2") &&
              writes == 0,
          "editing a narrow draft keeps fixed font size and updates preview");
  root.resize(1280, 720);
  settle();
  Require(undo->font().pixelSize() == 16 &&
              preview_button->font().pixelSize() == 16 &&
              undo->sizeHint().height() == design_height &&
              preview_button->sizeHint().height() == preview_design_height &&
              preview->mapTo(page, QPoint{}).x() >
                  editor->mapTo(page, QPoint{}).x() &&
              preview_button->palette().color(QPalette::Button) ==
                  QColor("#3861b2"),
          "appearance layout round trip restores columns without losing draft");
}

void CheckPreviewStyles() {
  const AppearanceTheme defaults;
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"),
                              QColor("#eceff4"), QColor("#8ab8ef")});
  for (const auto& theme : {defaults, dark}) {
    AppearancePage page(theme.overrides(), [](const auto&) { return true; });
    page.resize(1100, 720);
    page.show();
    QApplication::processEvents();
    auto* preview = Child<QWidget>(page, u"root"_s);
    const auto reduced = preview->styleSheet();
    const auto shared_rules = theme.previewStyleSheet();
    Require(reduced.startsWith(shared_rules),
            "preview uses common workbench rules");
    const auto reduced_image = preview->grab().toImage();
    preview->setStyleSheet(theme.styleSheet() +
                           reduced.sliced(shared_rules.size()));
    QApplication::processEvents();
    Require(reduced_image == preview->grab().toImage(),
            "preview rule selection preserves the full stylesheet rendering");
  }
}

void CheckSemanticContrast() {
  const AppearanceTheme defaults;
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"), QColor("#eceff4"), QColor("#8ab8ef")});
  const AppearanceTheme gray_split({QColor("#888888"), QColor("#9e9e9e"), QColor("#141413"), QColor("#d97757")});
  const AppearanceTheme gray_flat({QColor("#888888"), QColor("#888888"), QColor("#141413"), QColor("#2863cc")});
  const QRegularExpression muted_rule(u"QLabel#muted[^{]*\\{[^}]*?[;{\\s]color:\\s*(#[0-9a-fA-F]{6})"_s);
  const QRegularExpression primary_rule(u"QPushButton#primary[^{]*\\{[^}]*?background:\\s*([^;]+);[^}]*?[;{\\s]color:\\s*([^;]+);"_s);
  const QRegularExpression active_tab_rule(u"QTabBar#pageNav::tab:selected[^{]*\\{[^}]*?[;{\\s]color:\\s*(#[0-9a-fA-F]{6})"_s);

  for (const auto& theme : {defaults, dark, gray_split, gray_flat}) {
    Require(theme.contrastError().isEmpty(), "test theme itself meets base contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusSuccessInk(), theme.statusSuccessBg()) >= 4.5,
            "success badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusWarningInk(), theme.statusWarningBg()) >= 4.5,
            "warning badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.statusDangerInk(), theme.statusDangerBg()) >= 4.5,
            "danger badge keeps >= 4.5 contrast");
    Require(AppearanceTheme::contrastRatio(theme.panelMuted(QColor("#66645c")), theme.surface()) >= 4.5,
            "muted ink meets >= 4.5 contrast on surface");
    Require(AppearanceTheme::contrastRatio(theme.panelText(theme.text()), theme.subtleBackground()) >= 4.5,
            "body text keeps >= 4.5 contrast on subtle surface");

    const auto qss = theme.styleSheet();
    const auto muted_match = muted_rule.match(qss);
    Require(muted_match.hasMatch(), "extract resolved muted color from stylesheet");
    const QColor muted(muted_match.captured(1));
    Require(AppearanceTheme::contrastRatio(muted, theme.background()) >= 4.5 &&
                AppearanceTheme::contrastRatio(muted, theme.surface()) >= 4.5,
            "QSS muted text stays >= 4.5 on both window background and card surface");

    const auto primary_match = primary_rule.match(qss);
    Require(primary_match.hasMatch(), "extract resolved primary button colors from stylesheet");
    Require(AppearanceTheme::contrastRatio(QColor(primary_match.captured(2).trimmed()),
                                           QColor(primary_match.captured(1).trimmed())) >= 4.5,
            "primary button ink keeps >= 4.5 contrast");

    const auto tab_match = active_tab_rule.match(qss);
    Require(tab_match.hasMatch(), "extract active tab color from stylesheet");
    Require(AppearanceTheme::contrastRatio(QColor(tab_match.captured(1)), theme.bannerBackground()) >= 4.5,
            "active tab text keeps >= 4.5 contrast on banner");
  }
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
  CheckStyles();
  CheckSettings();
  CheckHarmonies();
  CheckWheel();
  CheckPage();
  CheckSemanticContrast();
  CheckResponsivePage();
  CheckPreviewStyles();
}
