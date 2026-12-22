/** @file sdk.h
 *  @brief 经 SocketCAN（CAN FD）或串口控制 PhaseChord 驱动板的 C
 * 接口，也是动态库 唯一导出的 ABI。C++ 用户使用同目录的 sdk.hpp。
 *
 *  约定：
 *  - 单位一律为 SI：rad、rad/s、N·m、A，时间为纳秒。只有配置键沿用固件单位。
 *  - 创建对象的函数返回 0 或 errno；其余会失败的函数都返回 phasechord_status。
 *  - 库不创建线程、不加锁。同一 bus 及其上所有 axis 的调用须来自同一线程，
 *    phasechord_axis_emergency_stop() 除外。
 *  - 指针参数均不可为 NULL。
 *
 *  串口：phasechord_serial_open() 得到的 bus 与 CAN 的用法相同，区别如下。
 *  - 一个串口接一块板，node_id 固定为 0，且只能由一个程序使用。
 *  - 实时调用写出一行文本即返回。未收到回执的命令达到 4 条时返回
 *    PHASECHORD_BUSY；回执丢失后重新对齐期间，心跳以外的实时调用也返回
 *    PHASECHORD_BUSY。两种情况都须持续调用 phasechord_bus_poll()。
 *  - 只有阻抗设定和 phasechord_axis_request_feedback() 的回执带状态、故障和测量
 *    值。电流、位置模式的其他回执只有成败，须定期调用
 *    phasechord_axis_request_feedback() 才能更新这些反馈。
 *  - 文本命令没有校验和。
 *  - 拔出后须销毁轴和总线，重新打开。
 *
 *  安全：固件在 command_timeout_ms 内收不到受理的设定值就立即关桥，电流不缓降，
 *  轴自由滑行，带重力负载的轴会下落。库不发后台心跳，也不自动清故障或重启。
 */
#ifndef PHASECHORD_SDK_H
#define PHASECHORD_SDK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
/* 库以隐藏可见性编译，只有本文件声明的函数导出。 */
#pragma GCC visibility push(default)

typedef struct phasechord_bus phasechord_bus;
typedef struct phasechord_axis phasechord_axis;

typedef enum phasechord_status {
  /* 实时调用：帧已交给内核；管理调用：板子已确认。 */
  PHASECHORD_OK = 0,
  /* 板子明确拒绝，原因见 phasechord_axis_error()。 */
  PHASECHORD_REJECTED,
  /* 没等到回复。命令可能已执行，先调用 phasechord_axis_connect() 再继续。 */
  PHASECHORD_TIMEOUT,
  /* 内核发送队列已满，或轴运行中调用了管理命令。 */
  PHASECHORD_BUSY,
  /* 接口不存在、已 down 或处于 Bus-Off。 */
  PHASECHORD_LINK_DOWN,
  /* 协议版本不符，或回复无法解析。 */
  PHASECHORD_PROTOCOL,
  /* 参数或当前模式不允许，没有发出任何帧。 */
  PHASECHORD_INVALID
} phasechord_status;

typedef enum phasechord_mode {
  PHASECHORD_MODE_CURRENT = 0,
  PHASECHORD_MODE_POSITION,
  PHASECHORD_MODE_IMPEDANCE
} phasechord_mode;

/* 以下两个枚举的数值属于线上协议，由 wire_test 与固件定义逐项比对。 */
typedef enum phasechord_state {
  PHASECHORD_STATE_IDLE = 0,
  PHASECHORD_STATE_PWM_TEST,
  PHASECHORD_STATE_CURRENT,
  PHASECHORD_STATE_POSITION,
  PHASECHORD_STATE_CALIBRATION,
  PHASECHORD_STATE_STOPPING,
  PHASECHORD_STATE_FAULT,
  PHASECHORD_STATE_OPEN_LOOP,
  PHASECHORD_STATE_IMPEDANCE,
  PHASECHORD_STATE_TONE
} phasechord_state;

typedef enum phasechord_fault {
  PHASECHORD_FAULT_NONE = 0,
  PHASECHORD_FAULT_BOARD,
  PHASECHORD_FAULT_SAMPLE,
  PHASECHORD_FAULT_ENCODER,
  PHASECHORD_FAULT_OVERCURRENT,
  PHASECHORD_FAULT_OVERSPEED,
  PHASECHORD_FAULT_COMMAND_TIMEOUT,
  PHASECHORD_FAULT_CONTROL,
  PHASECHORD_FAULT_CALIBRATION,
  PHASECHORD_FAULT_EMERGENCY_STOP,
  PHASECHORD_FAULT_FOLLOWING_ERROR
} phasechord_fault;

