/** @file tone_page.hpp
 *  @brief 工作台电机音频页。
 */

#pragma once

#include <QList>
#include <QWidget>
#include <array>

class AppearanceTheme;
class QBoxLayout;
class QComboBox;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QResizeEvent;
class ToneController;

class TonePage final : public QWidget {
  Q_OBJECT

 public:
  // 控制器由工作台持有，生命周期须覆盖页面。
  explicit TonePage(ToneController* controller, QWidget* parent = nullptr);

  void setAppearance(const AppearanceTheme& theme);

 signals:
  void emergencyStopRequested();
  void recoveryRequested();

 protected:
  void showEvent(QShowEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Budget {
    QLabel* context;
    QLabel* value;
    QLabel* hint = nullptr;
    QProgressBar* meter = nullptr;
  };
  struct Channel {
    QFrame* frame;
    QLabel* id;
    QLabel* frequency;
    QLabel* detail;
    QProgressBar* remaining;
    QLabel* seconds;
    QPushButton* replay;
  };
  struct Melody {
    QPushButton* button;
    QGridLayout* note_grid;
    QList<QLabel*> notes;
    bool notes_wrap = false;
    int total_ms = 0;
    QLabel* check;
  };

  QWidget* buildHeaderBand();
  QWidget* buildToneControls();
  QWidget* buildRightColumn();
  QWidget* buildAudioStreamCard();
  QWidget* buildMelodyCard();
  void refresh();
  void refreshProgress();
  int selectedChannel() const;
  void playFrequency(double hz);
  void browseAudioFile();
  void toggleAudioStream();

  ToneController* controller_;
  QWidget* content_ = nullptr;
  QBoxLayout* panels_ = nullptr;
  QBoxLayout* budget_layout_ = nullptr;
  QBoxLayout* presets_layout_ = nullptr;
  QGridLayout* keys_layout_ = nullptr;
  QGridLayout* channels_layout_ = nullptr;
  QGridLayout* melodies_layout_ = nullptr;
  int key_columns_ = 8;
  int channel_columns_ = 2;
  int melody_columns_ = 3;
  QLabel* capability_ = nullptr;
  QLabel* readiness_ = nullptr;
  QPushButton* stop_ = nullptr;
  QPushButton* emergency_ = nullptr;
  QFrame* banner_ = nullptr;
  QLabel* banner_message_ = nullptr;
  QPushButton* recover_ = nullptr;
  std::array<Budget, 3> budgets_{};
  QComboBox* channel_ = nullptr;
  QLineEdit* frequency_ = nullptr;
  QLineEdit* amplitude_ = nullptr;
  QLineEdit* duration_ = nullptr;
  QPushButton* play_ = nullptr;
  QLabel* validation_ = nullptr;
  QLabel* preview_ = nullptr;
  std::array<QPushButton*, 12> quick_{};
  std::array<QPushButton*, 3> chords_{};
  QLabel* channel_count_ = nullptr;
  std::array<Channel, 4> channels_{};
  std::array<Melody, 3> melodies_{};
  QLineEdit* audio_file_ = nullptr;
  QPushButton* audio_browse_ = nullptr;
  QComboBox* audio_rate_ = nullptr;
  QComboBox* audio_codec_ = nullptr;
  QComboBox* audio_axis_ = nullptr;
  QLineEdit* audio_volts_ = nullptr;
  QLineEdit* audio_min_hz_ = nullptr;
  QPushButton* audio_play_ = nullptr;
  QLabel* audio_validation_ = nullptr;
  QProgressBar* audio_progress_ = nullptr;
  QLabel* audio_time_ = nullptr;
  QProgressBar* audio_buffer_ = nullptr;
  QLabel* audio_telemetry_ = nullptr;
  QLabel* axis_state_ = nullptr;
  QLabel* last_command_ = nullptr;
  QLabel* feedback_ = nullptr;
};
