# 测试任务、会话与证据格式

GUI 与目录型 CLI 共用[任务目录](../desktop/assets/hardware_guide/tasks.json)、[目录加载器](../desktop/src/hardware_guide/guide_catalog.hpp)和[会话接口](../desktop/src/hardware_guide/guide_session.hpp)。执行动作仍使用既有单项执行器，不把任务依赖图当作自动连续运行脚本。[操作与安全边界](hardware-validation.md)

## 目录与测量场景

定位素材保留 `guide.json` 的 schema 2 与 `components.json` 的 schema 1；任务文档独立使用 schema 1。现有四个场景与八个工程接触点不改名。任务和场景各有稳定 ID，发布后的记录、脚本和关联依赖使用这些 ID，不使用中文标题或列表序号作身份。

| 字段 | 契约 |
| --- | --- |
| `pcb` | 板卡、PCB、原理图名称和 UUID，须与组件映射一致 |
| `scope` | `bringup`、`acceptance` 或 `algorithm`，分别为单板、板型和算法范围 |
| `kind` | `passive`、`controlled` 或 `manual-hazard`；人工高风险任务不能携带软件动作 |
| `legacy` | 兼容的旧阶段标识，不能决定首次上板顺序 |
| `requires`、`requires_any` | 前者每项都须有有效通过证据；后者非空时至少一项通过，如换相或编码器基础校准。引用须存在且无环 |
| `bench` | 供电、相线、机械、仪器、参考端和限制，以及需要人工执行的 CLI 步骤 |
| `prepare` | `manual` 人工声明、`device` 软件读回、`approval` 批准依据三栏；不得互相替代 |
| `measurements` | 稳定测项 ID、场景 ID、单位、判据、定位要求和相关叶任务 |
| `action` | 单项 `trial`、固定参数/校准种类及最大执行时间；无软件动作时为空 |
| `criteria` | 每项的来源、批准键、范围/采样/事件/附件及安全结束要求 |
| `binding_keys`、`parameter_keys` | 影响证据适用性的身份、工况和参数，不按所有变更清空全部历史 |
| `on_failure` | 停机、状态未知和重测处理，不自动清故障或重发 |

一个任务可以引用多相、多轮、不同板面和参考端的测项。R/L 外部对照、四类故障关断时序和正反速度等分别关联实际叶任务及其 attempt；不能用一次软件动作把全部外测判通过。

场景引用元件、引脚、`pad_id`、PCB/原理图网络和实体。精确落点只来自映射中的工程接触点及投影，不能用焊盘中心兜底。新增供电候选缺少接触点时只允许区域定位；缺失的栅极网络不得猜成 PCB 匿名网。实物核对与工程数据自洽是两件事，软件测试不能将素材标为实物已核对。

## 上下文与批准依据

`Context` 包含 `simulation`、人工 `board_id`、设备 `uid`、`pcb_revision`、`firmware`、`assembly`、`supply`、`mechanical`、`parameters` 和 `approvals`。尚未识别 UID 时先登记人工板卡标识，随后关联设备身份；固件协议号不代替构建提交与类型。

批准配置使用[空示例](../desktop/assets/hardware_guide/approval.example.json)。每个键至少包含明确的 `approved`、`source`、`version` 和 `evidence` 引用；数值界限及采样要求来自维护者确认的依据，不由标称值生成。示例故意全部未批准，不可直接用于实板准入。

基础上板和电机校准保留完整台架快照，但不会仅因锁轴、松轴或保存前关桥的准备切换就丢弃基础能力证据；实际板卡、装配、固件、供电配置和相关参数变化仍按各任务绑定复验。板型和算法性能证据继续绑定测量时的机械工况，不能移用到另一夹具或负载。

