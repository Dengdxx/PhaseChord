#pragma once

#include <QString>
#include <QWidget>

#include <memory>

class WavePage : public QWidget {
 public:
  explicit WavePage(QWidget* parent = nullptr);
  ~WavePage() override;

  bool openBaseline(const QString& path);
  bool openCandidate(const QString& path);
  bool openDemo();

 private:
  struct State;
  std::unique_ptr<State> state_;
};
