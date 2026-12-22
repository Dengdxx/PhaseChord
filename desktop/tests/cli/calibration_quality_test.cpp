/** @file calibration_quality_test.cpp
 *  @brief
 * 以已知绕组、补偿表和失败状态合成标定记录，验证离线质量摘要、失败原因与多轮重复性。
 */

#include <QCoreApplication>
#include <QDir>
#include <QSet>
#include <QTemporaryDir>
#include <cmath>

#include "cli/cli.hpp"

using namespace bench;
namespace {
constexpr double kPi = 3.14159265358979323846;

void require(bool ok, const QString& what) {
  if (!ok) {
    fail(what);
  }
}

bool close(const QJsonValue& actual, double expected, double tolerance = 1e-9) {
  return actual.isDouble() &&
         std::abs(actual.toDouble() - expected) <= tolerance;
}

Row window(double current, double beta, double voltage) {
  return {{"valid", 1},
          {"alpha_a", current},
          {"beta_a", beta},
          {"alpha_v", voltage}};
}

Row statusRow(const QString& kind, int failure, double progress) {
  return {{"label", "cal_" + kind},
          {"state", failure ? "fault" : "idle"},
          {"fault", failure ? 8 : 0},
          {"cal_progress", progress},
          {"cal_failure", failure}};
}

QString save(const QTemporaryDir& temp, const QString& name, const Row& result,
             const Rows& status, const Rows& tables = {}) {
  const QDir dir(temp.filePath(name));
  require(QDir().mkpath(dir.path()), "result directory");
  writeJson(dir.filePath("result.json"), result);
  writeCsv(dir.filePath("status.csv"), status);
  if (!tables.isEmpty()) {
    writeCsv(dir.filePath("tables.csv"), tables);
  }
  return dir.path();
}

// 电阻 2.5 Ω，零电流截距 0.3 V。
// 编码器表为一次谐波且最陡处跨零，齿槽表为七次谐波。
QString completeRun(const QTemporaryDir& temp, const QString& name,
                    double resistance, double offset, double cogging) {
  const Row windows{{"low", window(.2, .004, .3 + .2 * 2.5)},
                    {"high", window(.4, -.012, .3 + .4 * 2.5)},
                    {"motion", Row{{"position_span_counts", 3},
                                   {"position_limit_counts", 45}}}};
  Rows tables;
  for (int i = 0; i < 256; ++i) {
    const double angle = 2 * kPi * i / 256;
    tables << Row{{"label", "cal_encoder"},
                  {"index", i},
                  {"decoded", -.002 * std::sin(angle + kPi / 256)}}
           << Row{{"label", "cal_cogging"},
                  {"index", i},
                  {"decoded", cogging * std::sin(7 * angle)}};
  }
  const auto ratio = [](double error, double iq) {
    return Row{{"velocity_error_rms_turns_s", error}, {"iq_rms_a", iq}};
  };
  return save(
      temp, name,
      {{"timestamp", name},
       {"info", Row{{"board_uid", "board"}}},
       {"metrics",
        Row{{"r_windows", windows},
            {"cal_r", Row{{"phase_resistance_ohm", resistance}}},
            {"cal_encoder", Row{{"direction", -1},
                                {"electrical_offset_rad", offset},
                                {"encoder_correction_scale_turns", .002}}},
            {"cal_cogging", Row{{"cogging_scale_a", cogging}}},
            {"cogging_comparison",
             Row{{"cogging_enabled_off_forward", ratio(.2, .1)},
                 {"cogging_enabled_on_forward", ratio(.05, .08)},
                 {"cogging_enabled_off_reverse", ratio(.2, 0)},
                 {"cogging_enabled_on_reverse", ratio(.3, .08)}}}}}},
      {statusRow("r", 0, 1), statusRow("encoder", 0, 1),
       statusRow("cogging", 0, 1)},
      tables);
}

void checkQuality(const QTemporaryDir& temp) {
  // 换相偏置分布在 ±π 两侧，相邻轮次实际只差 0.02 rad。
  const auto first = completeRun(temp, "a", 2.5, kPi - .01, .02);
  const auto second = completeRun(temp, "b", 2.6, -kPi + .01, .03);
  const auto summary = calibrationQuality({first, second + "/result.json"});
  require(calibrationQuality({first})["repeatability"].toObject().isEmpty(),
          "single run has no repeatability");
  const auto run = summary["runs"][0];
  const auto r = run["calibrations"]["r"];
  require(r["complete"].toBool() &&
              close(r["quality"]["delta_current_a"], .2) &&
              close(r["quality"]["offset_v"], .3) &&
              close(r["quality"]["plateau_ohm"][0], 4) &&
              close(r["quality"]["plateau_ohm"][1], 3.25) &&
              close(r["quality"]["beta_ratio"][1], .03) &&
              r["quality"]["position_span_counts"] == 3,
          "resistance plateau quality");
  const auto encoder = run["calibrations"]["encoder"]["quality"];
  // 最陡处（节点 255 到 0）的修正量变化为 2·A·sin(π/256)。
  require(close(encoder["rms"], .002 / std::sqrt(2)) &&
              close(encoder["peak_to_peak"], .004 * std::cos(kPi / 256)) &&
              close(encoder["min_spacing_ratio"],
                    1 - 256 * 2 * .002 * std::sin(kPi / 256)),
          "encoder table quality");
  const auto cogging = run["calibrations"]["cogging"]["quality"].toObject();
  require(close(cogging["rms"], .02 / std::sqrt(2)) &&
              !cogging.contains("min_spacing_ratio"),
          "cogging table quality");
  const auto ratio = run["compensation_ratio"]["cogging_comparison"];
  require(close(ratio["forward"]["velocity_error_rms_turns_s"], .25) &&
              close(ratio["forward"]["iq_rms_a"], .8) &&
              close(ratio["reverse"]["velocity_error_rms_turns_s"], 1.5) &&
              ratio["reverse"]["iq_rms_a"].isNull(),
          "directional compensation ratio");
  const auto repeat = summary["repeatability"];
  require(
      repeat["r"]["runs"] == 2 &&
          close(repeat["r"]["phase_resistance_ohm"]["mean"], 2.55) &&
          close(repeat["r"]["phase_resistance_ohm"]["spread"], .1) &&
          close(repeat["encoder"]["electrical_offset_rad"]["spread"], .02) &&
          close(repeat["encoder"]["direction"]["spread"], 0) &&
          close(repeat["encoder"]["table"]["rms_deviation"], 0) &&
          close(repeat["cogging"]["table"]["rms_deviation"],
                .005 / std::sqrt(2)) &&
          close(repeat["cogging"]["table"]["relative_rms_deviation"], .2),
      "repeatability");
}

void checkFailures(const QTemporaryDir& temp) {
  int index = 0;
  const auto cause = [&](const QString& kind, int failure, double progress,
                         const Row& extra = {}) {
    Row result{{"error", "cal_" + kind + ": axis fault"}, {"metrics", Row{}}};
    for (auto it = extra.begin(); it != extra.end(); ++it) {
      result[it.key()] = it.value();
    }
    const auto path = save(temp, "f" + QString::number(++index), result,
                           {statusRow(kind, failure, progress)});
    const auto summary = calibrationQuality({path, path});
    const auto entry = summary["runs"][0]["calibrations"][kind];
    require(!entry["complete"].toBool() &&
                summary["repeatability"].toObject().isEmpty(),
            "failed run counted as complete");
    return entry["cause"].toString();
  };
  const auto resistance = [](double beta, double target) {
    return Row{
        {"metrics", Row{{"r_windows", Row{{"low", window(.2, beta, .8)}}}}},
        {"runtime_parameters",
         Row{{"calibration_resistance_max_beta_ratio", .2},
             {"calibration_resistance_target_a", target}}}};
  };
  const QList<QPair<QString, QString>> causes{
      {cause("r", 3, .5), "超时"},
      {cause("r", 5, .5), "过流"},
      {cause("r", 6, .5), "锁轴"},
      {cause("encoder", 6, .9), "失步"},
      {cause("encoder", 6, .97), "不单调"},
      {cause("encoder_refine", 6, .2), "目标转速"},
      {cause("cogging", 6, .44), "行程不足"},
      {cause("r", 7, .5, resistance(-.05, 0)), "正交电流"},
      {cause("r", 7, .5, resistance(.01, .4)), "目标电流"},
      {cause("r", 7, .5, resistance(.01, 0)), "两档电流差"},
      // 旧记录没有测阻参数，不能断言具体原因。
      {cause("r", 7, .5), "响应不足"},
      {cause("l", 7, .99), "电流摆幅"},
      {cause("encoder_refine", 7, .89), "滑行次数"}};
  QSet<QString> distinct;
  for (const auto& [actual, keyword] : causes) {
    require(actual.contains(keyword),
            "failure cause " + keyword + ": " + actual);
    distinct << actual;
  }
  require(distinct.size() == causes.size(),
          "failure causes must be distinguishable");
  require(cause("l", 6, .5) == causes[2].first, "inductance shaft lock");
  // 主机等待超时时固件仍在标定，没有失败码，改用主机侧错误。
  const auto waiting =
      save(temp, "waiting",
           {{"error", "cal_cogging: timed out"}, {"metrics", Row{}}},
           {{{"label", "cal_cogging"},
             {"state", "calibration"},
             {"fault", 0},
             {"cal_progress", .3},
             {"cal_failure", 0}}});
  require(calibrationQuality(
              {waiting})["runs"][0]["calibrations"]["cogging"]["cause"] ==
              "cal_cogging: timed out",
          "host timeout cause");
}

void checkRejected(const QTemporaryDir& temp) {
  const auto rejected = [](const QString& path, const QString& reason) {
    try {
      calibrationQuality({path});
    } catch (const std::exception& e) {
      return QString::fromUtf8(e.what()).contains(reason);
    }
    return false;
  };
  require(rejected(save(temp, "idle", {{"metrics", Row{}}},
                        {{{"label", "initial"}, {"state", "idle"}}}),
                   "No calibration recorded"),
          "record without calibration");
  // 目录写错时不能改读上级目录的结果。
  save(temp, "outer", {{"metrics", Row{}}}, {statusRow("r", 3, .5)});
  require(rejected(temp.filePath("outer/missing"), "missing/result.json"),
          "missing result directory");
  // 表节点缺失时幅值和重复性都会失真，必须拒绝。
  require(rejected(
              save(temp, "partial",
                   {{"metrics",
                     Row{{"cal_cogging", Row{{"cogging_scale_a", .1}}}}}},
                   {statusRow("cogging", 0, 1)},
                   {{{"label", "cal_cogging"}, {"index", 0}, {"decoded", .1}}}),
              "256 table nodes"),
          "partial table");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir temp;
    require(temp.isValid(), "temporary directory");
    checkQuality(temp);
    checkFailures(temp);
    checkRejected(temp);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
