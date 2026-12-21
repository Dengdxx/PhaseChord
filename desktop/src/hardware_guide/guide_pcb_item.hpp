/** @file guide_pcb_item.hpp
 *  @brief 基于 Qt Quick 场景图的只读 PCB 工程板图与整板缩略图绘制控件。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QImage>
#include <QMetaObject>
#include <QPointF>
#include <QQuickItem>
#include <QRectF>
#include <QSize>
#include <QString>
#include <memory>

class QQuickWindow;
class QSGSimpleTextureNode;

/** @brief 渲染高精度工程板图与局部/整板视角下的候选区域、工程触点探针标注。 */
class PcbBoardItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QString faceAsset READ faceAsset WRITE setFaceAsset NOTIFY changed)
  Q_PROPERTY(QSize faceSize READ faceSize WRITE setFaceSize NOTIFY changed)
  Q_PROPERTY(bool overview READ overview WRITE setOverview NOTIFY changed)
  Q_PROPERTY(bool wrongFace READ wrongFace WRITE setWrongFace NOTIFY changed)
  Q_PROPERTY(bool hasScene READ hasScene WRITE setHasScene NOTIFY changed)
  Q_PROPERTY(bool precise READ precise WRITE setPrecise NOTIFY changed)
  Q_PROPERTY(QRectF roi READ roi WRITE setRoi NOTIFY changed)
  Q_PROPERTY(QRectF localView READ localView WRITE setLocalView NOTIFY changed)
  Q_PROPERTY(double padding READ padding WRITE setPadding NOTIFY changed)
  Q_PROPERTY(QPointF redPoint READ redPoint WRITE setRedPoint NOTIFY changed)
  Q_PROPERTY(QString redLabel READ redLabel WRITE setRedLabel NOTIFY changed)
  Q_PROPERTY(
      QPointF blackPoint READ blackPoint WRITE setBlackPoint NOTIFY changed)
  Q_PROPERTY(
      QString blackLabel READ blackLabel WRITE setBlackLabel NOTIFY changed)
  Q_PROPERTY(QColor fallbackTextColor READ fallbackTextColor WRITE
                 setFallbackTextColor NOTIFY changed)
  Q_PROPERTY(bool hasImage READ hasImage NOTIFY changed)

 public:
  explicit PcbBoardItem(QQuickItem* parent = nullptr);
  ~PcbBoardItem() override;

  QString faceAsset() const { return face_asset_; }
  void setFaceAsset(const QString& asset);

  QSize faceSize() const { return face_size_; }
  void setFaceSize(const QSize& size);

  bool overview() const { return overview_; }
  void setOverview(bool overview);

  bool wrongFace() const { return wrong_face_; }
  void setWrongFace(bool wrong);

  bool hasScene() const { return has_scene_; }
  void setHasScene(bool has_scene);

  bool precise() const { return precise_; }
  void setPrecise(bool precise);

  QRectF roi() const { return roi_; }
  void setRoi(const QRectF& roi);

  QRectF localView() const { return local_view_; }
  void setLocalView(const QRectF& view);

  double padding() const { return padding_; }
  void setPadding(double padding);

  QPointF redPoint() const { return red_point_; }
  void setRedPoint(const QPointF& pt);

  QString redLabel() const { return red_label_; }
  void setRedLabel(const QString& label);

  QPointF blackPoint() const { return black_point_; }
  void setBlackPoint(const QPointF& pt);

  QString blackLabel() const { return black_label_; }
  void setBlackLabel(const QString& label);

  QColor fallbackTextColor() const { return fallback_text_color_; }
  void setFallbackTextColor(const QColor& color);

  bool hasImage() const;

 signals:
  void changed();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void itemChange(ItemChange change, const ItemChangeData& value) override;

 private:
  void connectWindow(QQuickWindow* win);

  QString face_asset_;
  QSize face_size_;
  bool overview_ = false;
  bool wrong_face_ = false;
  bool has_scene_ = false;
  bool precise_ = false;
  QRectF roi_;
  QRectF local_view_;
  double padding_ = 1.0;
  QPointF red_point_;
  QString red_label_;
  QPointF black_point_;
  QString black_label_;
  QColor fallback_text_color_{QStringLiteral("#66645c")};
  QMetaObject::Connection before_sync_conn_;
  std::shared_ptr<QSGSimpleTextureNode*> live_node_ =
      std::make_shared<QSGSimpleTextureNode*>(nullptr);
  bool canvas_dirty_ = true;
  QSizeF last_canvas_size_;
  qreal last_dpr_ = 0.0;
  QPointF last_scene_origin_;
};

/** @brief 渲染整板缩略图并在左下高亮当前 ROI 区域，点击触发切换视角信号。 */
class PcbMinimapItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QString faceAsset READ faceAsset WRITE setFaceAsset NOTIFY changed)
  Q_PROPERTY(QSize faceSize READ faceSize WRITE setFaceSize NOTIFY changed)
  Q_PROPERTY(bool hasScene READ hasScene WRITE setHasScene NOTIFY changed)
  Q_PROPERTY(bool precise READ precise WRITE setPrecise NOTIFY changed)
  Q_PROPERTY(QRectF roi READ roi WRITE setRoi NOTIFY changed)
  Q_PROPERTY(
      QColor borderColor READ borderColor WRITE setBorderColor NOTIFY changed)
  Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE
                 setBackgroundColor NOTIFY changed)

 public:
  explicit PcbMinimapItem(QQuickItem* parent = nullptr);

  QString faceAsset() const { return face_asset_; }
  void setFaceAsset(const QString& asset);

  QSize faceSize() const { return face_size_; }
  void setFaceSize(const QSize& size);

  bool hasScene() const { return has_scene_; }
  void setHasScene(bool has_scene);

  bool precise() const { return precise_; }
  void setPrecise(bool precise);

  QRectF roi() const { return roi_; }
  void setRoi(const QRectF& roi);

  QColor borderColor() const { return border_color_; }
  void setBorderColor(const QColor& color);

  QColor backgroundColor() const { return background_color_; }
  void setBackgroundColor(const QColor& color);

 signals:
  void changed();
  void clicked();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void itemChange(ItemChange change, const ItemChangeData& value) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  QString face_asset_;
  QSize face_size_;
  bool has_scene_ = false;
  bool precise_ = false;
  QRectF roi_;
  QColor border_color_{QStringLiteral("#c9c6b9")};
  QColor background_color_{QStringLiteral("#f2f0e8")};
  bool canvas_dirty_ = true;
  QSizeF last_canvas_size_;
  qreal last_dpr_ = 0.0;
};
