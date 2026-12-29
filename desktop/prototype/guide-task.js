/** 模拟设备的参数台账（新值 → RAM → Flash → 重启核对）、标定状态与只读 PCB 触点排查指引页。 */
(() => {
  'use strict';

  const viewStates = new Map();

  /** 界面可编辑参数的名称、单位和取值范围；标定页与试转页共用，保存清单也用这里的名称。 */
  const PARAM_META = Object.freeze({
    bus_voltage_v: { label: '母线电压', unit: 'V', min: 6, max: 60 },
    current_limit_a: { label: '运行限流', unit: 'A', min: 0.2, max: 10 },
    trip_current_a: { label: '过流跳闸', unit: 'A', min: 0.5, max: 15 },
    pole_pairs: { label: '极对数', unit: '', min: 1, max: 30, integer: true },
    torque_constant_nm_per_a: { label: '力矩常数 Kt', unit: 'N·m/A', min: 0, max: 5 },
    current_bandwidth_hz: { label: '电流带宽', unit: 'Hz', min: 20, max: 2000 },
    iq_slew_a_s: { label: 'Iq 变化率', unit: 'A/s', min: 0, max: 500 },
    deadtime_comp_v: { label: '死区补偿', unit: 'V', min: 0, max: 2 },
    deadtime_blend_a: { label: '补偿过渡', unit: 'A', min: 0.01, max: 2 },
    resistance_feedforward_enabled: { label: '电阻前馈', unit: '', min: 0, max: 1, toggle: true },
    inductance_feedforward_enabled: { label: '电感前馈', unit: '', min: 0, max: 1, toggle: true },
    back_emf_feedforward_enabled: { label: '反电势前馈', unit: '', min: 0, max: 1, toggle: true },
    velocity_kp: { label: '速度 Kp', unit: 'N·m/(rev/s)', min: 0, max: 50 },
    velocity_ki: { label: '速度 Ki', unit: 'N·m/rev', min: 0, max: 50 },
    velocity_integral_limit_nm: { label: '积分限幅', unit: 'N·m', min: 0, max: 10 },
    cascade_position_kp: { label: '位置 Kp', unit: 's⁻¹', min: 0, max: 50 },
    position_kp: { label: '单环 Kp', unit: 'N·m/rev', min: 0, max: 50 },
    position_ki: { label: '单环 Ki', unit: 'N·m/(rev·s)', min: 0, max: 50 },
    position_kd: { label: '单环 Kd', unit: 'N·m/(rev/s)', min: 0, max: 10 },
    position_integral_limit_nm: { label: '单环积分上限', unit: 'N·m', min: 0, max: 10 },
    trajectory_velocity_turns_s: { label: '移动限速', unit: 'rev/s', min: 0, max: 100 },
    trajectory_accel_turns_s2: { label: '轨迹加速度', unit: 'rev/s²', min: 0, max: 500 },
    torque_limit_nm: { label: '力矩上限', unit: 'N·m', min: 0, max: 10 },
    velocity_limit_turns_s: { label: '超速保护', unit: 'rev/s', min: 0, max: 100 },
    calibration_voltage_v: { label: '校准电压上限', unit: 'V', min: 0, max: 60 },
    calibration_current_a: { label: '校准电流上限', unit: 'A', min: 0, max: 30 },
    calibration_resistance_target_a: { label: '测阻目标电流', unit: 'A', min: 0, max: 30 },
    calibration_resistance_max_beta_ratio: { label: '测阻正交电流比上限', unit: '', min: 0, max: 5 },
    calibration_settle_s: { label: '校准稳定等待', unit: 's', min: 0.01, max: 10 },
    calibration_speed_turns_s: { label: '校准扫转转速', unit: 'rev/s', min: 0.01, max: 10 }
  });

  // 一次标定会改动多个标量，保存清单按标定结果合并成一行。
  const CALIBRATION_OUTPUTS = [
    ['三相零偏', ['offset_a', 'offset_b', 'offset_c', 'current_zero_valid_mask']],
    ['相电阻和相电感', ['phase_resistance_ohm', 'phase_inductance_h']],
    ['换相偏置和编码器表', ['direction', 'electrical_offset_rad', 'commutation_calibrated',
      'encoder_correction_enabled', 'encoder_correction_scale_turns', 'encoder_correction']],
    ['摩擦和惯量', ['friction_positive_nm', 'friction_negative_nm', 'inertia_kg_m2']],
    ['齿槽补偿表', ['cogging_enabled', 'cogging_scale_a', 'cogging']]
  ];

  // 重跑一步对下游的影响：[步骤, 变成的状态, 原因]。重跑前的提示和重跑后的状态都取自这张表。
  const DOWNSTREAM = Object.freeze({
    zero: [
      ['rl', 'stale', '第 1 步电流校零重跑过，建议复测。'],
      ['deadtime', 'stale', '第 1 步电流校零重跑过，建议复测。'],
      ['identify', 'stale', '第 1 步电流校零重跑过，建议复测。']
    ],
    rl: [
      ['deadtime', 'stale', '第 2 步电阻电感重跑过，建议复测。'],
      ['identify', 'stale', '第 2 步电阻电感重跑过，建议复测。']
    ],
    deadtime: [['identify', 'stale', '第 3 步更新了死区补偿，建议复测 Kt。']],
    sweep: [
      ['encoder_refine', 'invalidated', '第 4 步重跑过，原来的高阶精修已被覆盖，要重做。'],
      ['cogging', 'invalidated', '第 4 步重跑过，旧齿槽表已停用，要重做。'],
      ['identify', 'stale', '第 4 步更新了换相偏置，建议复测 Kt 和摩擦。']
    ],
    encoder_refine: [['cogging', 'invalidated', '第 6 步更新了角度表，旧齿槽表已停用，要重做。']]
  });

  const WRITE_DELAY_MS = 400;

  function initialConfiguration() {
    // 标量名称和默认值对应 docs/config-format.md 与 AxisConfig，表节点按协议顺序存放。
    const gain = 3.3 / (4096 * .005 * 20);
    return {
      scalars: {
        pwm_hz: 20000, deadtime_ns: 200, deadline_margin_ns: 2000,
        sample_fraction: .9, min_duty: .15, pll_filter_hz: 350, angle_delay_us: 0,
        pole_pairs: 7, direction: 1, electrical_offset_rad: 0,
        phase_resistance_ohm: 0, phase_inductance_h: 0, current_bandwidth_hz: 200,
        torque_constant_nm_per_a: 0, current_limit_a: 2, trip_current_a: 3, bus_voltage_v: 12.4,
        outer_loop_mode: 1, cascade_position_kp: 0, velocity_kp: 0, velocity_ki: 0, velocity_integral_limit_nm: 0,
        position_kp: .8, position_ki: 0, position_kd: .05, position_integral_limit_nm: .2,
        torque_limit_nm: .15, velocity_limit_turns_s: 20, stop_ramp_a_s: 1,
        command_timeout_ms: 500, commutation_calibrated: 0,
        offset_a: 2048, offset_b: 2048, offset_c: 2048, gain_a: gain, gain_b: gain, gain_c: gain,
        current_zero_valid_mask: 0, calibration_voltage_v: .6, calibration_current_a: .5,
        calibration_speed_turns_s: .2, calibration_settle_s: .1, deadtime_comp_v: 0,
        deadtime_blend_a: .1, encoder_correction_enabled: 0, cogging_enabled: 0,
        encoder_correction_scale_turns: 0, cogging_scale_a: 0, can_node_id: 1,
        adc_min_counts: 1, adc_max_counts: 4094, calibration_resistance_max_beta_ratio: 0,
        calibration_resistance_target_a: 0, trajectory_velocity_turns_s: 12,
        trajectory_accel_turns_s2: 60, following_position_turns: 0, following_velocity_turns_s: 0,
        following_timeout_ms: 0, soft_min_turns: 0, soft_max_turns: 0, soft_velocity_turns_s: 0,
        iq_slew_a_s: 0, resistance_feedforward_enabled: 0, inductance_feedforward_enabled: 0,
        back_emf_feedforward_enabled: 0, inertia_kg_m2: 0, friction_positive_nm: 0,
        friction_negative_nm: 0, friction_blend_turns_s: .01,
        position_filter_hz: 0, trajectory_decel_turns_s2: 0
      },
      tables: { encoder_correction: Array(256).fill(0), cogging: Array(256).fill(0) }
    };
  }

  function emptyCalFlow() {
    return {
      states: { zero: 'idle', rl: 'idle', deadtime: 'idle', sweep: 'idle', identify: 'idle', encoder_refine: 'idle', cogging: 'idle' },
      reasons: {},
      encoder_refined: false,
      viscous_diag: 0
    };
  }

  const board = {};
  resetCalibrationDemo({ blocked: 'mid' }[urlParams.get('calDemo')] || urlParams.get('calDemo') || 'mid');
  if (urlParams.get('calFault') === 'motion') latchFault('calibration', 'motion');

  function calibrationFlowState() {
    return board.calFlow;
  }

  /** 换成一块指定标定进度的模拟板卡：fresh 从零、mid 差第 5 步、done 全部标完；三种都是 RAM 与 Flash 一致。 */
  function resetCalibrationDemo(mode) {
    Object.assign(board, {
      ram: initialConfiguration(), calFlow: emptyCalFlow(), snapshot: null,
      drafts: {}, write: '', verify: '', fault: null
    });
    if (mode !== 'fresh') {
      for (const kind of ['zero', 'r', 'l', 'encoder']) applyCalibration(kind);
      if (mode === 'done') for (const kind of ['deadtime', 'identify', 'encoder_refine', 'cogging']) applyCalibration(kind);
      else skipCalibrationStep('deadtime');
    }
    commitFlash();
  }

  /** 供曲线和阻抗演练直接给出一块参数齐全的板卡。 */
  function seedConfiguration(values) {
    resetCalibrationDemo('done');
    Object.assign(board.ram.scalars, values);
    commitFlash();
  }

  function commitFlash() {
    board.flash = structuredClone(board.ram);
    board.flashFlow = structuredClone(board.calFlow);
  }

  // ── 新值与 RAM ───────────────────────────────────────────────────────────

  /** 返回界面上应显示的值：有未写入的新值就用新值，否则用 RAM。 */
  function draftValue(key) {
    return Object.hasOwn(board.drafts, key) ? board.drafts[key] : board.ram.scalars[key];
  }

  function setDraft(key, value) {
    const meta = PARAM_META[key];
    let next = Math.min(meta.max, Math.max(meta.min, Number(value)));
    if (meta.integer) next = Math.round(next);
    if (next === board.ram.scalars[key]) delete board.drafts[key];
    else board.drafts[key] = next;
    if (board.write === 'done') board.write = '';
  }

  function dropDrafts() {
    board.drafts = {};
    board.write = '';
  }

  /** 把全部新值写入 RAM 并读回；读回未确认时新值保留，须先 rereadRam。 */
  function writeDrafts() {
    board.write = 'busy';
    window.render();
    setTimeout(() => {
      if (guideUI.takeDemoEvent('write-unsure')) board.write = 'unsure';
      else {
        Object.assign(board.ram.scalars, board.drafts);
        board.drafts = {};
        board.write = 'done';
      }
      window.render();
    }, WRITE_DELAY_MS);
  }

  /** 模拟“写了一半”：重新读取后只有第一项生效，其余仍是新值。返回 [已生效项数, 未生效项数]。 */
  function rereadRam() {
    const [first, ...rest] = Object.keys(board.drafts);
    board.ram.scalars[first] = board.drafts[first];
    delete board.drafts[first];
    board.write = '';
    return [1, rest.length];
  }

  /** 切换外环结构（1 串联，0 单环），立即写入 RAM。 */
  function setOuterLoop(mode) {
    board.ram.scalars.outer_loop_mode = mode;
  }

  // ── RAM 与 Flash ─────────────────────────────────────────────────────────

  /** 逐项列出 RAM 与 Flash 的差异；空数组表示断电不会丢东西。 */
  function pendingChanges() {
    const { ram, flash } = board;
    const differs = key => key in ram.tables
      ? ram.tables[key].some((v, i) => v !== flash.tables[key][i])
      : ram.scalars[key] !== flash.scalars[key];
    const grouped = new Set(CALIBRATION_OUTPUTS.flatMap(([, keys]) => keys));
    const shown = (key, value) => PARAM_META[key]?.toggle ? (value ? '开' : '关') : String(Number(value.toPrecision(4)));
    const lines = CALIBRATION_OUTPUTS.filter(([, keys]) => keys.some(differs)).map(([name]) => name);
    for (const key of Object.keys(ram.scalars)) {
      if (grouped.has(key) || !differs(key)) continue;
      if (key === 'outer_loop_mode') lines.push('外环结构：改为' + (ram.scalars[key] ? '串联' : '单环'));
      else lines.push(`${PARAM_META[key].label}：${shown(key, flash.scalars[key])} 改为 ${shown(key, ram.scalars[key])}`);
    }
    return lines;
  }

  /** 整份 RAM 写入 Flash 并留快照，之后等待断电重启核对。 */
  function saveConfiguration() {
    commitFlash();
    board.snapshot = structuredClone(board.flash);
    board.verify = 'wait';
  }

  /** 模拟板卡断电重启：RAM 从 Flash 重新装载，机械参考和故障锁存随之清空。 */
  function powerCycle() {
    board.ram = structuredClone(board.flash);
    board.calFlow = structuredClone(board.flashFlow);
    board.drafts = {};
    board.write = '';
    board.fault = null;
    window.ImpedanceGuide.state.referenceValid = false;
  }

  /** 保存后的核对进度：'' 无需核对，wait 等断电，off 已断开，ready 已重连可核对。 */
  function verifyStage() {
    return board.verify;
  }

  function setVerifyStage(stage) {
    board.verify = stage;
  }

  /** 只读比对重启后的 RAM 与保存快照，返回不一致的键。 */
  function verifyConfiguration() {
    const differences = Object.keys(board.snapshot.scalars).filter(key => board.snapshot.scalars[key] !== board.ram.scalars[key]);
    for (const [key, table] of Object.entries(board.snapshot.tables)) {
      if (table.some((value, i) => value !== board.ram.tables[key][i])) differences.push(key);
    }
    if (!differences.length) board.verify = '';
    return differences;
  }

  // ── 故障锁存 ─────────────────────────────────────────────────────────────

  /** 锁存一次故障。from 是当时的输出来源，code 取 trip（过流）、estop（急停）、motion（标定时轴移动）、read（读回发现）。 */
  function latchFault(from, code) {
    board.fault = { from, code };
  }

  function fault() {
    return board.fault;
  }

  function clearFault() {
    board.fault = null;
  }

  // ── 就绪判定与只读回执 ───────────────────────────────────────────────────

  /** 按当前演练 RAM 计算动作就绪缺项，路由到标定校准、标定参数或电机试转。 */
  function configurationBlockers(mode) {
    const p = board.ram.scalars;
    const result = [];
    const fallbackTitles = {
      'spin.bench': '电机试转 · 台架参数',
      'spin.outer': '电机试转 · 外环参数',
      'config.bench-params': '标定参数',
    };
    function requireValue(valid, code, id, reason) {
      if (!valid) {
        result.push({
          id, code, measureId: 'result',
          title: GuideLibrary.task(id)?.title || fallbackTitles[id] || id,
          reason
        });
      }
    }
    const calParams = 'config.bench-params';
    const closedLoop = ['current', 'position', 'impedance', 'identify', 'encoder_refine', 'cogging'].includes(mode);
    requireValue((p.current_zero_valid_mask & 3) === 3, 'current_zero', 'sense.zero', '标定第 1 步还没做：三相电流校零');
    requireValue(p.bus_voltage_v > 0, 'bus_voltage', 'spin.bench', '母线电压要大于 0');
    requireValue(p.current_limit_a > 0, 'current_limit', 'spin.bench', '运行限流要大于 0');
    requireValue(p.trip_current_a > p.current_limit_a, 'trip_current', 'spin.bench', '过流跳闸要高于运行限流');
    if (closedLoop || mode === 'commutation' || mode === 'encoder')
      requireValue(p.pole_pairs > 0, 'pole_pairs', 'spin.bench', '极对数要大于 0');
    if (closedLoop || mode === 'l' || mode === 'deadtime')
      requireValue(p.phase_resistance_ohm > 0, 'phase_resistance', 'cal.r', '标定第 2 步还没做：相电阻');
    if (closedLoop || mode === 'deadtime') {
      requireValue(p.phase_inductance_h > 0, 'phase_inductance', 'cal.l', '标定第 2 步还没做：相电感');
    }
    if (closedLoop) {
      requireValue(p.commutation_calibrated === 1, 'commutation', 'cal.commutation', '标定第 4 步还没做：换相');
    }
    if (mode === 'position' || mode === 'impedance' || mode === 'encoder_refine' || mode === 'cogging') {
      requireValue(p.torque_constant_nm_per_a > 0, 'torque_constant', 'cal.identify', '标定第 5 步还没做：力矩常数 Kt');
      requireValue(p.torque_limit_nm > 0, 'torque_limit', 'spin.outer', '力矩上限要大于 0');
      requireValue(p.velocity_limit_turns_s > 0, 'velocity_limit', 'spin.outer', '超速保护要大于 0');
      if (mode === 'position' || mode === 'encoder_refine' || mode === 'cogging') {
        requireValue(p.position_kp > 0 || p.velocity_kp > 0, 'velocity_kp', 'cal.identify', '标定第 5 步还没做：速度环增益');
      }
      if (mode === 'encoder_refine') {
        requireValue(p.pll_filter_hz > 0, 'pll_filter_hz', 'spin.bench', 'PLL 带宽要大于 0');
      }
    }
    if (mode !== 'current' && mode !== 'position' && mode !== 'impedance' && mode !== 'deadtime' && mode !== 'identify' && mode !== 'encoder_refine') {
      requireValue(p.calibration_current_a > 0, 'calibration_current', calParams, '校准电流上限要大于 0');
      requireValue(p.calibration_settle_s > 0, 'calibration_settle', calParams, '校准稳定等待要大于 0');
      if (mode !== 'cogging') requireValue(p.calibration_voltage_v > 0, 'calibration_voltage', calParams, '校准电压上限要大于 0');
      if (mode === 'commutation' || mode === 'encoder' || mode === 'cogging') {
        requireValue(p.calibration_speed_turns_s > 0, 'calibration_speed', calParams, '校准扫转转速要大于 0');
        if (mode === 'cogging')
          requireValue(p.calibration_speed_turns_s < p.velocity_limit_turns_s, 'calibration_speed', calParams, '校准扫转转速要低于超速保护');
      }
    }
    return result;
  }

  /** 返回一次演练板只读快照。 */
  function deviceReadback() {
    const { ram, fault: latched } = board;
    const ready = {};
    for (const action of ['current', 'position', 'impedance', 'tone', 'audio', 'r', 'l', 'deadtime', 'commutation', 'encoder', 'identify', 'encoder_refine', 'cogging']) {
      const checkMode = (action === 'tone' || action === 'audio') ? 'current' : action;
      const first = configurationBlockers(checkMode)[0];
      ready[action] = latched
        ? { ready: false, reason: 'axis_fault', description: '设备故障已锁存', id: 'link.identify', measureId: 'result' }
        : first
          ? { ready: false, reason: first.code, description: first.reason, id: first.id, measureId: first.measureId }
          : { ready: true, reason: 'ready' };
    }
    const valid = [1, 2, 4].map(bit => Number((ram.scalars.current_zero_valid_mask & bit) !== 0));
    const toneSupported = urlParams.get('toneCap') === '0' ? 0 : 1;
    const toneActive = Boolean(window.TonePage?.active?.());
    const impSupported = urlParams.get('impCap') === '0' ? 0 : 1;
    return {
      info: { board_uid: '002900343147501832373433', fw: 6, config_version: 7, tick_hz: 170000000, tone: toneSupported, can_impedance: impSupported, can_impedance_version: 1, serial_impedance: impSupported },
      status: {
        state: latched ? 'fault' : toneActive ? 'tone' : 'idle',
        pwm: toneActive ? 1 : 0, armed: toneActive ? 1 : 0, tone: toneActive ? 1 : 0,
        fault: latched ? 8 : 0, cal_failure: latched?.code === 'motion' ? 6 : 0,
        board_fault: 0, zero_active: 0, fresh: 1,
        raw_valid: [1, 1, 1], encoder_valid: 1, position_valid: 1,
        current_valid: valid, pwm_hz: ram.scalars.pwm_hz
      },
      ready,
      configuration: structuredClone(ram)
    };
  }

  function deviceState() {
    const connected = guideUI.isConnected();
    return {
      disconnected: !connected,
      linkFailed: guideUI.linkState() === 'lost',
      unknown: guideUI.isUnknown(),
      running: false,
      initialChecks: [],
      readback: connected ? deviceReadback() : null
    };
  }

  /** 将一次模拟标定结果写入演练 RAM，并执行防耦合失效/建议复测传播。 */
  function applyCalibration(kind, options = {}) {
    const { ram, calFlow: flow } = board;
    const p = ram.scalars;
    const finish = id => {
      flow.states[id] = 'done';
      delete flow.reasons[id];
      for (const [target, next, reason] of DOWNSTREAM[id] || []) {
        if (!['done', 'stale'].includes(flow.states[target])) continue;
        flow.states[target] = next;
        flow.reasons[target] = reason;
      }
    };
    switch (kind) {
      case 'zero':
        Object.assign(p, { offset_a: 2047.2, offset_b: 2050.6, offset_c: 2045.3, current_zero_valid_mask: 7 });
        finish('zero');
        break;
      case 'r':
        p.phase_resistance_ohm = 3.169;
        break;
      case 'l':
        p.phase_inductance_h = .000407;
        finish('rl');
        break;
      case 'deadtime':
        p.deadtime_comp_v = Math.min(.025, p.deadtime_ns * 1e-9 * p.pwm_hz * p.bus_voltage_v);
        p.deadtime_blend_a = .1;
        finish('deadtime');
        break;
      case 'commutation':
      case 'encoder':
        Object.assign(p, {
          direction: -1, electrical_offset_rad: -.1276, commutation_calibrated: 1,
          encoder_correction_enabled: Number(kind === 'encoder'), cogging_enabled: 0, cogging_scale_a: 0
        });
        if (kind === 'encoder') {
          p.encoder_correction_scale_turns = .0121;
          ram.tables.encoder_correction = ram.tables.encoder_correction.map((_, i) => {
            const a = 2 * Math.PI * i / 256;
            return Math.round(127 * (.82 * Math.sin(2 * a - .5) + .12 * Math.sin(a + .8) + .06 * Math.sin(4 * a + .2)));
          });
        }
        flow.encoder_refined = false;
        finish('sweep');
        break;
      case 'identify':
        Object.assign(p, {
          torque_constant_nm_per_a: .0362,
          friction_positive_nm: .00063,
          friction_negative_nm: .00061,
          inertia_kg_m2: .0000184
        });
        flow.viscous_diag = .0000264;
        if (options.applyLoopInit !== false) {
          Object.assign(p, {
            velocity_kp: .005, velocity_ki: .20, back_emf_feedforward_enabled: 1,
            cascade_position_kp: p.cascade_position_kp || 10
          });
        }
        finish('identify');
        break;
      case 'encoder_refine':
        // 简单模拟叠加 ≥ 5× 无源高阶精修谐波，保留原有方向与换相偏置，并停用旧齿槽补偿。
        p.encoder_correction_enabled = 1;
        p.encoder_correction_scale_turns = Math.max(p.encoder_correction_scale_turns || 0, .01225);
        ram.tables.encoder_correction = ram.tables.encoder_correction.map((v, i) => {
          const a = 2 * Math.PI * i / 256;
          const delta = Math.round(127 * (.045 * Math.sin(8 * a - 1.1) + .02 * Math.sin(6 * a + .4) + .018 * Math.sin(10 * a + 1.5)));
          return Math.max(-127, Math.min(127, v + delta));
        });
        p.cogging_enabled = 0;
        p.cogging_scale_a = 0;
        flow.encoder_refined = true;
        finish('encoder_refine');
        break;
      case 'cogging':
        p.cogging_scale_a = .042;
        ram.tables.cogging = ram.tables.cogging.map((_, i) => {
          const a = 2 * Math.PI * i / 256;
          return Math.round(32767 * (.78 * Math.sin(7 * a) + .22 * Math.sin(14 * a + .5)));
        });
        p.cogging_enabled = 1;
        finish('cogging');
        break;
    }
  }

  function skipCalibrationStep(id) {
    board.calFlow.states[id] = 'skipped';
  }

  function viewStateFor(id, measureId) {
    const key = id + '/' + measureId;
    if (!viewStates.has(key)) {
      viewStates.set(key, {
        overview: false,
        faceOverride: '',
        refOverview: false,
        refFaceOverride: '',
        referenceOpen: true
      });
    }
    return viewStates.get(key);
  }

  function esc(value) {
    return String(value ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
  }

  function measureName(task, measure) {
    return measure.title && measure.title !== 'result' ? measure.title : task.title;
  }

  function powerPoint(task, measure) {
    if (task.id !== 'power.first-dcbus') return null;
    const aliases = { 'vgs-supply': 'vgs', 'static-current': 'current' };
    return POWER_MEASURES[aliases[measure.id] || measure.id.replaceAll('-', '_')];
  }

  function parentTitle(task, measure) {
    if (task.id === 'power.first-dcbus') {
      if (measure.id.startsWith('vgs-low-') || measure.id.startsWith('vgs-high-')) return '首次供电 / 六路 Vgs 静态关断';
      return measure.unit === 'V' ? '首次供电 / 电源轨' : '首次供电';
    }
    if (task.measurements.length > 1) return task.title;
    return '硬件参考';
  }

  function boardPanel(point, viewState, isRef = false) {
    if (!point.roi) return '';
    const precise = point.kind === 'precise';
    const override = isRef ? viewState.refFaceOverride : viewState.faceOverride;
    const activeFace = override || point.face;
    const onTargetFace = activeFace === point.face;
    const showOverview = !onTargetFace || (isRef ? viewState.refOverview : viewState.overview);
    const activeFaceLabel = activeFace === 'back' ? '背面' : '正面';
    const targetFaceLabel = point.face === 'back' ? '背面' : '正面';
    const image = `<image href="../assets/hardware_guide/pcb-${activeFace}.png" width="2800" height="2800"/>`;
    const [x, y, width, height] = point.roi;
    const refFlag = isRef ? '1' : '0';
    const headerTitle = onTargetFace
      ? `${precise ? '工程触点' : '候选区域'} · ${esc(point.comp)}`
      : `${esc(point.comp)} · 测点位于${targetFaceLabel}`;
    const caption = onTargetFace
      ? `工程板图 · ${point.face === 'back' ? '背面（翻板视角）' : '正面'} · 尚未实板核对`
      : `当前测点位于${targetFaceLabel}，已切换查看${activeFaceLabel}整板`;
    return `<figure class="gt-board">
      <div class="gt-board-bar">
        <strong>${headerTitle}</strong>
        <div class="gt-board-actions">
          <div class="segmented" role="group" aria-label="板面视角">
            <button type="button" data-gt-face="front" data-gt-ref="${refFlag}" class="${activeFace === 'front' ? 'active' : ''}">正面</button>
            <button type="button" data-gt-face="back" data-gt-ref="${refFlag}" class="${activeFace === 'back' ? 'active' : ''}">背面</button>
          </div>
          <button type="button" data-gt-command="zoom" data-gt-ref="${refFlag}" ${onTargetFace ? '' : 'disabled'}>${showOverview ? '查看局部' : '查看整板'}</button>
        </div>
      </div>
      <div class="gt-board-views${showOverview ? ' gt-expanded' : ''}">
        ${showOverview ? '' : `<svg class="gt-board-detail" viewBox="${point.view.join(' ')}" role="img" aria-label="${esc(point.title)}局部，${precise ? '工程触点' : '候选区域'}">
          ${image}${renderBoardOverlay(point, false)}
        </svg>`}
        <div class="gt-board-overview"><span>整板位置 · ${activeFaceLabel}</span>
          <svg viewBox="0 0 2800 2800" role="img" aria-label="${esc(point.comp)} 在板卡${activeFaceLabel}的位置">
            ${image}${!onTargetFace ? '' : showOverview ? renderBoardOverlay(point, true) :
              `<rect x="${x}" y="${y}" width="${width}" height="${height}" ${precise ? '' : 'stroke-dasharray="3 2"'}/>`}
          </svg>
        </div>
      </div>
      <figcaption>${caption}</figcaption>
    </figure>`;
  }

  function referencePanel(task, viewState) {
    const point = task.id === 'fw.flash' ? SCENES.aux : task.id === 'sense.static' ? SCENES.sense : null;
    if (!point) return '';
    return `<details class="gt-reference" data-gt-reference ${viewState.referenceOpen ? 'open' : ''}>
      <summary>参考板图 · ${esc(point.title)}</summary>
      <p class="gt-meta">供排查接线与引脚参考。</p>
      ${boardPanel(point, viewState, true)}
      <dl class="gt-points"><dt>测量端</dt><dd>${esc(point.redDesc)}</dd>
        <dt>参考端</dt><dd>${esc(point.blackDesc)}</dd></dl>
    </details>`;
  }

  function render(id, measureId) {
    const task = GuideLibrary.task(id);
    if (!task?.measurements.length) return '<p>任务目录中没有这个测项。</p>';
    const measure = task.measurements.find(m => m.id === measureId) || task.measurements[0];
    const point = powerPoint(task, measure);
    const viewState = viewStateFor(id, measure.id);
    const multi = task.measurements.length > 1;
    const title = point?.title || measureName(task, measure);
    const details = measure.description || '';
    const selection = multi ? `<label class="gt-select"><span>测项</span>
      <select data-gt-select>${task.measurements.map(m => {
        const label = powerPoint(task, m)?.title || measureName(task, m);
        return `<option value="${esc(m.id)}" ${m.id === measure.id ? 'selected' : ''}>${esc(label)}</option>`;
      }).join('')}</select></label>` : '';
    const pointsHtml = point ? `<div class="gt-points">
      <div class="gt-point-item"><span class="gt-point-swatch"></span><div><strong>${point.roi || point.group ? '测量端' : '观察'}</strong><div>${esc(point.redDesc)}</div></div></div>
      <div class="gt-point-item"><span class="gt-point-swatch is-black"></span><div><strong>${point.roi || point.group ? '参考端' : '复核'}</strong><div>${esc(point.blackDesc)}</div></div></div>
    </div>` : '';
    return `<article class="gt-page" data-gt-task="${esc(id)}" data-gt-measure="${esc(measure.id)}">
      <header class="gt-head">
        <div class="gt-head-title"><div class="gt-meta">${esc(parentTitle(task, measure))}</div><h2>${esc(title)}</h2></div>
        ${selection}
      </header>
      <section class="gt-pane gt-method">
        <h3>${point?.roi ? 'PCB 触点定位与接线指引' : '排查条件与接线说明'}</h3>
        <div class="gt-group">
          ${task.setup ? `<p><strong>台架</strong>　${esc(task.setup)}</p>` : ''}
          ${details && details !== title ? `<p>${esc(details)}</p>` : ''}
          ${point ? boardPanel(point, viewState, false) : ''}
          ${pointsHtml}
          ${referencePanel(task, viewState)}
        </div>
        <footer class="gt-task-foot"><span>${esc(task.title)}</span><code class="gt-id">${esc(id)} / ${esc(measure.id)}</code></footer>
      </section>
    </article>`;
  }

  document.addEventListener('change', e => {
    const root = e.target.closest('[data-gt-task]');
    if (!root) return;
    if (e.target.hasAttribute('data-gt-select')) guideUI.openTask(root.dataset.gtTask, e.target.value);
  });
  document.addEventListener('toggle', e => {
    if (!e.target.hasAttribute('data-gt-reference') || !e.target.isConnected) return;
    const root = e.target.closest('[data-gt-task]');
    viewStateFor(root.dataset.gtTask, root.dataset.gtMeasure).referenceOpen = e.target.open;
  }, true);
  document.addEventListener('click', e => {
    const faceBtn = e.target.closest('[data-gt-face]');
    if (faceBtn) {
      const root = faceBtn.closest('[data-gt-task]');
      const vs = viewStateFor(root.dataset.gtTask, root.dataset.gtMeasure);
      const isRef = faceBtn.dataset.gtRef === '1';
      if (isRef) {
        vs.refFaceOverride = faceBtn.dataset.gtFace;
        vs.referenceOpen = true;
      } else {
        vs.faceOverride = faceBtn.dataset.gtFace;
      }
      window.render();
      return;
    }
    const button = e.target.closest('[data-gt-command]');
    if (!button || button.disabled) return;
    const root = button.closest('[data-gt-task]');
    const command = button.dataset.gtCommand;
    if (command === 'zoom') {
      const vs = viewStateFor(root.dataset.gtTask, root.dataset.gtMeasure);
      if (button.dataset.gtRef === '1') {
        vs.refOverview = !vs.refOverview;
        vs.referenceOpen = true;
      } else {
        vs.overview = !vs.overview;
      }
      window.render();
    }
  });

  /** 暴露模拟设备状态接口及只读 PCB 触点排查指引渲染器。 */
  window.GuideTask = {
    render,
    PARAM_META, DOWNSTREAM,
    ram: () => board.ram.scalars,
    draftValue, setDraft, dropDrafts, writeDrafts, rereadRam, setOuterLoop,
    dirtyKeys: () => Object.keys(board.drafts),
    writeState: () => board.write,
    pendingChanges, saveConfiguration, powerCycle, verifyStage, setVerifyStage, verifyConfiguration,
    latchFault, fault, clearFault,
    deviceState,
    configurationBlockers,
    applyCalibration,
    skipCalibrationStep,
    resetCalibrationDemo,
    seedConfiguration,
    calibrationFlowState
  };
})();
