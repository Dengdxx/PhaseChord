(() => {
  'use strict';

  const sessions = new Map();
  const outcomes = { passed: '演练通过', failed: '失败', pending: '待补' };
  const positionParameters = [
    ['torque_constant_nm_per_a', '力矩常数', 'N·m/A'],
    ['torque_limit_nm', '力矩上限', 'N·m'],
    ['velocity_limit_turns_s', '速度上限', 'rev/s'],
    ['position_kp', '位置比例增益', 'N·m/rev']
  ];
  const settings = {
    'iq-step': [['amps', '目标电流', 'A']],
    'position-move': [['move_turns', '目标位移', 'rev']],
    'velocity': [['speed_turns_s', '目标速度', 'rev/s']],
    'torque-ff': [['torque_ff_nm', '施加力矩', 'N·m']],
    'saturation': [['saturation_a', '限压试验电流', 'A']],
    'pwm': [['duty_a', 'A 相占空比', '0–1'], ['duty_b', 'B 相占空比', '0–1'], ['duty_c', 'C 相占空比', '0–1'], ['pwm_duration_ms', '持续时间', 'ms']],
    'fault': [['injection_duration_ms', '注入时长', 'ms']]
  };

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
        friction_negative_nm: 0, friction_blend_turns_s: .01
      },
      tables: { encoder_correction: Array(256).fill(0), cogging: Array(256).fill(0) }
    };
    // 各演练工况预载同一组示例参数，板卡与装配的证据由日常入口按工况分别核对。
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

  function session() {
    const key = guideUI.sessionKey();
    if (!sessions.has(key)) sessions.set(key, {
      drafts: new Map(), ram: initialConfiguration(key), flash: null, snapshot: null, verified: false,
      motionFault: guideUI.linkMode() === 'demo' && urlParams.get('calFault') === 'motion'
    });
    return sessions.get(key);
  }

  function lockReason() {
    if (guideUI.isUnknown()) return '输出未知，请先完成恢复。';
    if (guideUI.isBusy()) return '日常调试的动作仍在执行，请先结束该动作。';
    return '';
  }

  function deviceOperationBlock() {
    const reason = lockReason();
    if (reason) return reason;
    const state = DailyGuide.deviceState();
    if (state.readback) return '';
    return state.initialChecks.length ? '先完成首次供电核对，再读取设备状态。' : '当前没有设备读回，请在状态栏重连并读取。';
  }

  /** 按当前演练 RAM 计算动作就绪缺项，关联可以纠正该项的既有任务。 */
  function configurationBlockers(mode) {
    const p = session().ram.scalars;
    const result = [];
    function requireValue(valid, code, id, reason) {
      if (!valid) result.push({ id, code, measureId: 'result', title: GuideLibrary.task(id).title, reason });
    }
    const bench = 'config.bench-params', position = 'config.position-params';
    const closedLoop = ['current','position','cogging'].includes(mode);
    requireValue((p.current_zero_valid_mask & 3) === 3, 'current_zero', 'sense.zero', '相电流零偏尚未校准');
    requireValue(p.bus_voltage_v > 0, 'bus_voltage', bench, 'RAM 母线电压须大于零');
    requireValue(p.current_limit_a > 0, 'current_limit', bench, 'RAM 电流上限须大于零');
    requireValue(p.trip_current_a > p.current_limit_a, 'trip_current', bench, 'RAM 过流阈值须高于电流上限');
    if (closedLoop || mode === 'commutation' || mode === 'encoder')
      requireValue(p.pole_pairs > 0, 'pole_pairs', bench, 'RAM 极对数须大于零');
    if (closedLoop || mode === 'l')
      requireValue(p.phase_resistance_ohm > 0, 'phase_resistance', 'cal.r', '相电阻尚未标定');
    if (closedLoop) {
      requireValue(p.phase_inductance_h > 0, 'phase_inductance', 'cal.l', '相电感尚未标定');
      requireValue(p.commutation_calibrated === 1, 'commutation', 'cal.commutation', '换相关系待标定');
    }
    if (mode === 'position' || mode === 'cogging') {
      requireValue(p.torque_constant_nm_per_a > 0, 'torque_constant', position, 'RAM 力矩常数须大于零');
      requireValue(p.torque_limit_nm > 0, 'torque_limit', position, 'RAM 力矩上限须大于零');
      requireValue(p.velocity_limit_turns_s > 0, 'velocity_limit', position, 'RAM 速度上限须大于零');
      requireValue(p.position_kp > 0, 'position_kp', position, 'RAM 位置比例增益须大于零');
    }
    if (mode !== 'current' && mode !== 'position') {
      requireValue(p.calibration_current_a > 0, 'calibration_current', bench, '校准电流上限须大于零');
      requireValue(p.calibration_settle_s > 0, 'calibration_settle', bench, '校准稳定时间须大于零');
      if (mode !== 'cogging') requireValue(p.calibration_voltage_v > 0, 'calibration_voltage', bench, '校准电压须大于零');
      if (mode === 'commutation' || mode === 'encoder')
        requireValue(p.calibration_speed_turns_s > 0, 'calibration_speed', bench, '校准扫转速度须大于零');
    }
    return result;
  }

  /** 返回一次演练板只读快照；连接和动作生命周期由日常调试模块核对。 */
  function deviceReadback() {
    const ram = session().ram;
    const ready = {};
    for (const action of ['current','position','r','l','commutation','encoder','cogging']) {
      const first = configurationBlockers(action)[0];
      ready[action] = session().motionFault ? {ready:false,reason:'axis_fault',description:'设备故障已锁存',id:'link.identify',measureId:'result'}
        : first ? {ready:false, reason:first.code, description:first.reason, id:first.id, measureId:first.measureId}
        : {ready:true, reason:'ready'};
    }
    const valid = [1,2,4].map(bit => Number((ram.scalars.current_zero_valid_mask & bit) !== 0));
    return {info:{board_uid:'002900343147501832373433',fw:4,tick_hz:170000000},
      status:{state:session().motionFault ? 'fault' : 'idle',pwm:0,armed:0,fault:session().motionFault ? 8 : 0,
        cal_failure:session().motionFault ? 6 : 0,board_fault:0,zero_active:0,fresh:1,
        raw_valid:[1,1,1],encoder_valid:1,position_valid:1,current_valid:valid,pwm_hz:ram.scalars.pwm_hz},
      ready, configuration:structuredClone(ram)};
  }

  function actionRequirements(task) {
    if (task.id === 'current.step') return DailyGuide.actionBlockers('current');
    if (task.id === 'position.hold' || task.id === 'position.small-move')
      return DailyGuide.actionBlockers('position');
    if (task.trial === 'cal' && task.actionKind) return configurationBlockers(task.actionKind);
    return [];
  }

  /** 返回当前会话模型的配置规模，以及最近快照的重启核对状态。 */
  function configurationSummary() {
    const model = session();
    const arrays = Object.values(model.ram.tables);
    return { count: Object.keys(model.ram.scalars).length, tableCount: arrays.length,
      tableSize: arrays[0].length, savedCount: model.snapshot && Object.keys(model.snapshot.scalars).length,
      saved: model.flash === JSON.stringify(model.ram), verified: model.verified };
  }

  /** 将一次模拟标定的结果写入会话 RAM；调用方先核对动作就绪和台架条件。 */
  function applyCalibration(kind) {
    const {ram} = session();
    const p = ram.scalars;
    switch (kind) {
      case 'zero':
        Object.assign(p, {offset_a:2047.9, offset_b:2048.4, offset_c:2048.1, current_zero_valid_mask:7});
        break;
      case 'r': p.phase_resistance_ohm = .806; break;
      case 'l': p.phase_inductance_h = .000982; break;
      case 'commutation':
      case 'encoder':
        Object.assign(p, {direction:-1, electrical_offset_rad:-.1093, commutation_calibrated:1,
          encoder_correction_enabled:Number(kind === 'encoder'), cogging_enabled:0});
        if (kind === 'encoder') {
          p.encoder_correction_scale_turns = .0006;
          ram.tables.encoder_correction = ram.tables.encoder_correction.map((_, i) => {
            const a = 2 * Math.PI * i / 256;
            return Math.round(127 * (.72 * Math.sin(a) + .23 * Math.sin(2*a + .8) + .05 * Math.cos(5*a)));
          });
        }
        break;
      case 'cogging':
        p.cogging_scale_a = .042;
        ram.tables.cogging = ram.tables.cogging.map((_, i) => {
          const a = 2 * Math.PI * i / 256;
          return Math.round(32767 * (.78 * Math.sin(7*a) + .22 * Math.sin(14*a + .5)));
        });
        p.cogging_enabled = 1;
        break;
      default: return;
    }
    session().verified = false;
  }

  /** 将当前会话的完整配置保存为独立演练快照；输出未知或动作进行中返回 null。 */
  function saveConfiguration() {
    if (deviceOperationBlock()) return null;
    const model = session();
    model.snapshot = structuredClone(model.ram);
    model.flash = JSON.stringify(model.ram);
    model.verified = false;
    return configurationSummary();
  }

  /** 模拟重启并核对全量读回；无本会话快照或动作被锁止时返回 null。 */
  function verifyConfiguration({ simulateDifference = false } = {}) {
    const model = session();
    if (deviceOperationBlock() || !model.snapshot) return null;
    model.ram = JSON.parse(model.flash);
    // 仅改变本次读回，复测仍使用原快照和保存副本。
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

  function draftFor(id, measure) {
    const drafts = session().drafts;
    const key = id + '/' + measure;
    if (!drafts.has(key)) drafts.set(key, { outcome: 'pending', files: [], result: '', values: {} });
    return drafts.get(key);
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

  function checkReading(point, reading) {
    if (reading == null || reading === '') return '';
    if (!point?.simRange) return 'unknown';
    const [min, max] = point.simRange;
    return Number(reading) < min || Number(reading) > max ? 'outside' : 'within';
  }

  function rangeNote(point, check) {
    if (!point?.simRange) return '缺少适用范围，可先记录，判定待补。';
    const [min, max] = point.simRange;
    const prefix = check === 'outside' ? '已越限 · ' : check === 'within' ? '读数在范围内 · ' : '';
    return `${prefix}模拟范围 ${min}–${max} ${point.unit}`;
  }

  function parentTitle(task, measure) {
    if (task.id === 'power.first-dcbus') {
      if (measure.id.startsWith('vgs-low-') || measure.id.startsWith('vgs-high-')) return '首次供电 / 六路 Vgs 静态关断';
      return measure.unit === 'V' ? '首次供电 / 电源轨' : '首次供电';
    }
    if (task.measurements.length > 1) return task.title;
    return {bringup: '基础调试', acceptance: '故障排查'}[task.scope] || '故障排查';
  }

  function boardPanel(point, overview) {
    if (!point.roi) return '';
    const precise = point.kind === 'precise';
    const face = point.face === 'back' ? '背面' : '正面';
    const image = `<image href="../assets/hardware_guide/pcb-${point.face}.png" width="2800" height="2800"/>`;
    const [x, y, width, height] = point.roi;
    return `<figure class="gt-board">
      <div class="gt-board-bar"><strong>${precise ? '工程触点' : '候选区域'} · ${esc(point.comp)}</strong>
        <button type="button" data-gt-command="zoom">${overview ? '查看局部' : '查看整板'}</button></div>
      <div class="gt-board-views${overview ? ' gt-expanded' : ''}">
        ${overview ? '' : `<svg class="gt-board-detail" viewBox="${point.view.join(' ')}" role="img" aria-label="${esc(point.title)}局部，${precise ? '工程触点' : '候选区域'}">
          ${image}${renderBoardOverlay(point, false)}
        </svg>`}
        <div class="gt-board-overview"><span>整板位置 · ${face}</span>
          <svg viewBox="0 0 2800 2800" role="img" aria-label="${esc(point.comp)} 在板卡${face}的位置">
            ${image}${overview ? renderBoardOverlay(point, true) :
              `<rect x="${x}" y="${y}" width="${width}" height="${height}" ${precise ? '' : 'stroke-dasharray="3 2"'}/>`}
          </svg>
        </div>
      </div>
      <figcaption>工程板图 · ${point.face === 'back' ? '背面（翻板视角）' : '正面'} · 待实物核对</figcaption>
    </figure>`;
  }

  function referencePanel(task, draft) {
    const point = task.id === 'fw.flash' ? SCENES.aux : task.id === 'sense.static' ? SCENES.sense : null;
    if (!point) return '';
    return `<details class="gt-reference" data-gt-reference ${draft.referenceOpen ? 'open' : ''}>
      <summary>参考板图 · ${esc(point.title)}</summary>
      <p class="gt-meta">供查阅接点。记录仍归入「${esc(task.title)}」。</p>
      ${boardPanel(point, draft.overview)}
      <dl class="gt-points"><dt>测量端</dt><dd>${esc(point.redDesc)}</dd>
        <dt>参考端</dt><dd>${esc(point.blackDesc)}</dd></dl>
    </details>`;
  }

  function parameterList(task) {
    if (task.id === 'config.bench-params') return BENCH_PARAMS;
    if (task.id === 'config.position-params') return positionParameters;
    return settings[task.trial] || [];
  }

  function cliAction(task) {
    return task.trial === 'compensation' || task.trial === 'rate-step';
  }

  function fields(task, draft, online) {
    const items = parameterList(task);
    if (!items.length) return '';
    const ram = session().ram.scalars;
    return `<div class="gt-values">${items.map(([key, label, unit]) => {
      const value = draft.values[key] ?? task.defaults?.[key] ?? '';
      const current = online && task.trial === 'parameters' && Object.hasOwn(ram, key) ? `当前 ${ram[key]}` : '';
      return `<label>${esc(label)} ${unit ? `<small>${esc(unit)}</small>` : ''}
        <input type="number" step="any" name="${esc(key)}" data-gt-value="${esc(key)}" value="${esc(value)}" placeholder="${esc(current || '输入数值')}"></label>`;
    }).join('')}</div>`;
  }

  function actionPanel(task, draft, locked) {
    if (!task.trial) return '';
    if (cliAction(task)) return '<section class="gt-group"><h3>关联 CLI 试验</h3><p>此动作使用命令行运行。可在记录中填写运行编号、参数和观察结果，并关联已有文件。</p></section>';
    const save = task.trial === 'save';
    const modifying = task.kind === 'controlled';
    const parameters = task.trial === 'parameters';
    const action = save ? '模拟保存当前 RAM' : parameters ? '模拟写入并读回 RAM' : modifying ? '模拟执行本单项' : '模拟采集本项';
    const fixed = { ...(task.defaults || {}), ...(task.parameters || {}) };
    if (task.actionKind) fixed.kind = task.actionKind;
    const fixedText = Object.entries(fixed).map(([key, value]) => `${key} = ${value}`).join(' · ');
    const config = save ? configurationSummary() : null;
    const unavailable = deviceOperationBlock();
    const needs = unavailable ? DailyGuide.deviceState().initialChecks : actionRequirements(task);
    return `<section class="gt-group">
      <h3>${save ? '保存与重启核对' : parameters ? '本任务 RAM 参数' : '本次动作'}</h3>
      ${fixedText ? `<p class="gt-meta">${esc(fixedText)}</p>` : ''}
      ${parameters ? '<p class="gt-meta">只填本次要修改的值。</p>' : ''}
      ${save ? `<p class="gt-meta">快照范围 · ${config.count} 个标量、${config.tableCount} 张 ${config.tableSize} 点表</p>` : ''}
      ${fields(task, draft, !unavailable)}
      ${unavailable && !locked ? `<p class="gt-blocked">${esc(unavailable)}</p>` : ''}
      ${needs.length ? `<div class="gt-blocked"><strong>动作待准备</strong><ul>${needs.map(n =>
        `<li><span>${esc(n.reason || n.title)}</span><button type="button" data-gt-command="prerequisite" data-gt-id="${esc(n.id)}" data-gt-mid="${esc(n.measureId || '')}">${esc(n.title)} ›</button></li>`
      ).join('')}</ul></div>` : ''}
      <div class="gt-run">
        ${modifying ? '<label class="gt-check"><input type="checkbox" data-gt-confirm>确认仅运行本次离线演练</label>' : ''}
        <button type="button" data-gt-command="run" ${unavailable || needs.length ? 'disabled' : ''}>${action}</button>
        ${save && config.savedCount !== null ? `<label class="gt-check"><input type="checkbox" data-gt-difference>模拟本次读回差异</label><button type="button" data-gt-command="verify" ${unavailable ? 'disabled' : ''}>模拟重启并核对读回</button>` : ''}
      </div>
      ${draft.result && !unavailable ? `<p class="gt-result" role="status">${esc(draft.result)}</p>` : ''}
    </section>`;
  }

  function history(records) {
    if (!records.length) return '<p class="gt-meta">本测项还没有记录。</p>';
    return `<ol class="gt-history">${records.map(r => `<li><div><time>${esc(r.time)}</time> <strong>${esc(guideUI.resultName(r.outcome))}</strong></div><p>${esc(r.detail)}</p></li>`).join('')}</ol>`;
  }

  function render(id, measureId, section) {
    const task = GuideLibrary.task(id);
    if (!task?.measurements.length) return '<p>任务目录中没有这个测项。</p>';
    const measure = task.measurements.find(m => m.id === measureId) || task.measurements[0];
    const point = powerPoint(task, measure);
    const draft = draftFor(id, measure.id);
    const locked = lockReason();
    const records = guideUI.records(id, measure.id);
    const multi = task.measurements.length > 1;
    const title = point?.title || measureName(task, measure);
    const quick = !!measure.unit && !task.trial;
    const check = checkReading(point, draft.reading);
    const outside = check === 'outside';
    const details = measure.description || '';
    const selection = multi ? `<label class="gt-select">测项
      <select data-gt-select>${task.measurements.map(m => {
        const label = powerPoint(task, m)?.title || measureName(task, m);
        const status = guideUI.measureStatus(id, m.id);
        return `<option value="${esc(m.id)}" ${m.id === measure.id ? 'selected' : ''}>${esc(label)}${status !== 'unmeasured' ? ' · ' + esc(guideUI.resultName(status)) : ''}</option>`;
      }).join('')}</select></label>` : '';
    const files = `<label class="gt-attachments">关联附件<input type="file" multiple data-gt-files></label><span data-gt-filenames>${esc(draft.files.join('、'))}</span>`;
    const evidence = `<label>${quick ? '备注' : '观察与证据'}<textarea data-gt-draft="note" rows="2" placeholder="现象或判定依据">${esc(draft.note)}</textarea></label>
      ${quick ? files : `<details${draft.files.length ? ' open' : ''}><summary>附件（${draft.files.length}）</summary>${files}</details>`}`;
    const saveButton = `<button class="primary" type="submit" ${locked ? 'disabled' : ''}>${quick ? '记录读数' : (records.length ? '追加重测记录' : '记录本次结果')}</button>`;
    const latest = records[0];
    return `<article class="gt-page" data-gt-task="${esc(id)}" data-gt-measure="${esc(measure.id)}" data-gt-capture="${quick ? 'reading' : 'full'}">
      <header class="gt-head">
        <button type="button" class="quiet" data-gt-command="back">← 返回</button>
        <div><div class="gt-meta">${esc(parentTitle(task, measure))}</div><h1>${esc(title)}</h1></div>
      </header>
      <div class="gt-body"><section class="gt-pane gt-method">
        <h3>${point?.roi ? '测点定位' : '本项检查'}</h3>
        ${selection}
        <div class="gt-group">
          ${task.setup ? `<p><strong>台架</strong>　${esc(task.setup)}</p>` : ''}
          ${details && details !== title ? `<p>${esc(details)}</p>` : ''}
          ${point ? boardPanel(point, draft.overview) : ''}
          ${point ? `<dl class="gt-points"><dt>${point.roi || point.group ? '测量端' : '观察'}</dt><dd>${esc(point.redDesc)}</dd><dt>${point.roi || point.group ? '参考端' : '复核'}</dt><dd>${esc(point.blackDesc)}</dd></dl>` : ''}
          ${referencePanel(task, draft)}
        </div>
        ${actionPanel(task, draft, locked)}
        <details class="gt-task-info"><summary>任务信息</summary><p>${esc(task.title)}</p><code class="gt-id">${esc(id)} / ${esc(measure.id)}</code></details>
      </section>
      <section class="gt-pane gt-capture"><h3>测量记录</h3>
        <form data-gt-record>
          ${measure.unit ? `<label>读数 <small>${esc(measure.unit)}</small><input name="reading" type="number" step="any" value="${esc(draft.reading)}" data-gt-draft="reading" aria-describedby="gt-range">
            <small id="gt-range" data-check="${check}" aria-live="polite">${esc(rangeNote(point, check))}</small></label>` : ''}
          <p class="gt-error" role="alert" data-gt-error></p>
          ${quick ? `${saveButton}<details class="gt-extra"${draft.anomaly || draft.note || draft.files.length ? ' open' : ''}><summary>补充异常或附件</summary>
            <label class="gt-check"><input type="checkbox" data-gt-draft="anomaly" ${draft.anomaly ? 'checked' : ''}>观察到异常</label>${evidence}</details>` :
            `${evidence}
            ${measure.unit ? `<label class="gt-check"><input type="checkbox" data-gt-draft="stopped" ${draft.stopped ? 'checked' : ''}>已确认本轮安全结束</label>` : ''}
            <label>本次结论<select data-gt-draft="outcome" ${outside ? 'disabled' : ''}>${Object.entries(outcomes).map(([v, label]) => `<option value="${v}" ${v === (outside ? 'failed' : draft.outcome) ? 'selected' : ''}>${label}</option>`).join('')}</select></label>
            ${saveButton}`}
        </form>
        ${quick && latest ? `<p class="gt-last" role="status">已记录${latest.reading == null ? '' : ' ' + esc(latest.reading) + ' ' + esc(measure.unit)} · ${esc(guideUI.resultName(latest.outcome))}</p>` : ''}
        <details class="gt-log" ${records.length && !quick ? 'open' : ''}><summary>本测项历史（${records.length}）</summary>${history(records)}</details>
      </section></div></article>`;
  }

  function validateSettings(task, measure, draft) {
    const entries = parameterList(task);
    const values = {};
    for (const [key, label] of entries) {
      const raw = draft.values[key] ?? task.defaults?.[key] ?? '';
      if (raw === '') {
        if (task.trial === 'parameters') continue;
        return { error: '请填写' + label + '。' };
      }
      const value = Number(raw);
      if (!Number.isFinite(value)) return { error: label + '须为有限数值。' };
      if ((key.startsWith('duty_') && (value < 0 || value > 1)) ||
          (key === 'pole_pairs' && (!Number.isInteger(value) || value <= 0)) ||
          (key.endsWith('_ms') && (!Number.isInteger(value) || value <= 0)) ||
          (task.trial === 'parameters' && value < 0))
        return { error: '请检查' + label + '的取值。' };
      if (key === 'amps' && (value === 0 || (measure === 'positive' && value < 0) || (measure === 'negative' && value > 0)))
        return { error: '目标电流须非零，且方向与所选测项一致。' };
      values[key] = value;
    }
    if (task.trial === 'parameters' && !Object.keys(values).length)
      return { error: '请至少填写一个要写入的参数。' };
    return { values };
  }

  function showError(root, msg) {
    const error = root.querySelector('[data-gt-error]');
    error.textContent = msg;
    error.scrollIntoView({ block: 'nearest' });
  }

  function run(root, task, draft, command) {
    const reason = deviceOperationBlock();
    if (reason) return showError(root, reason);
    const needs = actionRequirements(task);
    if (needs.length) return showError(root, needs[0].reason || needs[0].title);
    if (task.kind === 'controlled' && !root.querySelector('[data-gt-confirm]').checked)
      return showError(root, '请先单独确认本次离线演练。');
    const { values, error } = validateSettings(task, root.dataset.gtMeasure, draft);
    if (error) return showError(root, error);
    if (command === 'verify') {
      const result = verifyConfiguration({ simulateDifference: root.querySelector('[data-gt-difference]').checked });
      if (!result) return showError(root, '请先模拟保存当前 RAM。');
      draft.result = result.matches
        ? `模拟重启读回一致：${result.count} 个标量、${result.tableCount} 张 ${result.tableSize} 点表。`
        : '模拟读回差异：' + result.differences.join('、');
      draft.outcome = result.matches ? 'passed' : 'failed';
    } else if (task.trial === 'save') {
      saveConfiguration();
      draft.outcome = 'pending';
      draft.result = '已在本地保存演练快照，待模拟重启读回。';
    } else if (task.trial === 'parameters') {
      const ram = session().ram.scalars;
      if (Object.hasOwn(values, 'pole_pairs') && values.pole_pairs !== ram.pole_pairs) ram.commutation_calibrated = 0;
      Object.assign(ram, values);
      session().verified = false;
      draft.result = '本地 RAM 写入读回：' + Object.entries(values).map(([k, v]) => k + ' = ' + v).join('、');
    } else {
      const calibration = task.id === 'sense.zero' ? 'zero' : task.trial === 'cal' ? task.actionKind : null;
      if (calibration) {
        applyCalibration(calibration);
        const ram = session().ram.scalars;
        const readbacks = {
          zero: '三相电流零偏有效', r: `相电阻 ${ram.phase_resistance_ohm} Ω`,
          l: `相电感 ${ram.phase_inductance_h * 1000} mH`, commutation: '换相关系已标定',
          encoder: '编码器修正已启用，换相关系已标定', cogging: '齿槽补偿已启用'
        };
        draft.result = '模拟校准读回 · ' + readbacks[calibration];
        guideUI.log(task.title, draft.result, '已执行');
      } else {
        const settings = { ...task.defaults, ...task.parameters, ...values };
        const setup = Object.entries(settings).map(([k, v]) => k + ' = ' + v).join('、');
        draft.result = `单项演练已结束 · ${task.trial}${task.actionKind ? ' / ' + task.actionKind : ''}${setup ? ' · ' + setup : ''}。`;
      }
    }
    DailyGuide.recheckAfterTask(task.id);
    window.render();
  }

  function submit(root, task, draft) {
    const reason = lockReason();
    if (reason) return showError(root, reason);
    const measure = task.measurements.find(m => m.id === root.dataset.gtMeasure);
    const note = (draft.note || '').trim();
    const reading = draft.reading ?? '';
    const point = powerPoint(task, measure);
    const check = measure.unit ? checkReading(point, reading) : '';
    const quick = root.dataset.gtCapture === 'reading';
    const execution = task.trial && !cliAction(task) && deviceOperationBlock() ? '' : draft.result;
    const manualFailure = quick ? !!draft.anomaly : draft.outcome === 'failed';
    const missing = [];
    let outcome = draft.outcome;
    if (quick) {
      if (reading === '' && !(manualFailure && (note || draft.files.length)))
        return showError(root, '请填写读数，或展开异常说明记录无法测量的原因。');
      outcome = check === 'within' ? 'in-range' : 'pending';
    } else if (outcome === 'passed' && measure.unit) {
      if (check !== 'within') missing.push('适用范围内的读数');
      if (!draft.files.length) missing.push('原始附件');
      if (!draft.stopped) missing.push('安全结束确认');
      if (missing.length) outcome = 'pending';
    }
    if (check === 'outside' || manualFailure) outcome = 'failed';
    if (outcome === 'passed' && task.kind === 'controlled' && !cliAction(task) && !execution)
      return showError(root, deviceOperationBlock() || '请先运行本测项的离线演练。');
    if (outcome === 'passed' && task.trial === 'save' && !configurationSummary().verified)
      return showError(root, '请完成模拟重启读回后再记录通过。');
    if (!note && reading === '' && !draft.files.length && !execution)
      return showError(root, '请在观察与证据中说明结果或待补事项。');
    const detail = [reading !== '' ? reading + ' ' + measure.unit : '', check && rangeNote(point, check),
      manualFailure && '人工观察到异常', note, missing.length && ('待补：' + missing.join('、')),
      draft.baseline && '基线 ' + draft.baseline, draft.candidate && '候选 ' + draft.candidate,
      execution, draft.files.length && '附件 ' + draft.files.join('、')].filter(Boolean).join(' · ');
    const record = { outcome, detail, source: 'simulation', hardwarePass: false, files: [...draft.files] };
    if (measure.unit) Object.assign(record, {
      rangeCheck: check || 'unknown', manualFailure, captureMode: root.dataset.gtCapture,
      stopConfirmed: !quick && !!draft.stopped
    });
    if (reading !== '') { record.reading = Number(reading); record.unit = measure.unit; }
    if (guideUI.record(task.id, measure.id, record) === false) return;
    session().drafts.delete(task.id + '/' + measure.id);
    window.render();
  }

  document.addEventListener('input', e => {
    const root = e.target.closest('[data-gt-task]');
    if (!root) return;
    const draft = draftFor(root.dataset.gtTask, root.dataset.gtMeasure);
    if (e.target.hasAttribute('data-gt-draft'))
      draft[e.target.dataset.gtDraft] = e.target.type === 'checkbox' ? e.target.checked : e.target.value;
    if (e.target.dataset.gtDraft === 'reading') {
      const hint = root.querySelector('#gt-range');
      if (hint) {
        const task = GuideLibrary.task(root.dataset.gtTask);
        const point = powerPoint(task, { id: root.dataset.gtMeasure });
        const check = checkReading(point, draft.reading);
        hint.dataset.check = check;
        hint.textContent = rangeNote(point, check);
        const select = root.querySelector('[data-gt-draft="outcome"]');
        if (select) {
          select.disabled = check === 'outside';
          select.value = select.disabled ? 'failed' : draft.outcome;
        }
      }
    }
    if (e.target.hasAttribute('data-gt-value')) {
      draft.values[e.target.dataset.gtValue] = e.target.value;
      draft.result = '';
      const result = root.querySelector('.gt-result');
      if (result) result.remove();
      const confirm = root.querySelector('[data-gt-confirm]');
      if (confirm) confirm.checked = false;
    }
  });
  document.addEventListener('change', e => {
    const root = e.target.closest('[data-gt-task]');
    if (!root) return;
    if (e.target.hasAttribute('data-gt-select')) guideUI.openTask(root.dataset.gtTask, e.target.value);
    if (e.target.hasAttribute('data-gt-files')) {
      const draft = draftFor(root.dataset.gtTask, root.dataset.gtMeasure);
      draft.files = Array.from(e.target.files, file => file.name);
      root.querySelector('[data-gt-filenames]').textContent = draft.files.join('、');
    }
  });
  document.addEventListener('toggle', e => {
    if (!e.target.hasAttribute('data-gt-reference') || !e.target.isConnected) return;
    const root = e.target.closest('[data-gt-task]');
    draftFor(root.dataset.gtTask, root.dataset.gtMeasure).referenceOpen = e.target.open;
  }, true);
  document.addEventListener('click', e => {
    const button = e.target.closest('[data-gt-command]');
    if (!button || button.disabled) return;
    const root = button.closest('[data-gt-task]');
    const command = button.dataset.gtCommand;
    if (command === 'back') return guideUI.back();
    if (command === 'prerequisite') return guideUI.openTask(button.dataset.gtId, button.dataset.gtMid);
    const draft = draftFor(root.dataset.gtTask, root.dataset.gtMeasure);
    if (command === 'zoom') {
      draft.overview = !draft.overview;
      draft.referenceOpen = !!button.closest('[data-gt-reference]');
      window.render(); return;
    }
    run(root, GuideLibrary.task(root.dataset.gtTask), draft, command);
  });
  document.addEventListener('submit', e => {
    if (!e.target.hasAttribute('data-gt-record')) return;
    e.preventDefault();
    const root = e.target.closest('[data-gt-task]');
    submit(root, GuideLibrary.task(root.dataset.gtTask), draftFor(root.dataset.gtTask, root.dataset.gtMeasure));
  });

  /** 渲染目录任务的指定测项，测点视图、演练及记录均绑定同一测项。 */
  window.GuideTask = { render, deviceReadback, configurationBlockers, configurationSummary, applyCalibration, saveConfiguration, verifyConfiguration,
    clearCalibrationFault() { session().motionFault = false; } };
})();