软件检查配置与记录的适用性，不鉴定操作者身份或证明接线、电源与仪器实际安全。普通准备勾选不能创建批准；直接 CLI 的专家声明也不能替代目录型准入。更换板卡/PCB、固件、电机或编码器装配、相线、供电、机械工况及相关参数后，重新核对受影响的证据。[供电准入](hardware-validation.md#首次供电测量)

同一会话须串行维护，不能由 GUI、CLI 或多个进程同时写入。真实串口也须独占。设备读回由调用方在新的可信连接上取得，不能把缓存或迟到应答当成当前关桥证明。

## 追加式会话

```text
SESSION_DIR/
  session.json
  TASK_ID/
    000001/
      execution.json
      evidence.json
      run/
        execution.json
        result.json
        status.csv
        trace.csv
        tables.csv
        can.csv
    000002/
      …
```

`Session.startAttempt` 先持久化会话和开始计划；执行器使用该 attempt 下尚不存在的 `run/`。没有软件动作的测项只记录人工证据。CSV 有数据才生成，不能凭文件缺失补造样本。

独立保存完成后仍待人工重启复验。GUI 的 **重启后全量读回并核对** 或 `task verify-save --session SESSION_DIR --attempt config.save/000001 --port COM5 --confirm-reboot` 只读并比较完整配置，追加 `save-verification-*.json`；不改旧 result，不自动重启、保存或运动。匹配与实际差异分别为通过/失败，通信或身份核对不足保持待补/阻塞，后台不直接写 UI 持有的 Session。

每次重测新建 attempt，测项可独立重测；最近失败不能被较早成功隐藏。旧自动结果不被人工补证改写，终态不能重复覆盖。中断时只有开始而无终态的受控 attempt 视为状态未知，保留原始文件再恢复。

## 证据与判定

每条证据保留任务/测项/attempt、UTC、来源、上下文快照、仪器/探头、测点/参考、读数和单位、判据来源/版本、附件、实际采样间隔/丢样/事件覆盖、停机状态及相关 attempt。附件须是可读取文件；目录本身不算附件。

| `source` | 可证明的来源 |
| --- | --- |
| `simulation` | 演练或模型，不满足实板依赖或验收 |
| `manual-hardware` | 操作者输入的实测；独立外测须登记仪器、探头、测点和参考端 |
| `device` | 板卡软件读回、执行结果或录波，不代替独立仪表测量 |
| `imported` | 保留 `original_source` 和 `provenance`，不因导入变成实测 |

自动判据须关联实际执行终态和原始 `result.json`；手填 `pass` 不是软件验证。板源文件分析不强求外部探头，但也不能升级为独立保护时序或峰值验收。

缺阈值、读数、附件、适用身份或足够分辨率时为待补证据。实际已观察越限为失败；未观察到短时峰值不能判合格。`resolution_limited=false` 仍须核对真实样点间隔、丢样和事件首末覆盖。执行成功、自动检查通过、单板模式基本运行与板型实测通过分别处理。[采样与录波口径](protocol.md#实时录波)

会话状态包括待准备、阻塞、执行中、待补证据、通过、失败、安全取消、中止和状态未知，并分别返回动作许可、阻塞原因和待补项。安全取消不等于输出未知；通信失步、停机未确认或受控中断时禁止新动作。恢复只核对新连接上的身份、参数和关桥，再由操作者选择继续，旧未知执行不会变成通过。

## 基线与候选

比较卡用 `comparison_pair`、允许的 `comparison_tasks` 和 `comparison_parameter_keys` 关联两个不同 attempt。批准依据也须明确本次研究变量；实际参数差异只允许落在目录和批准共同允许的集合中。

保留基线和候选原记录，计算已采集参数的完整差异。缺必需参数、其他变量变化、来源或工况不同均标为待补/混杂，不宣称未采集的配置也相同。同固件的参数 A/B 可以形成合格比较；跨固件仍可离线显示差值，但须分别取得相应回归和适用证据。比较不会自动决定候选更好、应用参数或保存 Flash。[对照与机械辨识](developer-workflow.md#单项动作与对照边界)

## 兼容结果

`result.json` 及旧 CSV 的字段、检查名、标签和退出码保持兼容；`pending` 退出码仍为 0，表示没有失败项而非实板通过。旧 CLI 批次和既有校准/阶跃入口保留原适配语义，新目录型入口和 GUI 使用严格单项执行边界。没有新身份、判据或外测元数据的历史记录仍能回看和分析，但不能自动升级为新目录通过证据。
