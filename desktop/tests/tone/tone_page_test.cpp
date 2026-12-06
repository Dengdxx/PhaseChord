/** @file tone_page_test.cpp
 *  @brief 验证音频页的宽窄布局、按键映射和演练设备应答。
 */

#include "tone/tone_page.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QThread>
#include <cstdio>
#include <cstdlib>

#include "device/serial_session.hpp"
#include "tone/tone_controller.hpp"

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

template <class Widget>
Widget* Control(TonePage& page, const QString& name) {
  auto* widget = page.findChild<Widget*>(name);
  if (!widget) std::fprintf(stderr, "missing control: %s\n", qPrintable(name));
  Require(widget != nullptr, "tone page control missing");
  return widget;
}

template <class Predicate>
void WaitFor(Predicate predicate, const char* message) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < 3000) {
    QApplication::processEvents();
    QThread::msleep(2);
  }
  Require(predicate(), message);
}

void CheckLayout(TonePage& page, int width, bool side_by_side) {
  page.resize(width, 760);
  for (int i = 0; i < 5; ++i) QApplication::processEvents();
  auto* viewport = Control<QScrollArea>(page, u"toneScroll"_s)->viewport();
  for (auto* button : page.findChildren<QPushButton*>()) {
    if (!button->isVisible()) continue;
    const int left = button->mapTo(viewport, QPoint()).x();
    Require(left >= 0 && left + button->width() <= viewport->width(),
            "tone control clipped horizontally");
  }
  for (const auto& name :
       {u"toneMelody-startup"_s, u"toneMelody-done"_s, u"toneMelody-alert"_s}) {
    const auto* button = Control<QPushButton>(page, name);
    for (auto* label : button->findChildren<QLabel*>()) {
      Require(label->height() >= label->minimumSizeHint().height() &&
                  label->geometry().bottom() < button->height(),
              "melody button clipped a label");
    }
  }
  const auto play =
      Control<QPushButton>(page, u"tonePlay"_s)->mapTo(viewport, QPoint());
  const auto melody = Control<QPushButton>(page, u"toneMelody-startup"_s)
                          ->mapTo(viewport, QPoint());
  Require(side_by_side ? melody.x() > play.x() : melody.y() > play.y(),
          "tone panels did not reflow");
}

void CheckActions(TonePage& page, ToneController& controller) {
  auto* frequency = Control<QLineEdit>(page, u"toneFrequency"_s);
  auto* play = Control<QPushButton>(page, u"tonePlay"_s);
  auto* validation = Control<QLabel>(page, u"toneValidation"_s);
  auto* soft_stop = Control<QPushButton>(page, u"toneStop"_s);
  auto* command = Control<QLabel>(page, u"toneLastCommand"_s);

  frequency->setFocus();
  frequency->setText(u"99"_s);
  Require(!play->isEnabled() && !validation->text().isEmpty() &&
              frequency->hasFocus(),
          "frequency validation did not update in place");
  Control<QLineEdit>(page, u"toneAmplitude"_s)->setText(u"0.10"_s);
  Control<QLineEdit>(page, u"toneDuration"_s)->setText(u"1500"_s);

  const auto stopAndWait = [&] {
    Require(soft_stop->isEnabled(), "soft stop unavailable during playback");
    soft_stop->click();
    WaitFor(
        [&] {
          const auto state = controller.snapshot();
          return !state.outputLocked && !state.busy &&
                 command->text() == u"tone stop";
        },
        "soft stop not confirmed");
  };

  Control<QPushButton>(page, u"tonePreset523"_s)->click();
  WaitFor(
      [&] {
        const auto channel = controller.snapshot().channels[0];
        return channel.active && channel.note.hz == 523;
      },
      "scale button did not start C5 on channel 0");
  Require(frequency->text() == u"523",
          "scale button did not fill the frequency field");
  stopAndWait();

  Control<QPushButton>(page, u"toneReplay0"_s)->click();
  WaitFor(
      [&] {
        const auto channel = controller.snapshot().channels[0];
        return channel.active && channel.note.hz == 523;
      },
      "replay did not reuse channel 0's accepted note");
  stopAndWait();

  Control<QPushButton>(page, u"toneChord0"_s)->click();
  WaitFor(
      [&] {
        const auto state = controller.snapshot();
        return state.channels[0].active && state.channels[0].note.hz == 523 &&
               state.channels[1].active && state.channels[1].note.hz == 659 &&
               state.channels[2].active && state.channels[2].note.hz == 784 &&
               !state.channels[3].active;
      },
      "C major chord did not start on channels 0 through 2");
  stopAndWait();

  Control<QLineEdit>(page, u"toneMelodyAmplitude"_s)->setText(u"0.12"_s);
  Control<QPushButton>(page, u"toneMelody-alert"_s)->click();
  WaitFor([&] { return controller.snapshot().melodyId == u"alert"; },
          "alert melody did not start");
  Require(command->text() == u"tone play alert 0.12",
          "melody command did not use the independent amplitude");

  bool emergency_requested = false;
  QObject::connect(&page, &TonePage::emergencyStopRequested, &page,
                   [&] { emergency_requested = true; });
  Control<QPushButton>(page, u"toneEmergencyStop"_s)->click();
  Require(emergency_requested, "emergency button did not signal the workbench");
  stopAndWait();
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  TonePage page(&controller);
  page.show();
  CheckLayout(page, 640, false);
  CheckLayout(page, 1280, true);
  CheckActions(page, controller);
}
