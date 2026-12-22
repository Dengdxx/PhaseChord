/** @file gui_proxy.hpp
 *  @brief 本机 IPC 代理服务端与客户端，支持 CLI 在不中断 GUI
 * 连接时复用硬件链路。
 */

#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QString>
#include <cstdint>
#include <functional>
#include <memory>

namespace device {

/** 返回本机 GUI 代理端点名称。优先读取环境变量 PHASECHORD_GUI_SOCKET。 */
QString defaultGuiProxyName();

/** 描述 GUI 当前设备连接与占用状态的快照。 */
struct GuiProxyStatus {
  bool connected = false;
  bool is_can = false;
  QString transport;
  QString target;
  int can_node = 0;
  QString board_uid;
  bool busy = false;
  QString busy_reason;
};

/** 原始固件命令透传完成回调。无论成功或失败，每次受理解析都必须触发一次。 */
using GuiProxyReplyCallback = std::function<void(
    bool ok, const QJsonObject& reply, const QString& error)>;

/** GUI 侧向本机 IPC 代理提供的连接能力回调集合。 */
struct GuiProxyBackend {
  std::function<GuiProxyStatus()> status;
  /** 发送单条固件 ASCII 命令并异步/同步回调 done。 */
  std::function<void(const QString& command, int timeoutMs,
                     GuiProxyReplyCallback done)>
      exchange;
  /** 尽力发出急停指令；失败时可写入 error 说明原因。 */
  std::function<bool(QString* error)> emergencyStop;
  /** 可选异步急停通道，避免等待后台任务线程确认时阻塞 GUI 事件循环。 */
  std::function<void(std::function<void(bool ok, const QString& error)>)>
      emergencyStopAsync;
  /** 可选试转内存遥测导出接口，不依赖硬件连接或命令队列。 */
  std::function<QJsonObject(const QString& path)> exportScope;
};

/** 监听本机 Socket 的代理服务端。
 *  调用方须保证所在线程运行 Qt 事件循环，且 backend 的生命周期长于本对象。
 *  已存在活跃服务监听同名端点时，start() 返回 false 且不覆盖对方。
 */
class GuiProxyServer final : public QObject {
  Q_OBJECT

 public:
  explicit GuiProxyServer(GuiProxyBackend backend, QObject* parent = nullptr);
  ~GuiProxyServer() override;

  /** 启动本机代理监听；serverName 为空时使用 defaultGuiProxyName()。
   *  端口被活跃实例占用或监听失败时返回 false。
   */
  bool start(const QString& serverName = {});

  /** 停止监听并拒绝排队中的未派发请求。可重复调用。 */
  void stop();

  bool isListening() const { return server_.isListening(); }
  QString serverName() const { return server_name_; }

 private:
  struct PendingExchange {
    QPointer<QLocalSocket> socket;
    QString command;
    int timeout_ms = 750;
    QJsonValue request_id;
  };

  void onNewConnection();
  void onClientReadyRead(QLocalSocket* client);
  void onClientDisconnected(QLocalSocket* client);
  void handleLine(QLocalSocket* client, const QByteArray& line);
  void sendJson(QLocalSocket* client, const QJsonObject& object);
  void drainQueue();

  GuiProxyBackend backend_;
  QLocalServer server_;
  std::unique_ptr<QLockFile> lock_file_;
  QString server_name_;
  QHash<QLocalSocket*, QByteArray> rx_buffers_;
  QQueue<PendingExchange> queue_;
  bool in_flight_ = false;
  std::uint64_t request_seq_ = 0;
};

/** 供 CLI 使用的本机 GUI 代理客户端。
 *  与 GuiProxyServer 通过换行分隔 JSON 同步通信；断线、超时或协议错误时抛异常。
 *  通信异常后关闭失步连接，下次请求重新连接同一代理端点。
 */
class GuiProxyClient {
 public:
  GuiProxyClient() = default;
  ~GuiProxyClient();

  /** 连接运行中的 GUI 代理并确认其已持有真实硬件连接。
   *  连接失败、协议异常或 GUI 未连接实板时抛出 std::runtime_error。
   */
  void connectToGui(const QString& serverName = {},
                    int connectTimeoutMs = 1000);

  /** 通过 GUI 代理发送单条可打印 ASCII 命令并返回固件原始 JSON 应答。
   *  command 须为 1..127 字节无换行 ASCII，timeoutMs > 0。
   *  传输中断、超时或代理拒绝时抛出 std::runtime_error。
   */
  QJsonObject exchange(const QString& command, int timeoutMs = 500,
                       const std::function<void()>& checkInterrupt = {});

  /** 通过 GUI 代理请求紧急停机；仅在底层通信失败时返回 false，不抛出异常。 */
  bool emergencyStop();

  /** 通过 GUI 代理将运行中工作台内存里的试转遥测导出为 CSV 文件。
   *  不要求 GUI 已连接实板；失败、超时或无记录时抛出 std::runtime_error。
   */
  QJsonObject exportScope(const QString& path, const QString& serverName = {},
                          int timeoutMs = 5000);

  bool isCan() const { return is_can_; }
  int canNode() const { return can_node_; }
  QString targetDisplay() const { return target_display_; }

 private:
  void connectSocket(const QString& serverName, int connectTimeoutMs);
  QJsonObject request(const QString& op, const QJsonObject& payload,
                      int timeoutMs,
                      const std::function<void()>& checkInterrupt);

  QLocalSocket socket_;
  QByteArray rx_buffer_;
  QString server_name_;
  std::uint64_t next_request_id_ = 0;
  bool is_can_ = false;
  int can_node_ = 0;
  QString target_display_;
};

}  // namespace device