typedef struct phasechord_impedance_target {
  float position_rad;
  float velocity_rad_s;
  float stiffness_nm_per_rad;
  float damping_nm_s_per_rad;
  float torque_ff_nm;
} phasechord_impedance_target;

/* 最近一次收到的反馈。位置、速度和 Iq 来自同一次采样；对应的 valid 为 false 时
 * 数值为 0，不可用于控制。位置以 phasechord_axis_set_reference() 建立的机械
 * 参考为原点。时刻是主机收到帧时的 CLOCK_MONOTONIC，0 表示还没收到。 */
typedef struct phasechord_feedback {
  int64_t state_at_ns;
  int64_t motion_at_ns;
  float position_rad;
  float velocity_rad_s;
  float iq_a;
  uint8_t state; /* phasechord_state */
  uint8_t fault; /* phasechord_fault */
  bool position_valid;
  bool velocity_valid;
  bool iq_valid;
  bool setpoint_rejected; /* 最近一次有回执的设定值被板子拒绝。 */
} phasechord_feedback;

/* 打开已配置好比特率并 up 的接口，例如 "can0"。成功返回 0 并写入 *out；
 * 失败返回 errno，接口不支持 CAN FD 时为 EPROTONOSUPPORT，此时不改 *out。 */
int phasechord_bus_open(const char* interface_name, phasechord_bus** out);
/* 以 921600 8N1 打开驱动板的串口，例如 "/dev/ttyUSB0"。成功返回 0 并写入 *out；
 * 失败返回 errno，path 不是终端设备时为 ENOTTY，此时不改 *out。 */
int phasechord_serial_open(const char* path, phasechord_bus** out);
/* 须先销毁其上的所有 axis。 */
void phasechord_bus_close(phasechord_bus* bus);
/* 供 epoll 等待的描述符，可读时调用 phasechord_bus_poll()。仍由 bus 关闭。 */
int phasechord_bus_fd(const phasechord_bus* bus);
/* 收完已到达的帧并更新各轴反馈。timeout_ns 大于 0 时先等待，有帧到达或被信号
 * 打断即返回，期满仍没有帧返回 PHASECHORD_TIMEOUT；否则立即返回。
 * Bus-Off 恢复之前，或串口断开之后，一直返回 PHASECHORD_LINK_DOWN。 */
phasechord_status phasechord_bus_poll(phasechord_bus* bus, int64_t timeout_ns);

/* 创建节点 node_id 的轴，不与板子通信：CAN 总线上为 1 到 127，串口总线上为 0。
 * 成功返回 0 并写入 *out；节点号越界返回 EINVAL，同一 bus 上已有该节点返回
 * EEXIST，内存不足返回 ENOMEM。 */
int phasechord_axis_create(phasechord_bus* bus, uint8_t node_id,
                           phasechord_axis** out);
/* 仍在运行时尽力发送一次 stop，不等待结果。正常退出应先调用
 * phasechord_axis_stop()。 */
void phasechord_axis_destroy(phasechord_axis* axis);

/* 管理调用：阻塞到板子回复或超时（每条命令 1 s），只能在控制循环之外使用。闭环
 * 运行中调用返回 PHASECHORD_BUSY（stop 除外），因为阻塞期间不会送设定值，会触发
 * 固件的命令超时。
 *
 * 下面两个函数给出最近一次管理调用的英文错误说明和板子回复的单行 JSON，没有时为
 * 空串；指针在同一 axis 的下一次管理调用或销毁之前有效。 */
const char* phasechord_axis_error(const phasechord_axis* axis);
const char* phasechord_axis_reply(const phasechord_axis* axis);

/* 核对协议版本并取得首次反馈。版本不符返回 PHASECHORD_PROTOCOL。 */
phasechord_status phasechord_axis_connect(phasechord_axis* axis);
/* 发送一条文本命令，格式同串口，见 docs/protocol.md。line 须为 1 到 127 个
 * 可打印 ASCII 字符，不含换行。 */
phasechord_status phasechord_axis_command(phasechord_axis* axis,
                                          const char* line);
/* 读写 RAM 中的配置键，键名和单位见 docs/config-format.md。写入会清除机械参考，
 * 之后须重新调用 phasechord_axis_set_reference()；只写惯量、摩擦或粘滞参数时
 * 保留参考。 */
