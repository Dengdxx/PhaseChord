/** @file tone_page_test.cpp
 *  @brief 验证音频页的宽窄布局、按键映射和演练设备应答。
 */

#include "tone/tone_page.hpp"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTemporaryFile>
#include <QThread>
#include <cmath>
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
  const auto melody_done = Control<QPushButton>(page, u"toneMelody-done"_s)
                               ->mapTo(viewport, QPoint());
  Require(side_by_side
              ? (melody.x() > play.x() && melody_done.x() > melody.x())
              : (melody.y() > play.y() && melody_done.y() > melody.y()),
          "tone panels and melodies did not reflow");
  if (side_by_side) {
    Require(Control<QScrollArea>(page, u"toneScroll"_s)
                    ->verticalScrollBar()
                    ->maximum() == 0,
            "wide tone page must fit without a vertical scrollbar");
  }
}

void CheckActions(TonePage& page, ToneController& controller) {
  Require(page.findChild<QLineEdit*>(u"toneMelodyAmplitude"_s) == nullptr,
          "melody amplitude should be unified into toneAmplitude");
  auto* frequency = Control<QLineEdit>(page, u"toneFrequency"_s);
  auto* play = Control<QPushButton>(page, u"tonePlay"_s);
  auto* validation = Control<QLabel>(page, u"toneValidation"_s);
  auto* soft_stop = Control<QPushButton>(page, u"toneStop"_s);
  auto* command = Control<QLabel>(page, u"toneLastCommand"_s);
  auto* feedback = Control<QLabel>(page, u"toneFeedback"_s);
  Require(
      controller.snapshot().message.isEmpty() && !feedback->isVisibleTo(&page),
      "empty tone feedback label must stay hidden");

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
  Require(
      !controller.snapshot().message.isEmpty() && feedback->isVisibleTo(&page),
      "non-empty tone feedback label must become visible");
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
  Require(
      Control<QPushButton>(page, u"toneChord0"_s)->property("playing").toBool(),
      "active chord button must reflect playing state");
  stopAndWait();
  Require(!Control<QPushButton>(page, u"toneChord0"_s)
               ->property("playing")
               .toBool(),
          "stopped chord button must clear playing state");

  bool stream_subtitle_fixed = false;
  for (const auto* lbl : page.findChildren<QLabel*>()) {
    if (lbl->text() == u"IMA-ADPCM · PCM8/16 · q/d 轴"_s) {
      stream_subtitle_fixed = true;
      break;
    }
  }
  Require(stream_subtitle_fixed,
          "audio stream card subtitle must state IMA-ADPCM without leading !");

  Control<QLineEdit>(page, u"toneAmplitude"_s)->setText(u"0.12"_s);
  Control<QPushButton>(page, u"toneMelody-alert"_s)->click();
  WaitFor([&] { return controller.snapshot().melodyId == u"alert"; },
          "alert melody did not start");
  Require(command->text() == u"tone play alert 0.12",
          "melody command did not use the unified amplitude");

  bool emergency_requested = false;
  QObject::connect(&page, &TonePage::emergencyStopRequested, &page,
                   [&] { emergency_requested = true; });
  Control<QPushButton>(page, u"toneEmergencyStop"_s)->click();
  Require(emergency_requested, "emergency button did not signal the workbench");
  stopAndWait();

  // 长音频实时流控件预检与演练推流停止验证。
  QTemporaryFile wavFile;
  wavFile.setFileTemplate(QStringLiteral("XXXXXX.wav"));
  Require(wavFile.open(), "open temp wav in tone_page_test");
  QByteArray wav;
  auto put16 = [&](std::uint16_t v) {
    wav.append(static_cast<char>(v & 0xffU));
    wav.append(static_cast<char>((v >> 8U) & 0xffU));
  };
  auto put32 = [&](std::uint32_t v) {
    wav.append(static_cast<char>(v & 0xffU));
    wav.append(static_cast<char>((v >> 8U) & 0xffU));
    wav.append(static_cast<char>((v >> 16U) & 0xffU));
    wav.append(static_cast<char>((v >> 24U) & 0xffU));
  };
  wav.append("RIFF", 4);
  put32(36U + 4000U * 2U);
  wav.append("WAVE", 4);
  wav.append("fmt ", 4);
  put32(16U);
  put16(1U);
  put16(1U);
  put32(16000U);
  put32(32000U);
  put16(2U);
  put16(16U);
  wav.append("data", 4);
  put32(4000U * 2U);
  for (int i = 0; i < 4000; ++i) {
    put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(
        12000.0 * std::sin(2.0 * 3.1415926535 * 500.0 * i / 16000.0)))));
  }
  wavFile.write(wav);
  wavFile.flush();

  auto* audio_file = Control<QLineEdit>(page, u"toneAudioFile"_s);
  auto* audio_rate = Control<QComboBox>(page, u"toneAudioRate"_s);
  auto* audio_codec = Control<QComboBox>(page, u"toneAudioCodec"_s);
  auto* audio_volts = Control<QLineEdit>(page, u"toneAudioVolts"_s);
  auto* audio_min_hz = Control<QLineEdit>(page, u"toneAudioMinHz"_s);
  auto* audio_play = Control<QPushButton>(page, u"toneAudioPlay"_s);
  Require(audio_rate->itemData(0).toInt() == 0 &&
              audio_rate->itemText(0).contains(u"20000 Hz"_s) &&
              audio_rate->findData(20000) >= 0 &&
              audio_codec->findData(AUDIO_CODEC_PCM16) >= 0,
          "tone page offers follow-PWM, 20 kHz, and PCM-16 options");
  audio_file->setText(wavFile.fileName());
  Require(audio_play->isEnabled(),
          "toneAudioPlay should enable when valid WAV and params set");
  audio_play->click();
  WaitFor([&] { return controller.snapshot().stream.active; },
          "toneAudioPlay did not activate real-time stream");
  Require(controller.snapshot().stream.sampleRateHz == 20000,
          "default follow-PWM option resolves to reported 20000 Hz");
  Require(!audio_file->isEnabled() && !audio_volts->isEnabled() &&
              !audio_min_hz->isEnabled(),
          "audio stream inputs must lock while streaming");
  audio_play->click();
  WaitFor(
      [&] {
        const auto s = controller.snapshot();
        return !s.stream.active && !s.outputLocked && !s.busy;
      },
      "clicking stop audio did not return to unlocked idle");
  Require(audio_file->isEnabled() && audio_volts->isEnabled() &&
              audio_min_hz->isEnabled(),
          "audio stream inputs must re-enable after stop");
  audio_codec->setCurrentIndex(audio_codec->findData(AUDIO_CODEC_PCM16));
  Require(audio_play->isEnabled(),
          "toneAudioPlay remains enabled with follow-PWM and PCM-16");

  // 音频流参数越界时高亮对应字段，恢复后清除。
  audio_volts->setText(u"99.0"_s);
  Require(!audio_play->isEnabled() &&
              audio_volts->parentWidget()->property("invalid").toBool(),
          "over-voltage audio stream must mark volts field invalid");
  audio_volts->setText(u"0.80"_s);
  Require(audio_play->isEnabled() &&
              !audio_volts->parentWidget()->property("invalid").toBool(),
          "valid volts must clear stream volts invalid state");
  audio_min_hz->setText(u"50"_s);
  Require(!audio_play->isEnabled() &&
              audio_min_hz->parentWidget()->property("invalid").toBool(),
          "out-of-range audio minHz must mark minHz field invalid");
  audio_min_hz->setText(u"180"_s);
  Require(audio_play->isEnabled() &&
              !audio_min_hz->parentWidget()->property("invalid").toBool(),
          "valid minHz must clear stream minHz invalid state");
  audio_rate->addItem(u"32000 Hz"_s, 32000);
  audio_rate->setCurrentIndex(audio_rate->count() - 1);
  Require(!audio_play->isEnabled() &&
              audio_rate->property("invalid").toBool() &&
              !audio_codec->property("invalid").toBool(),
          "out-of-range sample rate must mark toneAudioRate invalid");
  audio_rate->setCurrentIndex(0);
  audio_rate->removeItem(audio_rate->count() - 1);
  Require(audio_play->isEnabled() && !audio_rate->property("invalid").toBool(),
          "restoring follow-PWM rate must clear toneAudioRate invalid state");
}

void CheckDisconnectedNeutralHints() {
  SerialSession session;
  ToneController controller(&session);
  TonePage page(&controller);
  page.show();
  QApplication::processEvents();
  auto* custom_val = Control<QLabel>(page, u"toneValidation"_s);
  auto* audio_val = Control<QLabel>(page, u"toneAudioValidation"_s);
  Require(!custom_val->property("invalid").toBool() &&
              !custom_val->text().contains(u"请先连接设备"_s) &&
              !audio_val->property("invalid").toBool() &&
              !audio_val->text().contains(u"请先连接设备"_s),
          "disconnected tone page must not repeat red connection errors");
  for (const auto& name :
       {u"toneMelody-startup"_s, u"toneMelody-done"_s, u"toneMelody-alert"_s}) {
    const auto* button = Control<QPushButton>(page, name);
    for (auto* label : button->findChildren<QLabel*>()) {
      Require(!label->property("invalid").toBool() &&
                  !label->text().contains(u"请先连接设备"_s),
              "disconnected melody card must show local summary without error");
    }
  }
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
  CheckDisconnectedNeutralHints();
}
