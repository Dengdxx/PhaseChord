/** @file guide_table_curve_item.hpp
 *  @brief 基于 Qt Quick 场景图绘制 256 点编码器误差表或齿槽补偿表曲线。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QQuickItem>
#include <QString>
#include <QVariantList>

/** @brief 渲染 256 点周期查找表曲线与填色包络，并响应悬停角度读取。 */
class GpuTableCurveItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QVariantList nodes READ nodes WRITE setNodes NOTIFY curveChanged)
  Q_PROPERTY(double scale READ scale WRITE setScale NOTIFY curveChanged)
  Q_PROPERTY(
      double fullScale READ fullScale WRITE setFullScale NOTIFY curveChanged)
  Q_PROPERTY(bool encoder READ encoder WRITE setEncoder NOTIFY curveChanged)
  Q_PROPERTY(
      QColor lineColor READ lineColor WRITE setLineColor NOTIFY curveChanged)
  Q_PROPERTY(
      QColor gridColor READ gridColor WRITE setGridColor NOTIFY curveChanged)
  Q_PROPERTY(QColor zeroLineColor READ zeroLineColor WRITE setZeroLineColor
                 NOTIFY curveChanged)
  Q_PROPERTY(QColor canvasColor READ canvasColor WRITE setCanvasColor NOTIFY
                 curveChanged)

  Q_PROPERTY(int hoverIndex READ hoverIndex NOTIFY hoverChanged)
  Q_PROPERTY(QString hoverReadout READ hoverReadout NOTIFY hoverChanged)

 public:
  explicit GpuTableCurveItem(QQuickItem* parent = nullptr);

  QVariantList nodes() const { return nodes_; }
  void setNodes(const QVariantList& nodes);

  double scale() const { return scale_; }
  void setScale(double scale);

  double fullScale() const { return full_scale_; }
  void setFullScale(double full_scale);

  bool encoder() const { return encoder_; }
  void setEncoder(bool encoder);

  QColor lineColor() const { return line_color_; }
  void setLineColor(const QColor& color);

  QColor gridColor() const { return grid_color_; }
  void setGridColor(const QColor& color);

  QColor zeroLineColor() const { return zero_line_color_; }
  void setZeroLineColor(const QColor& color);

  QColor canvasColor() const { return canvas_color_; }
  void setCanvasColor(const QColor& color);

  int hoverIndex() const { return hover_index_; }
  QString hoverReadout() const;

 signals:
  void curveChanged();
  void hoverChanged();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void hoverMoveEvent(QHoverEvent* event) override;
  void hoverLeaveEvent(QHoverEvent* event) override;

 private:
  QVariantList nodes_;
  double scale_ = 0.0;
  double full_scale_ = 32767.0;
  bool encoder_ = false;
  int hover_index_ = -1;

  QColor line_color_{QStringLiteral("#d97757")};
  QColor grid_color_{QStringLiteral("#e2e0d6")};
  QColor zero_line_color_{QStringLiteral("#b4b1a6")};
  QColor canvas_color_{QStringLiteral("#ffffff")};
};
