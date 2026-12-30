/** @file tone_page_test.cpp
 *  @brief 验证音频页（ToneViewModel + TonePage
 * QML）的宽窄布局、按键映射和演练设备应答。
 */

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTemporaryFile>
#include <QThread>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "../common/test_support.hpp"
#include "appearance/appearance_model.hpp"
#include "device/serial_session.hpp"
#include "tone/tone_controller.hpp"
#include "tone/tone_view_model.hpp"

using namespace Qt::StringLiterals;

namespace {

using test_support::FindVisualItem;
using test_support::Require;

template <class Predicate>
void WaitFor(Predicate predicate, const char* message) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < 3000) {
    QCoreApplication::processEvents();
    QThread::msleep(2);
  }
  Require(predicate(), message);
}

QQuickItem* Item(QQuickItem* root, const QString& name) {
  auto* item = FindVisualItem(root, name);
  if (!item) {
    item = root->findChild<QQuickItem*>(name);
  }
  if (!item) {
    std::fprintf(stderr, "missing QML item: %s\n", qPrintable(name));
  }
  Require(item != nullptr, "tone page QML item missing");
  return item;
}

void CheckLayout(QQuickView& view, int width, bool side_by_side) {
  view.resize(width, 760);
  for (int i = 0; i < 6; ++i) {
    QCoreApplication::processEvents();
  }
  auto* root = view.rootObject();
  auto* play = Item(root, u"tonePlay"_s);
  auto* m0 = Item(root, u"toneMelody-startup"_s);
  auto* m1 = Item(root, u"toneMelody-done"_s);

  const QPointF play_p = play->mapToScene({0, 0});
  const QPointF m0_p = m0->mapToScene({0, 0});
  const QPointF m1_p = m1->mapToScene({0, 0});

  Require(play_p.x() >= 0 && play_p.x() + play->width() <= width &&
              m0_p.x() >= 0 && m0_p.x() + m0->width() <= width &&
              m1_p.x() >= 0 && m1_p.x() + m1->width() <= width,
          "tone control clipped horizontally");
  Require(m1_p.y() > m0_p.y() &&
              (side_by_side ? m0_p.x() > play_p.x() : m0_p.y() > play_p.y()),
          "tone panels did not reflow");

  // 键长表示音高：低音键比高音键长，两端都不超出页面。
  auto* low = Item(root, u"tonePreset523"_s);
  auto* high = Item(root, u"tonePreset1047"_s);
  Require(low->height() > high->height() * 1.8 &&
              low->mapToScene({0, 0}).x() >= 0 &&
              high->mapToScene({high->width(), 0}).x() <= width,
          "scale keys do not show pitch or are clipped");
}

