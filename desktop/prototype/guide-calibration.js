/** @file 标定校准原型（新版 3 工装阶段 × 7 步防耦合标定与参数辨识流程）。
 *  仅管视觉与简单点击交互，复用当前演练 RAM、设备读回、256 点表悬停曲线与标定参数弹窗。
 */
(() => {
  'use strict';

  const PHASES = [
    { id: 'A', label: '阶段 1 · 关桥静态', fixture: '无需工装', cls: '' },
    { id: 'B', label: '阶段 2 · 锁轴电气', fixture: '只锁一次轴', cls: 'is-lock' },
    { id: 'C', label: '阶段 3 · 松轴空载旋转', fixture: '拆夹具一次跑完', cls: 'is-spin' }
  ];

  const STEPS = ['zero', 'rl', 'deadtime', 'sweep', 'identify', 'encoder_refine', 'cogging'];

  const actions = {
    zero: {
      num: 1, phase: 'A', owner: 'fw', ownerLabel: '固件内置', optional: false, recommended: false,
      title: '三相电流校零',
      description: '关桥零电流状态下测量 A/B/C 三相 ADC 零偏码值（128 个线性窗样本），建立后续全部电流测量基准。',
      setup: '保持关桥静止，确认三相绕组实际电流为零。',
      isolate: 'PWM 全关，无激励、不启用任何补偿。',
      invalidation: '重跑会标记步骤 2（R/L）、3（死区）、5（Kt/摩擦/J）为“建议复测”。'
    },
    rl: {
      num: 2, phase: 'B', owner: 'fw', ownerLabel: '固件内置', optional: false, recommended: false,
      title: '相电阻与相电感',
      description: '锁轴依次执行相电阻（cal r，两档稳态差分 ΔV/ΔI）和相电感（cal l，0.5 ms 脉冲瞬态拟合）。',
      setup: '固定电机轴（位置波动 < 4 码 / 0.088°），记录绕组温度与限压限流条件。',
      isolate: '开环 αβ 脉冲，不走 dq 伺服与死区补偿；测阻差分自动消去恒定管压降。',
      invalidation: '重跑会标记步骤 3（死区）与步骤 5（Kt/摩擦/J）为“建议复测”。'
    },
    deadtime: {
      num: 3, phase: 'B', owner: 'host', ownerLabel: '上位机 · 可选', optional: true, recommended: false,
      title: '死区电压辨识',
      description: '与步骤 2 共用同一次锁轴装夹，正反双向扫小电流（自动消除电流零偏）提取 Vβ − R·Iβ 过零跳变台阶，并钳位在硬件理论上限 t_dt × f_pwm × Vbus 内。',
      setup: '继续保持锁轴，建议在刚测完 R 的恒温状态下执行；也可跳过并沿用默认值。',
      isolate: '执行前自动临时置 deadtime_comp_v = 0，避免旧补偿量叠入测量造成重复补偿。',
      invalidation: '若步骤 5 已完成，重跑会提示复核 Kt 拟合；不影响编码器与齿槽表。'
    },
    sweep: {
      num: 4, phase: 'C', owner: 'fw', ownerLabel: '固件内置', optional: false, recommended: false,
      title: '换相与低阶编码器',
      description: '松轴后正反向开环扫转，确定编码器方向与换相偏置；勾选误差表时同步生成保留 1×–4× 谐波的 256 点表。',
      setup: '此时松开锁轴、卸除外载，核对极对数，确认正反方向均有整圈以上自由旋转空间。',
      isolate: '开环电压矢量拖动，旁路旧编码器表、齿槽表与全部前馈；正反均值消去方向摩擦。',
      invalidation: '重跑会强制失效步骤 6（覆盖高阶精修）与步骤 7（停用旧齿槽表），并提示复测步骤 5。'
    },
    identify: {
      num: 5, phase: 'C', owner: 'host', ownerLabel: '上位机 · 500 Hz 推流', optional: false, recommended: false,
      title: '电磁与机械参数辨识',
      description: '走电流环（start current）执行 ±iq 脉冲拉速 + iq = 0 主动滑行，无需提前填写 Kt 或速度环增益，一次测出 Kt、正反向库仑摩擦与转动惯量 J。',
      setup: '保持松轴空载自由旋转，确认无重力或恒定外载（外载会混入摩擦截距）。',
      isolate: '自动旁路摩擦/惯量前馈并临时关闭 cogging_enabled = 0；iq = 0 滑行段免疫 R 温漂。',
      invalidation: '不使角度表（步骤 4/6）或按电流（A）存储的齿槽表失效；写入后自动解锁步骤 6 与 7。'
    },
    encoder_refine: {
      num: 6, phase: 'C', owner: 'fw', ownerLabel: '固件内置 · 推荐', optional: false, recommended: true,
      title: '编码器高阶滑行精修',
      description: '正反向闭环拉速后关桥进入零电流自由滑行，保留步骤 4 低阶 1–4× 并精修 ≥ 5× 无源高阶编码器误差，生成 256 点非参数校正表。',
      setup: '保持松轴空载自由高速旋转，留足双向滑行减速空间。',
      isolate: '滑行测量窗口完全关桥（PWM = 0, iq = 0），零电流零前馈，天然免疫电磁力矩与死区。',
      invalidation: '保留原有 direction 与 electrical_offset_rad，强制失效步骤 7（须在本步后重标齿槽）。'
    },
    cogging: {
      num: 7, phase: 'C', owner: 'fw', ownerLabel: '固件内置 · 推荐', optional: false, recommended: true,
      title: '齿槽力矩标定',
      description: '在最终校正后的机械坐标下，正反向三段变速闭环扫转，在 256 个位置学习抵消齿槽力矩所需的补偿电流表。',
      setup: '确认电流环与闭环控制就绪，卸除周期性外负载，留出双向多圈转动行程。',
      isolate: '固件标定模式内部关闭旧齿槽表与摩擦/惯量前馈；正反均值消摩擦、扣直流消恒载。',
      invalidation: '流程终点，无下游失效。完成后建议保存到 Flash 并重启读回核对。'
    }
  };

  const TASK_BY_ID = {
    zero: 'sense.zero',
    rl: 'cal.rl',
    deadtime: 'cal.deadtime',
    sweep: 'cal.encoder',
    identify: 'cal.identify',
    encoder_refine: 'cal.encoder-refine',
    cogging: 'algorithm.cogging-calibration'
  };

  const ID_BY_CODE = {
    current_zero: 'zero',
    phase_resistance: 'rl',
    phase_inductance: 'rl',
    commutation: 'sweep',
    torque_constant: 'identify',
    velocity_kp: 'identify'
  };

  const CAL_PARAM_SPECS = [
    ['calibration_voltage_v', '校准电压上限', 'V', 0, 60, 0.05, 2, 0.6],
    ['calibration_current_a', '校准电流上限', 'A', 0, 30, 0.05, 2, 0.5],
    ['calibration_resistance_target_a', '测阻目标电流', 'A', 0, 30, 0.05, 2, 0],
    ['calibration_resistance_max_beta_ratio', '测阻正交电流比上限', '', 0, 5, 0.05, 2, 0],
    ['calibration_settle_s', '校准稳定等待', 's', 0.01, 10, 0.05, 2, 0.1],
    ['calibration_speed_turns_s', '校准扫转转速', 'rev/s', 0.01, 10, 0.05, 2, 0.2]
  ];

  const STATUS_META = {
    idle:        { label: '未就绪', tone: 'idle' },
    ready:       { label: '已就绪', tone: 'ready' },
    done:        { label: '已完成', tone: 'done' },
    stale:       { label: '建议复测', tone: 'stale' },
    invalidated: { label: '已失效', tone: 'invalidated' },
    skipped:     { label: '已跳过', tone: 'skipped' }
  };

  let selected = urlParams.get('calFault') === 'motion' ? 'rl' : 'zero';
  let encoderTable = true;
  let applyLoopInit = true;
  let targetVelBwHz = 28.5;
  let verifyMessage = '';
  let activeDemoMode = '';
  let demoBooted = false;
  const latest = new Map();
  let paramDraft = {};
  let paramBaseline = {};
  let writtenSession = null;

  const fmt = (value, places = 3) => String(Number(Number(value).toFixed(places)));
  const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);

  function ensureUrlDemo() {
    if (demoBooted) return;
    const mode = urlParams.get('calDemo');
    if (!mode || !guideUI.isConnected()) return;
    demoBooted = true;
    activeDemoMode = mode;
    if (mode === 'fresh') {
      GuideTask.resetCalibrationDemo('fresh');
      selected = 'zero';
    } else if (mode === 'mid') {
      GuideTask.resetCalibrationDemo('mid');
      selected = 'identify';
    } else if (mode === 'blocked') {
      GuideTask.resetCalibrationDemo('blocked');
      selected = 'encoder_refine';
    } else if (mode === 'done') {
      GuideTask.resetCalibrationDemo('done');
      selected = 'encoder_refine';
    }
  }

  function fwKinds(id) {
    if (id === 'rl') return ['r', 'l'];
    if (id === 'sweep') return [encoderTable ? 'encoder' : 'commutation'];
    return [id];
  }

  function actionEffect(id) {
    if (id !== 'sweep') return '';
    return encoderTable
      ? '更新方向与换相偏置，启用 1×–4× 编码器误差表，强制失效高阶精修与旧齿槽补偿。'
      : '更新方向与换相偏置，停用编码器误差表、高阶精修与旧齿槽补偿。';
  }

  function flowState() {
    return GuideTask.calibrationFlowState();
  }

  function blockerFor(id, read) {
    if (!read) return { reason: '请先连接设备并读取状态。', jump: '' };
    if (!canUseStoppedDevice(read.status)) return { reason: '等待设备空闲并确认关桥。', jump: '' };
    const p = read.configuration.scalars;
    if (id !== 'zero' && p.soft_min_turns < p.soft_max_turns) return { reason: '软行程已启用，无法执行带电标定。', jump: '' };
    if (id === 'zero') return { reason: '', jump: '' };
    const first = GuideTask.configurationBlockers(fwKinds(id)[0])[0];
    if (!first) return { reason: '', jump: '' };
    return { reason: first.reason, jump: ID_BY_CODE[first.code] || '' };
  }

  function block(read) {
    return blockerFor(selected, read).reason;
  }

  function stepStatus(id, p, read) {
    const flow = flowState();
    const raw = flow.states[id] || 'idle';
    if (raw !== 'idle') return raw;
    if (!read || !p) return 'idle';
    return blockerFor(id, read).reason ? 'idle' : 'ready';
  }

  function summary(id, p) {
    if (!p) return '未读回';
    const flow = flowState();
    const st = flow.states[id];
    if (st === 'skipped') return '已跳过 · ' + fmt(p.deadtime_comp_v, 3) + ' V';
    if (st === 'invalidated') return '已失效需重标';
    switch (id) {
      case 'zero':
        return (p.current_zero_valid_mask & 7) === 7 ? '三相有效' : '待校零';
      case 'rl':
        if (p.phase_resistance_ohm > 0 && p.phase_inductance_h > 0) {
          return fmt(p.phase_resistance_ohm) + ' Ω · ' + fmt(p.phase_inductance_h * 1000) + ' mH';
        }
        return p.phase_resistance_ohm > 0 ? 'R 已测 · L 待测' : '待标定';
      case 'deadtime':
        return st === 'done' || st === 'stale' ? fmt(p.deadtime_comp_v, 3) + ' V' : '可选';
      case 'sweep':
        if (!p.commutation_calibrated) return '待标定';
        return p.encoder_correction_enabled ? (flow.encoder_refined ? '1–16× 表' : '1–4× 表') : '无表';
      case 'identify':
        return p.torque_constant_nm_per_a > 0 ? 'Kt ' + fmt(p.torque_constant_nm_per_a, 4) : '待辨识';
      case 'encoder_refine':
        return flow.encoder_refined ? '256 点已精修' : '待精修';
      case 'cogging':
        return p.cogging_enabled ? '已启用 ±' + fmt(p.cogging_scale_a * 1000, 0) + ' mA' : '未启用';
    }
    return '';
  }

  function metrics(id, p) {
    const flow = flowState();
    const value = (key, scale = 1, places = 3) => p ? fmt(p[key] * scale, places) : '—';
    const dir = !p?.commutation_calibrated ? '—' : p.direction > 0 ? '+1' : '−1';
    const offset = p?.commutation_calibrated ? value('electrical_offset_rad', 1, 4) : '—';
    switch (id) {
      case 'zero':
        return ['a', 'b', 'c'].map((phase, i) => [phase.toUpperCase() + ' 相零偏',
          p && (p.current_zero_valid_mask & (1 << i)) ? value('offset_' + phase, 1, 1) : '—', 'counts']);
      case 'rl':
        return [
          ['相电阻 R', p?.phase_resistance_ohm ? value('phase_resistance_ohm') : '—', 'Ω'],
          ['相电感 L', p?.phase_inductance_h ? value('phase_inductance_h', 1000) : '—', 'mH'],
          ['校准电流上限', value('calibration_current_a'), 'A']
        ];
      case 'deadtime': {
        const vmax = p ? p.deadtime_ns * 1e-9 * p.pwm_hz * p.bus_voltage_v : 0.0496;
        return [
          ['deadtime_comp_v', p && (flow.states.deadtime === 'done' || flow.states.deadtime === 'stale') ? value('deadtime_comp_v', 1, 3) : (p ? value('deadtime_comp_v', 1, 3) + ' 默认' : '—'), 'V'],
          ['硬件理论上限', fmt(vmax, 3), 'V'],
          ['deadtime_blend_a', value('deadtime_blend_a', 1, 2), 'A']
        ];
      }
      case 'sweep':
        return [
          ['编码器方向', dir, ''],
          ['换相偏置', offset, 'rad'],
          ['校正满幅', p?.encoder_correction_enabled ? value('encoder_correction_scale_turns', 360) : '—', '°']
        ];
      case 'identify':
        return [
          ['转矩常数 Kt', p?.torque_constant_nm_per_a ? value('torque_constant_nm_per_a', 1, 4) : '—', 'N·m/A'],
          ['正 / 反库仑摩擦', p?.friction_positive_nm ? fmt(p.friction_positive_nm * 1000, 2) + ' / ' + fmt(p.friction_negative_nm * 1000, 2) : '—', 'mN·m'],
          ['转动惯量 J', p?.inertia_kg_m2 ? fmt(p.inertia_kg_m2 * 1e6, 1) : '—', 'µkg·m²'],
          ['速度环 Kp / Ki', p?.velocity_kp ? fmt(p.velocity_kp, 3) + ' / ' + fmt(p.velocity_ki, 2) : '—', p?.back_emf_feedforward_enabled ? '前馈开' : '']
        ];
      case 'encoder_refine':
        return [
          ['精修状态', flow.encoder_refined ? '256 点已精修' : '未精修', ''],
          ['保留方向 / 偏置', p?.commutation_calibrated ? dir + ' · ' + offset : '—', 'rad'],
          ['误差表满幅', p?.encoder_correction_enabled ? value('encoder_correction_scale_turns', 360) : '—', '°']
        ];
      case 'cogging':
        return [
          ['补偿满幅', p?.cogging_enabled ? value('cogging_scale_a') : '—', 'A'],
          ['索引坐标系', flow.encoder_refined ? '1–16× 精修' : (p?.encoder_correction_enabled ? '1–4× 校正' : '原始角度'), ''],
          ['运行限流', value('current_limit_a'), 'A']
        ];
    }
    return [];
  }

  function tablePlot(kind, config) {
    const encoder = kind === 'sweep' || kind === 'encoder_refine';
    const key = encoder ? 'encoder_correction' : 'cogging';
    const label = kind === 'encoder_refine' ? '精修后角度校正量（1×–16×）' : (encoder ? '角度校正量（1×–4×）' : '补偿电流');
    const unit = encoder ? '°' : 'mA';
    const flow = flowState();
    const readyToShow = kind === 'encoder_refine' ? flow.encoder_refined : Boolean(config?.scalars[key + '_enabled']);
    if (!readyToShow) {
      const emptyMsg = kind === 'encoder_refine'
        ? '当前仅含基础 1×–4× 误差表 · 执行高阶滑行精修后叠加显示 256 点非参数精修曲线'
        : '256 点表尚未启用或读回 · 执行标定或读取 RAM 后显示曲线';
      return `<figure class="cal-plot is-empty"><figcaption><strong>${label} <small>/ ${unit}</small></strong><span>机械角度 · 256 点</span></figcaption>
        <div class="cal-plot-empty">${emptyMsg}</div></figure>`;
    }
    const values = config.tables[key];
    const scale = encoder ? config.scalars.encoder_correction_scale_turns * 360 : config.scalars.cogging_scale_a * 1000;
    const maxCode = encoder ? 127 : 32767;
    const left = 62, right = 683, mid = 70, amp = 44;
    const wrapped = [...values, values[0]];
    const points = wrapped.map((v, i) =>
      (left + (right - left) * i / values.length).toFixed(2) + ',' + (mid - amp * v / maxCode).toFixed(2)).join(' ');
    const fillPoints = `${left},${mid} ${points} ${right},${mid}`;
    const horizontal = [1, 0, -1].map(n => `<line class="${n === 0 ? 'cal-zero-line' : ''}" x1="${left}" x2="${right}" y1="${mid - n * amp}" y2="${mid - n * amp}"/>
      <text x="${left - 10}" y="${mid - n * amp + 4}" text-anchor="end">${fmt(n * scale)}</text>`).join('');
    const vertical = [0, 90, 180, 270, 360].map((d, i) => {
      const x = left + (right - left) * i / 4;
      return `<line x1="${x}" x2="${x}" y1="26" y2="114"/><text x="${x}" y="138" text-anchor="middle">${d}°</text>`;
    }).join('');
    return `<figure class="cal-plot"><figcaption><strong>${label} <small>/ ${unit}</small></strong><span data-cal-readout>机械角度 · ${values.length} 点（悬停读数）</span></figcaption>
      <svg role="img" data-cal-plot="${key}" aria-label="${label}随单圈机械角度的变化" viewBox="0 0 710 148">${horizontal}${vertical}
      <polygon class="cal-plot-fill" points="${fillPoints}" />
      <polyline points="${points}" />
      <line class="cal-cursor-line" x1="0" x2="0" y1="26" y2="114" hidden />
      <circle class="cal-cursor-dot" cx="0" cy="0" r="3.5" hidden />
      </svg></figure>`;
  }

  function deadtimePlot(config) {
    const st = flowState().states.deadtime;
    if (st !== 'done' && st !== 'stale') {
      return `<figure class="cal-plot is-empty"><figcaption><strong>Vα − R·Iα 过零跳变拟合</strong><span>锁轴小电流 · 可选</span></figcaption>
        <div class="cal-plot-empty">执行后展示过零电压跳变与理论上限虚线（±0.050 V）</div></figure>`;
    }
    return `<figure class="cal-plot cal-mini-plot"><figcaption><strong>Vα − R·Iα 过零跳变拟合 <small>/ V</small></strong><span>死区 0.025 V · 上限 ±0.050 V（演示）</span></figcaption>
      <svg viewBox="0 0 710 108" role="img" aria-label="死区电压过零拟合预览">
        <line x1="62" x2="683" y1="20" y2="20" class="cal-limit-line"/><line x1="62" x2="683" y1="88" y2="88" class="cal-limit-line"/>
        <line x1="62" x2="683" y1="54" y2="54" class="cal-zero-line"/><line x1="372" x2="372" y1="14" y2="94"/>
        <text x="54" y="24" text-anchor="end">+0.05</text><text x="54" y="58" text-anchor="end">0</text><text x="54" y="92" text-anchor="end">-0.05</text>
        <text x="68" y="105">-0.3 A</text><text x="372" y="105" text-anchor="middle">0</text><text x="680" y="105" text-anchor="end">+0.3 A</text>
        <path d="M62,74 Q260,72 342,67 T372,54 T402,41 T683,34" fill="none" stroke="var(--primary)" stroke-width="2.2"/>
        <text x="676" y="16" text-anchor="end" fill="var(--danger)">上限 ±0.050 V</text>
      </svg></figure>`;
  }

  function identifyPlot(p) {
    const flow = flowState();
    if (!(p?.torque_constant_nm_per_a > 0)) {
      return `<figure class="cal-plot is-empty"><figcaption><strong>辨识曲线预览（Kt / 摩擦 / J）</strong><span>500 Hz 电流环脉冲 + iq=0 主动滑行</span></figcaption>
        <div class="cal-plot-empty">执行后显示三联拟合预览：① vq−R·iq 斜率（Kt） ② 双向 iq 截距（摩擦） ③ τ−α 斜率（惯量 J）</div></figure>`;
    }
    const diag = flow.viscous_diag > 0 ? `粘性阻尼诊断 ${fmt(flow.viscous_diag * 1000, 4)} mN·m/(t/s)（仅展示，不改固件配置版本）` : '';
    return `<div class="cal-mini-grid">
      <figure class="cal-plot cal-mini-plot"><figcaption><strong>① Kt 斜率</strong><span>iq=0 滑行 · R² 0.999</span></figcaption>
        <svg viewBox="0 0 220 96"><line x1="28" x2="210" y1="48" y2="48" class="cal-zero-line"/><line x1="119" x2="119" y1="10" y2="82"/>
        <line x1="36" x2="202" y1="76" y2="20" stroke="#7848a9" stroke-width="2"/><text x="34" y="92">-15</text><text x="208" y="92" text-anchor="end">+15 t/s</text></svg></figure>
      <figure class="cal-plot cal-mini-plot"><figcaption><strong>② 正/反摩擦</strong><span>iq 截距 · 0.62 mN·m</span></figcaption>
        <svg viewBox="0 0 220 96"><line x1="28" x2="210" y1="48" y2="48" class="cal-zero-line"/><line x1="119" x2="119" y1="10" y2="82"/>
        <line x1="36" x2="114" y1="78" y2="62" stroke="#26725e" stroke-width="2"/><line x1="124" x2="202" y1="34" y2="18" stroke="#26725e" stroke-width="2"/>
        <text x="34" y="92">-15</text><text x="208" y="92" text-anchor="end">+15 t/s</text></svg></figure>
      <figure class="cal-plot cal-mini-plot"><figcaption><strong>③ 惯量 J</strong><span>τ vs α · 18.4 µkg·m²</span></figcaption>
        <svg viewBox="0 0 220 96"><line x1="28" x2="210" y1="48" y2="48" class="cal-zero-line"/><line x1="119" x2="119" y1="10" y2="82"/>
        <line x1="38" x2="200" y1="74" y2="22" stroke="#2b6972" stroke-width="2"/><text x="34" y="92">-α</text><text x="208" y="92" text-anchor="end">+α</text></svg></figure>
    </div>${diag ? `<p class="cal-diag-note">${diag}</p>` : ''}`;
  }

  function syncParamDraftFromReadback() {
    const p = GuideTask.deviceState().readback?.configuration.scalars || {};
    paramBaseline = {};
    paramDraft = {};
    for (const [key, , , , , , , fallback] of CAL_PARAM_SPECS) {
      const v = Number.isFinite(Number(p[key])) ? Number(p[key]) : fallback;
      paramBaseline[key] = v;
      paramDraft[key] = v;
    }
  }

  function isParamDirty() {
    return CAL_PARAM_SPECS.some(([key]) => Number(paramDraft[key]) !== Number(paramBaseline[key]));
  }

  function canEditParams() {
    return canUseStoppedDevice(GuideTask.deviceState().readback?.status);
  }

  function canUseStoppedDevice(status, clearing = false) {
    const off = value => value === 0 || value === false;
    return !guideUI.isUnknown() && !guideUI.isBusy() &&
      DeviceStatus.wireProtection(status) === (clearing ? 'fault' : 'normal') &&
      (status.state === 'idle' || (clearing && status.state === 'fault')) &&
      off(status.pwm) && off(status.armed) && off(status.zero_active);
  }

  function paramStatus(dirty) {
    if (dirty) writtenSession = null;
    return dirty ? '待写入 RAM' : writtenSession === guideUI.sessionKey() ? '已写入 RAM' : 'RAM 已读回';
  }

  function renderParamsDialogContent() {
    const editable = canEditParams();
    const dirty = isParamDirty();
    const cells = CAL_PARAM_SPECS.map(([key, label, unit, min, max, step, decimals]) => {
      const val = fmt(paramDraft[key], decimals);
      return `<div class="spin-cell">
        <div class="spin-cell-head"><label for="cal-param-${key}">${esc(label)}</label></div>
        <div class="spin-cell-ctrl">
          <input id="cal-param-${key}" type="number" data-cal-param="${key}" min="${min}" max="${max}" step="${step}" value="${val}" ${editable ? '' : 'disabled'} />
          ${unit ? `<small>${esc(unit)}</small>` : ''}
        </div>
      </div>`;
    }).join('');
    return `<div class="gh-dialog-head">
        <h3 id="cal-params-title">标定参数</h3>
        <button type="button" class="quiet" data-cal-action="close-params">关闭</button>
      </div>
      <div class="spin-dialog-body">
        <p class="spin-dialog-note">关桥空闲时可写入 RAM 标定限值与扫转速度；不自动写入 Flash。</p>
        <div class="spin-ledger cal-params-grid">${cells}</div>
        <div class="spin-dialog-foot">
          <span class="spin-sync-tag ${dirty ? 'is-dirty' : ''}" data-cal-sync role="status"><i></i><span>${paramStatus(dirty)}</span></span>
          <div class="spin-zone-actions">
            <button type="button" class="quiet" data-cal-action="reset-params" ${editable ? '' : 'disabled'}>恢复默认</button>
            <button type="button" class="primary" data-cal-action="apply-params" ${!editable || !dirty ? 'disabled' : ''}>写入 RAM</button>
          </div>
        </div>
      </div>`;
  }

  function updateParamsFooterInPlace() {
    const dlg = document.getElementById('cal-params-dialog');
    if (!dlg) return;
    const dirty = isParamDirty();
    const editable = canEditParams();
    const tag = dlg.querySelector('[data-cal-sync]');
    if (tag) {
      tag.classList.toggle('is-dirty', dirty);
      const span = tag.querySelector('span');
      if (span) span.textContent = paramStatus(dirty);
    }
    const applyBtn = dlg.querySelector('[data-cal-action="apply-params"]');
    if (applyBtn) applyBtn.disabled = !editable || !dirty;
  }

  function openParams() {
    syncParamDraftFromReadback();
    let dlg = document.getElementById('cal-params-dialog');
    if (!dlg) {
      dlg = document.createElement('dialog');
      dlg.id = 'cal-params-dialog';
      dlg.setAttribute('aria-labelledby', 'cal-params-title');
      document.body.append(dlg);
    }
    dlg.innerHTML = renderParamsDialogContent();
    if (!dlg.open) dlg.showModal();
  }

  function closeParams() {
    const dlg = document.getElementById('cal-params-dialog');
    if (dlg?.open) dlg.close();
  }

  function selectTask(taskId) {
    if (taskId === 'sense.zero') selected = 'zero';
    else if (taskId === 'cal.r' || taskId === 'cal.l' || taskId === 'cal.rl') selected = 'rl';
    else if (taskId === 'cal.deadtime') selected = 'deadtime';
    else if (taskId === 'cal.commutation' || taskId === 'cal.encoder-basic' || taskId === 'cal.encoder' || taskId === 'cal.sweep') {
      selected = 'sweep';
      if (taskId === 'cal.commutation') encoderTable = false;
      else if (taskId === 'cal.encoder-basic' || taskId === 'cal.encoder') encoderTable = true;
    } else if (taskId === 'cal.identify') selected = 'identify';
    else if (taskId === 'cal.encoder-refine') selected = 'encoder_refine';
    else if (taskId === 'algorithm.cogging-calibration') selected = 'cogging';
  }

  function renderPage() {
    ensureUrlDemo();
    const read = GuideTask.deviceState().readback;
    const config = read?.configuration, p = config?.scalars;
    const a = actions[selected];
    const flow = flowState();
    const blk = blockerFor(selected, read);
    const reason = blk.reason;
    const st = stepStatus(selected, p, read);
    const meta = STATUS_META[st] || STATUS_META.idle;
    const effect = actionEffect(selected);
    const optionHtml = selected === 'sweep'
      ? `<label class="cal-option"><input type="checkbox" data-cal-option="encoderTable" ${encoderTable ? 'checked' : ''}> 生成并启用 1×–4× 编码器误差表</label>`
      : selected === 'identify'
        ? `<label class="cal-option"><input type="checkbox" data-cal-option="applyLoopInit" ${applyLoopInit ? 'checked' : ''}> 同步写入速度环初值（velocity_kp / ki）并启用反电势前馈</label>
           <div class="cal-option cal-bw-row"><span>目标速度环带宽</span><input type="number" data-cal-option="targetVelBw" min="3" max="80" step="1" value="${targetVelBwHz}" ${applyLoopInit ? '' : 'disabled'}><span>Hz</span><small>推荐 28.5 Hz（3–80 Hz）</small></div>`
        : '';
    const runs = latest.get(guideUI.sessionKey());
    const last = runs?.get(selected);
    const feedback = read?.status.state === 'fault' && read.status.cal_failure === 6
      ? '标定期间轴位置变化 6 码，门限 4 码。'
      : (last ? last.time + ' · ' + last.change : '');
    const saved = GuideTask.configurationSummary();
    const hasSaved = saved.savedCount !== null;
    const idle = canUseStoppedDevice(read?.status);
    const faulted = DeviceStatus.wireProtection(read?.status) === 'fault';
    const nav = PHASES.map(ph => {
      const ids = STEPS.filter(id => actions[id].phase === ph.id);
      return `<div class="cal-group">
        <div class="cal-phase-head"><h3>${ph.label}</h3><span class="cal-fixture ${ph.cls}">${ph.fixture}</span></div>
        ${ids.map(id => {
          const item = actions[id];
          const itemSt = stepStatus(id, p, read);
          return `<button type="button" data-cal-select="${id}" aria-pressed="${selected === id}">
            <span class="cal-nav-title"><span class="cal-step-num" data-tone="${itemSt}">${item.num}</span><strong>${item.title}</strong></span>
            <small>${summary(id, p)}</small>
          </button>`;
        }).join('')}
      </div>`;
    }).join('');

    let banner = '';
    if (flow.states[selected] === 'invalidated') {
      banner = `<div class="cal-state-banner is-invalid" role="alert"><strong>已失效需重标：</strong>${esc(flow.reasons[selected] || '上游参数已更新')}</div>`;
    } else if (flow.states[selected] === 'stale') {
      banner = `<div class="cal-state-banner is-stale" role="status"><strong>建议复测：</strong>${esc(flow.reasons[selected] || '上游参数已更新')}</div>`;
    }
    if (reason && !faulted) {
      const jumpBtn = blk.jump
        ? `<button type="button" data-cal-select="${blk.jump}">前往：${actions[blk.jump].num}. ${actions[blk.jump].title} ›</button>`
        : '';
      banner += `<div class="cal-state-banner is-blocked" role="status"><span><strong>前置未满足：</strong>${esc(reason)}</span>${jumpBtn}</div>`;
    }
    if (selected === 'cogging' && !reason && !flow.encoder_refined) {
      banner += `<div class="cal-state-banner is-hint">提示：建议先执行步骤 6（高阶滑行精修）再标定齿槽，避免重跑精修后齿槽表被停用。</div>`;
    }

    let plotHtml = '';
    if (selected === 'deadtime') plotHtml = deadtimePlot(config);
    else if (selected === 'sweep' || selected === 'encoder_refine' || selected === 'cogging') plotHtml = tablePlot(selected, config);
    else if (selected === 'identify') plotHtml = identifyPlot(p);

    const isRerun = flow.states[selected] === 'done' || flow.states[selected] === 'stale';
    const nextId = STEPS[a.num];
    const nextBtn = nextId && (flow.states[selected] === 'done' || flow.states[selected] === 'skipped')
      ? `<button type="button" data-cal-select="${nextId}">下一步：${actions[nextId].num}. ${actions[nextId].title} →</button>`
      : '';
    const skipBtn = a.optional
      ? `<button type="button" data-cal-action="skip" ${!idle ? 'disabled' : ''}>跳过此步</button>`
      : '';

    const metricList = metrics(selected, p);
    const saveText = verifyMessage || (!read
      ? '等待读取 RAM'
      : saved.saved
        ? '当前 RAM 与已保存快照一致'
        : runs?.size
          ? '标定结果已写入 RAM，尚未保存到 Flash。'
          : '保存整份 RAM 配置，包含两张补偿表。');
    const runBtnLabel = isRerun ? '重跑本步' : (selected === 'identify' || selected === 'deadtime' ? '开始辨识' : '开始标定');

    return `<section class="cal-page">
      <header class="cal-top">
        <h2>标定校准</h2>
        <div class="cal-top-actions">
          <span class="cal-demo-group" role="group" aria-label="原型流程演练">
            <button type="button" data-cal-demo="fresh" aria-pressed="${activeDemoMode === 'fresh'}" ${!guideUI.isConnected() ? 'disabled' : ''}>从零演练</button>
            <button type="button" data-cal-demo="done" aria-pressed="${activeDemoMode === 'done'}" ${!guideUI.isConnected() ? 'disabled' : ''}>已标完</button>
          </span>
          <button type="button" data-cal-action="open-params" ${!guideUI.isConnected() || guideUI.isBusy() ? 'disabled' : ''}>标定参数…</button>
          <button type="button" data-cal-action="read" ${!guideUI.isConnected() || guideUI.isBusy() ? 'disabled' : ''}>读取 RAM</button>
        </div>
      </header>
      ${faulted ? `<div class="cal-fault" role="alert"><span><strong>${read.status.cal_failure === 6 ? '标定失败 · 检测到轴移动' : '设备故障已锁存'}</strong><small>fault=${esc(read.status.fault ?? '未读')} · board_fault=${esc(read.status.board_fault ?? '未读')} · cal_failure=${esc(read.status.cal_failure ?? '未读')}</small></span><button data-cal-action="clear" ${canUseStoppedDevice(read.status, true) ? '' : 'disabled'}>清除故障</button></div>` : ''}
      <div class="cal-layout"><nav class="cal-list" aria-label="标定步骤">${nav}</nav>
      <article class="cal-detail">
        <div class="cal-title">
          <h3><span class="cal-title-num">${a.num}</span> ${a.title} <span class="cal-owner-tag ${a.owner === 'fw' ? 'is-fw' : 'is-host'}">${a.ownerLabel}</span></h3>
          <span class="cal-ready" data-tone="${meta.tone}">${meta.label}</span>
        </div>
        ${banner}
        <p class="cal-description">${a.description}</p>
        <div class="cal-decouple">
          <div><strong class="is-iso">执行期隔离（防重复补偿）</strong><p>${a.isolate}</p></div>
          <div><strong class="is-inv">重跑下游影响</strong><p>${a.invalidation}</p></div>
        </div>
        <section class="cal-results">
          <div class="cal-section-head"><h4>当前 RAM</h4><span>${p ? summary(selected, p) : ''}</span></div>
          <dl class="cal-metrics" style="grid-template-columns:repeat(${metricList.length},minmax(0,1fr))">${metricList.map(([label, value, unit]) =>
            `<div><dt>${label}</dt><dd>${value} <small>${unit}</small></dd></div>`).join('')}</dl>
          ${plotHtml}
        </section>
        <section class="cal-prep">
          <h4>执行条件</h4><p>${a.setup}</p>${optionHtml}${effect ? `<p class="cal-effect">${effect}</p>` : ''}
        </section>
        <div class="cal-run">
          <button type="button" class="primary" data-cal-action="prepare" ${reason ? 'disabled' : ''}>${runBtnLabel}</button>
          ${skipBtn}${nextBtn}
          <span role="status">${esc(feedback)}</span>
        </div>
      </article></div>
      <footer class="cal-footer">
        <div><strong>配置保存</strong><span>${esc(saveText)}</span></div>
        <div class="cal-footer-actions">
          ${hasSaved ? `<button type="button" data-cal-action="verify" ${!idle ? 'disabled' : ''}>重启读回核对</button>` : ''}
          <button type="button" data-cal-action="save" ${!idle || saved.saved ? 'disabled' : ''}>保存到 Flash</button>
        </div>
      </footer>
    </section>`;
  }

  document.addEventListener('input', e => {
    const input = e.target.closest('[data-cal-param]');
    if (!input) return;
    const key = input.dataset.calParam;
    const n = Number(input.value);
    if (Number.isFinite(n)) paramDraft[key] = n;
    updateParamsFooterInPlace();
  });

  document.addEventListener('click', e => {
    const demoBtn = e.target.closest('[data-cal-demo]');
    if (demoBtn && !demoBtn.disabled) {
      activeDemoMode = demoBtn.dataset.calDemo;
      GuideTask.resetCalibrationDemo(activeDemoMode);
      selected = activeDemoMode === 'fresh' ? 'zero' : 'sweep';
      verifyMessage = '';
      latest.delete(guideUI.sessionKey());
      window.render();
      return;
    }
    const b = e.target.closest('[data-cal-select], [data-cal-action]');
    if (!b || b.disabled) return;
    if (b.dataset.calSelect) { selected = b.dataset.calSelect; window.render(); return; }
    const read = GuideTask.deviceState().readback, a = actions[selected];
    switch (b.dataset.calAction) {
      case 'open-params':
        openParams();
        return;
      case 'close-params':
        closeParams();
        return;
      case 'reset-params':
        writtenSession = null;
        for (const [key, , , , , , decimals, fallback] of CAL_PARAM_SPECS) {
          paramDraft[key] = fallback;
          const el = document.getElementById('cal-param-' + key);
          if (el) el.value = fmt(fallback, decimals);
        }
        updateParamsFooterInPlace();
        return;
      case 'apply-params':
        if (!canEditParams()) return;
        GuideTask.updateCalibrationParams(paramDraft);
        writtenSession = guideUI.sessionKey();
        syncParamDraftFromReadback();
        updateParamsFooterInPlace();
        return;
      case 'clear':
        if (!canUseStoppedDevice(read?.status, true)) return;
        GuideTask.clearCalibrationFault();
        GuideTask.refreshDevice();
        break;
      case 'read':
        verifyMessage = '';
        GuideTask.refreshDevice();
        break;
      case 'skip':
        if (GuideTask.skipCalibrationStep(selected)) {
          const next = STEPS[a.num];
          if (next) selected = next;
        }
        break;
      case 'prepare': {
        if (block(read)) return;
        const effect = actionEffect(selected);
        guideUI.dialog(`${a.num}. ${a.title}`, `<p>${a.setup}</p><p><strong>隔离：</strong>${a.isolate}</p>${effect ? '<p>' + effect + '</p>' : ''}
          <div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-cal-action="run">确认并模拟执行</button></div>`);
        return;
      }
      case 'run': {
        guideUI.closeDialog();
        if (block(read)) break;
        const kinds = fwKinds(selected);
        let invalidList = [], staleList = [];
        for (const k of kinds) {
          const res = GuideTask.applyCalibration(k, { applyLoopInit });
          if (res?.invalidated) invalidList = invalidList.concat(res.invalidated);
          if (res?.staled) staleList = staleList.concat(res.staled);
        }
        const after = summary(selected, GuideTask.refreshDevice().readback.configuration.scalars);
        const notes = [after];
        if (invalidList.length) notes.push('已失效：' + [...new Set(invalidList)].map(id => actions[id].num + '.' + actions[id].title).join('、'));
        if (staleList.length) notes.push('建议复测：' + [...new Set(staleList)].map(id => actions[id].num + '.' + actions[id].title).join('、'));
        const key = guideUI.sessionKey();
        if (!latest.has(key)) latest.set(key, new Map());
        latest.get(key).set(selected, { time: new Date().toLocaleTimeString('zh-CN', { hour12: false }), change: notes.join(' ｜ ') });
        verifyMessage = '';
        break;
      }
      case 'save':
        guideUI.dialog('保存到 Flash', '<p>将当前 RAM 的完整配置写入模拟 Flash，包括标量参数、编码器误差表和齿槽补偿表。</p><div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-cal-action="confirm-save">确认保存</button></div>');
        return;
      case 'confirm-save':
        guideUI.closeDialog();
        if (GuideTask.saveConfiguration()) verifyMessage = '整份配置已保存到模拟 Flash。';
        break;
      case 'verify':
        guideUI.dialog('重启读回核对', '<p>模拟断电重启后全量读回配置，逐键核对标量与两张 256 点表。</p><div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-cal-action="confirm-verify">确认核对</button></div>');
        return;
      case 'confirm-verify': {
        guideUI.closeDialog();
        const res = GuideTask.verifyConfiguration();
        verifyMessage = res?.matches
          ? `模拟重启后，全部 ${res.count} 个标量与 ${res.tableCount} 张 ${res.tableSize} 点表一致。`
          : '未找到保存快照或存在配置差异。';
        break;
      }
    }
    window.render();
  });

  document.addEventListener('change', e => {
    if (e.target.matches('[data-gh-link], [data-gh-scenario]')) {
      writtenSession = null;
      demoBooted = false;
      return;
    }
    if (e.target.closest('[data-cal-option="encoderTable"]')) {
      encoderTable = Boolean(e.target.checked);
      window.render();
    } else if (e.target.closest('[data-cal-option="applyLoopInit"]')) {
      applyLoopInit = Boolean(e.target.checked);
      window.render();
    } else if (e.target.closest('[data-cal-option="targetVelBw"]')) {
      const n = Number(e.target.value);
      if (Number.isFinite(n)) targetVelBwHz = Math.min(80, Math.max(3, n));
    }
  });

  // 256 点表悬停十字游标
  document.addEventListener('pointermove', e => {
    const svg = e.target.closest?.('svg[data-cal-plot]');
    if (!svg) return;
    const key = svg.dataset.calPlot;
    const config = GuideTask.deviceState().readback?.configuration;
    const values = config?.tables?.[key];
    if (!values?.length) return;
    const rect = svg.getBoundingClientRect();
    const svgX = ((e.clientX - rect.left) / Math.max(1, rect.width)) * 710;
    const left = 62, right = 683, mid = 70, amp = 44;
    const frac = Math.min(1, Math.max(0, (svgX - left) / (right - left)));
    const idx = Math.min(values.length - 1, Math.round(frac * values.length));
    const cx = left + (right - left) * (frac * values.length >= values.length - 0.5 ? 1 : idx / values.length);
    const vRaw = values[idx];
    const encoder = key === 'encoder_correction';
    const scale = encoder ? config.scalars.encoder_correction_scale_turns * 360 : config.scalars.cogging_scale_a * 1000;
    const maxCode = encoder ? 127 : 32767;
    const cy = mid - (amp * vRaw) / maxCode;
    const physVal = (vRaw / maxCode) * scale;
    const deg = (idx / values.length) * 360;
    const unit = encoder ? '°' : 'mA';
    const lineEl = svg.querySelector('.cal-cursor-line');
    const dotEl = svg.querySelector('.cal-cursor-dot');
    if (lineEl) { lineEl.setAttribute('x1', cx.toFixed(1)); lineEl.setAttribute('x2', cx.toFixed(1)); lineEl.hidden = false; }
    if (dotEl) { dotEl.setAttribute('cx', cx.toFixed(1)); dotEl.setAttribute('cy', cy.toFixed(1)); dotEl.hidden = false; }
    const readout = svg.closest('.cal-plot')?.querySelector('[data-cal-readout]');
    if (readout) readout.textContent = `θ = ${deg.toFixed(1)}° (#${idx}) · ${physVal >= 0 ? '+' : ''}${fmt(physVal)} ${unit}`;
  });

  document.addEventListener('pointerout', e => {
    const svg = e.target.closest?.('svg[data-cal-plot]');
    if (!svg || (e.relatedTarget && svg.contains(e.relatedTarget))) return;
    const lineEl = svg.querySelector('.cal-cursor-line');
    const dotEl = svg.querySelector('.cal-cursor-dot');
    if (lineEl) lineEl.hidden = true;
    if (dotEl) dotEl.hidden = true;
    const readout = svg.closest('.cal-plot')?.querySelector('[data-cal-readout]');
    if (readout) readout.textContent = '机械角度 · 256 点（悬停读数）';
  });

  window.CalibrationGuide = { render: renderPage, selectTask, openParams, taskId: id => TASK_BY_ID[id] || '' };
})();
