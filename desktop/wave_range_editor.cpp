/** @file wave_range_editor.cpp
 *  @brief 编辑波形坐标轴的数值上下限。
 */

#include "wave_range_editor.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>

using namespace Qt::StringLiterals;

void openWaveRangeEditor(QWidget* parent, const QVector<WaveRangeAxis>& axes) {
  if (axes.empty()) {
    return;
  }

  auto* dialog = new QDialog(parent);
  dialog->setObjectName(u"waveRangeDialog"_s);
  dialog->setWindowTitle(u"手动量程"_s);
  dialog->setWindowFlag(Qt::WindowContextHelpButtonHint, false);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setMinimumWidth(320);

  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(16, 16, 16, 16);
  layout->setSpacing(12);
  auto* form = new QFormLayout;
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  auto* axis = new QComboBox(dialog);
  axis->setObjectName(u"waveRangeAxis"_s);
  for (const auto& target : axes) {
    axis->addItem(target.label);
  }
  form->addRow(u"坐标轴"_s, axis);

  auto* minimum = new QLineEdit(dialog);
  minimum->setObjectName(u"waveRangeMinimum"_s);
  form->addRow(u"下限"_s, minimum);
  auto* maximum = new QLineEdit(dialog);
  maximum->setObjectName(u"waveRangeMaximum"_s);
  form->addRow(u"上限"_s, maximum);
  layout->addLayout(form);

  auto* error = new QLabel(dialog);
  error->setObjectName(u"muted"_s);
  error->setWordWrap(true);
  error->hide();
  layout->addWidget(error);

  auto* buttons = new QDialogButtonBox(
      QDialogButtonBox::Apply | QDialogButtonBox::Cancel, dialog);
  auto* apply = buttons->button(QDialogButtonBox::Apply);
  apply->setObjectName(u"waveRangeApply"_s);
  apply->setText(u"应用"_s);
  apply->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(u"取消"_s);
  layout->addWidget(buttons);

  QLocale numbers = QLocale::c();
  numbers.setNumberOptions(QLocale::OmitGroupSeparator);
  const auto showRange = [axes, minimum, maximum, error, numbers](int index) {
    const auto& target = axes[index];
    // 最短往返格式保留精确边界，也适合输入很短的时窗。
    minimum->setText(
        numbers.toString(target.minimum, 'g', QLocale::FloatingPointShortest));
    maximum->setText(
        numbers.toString(target.maximum, 'g', QLocale::FloatingPointShortest));
    error->hide();
  };
  QObject::connect(axis, &QComboBox::currentIndexChanged, dialog, showRange);
  showRange(axis->currentIndex());
  QObject::connect(buttons, &QDialogButtonBox::rejected, dialog,
                   &QDialog::reject);
  QObject::connect(
      apply, &QPushButton::clicked, dialog,
      [axes, axis, minimum, maximum, error, dialog] {
        bool valid_minimum = false;
        bool valid_maximum = false;
        const double lower = minimum->text().trimmed().toDouble(&valid_minimum);
        const double upper = maximum->text().trimmed().toDouble(&valid_maximum);
        if (!valid_minimum || !valid_maximum || !std::isfinite(lower) ||
            !std::isfinite(upper)) {
          error->setText(u"请输入有限数值。可用 e 表示指数。"_s);
        } else if (lower >= upper) {
          error->setText(u"下限须小于上限。"_s);
        } else if (!axes[axis->currentIndex()].apply(lower, upper)) {
          error->setText(u"无法应用此量程。请调整范围或重新打开对话框。"_s);
        } else {
          dialog->accept();
          return;
        }
        error->show();
      });

  minimum->setFocus();
  minimum->selectAll();
  dialog->open();
}
