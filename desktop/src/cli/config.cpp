/** @file desktop/src/cli/config.cpp
 *  @brief 实现配置备份、差异比较和恢复，并编解码固件配置记录。
 */

#include <QDataStream>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>

#include "cli.hpp"

namespace bench {
namespace {
// 此表须与固件的编码顺序逐项对应，旧版本只读取前缀。见 docs/config-format.md。
// kind：'I' 为 uint32，'i' 为 int32，'f' 为 float32；group/key 同时是备份 JSON
// 的路径。
struct Field {
  const char* group;
  const char* key;
  char kind;
};
constexpr Field fields[] = {
    {"board", "pwm_hz", 'I'},
    {"board", "deadtime_ns", 'I'},
    {"board", "deadline_margin_ns", 'I'},
    {"board", "sample_fraction", 'f'},
    {"board", "min_duty", 'f'},
    {"assembly", "pll_filter_hz", 'f'},
    {"assembly", "angle_delay_us", 'f'},
    {"motor", "pole_pairs", 'I'},
    {"assembly", "direction", 'i'},
    {"assembly", "electrical_offset_rad", 'f'},
    {"motor", "phase_resistance_ohm", 'f'},
    {"motor", "phase_inductance_h", 'f'},
    {"motor", "current_bandwidth_hz", 'f'},
    {"motor", "torque_constant_nm_per_a", 'f'},
    {"motor", "current_limit_a", 'f'},
    {"motor", "trip_current_a", 'f'},
    {"board", "bus_voltage_v", 'f'},
    {"assembly", "position_kp", 'f'},
    {"assembly", "position_ki", 'f'},
    {"assembly", "position_kd", 'f'},
    {"assembly", "position_integral_limit_nm", 'f'},
    {"assembly", "torque_limit_nm", 'f'},
    {"assembly", "velocity_limit_turns_s", 'f'},
    {"motor", "stop_ramp_a_s", 'f'},
    {"board", "command_timeout_ms", 'I'},
    {"assembly", "commutation_calibrated", 'I'},
    {"board", "offset_a", 'f'},
    {"board", "offset_b", 'f'},
    {"board", "offset_c", 'f'},
    {"board", "gain_a", 'f'},
    {"board", "gain_b", 'f'},
    {"board", "gain_c", 'f'},
    {"board", "current_zero_valid_mask", 'I'},
    {"motor", "calibration_voltage_v", 'f'},
    {"motor", "calibration_current_a", 'f'},
    {"assembly", "calibration_speed_turns_s", 'f'},
    {"assembly", "calibration_settle_s", 'f'},
    {"board", "deadtime_comp_v", 'f'},
    {"board", "deadtime_blend_a", 'f'},
    {"assembly", "encoder_correction_enabled", 'I'},
    {"assembly", "cogging_enabled", 'I'},
    {"assembly", "encoder_correction_scale_turns", 'f'},
    {"assembly", "cogging_scale_a", 'f'},
    {"board", "can_node_id", 'I'},
    {"board", "adc_min_counts", 'I'},
    {"board", "adc_max_counts", 'I'},
    {"motor", "calibration_resistance_max_beta_ratio", 'f'},
    {"motor", "calibration_resistance_target_a", 'f'},
    {"assembly", "trajectory_velocity_turns_s", 'f'},
    {"assembly", "trajectory_accel_turns_s2", 'f'},
    {"assembly", "following_position_turns", 'f'},
    {"assembly", "following_velocity_turns_s", 'f'},
    {"assembly", "following_timeout_ms", 'I'},
    {"assembly", "soft_min_turns", 'f'},
    {"assembly", "soft_max_turns", 'f'},
    {"assembly", "soft_velocity_turns_s", 'f'},
    {"motor", "iq_slew_a_s", 'f'},
    {"motor", "resistance_feedforward_enabled", 'I'},
    {"motor", "inductance_feedforward_enabled", 'I'},
    {"motor", "back_emf_feedforward_enabled", 'I'},
    {"assembly", "inertia_kg_m2", 'f'},
    {"assembly", "friction_positive_nm", 'f'},
    {"assembly", "friction_negative_nm", 'f'},
    {"assembly", "friction_blend_turns_s", 'f'},
    {"assembly", "outer_loop_mode", 'I'},
    {"assembly", "cascade_position_kp", 'f'},
    {"assembly", "velocity_kp", 'f'},
    {"assembly", "velocity_ki", 'f'},
    {"assembly", "velocity_integral_limit_nm", 'f'},
    {"board", "can_fd", 'I'},
};
constexpr int kV2FieldCount = 64;
constexpr int kV3FieldCount = 68;
constexpr int kV4FieldCount = 69;
// 传输记录由头部、标量和两张表组成，不含 Flash 页填充及提交双字。
constexpr int tableSize = 256, headerSize = 20;
int fieldCount(quint32 version) {
  switch (version) {
    case 2:
      return kV2FieldCount;
    case 3:
      return kV3FieldCount;
    case 4:
      return kV4FieldCount;
    case 5:
      return std::size(fields);
    default:
      fail("Unsupported configuration version");
  }
}
int recordSize(quint32 version) {
  return headerSize + 4 * fieldCount(version) + 3 * tableSize;
}
// 先存 int8 编码器校正表，再存 int16 齿槽补偿表。
const QStringList tables{"encoder_correction", "cogging"};
// UID 是 info 报告的 96 位板卡编号，编码为 24 位小写十六进制；整包恢复须匹配本板。
void checkUid(const QString& uid) {
  static const QRegularExpression valid("^[0-9a-f]{24}$");
  if (!valid.match(uid).hasMatch()) {
    fail("Expected a 24-digit board UID");
  }
}
// CRC-32/ISO-HDLC：反射多项式 0xEDB88320，初值和终值异或均为 0xFFFFFFFF。
// 按固件约定跳过偏移 [16,20) 的 CRC 字段，只覆盖头部其余字节和负载。
quint32 crc(const QByteArray& bytes) {
  quint32 result = 0xffffffff;
  for (int i = 0; i < bytes.size(); ++i) {
    if (i >= 16 && i < headerSize) {
      continue;
    }
    result ^= quint8(bytes[i]);
    for (int bit = 0; bit < 8; ++bit) {
      result = (result >> 1) ^ ((result & 1) ? 0xedb88320U : 0);
    }
  }
  return ~result;
}
// 与固件 cfg 协议一致：小端、IEEE 754 单精度浮点。
void configure(QDataStream& s) {
  s.setByteOrder(QDataStream::LittleEndian);
  s.setFloatingPointPrecision(QDataStream::SinglePrecision);
}
// 固件按整型接收标量；JSON 数值落在闭区间内且无小数部分才放行。
qint64 integer(QJsonValue v, const QString& name, qint64 min, qint64 max) {
  const double n = number(v, name, double(min), double(max));
  if (n != std::trunc(n)) {
    fail("Expected integer: " + name);
  }
  return qint64(n);
}
// 固定宽度编码只检查字段类型和可表示范围；参数及其组合约束由固件检查。
QByteArray encode(const Row& snap) {
  checkUid(snap["board_uid"].toString());
  const auto version = quint32(snap["config_version"].toInt());
  const int count = fieldCount(version);
  const Row params = snap["parameters"].toObject(), arrays = snap["tables"].toObject();
  QMap<QString, int> counts;
  QByteArray bytes;
  QDataStream s(&bytes, QIODevice::WriteOnly);
  configure(s);
  // UART 记录头里的 Flash 序号固定为 0；cfg begin 使用单独返回的 RAM revision。
  s.writeRawData("KCFG", 4);
  s << version << quint32(recordSize(version) - headerSize) << quint32(0)
    << quint32(0);
  for (int i = 0; i < count; ++i) {
    const auto& field = fields[i];
    ++counts[field.group];
    const auto v = params[field.group].toObject().value(field.key);
    if (field.kind == 'I') {
      s << quint32(integer(v, field.key, 0, UINT32_MAX));
    } else if (field.kind == 'i') {
      s << qint32(integer(v, field.key, INT32_MIN, INT32_MAX));
    } else {
      s << float(number(v, field.key, -std::numeric_limits<float>::max(), std::numeric_limits<float>::max()));
    }
  }
  // 拒绝无法表示在二进制记录中的额外字段，避免忽略手工编辑的参数。
  if (params.size() != counts.size() || arrays.size() != tables.size()) {
    fail("Unexpected configuration groups or tables");
  }
  for (auto it = counts.begin(); it != counts.end(); ++it) {
    if (params[it.key()].toObject().size() != it.value()) {
      fail("Unexpected parameters: " + it.key());
    }
  }
  for (const auto& name : tables) {
    const auto values = arrays[name].toArray();
    if (values.size() != tableSize) {
      fail("Expected 256 entries in " + name);
    }
    for (const auto& v : values) {
      if (name == tables.first()) {
        s << qint8(integer(v, name, -128, 127));
      } else {
        s << qint16(integer(v, name, -32768, 32767));
      }
    }
  }
  qToLittleEndian(crc(bytes), bytes.data() + 16);
  return bytes;
}
// 校验长度、魔数、版本、负载长度和 CRC 后还原参数与补偿表；不含 UID 校验。
Row decodeRecord(const QByteArray& bytes) {
  if (bytes.size() < headerSize || !bytes.startsWith("KCFG")) {
    fail("Invalid configuration record header");
  }
  const auto version = qFromLittleEndian<quint32>(bytes.data() + 4);
  const int count = fieldCount(version);
  const int size = recordSize(version);
  if (bytes.size() != size ||
      qFromLittleEndian<quint32>(bytes.data() + 8) !=
          quint32(size - headerSize) ||
      qFromLittleEndian<quint32>(bytes.data() + 16) != crc(bytes)) {
    fail("Invalid configuration record length or CRC");
  }
  QDataStream s(bytes);
  configure(s);
  s.skipRawData(headerSize);
  QMap<QString, Row> groups;
  for (int i = 0; i < count; ++i) {
    const auto& field = fields[i];
    double n;
    if (field.kind == 'I') {
      quint32 v;
      s >> v;
      n = v;
    } else if (field.kind == 'i') {
      qint32 v;
      s >> v;
      n = v;
    } else {
      float v;
      s >> v;
      n = v;
    }
    // 非有限字段不能作为普通 JSON 数值参与调参对照。
    if (!std::isfinite(n)) {
      fail("Invalid field: " + QString(field.key));
    }
    groups[field.group][field.key] = n;
  }
  Row p, t;
  for (auto it = groups.begin(); it != groups.end(); ++it) {
    p[it.key()] = it.value();
  }
  for (const auto& name : tables) {
    QJsonArray a;
    for (int i = 0; i < tableSize; ++i) {
      if (name == tables.first()) {
        qint8 v;
        s >> v;
        a.append(v);
      } else {
        qint16 v;
        s >> v;
        a.append(v);
      }
    }
    t[name] = a;
  }
  return {{"config_version", int(version)}, {"parameters", p}, {"tables", t}};
}
// 在记录解析结果上附加 UID 和可选备注。
Row decode(const QByteArray& bytes, const QString& uid, QJsonValue motor = {},
           QJsonValue assembly = {}) {
  checkUid(uid);
  auto decoded = decodeRecord(bytes);
  decoded["board_uid"] = uid;
  decoded["motor"] = motor;
  decoded["assembly"] = assembly;
  return decoded;
}
Row loadSnapshot(const QString& file) {
  // 统一到固件的 float32 精度再比较；整型字段不接受小数，设备约束由固件在 apply 时校验。
  const auto s = loadJson(file);
  return decode(encode(s), s["board_uid"].toString(), s["motor"], s["assembly"]);
}
// 旧备份按固件的迁移规则补充串联参数与 CAN 模式，旧增益保持原值。
Row restoreSnapshot(Row snapshot, int targetVersion) {
  const int sourceVersion = snapshot["config_version"].toInt();
  if (sourceVersion == targetVersion) {
    return snapshot;
  }
  if (sourceVersion < 2 || sourceVersion > 4 || targetVersion != 5) {
    fail(
        QString("A v%1 backup requires firmware that supports v5 configuration")
            .arg(sourceVersion));
  }
  auto parameters = snapshot["parameters"].toObject();
  auto assembly = parameters["assembly"].toObject();
  auto board = parameters["board"].toObject();
  if (sourceVersion == 2) {
    assembly["outer_loop_mode"] = 1;
    assembly["cascade_position_kp"] = 0;
    assembly["velocity_kp"] = 0;
    assembly["velocity_ki"] = 0;
  }
  if (sourceVersion <= 3) {
    assembly["velocity_integral_limit_nm"] = 0;
  }
  board["can_fd"] = 1;
  parameters["assembly"] = assembly;
  parameters["board"] = board;
  snapshot["parameters"] = parameters;
  snapshot["config_version"] = targetVersion;
  return snapshot;
}
// 生成差异预览：标量记为 [旧值, 新值]，表项只列变化的节点，metadata 含 UID 和电机/装配备注。
Row diff(const Row& a, const Row& b) {
  Row metadata, p, t;
  for (QString k : {"board_uid", "motor", "assembly"}) {
    if (a[k] != b[k]) {
      metadata[k] = QJsonArray{a[k], b[k]};
    }
  }
  QMap<QString, Row> parameterChanges;
  for (const auto& field : fields) {
    auto& changes = parameterChanges[field.group];
    const auto left = a["parameters"][field.group][field.key];
    const auto right = b["parameters"][field.group][field.key];
    if (left != right) {
      changes[field.key] = QJsonArray{left, right};
    }
  }
  for (auto it = parameterChanges.constBegin();
       it != parameterChanges.constEnd(); ++it) {
    p[it.key()] = it.value();
  }
  for (const auto& name : tables) {
    QJsonArray changes;
    for (int i = 0; i < tableSize; ++i) {
      auto l = a["tables"][name][i], r = b["tables"][name][i];
      if (l != r) {
        changes.append(Row{{"index", i}, {"old", l}, {"new", r}});
      }
    }
    t[name] = changes;
  }
  return {{"metadata", metadata}, {"parameters", p}, {"tables", t}};
}
// 发送一条 UART 命令；固件拒绝或缺少 ok 都视为失败，错误信息带上原命令。
Row call(Console& port, const QString& cmd) {
  auto reply = port.exchange(cmd);
  if (!reply["ok"].toBool()) {
    fail(cmd + ": " + reply["error"].toString("rejected"));
  }
  return reply;
}
struct Record {
  QByteArray bytes;
  // revision 是后续 cfg begin 的基线序号；chunk 是固件单次 cfg write 接受的最大字节数。
  qint64 revision;
  int chunk;
};
// 读取当前 RAM（默认 snapshot）或出厂默认（defaults）记录：先核对固件报告的版本和长度，
// 再按偏移逐块读取，并校验每块的偏移、长度和十六进制格式；CRC 统一留给 decode()。
Record readRecord(Console& port, QString cmd = "snapshot") {
  const auto meta = call(port, "cfg " + cmd);
  const auto version = quint32(meta["version"].toInt());
  const int size = recordSize(version);
  if (meta["size"] != size) {
    fail("Invalid configuration record size");
  }
  Record r{
      {}, integer(meta["revision"], "revision", 0, UINT32_MAX), int(integer(meta["chunk"], "chunk", 1, 48))};
  static const QRegularExpression hex("^[0-9a-f]+$");
  for (int i = 0; i < size; i += r.chunk) {
    const auto data = call(port, "cfg read " + QString::number(i));
    const auto part = data["data"].toString();
    if (data["offset"] != i || part.size() != 2 * std::min(r.chunk, size - i) ||
        !hex.match(part).hasMatch()) {
      fail("Invalid configuration chunk at " + QString::number(i));
    }
    r.bytes += QByteArray::fromHex(part.toLatin1());
  }
  if (qFromLittleEndian<quint32>(r.bytes.data() + 4) != version) {
    fail("Configuration record version differs from snapshot metadata");
  }
  return r;
}
// 以完整读回的 RAM 快照及其 revision 为基线；固件在 begin 和 apply 检查是否可重配。
// begin 成功后，上传或申请应用失败时尽力 abort；abort 只丢弃暂存，不能撤销已应用的配置。
// 固件重配失败时尝试回滚。若 apply 的结果或全量读回无法确认，先重新备份核对，再决定是否 save。
void apply(Console& port, const Record& active, const QByteArray& bytes) {
  call(port, "cfg begin " + QString::number(active.revision));
  bool applyRequested = false;
  try {
    for (int i = 0; i < bytes.size(); i += active.chunk) {
      call(port,
           QString("cfg write %1 %2").arg(i).arg(QString::fromLatin1(bytes.mid(i, active.chunk).toHex())));
    }
    // 一旦发出 cfg apply，就不能再假定 RAM 仍是旧内容。
    applyRequested = true;
    call(port, "cfg apply");
  } catch (const std::exception& error) {
    try {
      call(port, "cfg abort");
    } catch (const std::exception&) {
    }
    if (applyRequested) {
      fail(QString::fromUtf8(error.what()) + "; RAM state unverified. Read a fresh backup before saving.");
    }
    throw;
  }
  try {
    // cfg apply 的应答确认请求成功，完整回读再核对实际生效的 RAM 记录。
    if (readRecord(port).bytes != bytes) {
      fail("RAM readback mismatch");
    }
  } catch (const std::exception& error) {
    fail(QString::fromUtf8(error.what()) +
         "; RAM application unverified. Read a fresh backup before saving.");
  }
}
}  // namespace
Row simulatedRamParameters(bool calibrated) {
  Row result;
  for (int i = 0; i < kV2FieldCount; ++i) result[fields[i].key] = 0;
  const double gain = 3.3 / (4096 * .005 * 20);
  const Row values{{"pwm_hz", 20000},
                   {"deadtime_ns", 200},
                   {"deadline_margin_ns", 2000},
                   {"sample_fraction", .9},
                   {"min_duty", .15},
                   {"pll_filter_hz", 400},
                   {"direction", 1},
                   {"bus_voltage_v", 12},
                   {"current_limit_a", 1},
                   {"trip_current_a", 2},
                   {"pole_pairs", 7},
                   {"phase_resistance_ohm", calibrated ? .8 : 0},
                   {"phase_inductance_h", calibrated ? .001 : 0},
                   {"commutation_calibrated", calibrated ? 1 : 0},
                   {"current_zero_valid_mask", calibrated ? 7 : 0},
                   {"current_bandwidth_hz", 200},
                   {"torque_constant_nm_per_a", .1},
                   {"torque_limit_nm", .1},
                   {"velocity_limit_turns_s", .5},
                   {"position_kp", 1},
                   {"stop_ramp_a_s", 1},
                   {"command_timeout_ms", 500},
                   {"offset_a", 2048},
                   {"offset_b", 2048},
                   {"offset_c", 2048},
                   {"gain_a", gain},
                   {"gain_b", gain},
                   {"gain_c", gain},
                   {"calibration_voltage_v", .6},
                   {"calibration_current_a", .5},
                   {"calibration_speed_turns_s", .2},
                   {"calibration_settle_s", .1},
                   {"deadtime_blend_a", .1},
                   {"can_node_id", 1},
                   {"can_fd", 1},
                   {"adc_min_counts", 1},
                   {"adc_max_counts", 4094},
                   {"friction_blend_turns_s", .01}};
  for (auto it = values.begin(); it != values.end(); ++it)
    result[it.key()] = it.value();
  return result;
}

Row readConfigurationSnapshot(Console& port, const QString& expected_uid,
                              const QString& assembly) {
  const auto uid = call(port, "info")["board_uid"].toString();
  checkUid(uid);
  if (uid != expected_uid) {
    fail(QStringLiteral("板卡 UID 已变化，请重新识别设备。"));
  }
  return decode(readRecord(port).bytes, uid, QJsonValue::Null, assembly);
}

Row readConfigurationTables(Console& port) {
  return decodeRecord(readRecord(port).bytes);
}

// 写入前核对 restore 的板卡 UID；UID 不验证电机型号、编码器或机械装配。
int runConfig(const Arguments& args, Console& port) {
  auto meta = [&](QString key) { return args.has(key) ? QJsonValue(args.get(key)) : QJsonValue::Null; };
  if (args.action == "diff") {
    // 两份文件都先规范化，不打开串口。
    printJson(diff(loadSnapshot(args.positional[0]), loadSnapshot(args.positional[1])));
    return 0;
  }
  const bool swap = args.action == "swap", write = args.has("apply");
  // 带写入的换机必须先留下旧配置，否则回退无处可查。
  if (swap && write) {
    args.require("backup");
  }
  if (args.has("pole-pairs") && args.has("motor-from")) {
    throw UsageError("Choose --pole-pairs or --motor-from");
  }
  requireDeviceTarget(args);
  Row replacement, source;
  if (args.action == "restore") {
    replacement = loadSnapshot(args.positional.first());
  }
  if (args.has("motor-from")) {
    source = loadSnapshot(args.require("motor-from"));
  }
  int poles = 0;
  if (args.has("pole-pairs")) {
    poles = int(integer(args.numeric("pole-pairs", 1, 256), "pole-pairs", 1, 256));
  }
  openDevice(args, port);
  const QString uid = call(port, "info")["board_uid"].toString();
  checkUid(uid);
  if (args.action == "restore" && replacement["board_uid"] != uid) {
    fail("Backup belongs to a different board");
  }
  if (swap) {
    // 换机从固件默认配置起步；装配参数和两张补偿表回到默认值，稍后再恢复板级组。
    replacement = decode(readRecord(port, "defaults").bytes, uid, meta("motor"), meta("assembly"));
  }
  const auto active = readRecord(port);
  auto current = decode(active.bytes, uid, meta(swap ? "previous-motor" : "motor"),
                        meta(swap ? "previous-assembly" : "assembly"));
  if (args.action == "backup") {
    // 独占创建：已存在的文件绝不覆盖，避免丢失更早的可用备份。
    writeJson(args.positional.first(), current, true);
    printJson({{"backup", args.positional.first()}, {"board_uid", uid}});
    return 0;
  }
  if (args.action == "restore") {
    replacement =
        restoreSnapshot(replacement, current["config_version"].toInt());
  }
  if (swap) {
    auto params = replacement["parameters"].toObject(), motor = params["motor"].toObject();
    // 换机保留整组板级参数（含电流标定），电机与装配从默认基线起步。
    params["board"] = current.value("parameters").toObject().value("board");
    if (!source.isEmpty()) {
      // 操作者须确认备份来自同型号电机且单位口径一致。仅复用极对数、相电阻、相电感和 Kt。
      for (QString k :
           {"pole_pairs", "phase_resistance_ohm", "phase_inductance_h", "torque_constant_nm_per_a"}) {
        motor[k] = source.value("parameters").toObject().value("motor").toObject().value(k);
      }
      if (!args.has("motor")) {
        replacement["motor"] = source["motor"];
      }
    } else if (poles) {
      motor["pole_pairs"] = poles;
    }
    params["motor"] = motor;
    replacement["parameters"] = params;
  }
  Row result{{"action", args.action},
             {"applied", false},
             {"board_uid", uid},
             {"changes", diff(current, replacement)}};
  if (swap) {
    result["supply_note"] = "Retain bus_voltage_v only while the bench supply is unchanged.";
  }
  if (write) {
    const auto curBoard =
        current.value("parameters").toObject().value("board").toObject();
    const auto nextBoard =
        replacement.value("parameters").toObject().value("board").toObject();
    if (port.isCan() && (curBoard.value("can_node_id").toInt() !=
                             nextBoard.value("can_node_id").toInt() ||
                         curBoard.value("can_fd").toInt() !=
                             nextBoard.value("can_fd").toInt())) {
      fail("Changing board.can_node_id or board.can_fd during CAN config " +
           args.action +
           " --apply is not supported; use --port or update CAN transport "
           "parameters first and reconnect");
    }
    auto bytes = encode(replacement);
    if (swap) {
      writeJson(args.get("backup"), current, true);
      result["backup"] = args.get("backup");
    }
    apply(port, active, bytes);
    result["applied"] = true;
    result["readback_verified"] = true;
    // 只写 RAM；要让新配置跨断电保留，须在 IDLE 下另行 save。
    result["saved"] = false;
    if (swap) {
      result["next"] = "Run save in IDLE before powering down for the motor swap.";
    }
  }
  printJson(result);
  return 0;
}
}  // namespace bench
