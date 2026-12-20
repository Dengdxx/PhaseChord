/** 模拟设备 RAM/标定状态存储与纯只读 PCB 触点排查指引页。 */
(() => {
  'use strict';

  const sessions = new Map();
  const viewStates = new Map();

  function initialConfiguration(scenario) {
    // 标量名称和默认值对应 docs/config-format.md 与 AxisConfig，表节点按协议顺序存放。
    const gain = 3.3 / (4096 * .005 * 20);
    const config = {
      scalars: {
        pwm_hz: 20000, deadtime_ns: 200, deadline_margin_ns: 2000,
        sample_fraction: .9, min_duty: .15, pll_filter_hz: 400, angle_delay_us: 0,
        pole_pairs: 0, direction: 1, electrical_offset_rad: 0,
        phase_resistance_ohm: 0, phase_inductance_h: 0, current_bandwidth_hz: 200,
        torque_constant_nm_per_a: 0, current_limit_a: 0, trip_current_a: 0, bus_voltage_v: 0,
        position_kp: 0, position_ki: 0, position_kd: 0, position_integral_limit_nm: 0,
        torque_limit_nm: 0, velocity_limit_turns_s: 0, stop_ramp_a_s: 1,
        command_timeout_ms: 500, commutation_calibrated: 0,
        offset_a: 2048, offset_b: 2048, offset_c: 2048, gain_a: gain, gain_b: gain, gain_c: gain,
        current_zero_valid_mask: 0, calibration_voltage_v: 0, calibration_current_a: 0,
        calibration_speed_turns_s: .1, calibration_settle_s: .2, deadtime_comp_v: 0,
        deadtime_blend_a: .1, encoder_correction_enabled: 0, cogging_enabled: 0,
        encoder_correction_scale_turns: 0, cogging_scale_a: 0, can_node_id: 1,
        adc_min_counts: 1, adc_max_counts: 4094, calibration_resistance_max_beta_ratio: 0,
        calibration_resistance_target_a: 0, trajectory_velocity_turns_s: 0,
        trajectory_accel_turns_s2: 0, following_position_turns: 0, following_velocity_turns_s: 0,
        following_timeout_ms: 0, soft_min_turns: 0, soft_max_turns: 0, soft_velocity_turns_s: 0,
        iq_slew_a_s: 0, resistance_feedforward_enabled: 0, inductance_feedforward_enabled: 0,
        back_emf_feedforward_enabled: 0, inertia_kg_m2: 0, friction_positive_nm: 0,
        friction_negative_nm: 0, friction_blend_turns_s: .01,
        position_filter_hz: 0, trajectory_decel_turns_s2: 0
      },
      tables: { encoder_correction: Array(256).fill(0), cogging: Array(256).fill(0) }
    };
    for (const [key, , , value] of BENCH_PARAMS) config.scalars[key] = Number(value);
    Object.assign(config.scalars, {
      phase_resistance_ohm: .8, phase_inductance_h: .001, commutation_calibrated: 1,
      current_zero_valid_mask: 7, torque_constant_nm_per_a: .1, torque_limit_nm: .1,
      velocity_limit_turns_s: .5, position_kp: 1
    });
    if (scenario === 'swap') Object.assign(config.scalars, {
      phase_resistance_ohm: 0, phase_inductance_h: 0, commutation_calibrated: 0, current_zero_valid_mask: 0
    });
    return config;
  }

  function emptyCalFlow() {
    return {
      states: { zero: 'idle', rl: 'idle', deadtime: 'idle', sweep: 'idle', identify: 'idle', encoder_refine: 'idle', cogging: 'idle' },
      reasons: {},
      encoder_refined: false,
      viscous_diag: 0
    };
  }

  function syncCalFlowFromRam(model) {
    if (model.calFlow) return model.calFlow;
    const p = model.ram.scalars;
    const flow = emptyCalFlow();
    if ((p.current_zero_valid_mask & 7) === 7) flow.states.zero = 'done';
    if (p.phase_resistance_ohm > 0 && p.phase_inductance_h > 0) flow.states.rl = 'done';
    if (p.commutation_calibrated === 1) flow.states.sweep = 'done';
    if (p.torque_constant_nm_per_a > 0 && p.inertia_kg_m2 > 0) flow.states.identify = 'done';
    if (p.cogging_enabled === 1) flow.states.cogging = 'done';
    model.calFlow = flow;
    return flow;
  }

  function session() {
    const key = guideUI.sessionKey();
    if (!sessions.has(key)) {
      const model = {
        ram: initialConfiguration(key), flash: null, snapshot: null, verified: false,
        motionFault: guideUI.linkMode() === 'demo' && urlParams.get('calFault') === 'motion',
        calFlow: null
      };
      syncCalFlowFromRam(model);
      sessions.set(key, model);
    }
    return sessions.get(key);
  }

  function calibrationFlowState() {
    return syncCalFlowFromRam(session());
  }

  function resetCalibrationDemo(mode) {
    const model = session();
    const p = model.ram.scalars;
    model.motionFault = false;
    model.verified = false;
    model.flash = null;
    model.snapshot = null;
    model.calFlow = emptyCalFlow();
    model.ram.tables.encoder_correction = Array(256).fill(0);
    model.ram.tables.cogging = Array(256).fill(0);
    Object.assign(p, {
      pole_pairs: 7, bus_voltage_v: 12.4, current_limit_a: 2, trip_current_a: 3,
      torque_limit_nm: 0.15, velocity_limit_turns_s: 20, pll_filter_hz: 350,
      calibration_voltage_v: 0.6, calibration_current_a: 0.5,
      calibration_settle_s: 0.1, calibration_speed_turns_s: 0.2,
      current_zero_valid_mask: 0, phase_resistance_ohm: 0, phase_inductance_h: 0,
      deadtime_comp_v: 0, deadtime_blend_a: 0.1,
      commutation_calibrated: 0, direction: 1, electrical_offset_rad: 0,
      encoder_correction_enabled: 0, encoder_correction_scale_turns: 0,
      torque_constant_nm_per_a: 0, friction_positive_nm: 0, friction_negative_nm: 0,
      inertia_kg_m2: 0, velocity_kp: 0, velocity_ki: 0, position_kp: 0,
      back_emf_feedforward_enabled: 0, cogging_enabled: 0, cogging_scale_a: 0
    });
    if (mode === 'mid' || mode === 'blocked') {
      applyCalibration('zero');
      applyCalibration('r');
      applyCalibration('l');
      skipCalibrationStep('deadtime');
      applyCalibration('encoder');
    } else if (mode === 'done') {
      applyCalibration('zero');
      applyCalibration('r');
      applyCalibration('l');
      applyCalibration('deadtime');
      applyCalibration('encoder');
      applyCalibration('identify', { applyLoopInit: true });
      applyCalibration('encoder_refine');
      applyCalibration('cogging');
      model.snapshot = structuredClone(model.ram);
      model.flash = JSON.stringify(model.ram);
    }
    return model;
  }

  /** 按当前演练 RAM 计算动作就绪缺项，路由到标定校准、标定参数或电机试转。 */
  function configurationBlockers(mode) {
    const p = session().ram.scalars;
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
    requireValue((p.current_zero_valid_mask & 3) === 3, 'current_zero', 'sense.zero', '步骤 1 三相电流校零未完成');
    requireValue(p.bus_voltage_v > 0, 'bus_voltage', 'spin.bench', 'RAM 母线电压须大于零');
    requireValue(p.current_limit_a > 0, 'current_limit', 'spin.bench', 'RAM 电流上限须大于零');
    requireValue(p.trip_current_a > p.current_limit_a, 'trip_current', 'spin.bench', 'RAM 过流阈值须高于电流上限');
    if (closedLoop || mode === 'commutation' || mode === 'encoder')
      requireValue(p.pole_pairs > 0, 'pole_pairs', 'spin.bench', 'RAM 极对数须大于零');
    if (closedLoop || mode === 'l' || mode === 'deadtime')
      requireValue(p.phase_resistance_ohm > 0, 'phase_resistance', 'cal.r', '步骤 2 相电阻尚未标定');
    if (closedLoop || mode === 'deadtime') {
      requireValue(p.phase_inductance_h > 0, 'phase_inductance', 'cal.l', '步骤 2 相电感尚未标定');
    }
    if (closedLoop) {
      requireValue(p.commutation_calibrated === 1, 'commutation', 'cal.commutation', '步骤 4 换相标定未完成');
    }
    if (mode === 'position' || mode === 'impedance' || mode === 'encoder_refine' || mode === 'cogging') {
      requireValue(p.torque_constant_nm_per_a > 0, 'torque_constant', 'cal.identify', '步骤 5 力矩常数 Kt > 0 未辨识');
      requireValue(p.torque_limit_nm > 0, 'torque_limit', 'spin.outer', 'RAM 力矩上限须大于零');
      requireValue(p.velocity_limit_turns_s > 0, 'velocity_limit', 'spin.outer', 'RAM 速度上限须大于零');
      if (mode === 'position' || mode === 'encoder_refine' || mode === 'cogging') {
        requireValue(p.position_kp > 0 || p.velocity_kp > 0, 'velocity_kp', 'cal.identify', '步骤 5 速度环增益未就绪');
      }
      if (mode === 'encoder_refine') {
        requireValue(p.pll_filter_hz > 0, 'pll_filter_hz', 'spin.bench', 'PLL 带宽须大于零');
      }
    }
    if (mode !== 'current' && mode !== 'position' && mode !== 'impedance' && mode !== 'deadtime' && mode !== 'identify' && mode !== 'encoder_refine') {
      requireValue(p.calibration_current_a > 0, 'calibration_current', calParams, '校准电流上限须大于零');
      requireValue(p.calibration_settle_s > 0, 'calibration_settle', calParams, '校准稳定时间须大于零');
      if (mode !== 'cogging') requireValue(p.calibration_voltage_v > 0, 'calibration_voltage', calParams, '校准电压须大于零');
      if (mode === 'commutation' || mode === 'encoder' || mode === 'cogging') {
        requireValue(p.calibration_speed_turns_s > 0, 'calibration_speed', calParams, '校准扫转速度须大于零');
        if (mode === 'cogging')
          requireValue(p.calibration_speed_turns_s < p.velocity_limit_turns_s, 'calibration_speed', calParams, '校准扫转速度须低于速度上限');
      }
    }
    return result;
  }

  /** 返回一次演练板只读快照。 */
  function deviceReadback() {
    const ram = session().ram;
    const ready = {};
    for (const action of ['current', 'position', 'impedance', 'tone', 'audio', 'r', 'l', 'deadtime', 'commutation', 'encoder', 'identify', 'encoder_refine', 'cogging']) {
      const checkMode = (action === 'tone' || action === 'audio') ? 'current' : action;
      const first = configurationBlockers(checkMode)[0];
      ready[action] = session().motionFault
        ? { ready: false, reason: 'axis_fault', description: '设备故障已锁存', id: 'link.identify', measureId: 'result' }
        : first
          ? { ready: false, reason: first.code, description: first.reason, id: first.id, measureId: first.measureId }
          : { ready: true, reason: 'ready' };
    }
    const valid = [1, 2, 4].map(bit => Number((ram.scalars.current_zero_valid_mask & bit) !== 0));
    const toneSupported = urlParams.get('toneCap') === '0' ? 0 : 1;
    const toneActive = Boolean(window.TonePage?.active?.());
    const toneIdle = !session().motionFault && Boolean(window.TonePage?.idlePlaying?.());
    const impSupported = urlParams.get('impCap') === '0' ? 0 : 1;
    return {
      info: { board_uid: '002900343147501832373433', fw: 6, config_version: 7, tick_hz: 170000000, tone: toneSupported, can_impedance: impSupported, can_impedance_version: 1, serial_impedance: impSupported },
      status: {
        state: session().motionFault ? 'fault' : toneIdle ? 'tone' : 'idle',
        pwm: toneIdle ? 1 : 0, armed: toneIdle ? 1 : 0, tone: toneActive ? 1 : 0,
        fault: session().motionFault ? 8 : 0, cal_failure: session().motionFault ? 6 : 0,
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
      linkFailed: false,
      unknown: guideUI.isUnknown(),
      running: false,
      initialChecks: [],
      readback: connected ? deviceReadback() : null
    };
  }

  function refreshDevice() {
    return deviceState();
  }

  function updateCalibrationParams(values) {
    const scalars = session().ram.scalars;
    for (const [key, value] of Object.entries(values || {})) {
      if (Object.hasOwn(scalars, key) && Number.isFinite(Number(value))) {
        scalars[key] = Number(value);
      }
    }
    session().verified = false;
    return scalars;
  }

  /** 返回当前演练配置规模，以及最近快照的重启核对状态。 */
  function configurationSummary() {
    const model = session();
    const arrays = Object.values(model.ram.tables);
    return {
      count: Object.keys(model.ram.scalars).length,
      tableCount: arrays.length,
      tableSize: arrays[0].length,
      savedCount: model.snapshot && Object.keys(model.snapshot.scalars).length,
      saved: model.flash === JSON.stringify(model.ram),
      verified: model.verified
    };
  }

  /** 将一次模拟标定结果写入演练 RAM，并执行防耦合失效/建议复测传播。 */
  function applyCalibration(kind, options = {}) {
    const model = session();
    const { ram } = model;
    const p = ram.scalars;
    const flow = syncCalFlowFromRam(model);
    const invalidated = [];
    const staled = [];
    const markStale = (id, msg) => {
      if (flow.states[id] === 'done') {
        flow.states[id] = 'stale';
        flow.reasons[id] = msg;
        staled.push(id);
      }
    };
    const markInvalid = (id, msg) => {
      if (flow.states[id] === 'done' || flow.states[id] === 'stale') {
        flow.states[id] = 'invalidated';
        flow.reasons[id] = msg;
        invalidated.push(id);
      }
    };
    switch (kind) {
      case 'zero':
        Object.assign(p, { offset_a: 2047.2, offset_b: 2050.6, offset_c: 2045.3, current_zero_valid_mask: 7 });
        flow.states.zero = 'done';
        delete flow.reasons.zero;
        markStale('rl', '上游步骤 1（电流校零）已重跑，建议复测');
        markStale('deadtime', '上游步骤 1（电流校零）已重跑，建议复测');
        markStale('identify', '上游步骤 1（电流校零）已重跑，建议复测');
        break;
      case 'r':
        p.phase_resistance_ohm = 3.169;
        break;
      case 'l':
        p.phase_inductance_h = .000407;
        flow.states.rl = 'done';
        delete flow.reasons.rl;
        markStale('deadtime', '上游步骤 2（R/L）已重跑，建议复测');
        markStale('identify', '上游步骤 2（R/L）已重跑，建议复测');
        break;
      case 'deadtime':
        p.deadtime_comp_v = Math.min(.025, p.deadtime_ns * 1e-9 * p.pwm_hz * p.bus_voltage_v);
        p.deadtime_blend_a = .1;
        flow.states.deadtime = 'done';
        delete flow.reasons.deadtime;
        markStale('identify', '死区补偿已更新，建议复核 Kt 拟合');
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
        flow.states.sweep = 'done';
        delete flow.reasons.sweep;
        markInvalid('encoder_refine', '步骤 4 已重跑，原高阶精修结果已被覆盖');
        markInvalid('cogging', '步骤 4 已重跑，旧齿槽表已强制停用');
        markStale('identify', '换相偏置已更新，建议复测 Kt 与摩擦');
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
            velocity_kp: .005, velocity_ki: .20, position_kp: 4,
            back_emf_feedforward_enabled: 1
          });
        }
        flow.states.identify = 'done';
        delete flow.reasons.identify;
        break;
      case 'encoder_refine':
        // 简单模拟叠加 5×–16× 无源高阶谐波，保留原有方向与换相偏置，并停用旧齿槽补偿。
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
        flow.states.encoder_refine = 'done';
        delete flow.reasons.encoder_refine;
        markInvalid('cogging', '步骤 6 更新了机械坐标表，旧齿槽表已强制停用');
        break;
      case 'cogging':
        p.cogging_scale_a = .042;
        ram.tables.cogging = ram.tables.cogging.map((_, i) => {
          const a = 2 * Math.PI * i / 256;
          return Math.round(32767 * (.78 * Math.sin(7 * a) + .22 * Math.sin(14 * a + .5)));
        });
        p.cogging_enabled = 1;
        flow.states.cogging = 'done';
        delete flow.reasons.cogging;
        break;
      default: return { invalidated, staled };
    }
    model.verified = false;
    return { invalidated, staled };
  }

  function skipCalibrationStep(id) {
    if (id !== 'deadtime') return false;
    const flow = syncCalFlowFromRam(session());
    flow.states.deadtime = 'skipped';
    flow.reasons.deadtime = '已跳过（沿用当前 deadtime_comp_v）';
    return true;
  }

  /** 将当前演练完整配置保存为独立快照；未连接或输出未知时返回 null。 */
  function saveConfiguration() {
    if (!guideUI.isConnected() || guideUI.isUnknown()) return null;
    const model = session();
    model.snapshot = structuredClone(model.ram);
    model.flash = JSON.stringify(model.ram);
    model.verified = false;
    return configurationSummary();
  }

  /** 模拟重启并核对全量读回；无快照或动作受阻时返回 null。 */
  function verifyConfiguration({ simulateDifference = false } = {}) {
    const model = session();
    if (!guideUI.isConnected() || guideUI.isUnknown() || !model.snapshot) return null;
    model.ram = JSON.parse(model.flash);
    if (simulateDifference) model.ram.tables.encoder_correction[0] += 1;
    const differences = [];
    for (const [key, value] of Object.entries(model.snapshot.scalars)) {
      if (value !== model.ram.scalars[key]) differences.push(key);
    }
    for (const [key, savedTable] of Object.entries(model.snapshot.tables)) {
      const readTable = model.ram.tables[key];
      if (readTable.length !== savedTable.length) differences.push(key + '.length');
      savedTable.forEach((value, index) => {
        if (value !== readTable[index]) differences.push(`${key}[${index}]`);
      });
    }
    model.verified = differences.length === 0;
    return { ...configurationSummary(), matches: model.verified, differences };
  }

  function viewStateFor(id, measureId) {
    const key = id + '/' + measureId;
    if (!viewStates.has(key)) {
      viewStates.set(key, {
        overview: false,
        faceOverride: '',
        refOverview: false,
        refFaceOverride: '',
        referenceOpen: false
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
    return '故障排查 / 硬件参考';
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
        <button type="button" data-gt-command="back">← 返回</button>
        <div class="gt-head-title"><div class="gt-meta">${esc(parentTitle(task, measure))}</div><h1>${esc(title)}</h1></div>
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
    if (command === 'back') return guideUI.back();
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
    deviceState,
    refreshDevice,
    deviceReadback,
    configurationBlockers,
    configurationSummary,
    applyCalibration,
    skipCalibrationStep,
    resetCalibrationDemo,
    calibrationFlowState,
    updateCalibrationParams,
    saveConfiguration,
    verifyConfiguration,
    clearCalibrationFault() { session().motionFault = false; }
  };
})();