phasechord_status phasechord_axis_get_parameter(phasechord_axis* axis,
                                                const char* key, double* value);
phasechord_status phasechord_axis_set_parameter(phasechord_axis* axis,
                                                const char* key, double value);
/* 把 RAM 配置写入 Flash。同样会清除机械参考。 */
phasechord_status phasechord_axis_save(phasechord_axis* axis);
/* 把当前位置登记为机械坐标 position_rad。阻抗模式启动前必须先建立参考。 */
phasechord_status phasechord_axis_set_reference(phasechord_axis* axis,
                                                double position_rad);
/* 启动闭环，确认已开桥并取得反馈后返回，之后须立即开始送设定值。被拒绝时的
 * 错误说明是固件给出的阻塞原因。未被拒绝但没能确认启动时，库会发出 stop；连
 * stop 也发不出去时轴仍算运行中，须在链路恢复后调用 phasechord_axis_stop()。 */
phasechord_status phasechord_axis_start(phasechord_axis* axis,
                                        phasechord_mode mode);
/* 请求受控停机，确认空闲且关桥后返回。固件按 stop_ramp_a_s 缓降电流，
 * timeout_ns 须大于当前 Iq 除以该值所得的时间；它只限定等到空闲的时间，之后
 * 确认关桥还要一条命令，最多再等 1 s。
 * 返回 PHASECHORD_REJECTED：轴处于故障态，桥已关闭。
 * 返回 PHASECHORD_TIMEOUT：轴可能仍在运行，由调用方决定是否急停。 */
phasechord_status phasechord_axis_stop(phasechord_axis* axis,
                                       int64_t timeout_ns);
/* 清除锁存的故障，不会启动轴。 */
phasechord_status phasechord_axis_clear_fault(phasechord_axis* axis);

/* 实时调用：不阻塞、不分配内存、不加锁，每次只做一次 send()（串口为 write()）。
 * PHASECHORD_OK 只表示命令已交给内核，是否受理看之后反馈的 setpoint_rejected、
 * state 和 fault。 */

/* 送出阻抗设定，仅用于阻抗模式，板子每次都回位置、速度和 Iq。含非有限值，或
 * 刚度、阻尼为负时返回 PHASECHORD_INVALID。 */
phasechord_status phasechord_axis_set_impedance(
    phasechord_axis* axis, const phasechord_impedance_target* target);
/* 仅用于电流模式。 */
phasechord_status phasechord_axis_set_current(phasechord_axis* axis,
                                              float iq_a);
/* 以下三个仅用于位置模式。move_by 从板子当下的实测位置起算。 */
phasechord_status phasechord_axis_set_velocity(phasechord_axis* axis,
                                               float velocity_rad_s);
phasechord_status phasechord_axis_move_by(phasechord_axis* axis,
                                          float delta_rad);
/* 位置模式的外部力矩前馈。空闲时可预置，启动位置模式后立即施加，停机、故障或
 * 启动其他模式后清除；预置值没有超时，不再启动时须写零取消。 */
phasechord_status phasechord_axis_set_torque_feedforward(phasechord_axis* axis,
                                                         float torque_nm);
/* 设定值不变时刷新固件的命令超时。阻抗模式只能靠阻抗设定保活，运行中调用返回
 * PHASECHORD_INVALID。 */
phasechord_status phasechord_axis_keep_alive(phasechord_axis* axis);
/* 请求一次位置、速度和 Iq，不改变轴状态，也不刷新命令超时。阻抗模式每次设定都有
 * 反馈，运行中调用返回 PHASECHORD_INVALID。 */
phasechord_status phasechord_axis_request_feedback(phasechord_axis* axis);
/* 立即关桥并锁存故障，轴自由滑行。可从任意线程或信号处理函数调用，此时 axis 和
 * bus 须仍存在。串口上它不受未回执命令数限制，但排在板子已收到的命令之后处理；
 * 发送缓冲已满时最多等待约 100 ms。 */
phasechord_status phasechord_axis_emergency_stop(const phasechord_axis* axis);

/* 读取缓存的反馈，不做系统调用。 */
void phasechord_axis_get_feedback(const phasechord_axis* axis,
                                  phasechord_feedback* out);

/* 枚举值的英文名称，静态字符串；未知值返回 "unknown"。 */
const char* phasechord_status_name(phasechord_status status);
const char* phasechord_state_name(phasechord_state state);
const char* phasechord_fault_name(phasechord_fault fault);

#pragma GCC visibility pop
#ifdef __cplusplus
}
#endif

#endif