void CheckActions(ToneViewModel& vm, ToneController& controller,
                  QQuickView& view) {
  auto* root = view.rootObject();
  Require(root->findChild<QQuickItem*>(u"toneMelodyAmplitude"_s) == nullptr,
          "melody amplitude should be unified into toneAmplitude");
  Require(controller.snapshot().message.isEmpty() && vm.noteTone().isEmpty() &&
              vm.noteText().contains(u"可以播放"_s),
          "an idle ready device must say that tones can be played");

  // 频率验证：99 Hz 禁用播放、标记 invalid，但不破坏音频文本框焦点
  auto* freq_item = Item(root, u"toneFrequency"_s);
  freq_item->forceActiveFocus();
  vm.setFrequencyText(u"99"_s);
  Require(!vm.canPlayTone() && vm.freqInvalid() &&
              vm.noteTone() == u"danger"_s &&
              vm.noteText().contains(u"频率"_s) && freq_item->hasActiveFocus(),
          "frequency validation did not update in place");
  vm.setAmplitudeText(u"0.10"_s);
  vm.setDurationText(u"1500"_s);

  const auto stopAndWait = [&] {
    Require(vm.canStop(), "soft stop unavailable during playback");
    vm.stopTone();
    WaitFor(
        [&] {
          const auto state = controller.snapshot();
          return !state.outputLocked && !state.busy &&
                 state.lastCommand == u"tone stop"_s;
        },
        "soft stop not confirmed");
  };

  vm.playPresetFrequency(523);
  WaitFor(
      [&] {
        const auto ch = controller.snapshot().channels[0];
        return ch.active && ch.note.hz == 523;
      },
      "scale button did not start C5 on channel 0");
  Require(vm.frequencyText() == u"523"_s,
          "scale button did not fill the frequency field");
  Require(!controller.snapshot().message.isEmpty() &&
              vm.noteText() == controller.snapshot().message && vm.playing() &&
              vm.voltsName().contains(u"合计"_s),
          "playback feedback must become visible");
  const auto sounding = vm.channels().first().toMap();
  Require(sounding[u"text"_s].toString().startsWith(u"C5 523 Hz"_s) &&
              sounding[u"ripple"_s].toString().endsWith(u" mA"_s),
          "a sounding channel must show its own share of the ripple");
  stopAndWait();

  vm.replayChannel(0);
  WaitFor(
      [&] {
        const auto ch = controller.snapshot().channels[0];
        return ch.active && ch.note.hz == 523;
      },
      "replay did not reuse channel 0's accepted note");
  stopAndWait();

  vm.playChord(0);
  WaitFor(
      [&] {
        const auto state = controller.snapshot();
        return state.channels[0].active && state.channels[0].note.hz == 523 &&
               state.channels[1].active && state.channels[1].note.hz == 659 &&
               state.channels[2].active && state.channels[2].note.hz == 784 &&
               !state.channels[3].active;
      },
      "C major chord did not start on channels 0 through 2");
  Require(vm.chords().first().toMap().value(u"playing"_s).toBool(),
          "active chord must reflect playing state");
  stopAndWait();
  Require(!vm.chords().first().toMap().value(u"playing"_s).toBool(),
          "stopped chord must clear playing state");

  vm.setAmplitudeText(u"0.12"_s);
  vm.playMelody(u"alert"_s);
  WaitFor([&] { return controller.snapshot().melodyId == u"alert"_s; },
          "alert melody did not start");
  Require(vm.commandHint().contains(u"tone play alert 0.12"_s),
          "the last command must stay readable for scripting");
  Require(controller.snapshot().lastCommand == u"tone play alert 0.12"_s,
          "melody command did not use unified amplitude");

  stopAndWait();

  // 长音频实时流控件预检与演练推流停止验证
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

  Require(vm.audioRateOptions().size() >= 2 &&
              vm.audioRateOptions().first().contains(u"20000 Hz"_s) &&
              vm.audioRateOptions().contains(u"20000 Hz"_s) &&
              vm.audioCodecOptions().contains(u"PCM-16"_s),
          "tone page offers follow-PWM, 20 kHz, and PCM-16 options");
  auto* play_audio = root->findChild<QQuickItem*>(u"toneAudioPlay"_s);
  Require(play_audio && !play_audio->isVisible() && vm.audioSupported(),
          "stream settings must stay hidden until a file is chosen");
  vm.setAudioFilePath(wavFile.fileName());
  Require(play_audio->isVisible() && !vm.audioFileName().isEmpty(),
          "choosing a file must reveal the stream settings");
  Require(vm.canPlayAudio(),
          "audio play should enable when valid WAV and params set");
  vm.toggleAudioStream();
  WaitFor([&] { return controller.snapshot().stream.active; },
          "audio play did not activate real-time stream");
  Require(controller.snapshot().stream.sampleRateHz == 20000,
          "default follow-PWM option resolves to reported 20000 Hz");
  Require(vm.audioLocked(), "audio stream inputs must lock while streaming");
  auto* buffer = root->findChild<QQuickItem*>(u"toneAudioBuffer"_s);
  Require(buffer != nullptr, "missing audio buffer gauge");
  WaitFor(
      [&] {
        return buffer->isVisible() && vm.audioBufferRatio() > 0.0 &&
               vm.audioTelemetryText().contains(u"缓冲"_s);
      },
      "streaming must show how full the audio buffer is");
  Require(buffer->mapToItem(root, QPointF(0, buffer->height())).y() <=
              root->height(),
          "playback progress must be in view in the default window");
  vm.toggleAudioStream();
  WaitFor(
      [&] {
        const auto s = controller.snapshot();
        return !s.stream.active && !s.outputLocked && !s.busy;
      },
      "clicking stop audio did not return to unlocked idle");
  Require(!vm.audioLocked(), "audio stream inputs must unlock after stop");
  vm.setAudioCodecIndex(2);  // PCM-16
  Require(vm.canPlayAudio(),
          "audio play remains enabled with follow-PWM and PCM-16");

  // 参数越界高亮与恢复
  vm.setAudioVoltsText(u"99.0"_s);
  Require(!vm.canPlayAudio() && vm.audioVoltsInvalid(),
          "over-voltage must mark volts invalid");
  vm.setAudioVoltsText(u"0.80"_s);
  Require(vm.canPlayAudio() && !vm.audioVoltsInvalid(),
          "valid volts must clear invalid state");
  vm.setAudioMinHzText(u"50"_s);
  Require(!vm.canPlayAudio() && vm.audioMinHzInvalid(),
          "out-of-range minHz must mark minHz invalid");
  vm.setAudioMinHzText(u"180"_s);
  Require(vm.canPlayAudio() && !vm.audioMinHzInvalid(),
          "valid minHz must clear invalid state");
  vm.setAudioRateOverrideHz(32000);
  Require(
      !vm.canPlayAudio() && vm.audioRateInvalid() && !vm.audioCodecInvalid(),
      "out-of-range rate must mark audioRateInvalid");
  vm.setAudioRateOverrideHz(0);
  Require(vm.canPlayAudio() && !vm.audioRateInvalid(),
          "restoring follow-PWM rate must clear audioRateInvalid");
}

void CheckDisconnectedNeutralHints() {
  SerialSession session;
  ToneController controller(&session);
  ToneViewModel vm(&controller);
  Require(vm.noteTone().isEmpty() && vm.noteText().contains(u"设备页"_s) &&
              !vm.audioValidationInvalid() &&
              vm.audioValidationText().isEmpty(),
          "disconnected tone page must not repeat red connection errors");
  for (const auto& m : vm.melodies()) {
    const auto map = m.toMap();
    Require(!map.value(u"invalid"_s).toBool() &&
                map.value(u"text"_s).toString().contains(u"个音"_s),
            "disconnected melody card must show local summary without error");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }

  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);

  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  ToneViewModel vm(&controller);

  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
  view.loadFromModule(u"PhaseChord"_s, u"TonePage"_s);
  Require(view.status() == QQuickView::Ready, "TonePage QML load failed");
  view.show();

  CheckLayout(view, 640, false);
  CheckLayout(view, 1280, true);
  CheckActions(vm, controller, view);
  CheckDisconnectedNeutralHints();

  ThemeManager::setGlobalInstance(nullptr);
  return 0;
}
