/** @file 标定页：7 步标定加“保存到 Flash”和“重启读回核对”，每次只执行选中的一步，结果进 RAM，不自动开始下一步。 */
(() => {
  'use strict';

  const PHASES = [
    { id: 'A', label: '关桥静态', fixture: '不用工装' },
    { id: 'B', label: '锁轴电气', fixture: '锁紧轴' },
    { id: 'C', label: '松轴旋转', fixture: '松开锁轴，卸下外载' },
    { id: 'D', label: '收尾', fixture: '' }
  ];

  // doing 是执行中的说明，error 是没有通过时的处理办法；limits 是本步用到、可就地修改的限值。
  const STEPS = {
    zero: {
      num: 1, phase: 'A', owner: '固件内置', title: '三相电流校零', verb: '开始标定', limits: [],
      description: '在关桥零电流下测 A、B、C 三相的 ADC 零偏，作为后面所有电流测量的基准。',
      setup: '轴静止，三相实际电流为零',
      doing: '正在关桥测量，轴不会动',
      error: '零偏波动超过允许范围，结果没有写入 RAM。确认三相没有电流后重跑。',
      isolate: 'PWM 全关，不启用任何补偿。'
    },
    rl: {
      num: 2, phase: 'B', owner: '固件内置', title: '相电阻与相电感', verb: '开始标定',
      limits: ['calibration_voltage_v', 'calibration_current_a', 'calibration_settle_s', 'calibration_resistance_target_a', 'calibration_resistance_max_beta_ratio'],
      description: '先用两档电压的稳态电流差算相电阻，再用电流瞬态算相电感。电阻失败时不再测电感。',
      setup: '电机轴已锁紧，晃动小于 4 码（0.088°），可随时断电',
      doing: '正在锁轴通电，轴不应转动',
      error: '测阻窗口内转轴移动过大，结果没有写入 RAM。锁紧轴后重跑。',
      isolate: '开环 αβ 脉冲，不走电流环和死区补偿。'
    },
    deadtime: {
      num: 3, phase: 'B', owner: '上位机，可选', title: '死区电压辨识', verb: '开始辨识', optional: true,
      limits: ['calibration_voltage_v', 'calibration_current_a'],
      description: '和第 2 步共用一次锁轴。正反双向扫小电流，拟合过零处的电压台阶，得出死区补偿。',
      setup: '轴仍然锁紧，刚测完相电阻',
      doing: '正在锁轴扫小电流，轴不应转动',
      error: '拟合质量不够，原来的补偿值已恢复。锁紧轴后重跑，或跳过此步。',
      isolate: '临时把死区补偿清零，失败或取消时自动恢复。'
    },
    sweep: {
      num: 4, phase: 'C', owner: '固件内置', title: '换相与低阶编码器', verb: '开始标定',
      limits: ['calibration_voltage_v', 'calibration_current_a', 'calibration_speed_turns_s'],
      description: '正反向慢速扫转，确定编码器方向和换相偏置，同时生成保留 1×–4× 谐波的角度校正表。',
      setup: '已松开锁轴并卸除外载，极对数核对过，正反方向都能转一圈以上',
      doing: '正在开环扫转，轴会转动',
      error: '正反方向的偏置对不上，结果没有写入 RAM。检查外载和极对数后重跑。',
      isolate: '开环电压矢量拖动，旁路旧编码器表、齿槽表和前馈。'
    },
    identify: {
      num: 5, phase: 'C', owner: '上位机，500 Hz 推流', title: '电磁与机械参数辨识', verb: '开始辨识', limits: ['current_limit_a'],
      description: '用正反 Iq 脉冲拉速，再零电流滑行，一次测出 Kt、正反向摩擦和转动惯量 J，并算出速度环初值。',
      setup: '轴空载自由旋转，没有重力或恒定外载',
      doing: '正在加速和滑行，轴会快速转动',
      error: 'Kt 拟合质量不够，结果没有写入 RAM。去掉恒定外载后重跑。',
      isolate: '临时关闭齿槽补偿，旁路摩擦和惯量前馈。'
    },
    encoder_refine: {
      num: 6, phase: 'C', owner: '固件内置，推荐', title: '编码器高阶滑行精修', verb: '开始标定', recommended: true, limits: ['calibration_current_a'],
      description: '正反向拉速后关桥滑行，按原始码过格的耗时，在第 4 步的基础上补上 5× 以上的高阶误差。',
      setup: '轴空载，留足双向滑行减速空间',
      doing: '正在拉速后关桥滑行，轴会快速转动',
      error: '滑行段太短，结果没有写入 RAM。确认空载后重跑。',
      isolate: '测量窗口完全关桥，零电流、零前馈。'
    },
    cogging: {
      num: 7, phase: 'C', owner: '固件内置，推荐', title: '齿槽力矩标定', verb: '开始标定', recommended: true,
      limits: ['calibration_current_a', 'calibration_speed_turns_s'],
      description: '正反向闭环扫转，在 256 个机械位置学习抵消齿槽力矩的补偿电流。',
      setup: '已卸除周期性负载，双向都有多圈行程',
      doing: '正在闭环扫转，轴会转动',
      error: '扫转跟踪误差过大，结果没有写入 RAM。检查外载后重跑。',
      isolate: '关闭旧齿槽表并清零前馈，正反均值抵消摩擦。'
    },
    save: {
      num: '存', phase: 'D', owner: '断电前必做', title: '保存到 Flash', verb: '保存到 Flash', limits: [],
      description: '把 RAM 的全部参数和两张 256 点补偿表写进 Flash。没保存的结果断电就丢。',
      isolate: '要求关桥。保存后按板卡 UID 留一份快照，用来核对。', impact: '覆盖 Flash 里的旧配置。'
    },
    verify: {
      num: '核', phase: 'D', owner: '人工重启后', title: '重启读回核对', verb: '开始核对', limits: [],
      description: '人工断电重启并重新连接后，逐项比对全部标量和两张补偿表。',
      setup: '已断电重启，并重新连接了这块板卡',
      doing: '正在只读比对，轴不会动',
      isolate: '只读，不改 RAM 和 Flash。', impact: '不影响任何步骤。'
    }
  };
  const IDS = Object.keys(STEPS);
  const LIMIT_NAMES = {
    calibration_voltage_v: '电压上限', calibration_current_a: '电流上限', calibration_settle_s: '稳定等待', calibration_speed_turns_s: '扫转转速',
    current_limit_a: '运行限流', calibration_resistance_target_a: '测阻电流', calibration_resistance_max_beta_ratio: '正交比上限'
  };

  const STEP_BY_TASK = {
    'sense.zero': 'zero', 'cal.r': 'rl', 'cal.l': 'rl', 'cal.rl': 'rl', 'cal.deadtime': 'deadtime',
    'cal.commutation': 'sweep', 'cal.encoder-basic': 'sweep', 'cal.encoder': 'sweep', 'cal.sweep': 'sweep',
    'cal.identify': 'identify', 'cal.encoder-refine': 'encoder_refine',
    'algorithm.cogging-calibration': 'cogging', 'config.save': 'save'
  };

  const RUN_TICK_MS = 100;
  const RUN_STEP = 0.04;
  const STOP_DELAY_MS = 500;

  let selected = urlParams.get('calFault') === 'motion' ? 'rl'
    : { fresh: 'zero', blocked: 'encoder_refine', done: 'cogging' }[urlParams.get('calDemo')] || 'identify';
  let confirmed = false, redoing = false, failure = '';
  let run = null; // 执行中：{ progress, stopping, timer }
  let encoderTable = true;
  let applyLoopInit = true;
  let targetVelBwHz = 28.5;

  const fmt = (value, places = 3) => String(Number(Number(value).toFixed(places)));
  const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
  const flowState = () => GuideTask.calibrationFlowState();
  const label = id => `第 ${STEPS[id].num} 步`;

  function fwKinds(id) {
    if (id === 'rl') return ['r', 'l'];
    if (id === 'sweep') return [encoderTable ? 'encoder' : 'commutation'];
    return [id];
  }

  /** 前置条件缺项，返回 { reason, step }；step 是要先去做的标定步骤。 */
  function blockerFor(id) {
    if (id === 'save' || id === 'verify' || id === 'zero') return null;
    const p = GuideTask.ram();
    if (p.soft_min_turns < p.soft_max_turns) return { reason: '软行程已启用，不能执行带电标定。' };
    const first = GuideTask.configurationBlockers(fwKinds(id)[0])[0];
    return first ? { reason: first.reason, step: STEP_BY_TASK[first.id] } : null;
  }

  /** 已完成步骤在列表里的一句结果。 */
  function summary(id, p) {
    const flow = flowState();
    if (flow.states[id] === 'skipped') return '已跳过';
    switch (id) {
      case 'zero':
        return '三相有效';
      case 'rl':
        return fmt(p.phase_resistance_ohm) + ' Ω · ' + fmt(p.phase_inductance_h * 1000) + ' mH';
      case 'deadtime':
        return fmt(p.deadtime_comp_v, 3) + ' V';
      case 'sweep':
        return p.encoder_correction_enabled ? (flow.encoder_refined ? '1–16× 表' : '1–4× 表') : '无表';
      case 'identify':
        return 'Kt ' + fmt(p.torque_constant_nm_per_a, 4);
      case 'encoder_refine':
        return '256 点已精修';
      case 'cogging':
        return '±' + fmt(p.cogging_scale_a * 1000, 0) + ' mA';
    }
  }

  function metrics(id, p) {
    const flow = flowState();
    const value = (key, scale = 1, places = 3) => p ? fmt(p[key] * scale, places) : '—';
    const dir = !p?.commutation_calibrated ? '—' : p.direction > 0 ? '+1' : '−1';
    const offset = p?.commutation_calibrated ? value('electrical_offset_rad', 1, 4) : '—';
    switch (id) {
      case 'zero':
        return ['a', 'b', 'c'].map((phase, i) => [phase.toUpperCase() + ' 相零偏',
          p && (p.current_zero_valid_mask & (1 << i)) ? value('offset_' + phase, 1, 1) : '—', '码']);
      case 'rl':
        return [
          ['相电阻 R', p?.phase_resistance_ohm ? value('phase_resistance_ohm') : '—', 'Ω'],
          ['相电感 L', p?.phase_inductance_h ? value('phase_inductance_h', 1000) : '—', 'mH']
        ];
      case 'deadtime': {
        const vmax = p ? p.deadtime_ns * 1e-9 * p.pwm_hz * p.bus_voltage_v : 0.0496;
        return [
          ['死区补偿', value('deadtime_comp_v'), 'V'],
          ['硬件理论上限', fmt(vmax, 3), 'V'],
          ['补偿过渡', value('deadtime_blend_a', 1, 2), 'A']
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
          ['力矩常数 Kt', p?.torque_constant_nm_per_a ? value('torque_constant_nm_per_a', 1, 4) : '—', 'N·m/A'],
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
      default:
        return [['保存范围', '整份 RAM', ''], ['标量参数', p ? Object.keys(p).length : '—', '个'], ['补偿表', '2', '张']];
    }
  }

  function tablePlot(kind, config) {
    const encoder = kind === 'sweep' || kind === 'encoder_refine';
    const key = encoder ? 'encoder_correction' : 'cogging';
    const label = kind === 'encoder_refine' ? '精修后角度校正量（1×–16×）' : (encoder ? '角度校正量（1×–4×）' : '补偿电流');
    const unit = encoder ? '°' : 'mA';
    const flow = flowState();
    const readyToShow = kind === 'encoder_refine' ? flow.encoder_refined : Boolean(config?.scalars[key + '_enabled']);
    if (!readyToShow) return '';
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

  function deadtimePlot() {
    if (!['done', 'stale'].includes(flowState().states.deadtime)) return '';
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
    if (!(p.torque_constant_nm_per_a > 0)) return '';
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

  // ── 步骤列表 ─────────────────────────────────────────────────────────────

  /** 重跑当前步骤会影响、且已经有结果的下游步骤。 */
  function affected(next) {
    const { states } = flowState();
    return (GuideTask.DOWNSTREAM[selected] || []).filter(([id, state]) => state === next && ['done', 'stale'].includes(states[id])).map(([id]) => id);
  }

  function listNote(id, p) {
    if (!p) return ['', ''];
    const changes = GuideTask.pendingChanges().length, stage = GuideTask.verifyStage();
    if (run && id === selected) return ['执行中', 'warn'];
    if (redoing && affected('invalidated').includes(id)) return ['重跑后失效', 'warn'];
    if (redoing && affected('stale').includes(id)) return ['重跑后复测', 'warn'];
    if (id === 'save') return changes ? [`${changes} 项待保存`, 'warn'] : ['没有改动', ''];
    if (id === 'verify') return { wait: ['等重启', 'warn'], ready: ['可以核对', 'warn'] }[stage] || ['不用核对', ''];
    const state = flowState().states[id];
    if (state === 'stale') return ['建议复测', 'warn'];
    if (state === 'invalidated') return ['已失效', 'warn'];
    if (state === 'idle') return [STEPS[id].optional ? '可选' : STEPS[id].recommended ? '推荐' : '待标定', ''];
    return [summary(id, p), ''];
  }

  function stepList(p) {
    const { states } = flowState();
    const isDone = id => id === 'save' ? !GuideTask.pendingChanges().length : id === 'verify' ? !GuideTask.verifyStage() : ['done', 'stale'].includes(states[id]);
    return PHASES.map(phase => `<div class="cal-group">
      <div class="cal-phase-head"><h3>${phase.label}</h3><span>${phase.fixture}</span></div>
      ${IDS.filter(id => STEPS[id].phase === phase.id).map(id => {
        const [text, tone] = listNote(id, p);
        return `<button type="button" data-cal-select="${id}" aria-pressed="${selected === id}" ${run ? 'disabled' : ''}>
          <span class="cal-step-num" data-done="${Boolean(p) && isDone(id)}">${STEPS[id].num}</span><strong>${STEPS[id].title}</strong><small data-tone="${tone}">${esc(text)}</small></button>`;
      }).join('')}</div>`).join('');
  }

  // ── 当前步骤的操作框 ─────────────────────────────────────────────────────

  function headline(p) {
    if (run) return [run.stopping ? '停机中' : '执行中', 'hot'];
    if (!p) return ['未连接', 'warn'];
    if (guideUI.gate()) return ['暂时不能做', 'warn'];
    if (selected === 'save') return GuideTask.pendingChanges().length ? ['待保存', 'warn'] : ['已同步', 'ok'];
    if (selected === 'verify') return { wait: ['等重启', 'warn'], ready: ['可以核对', 'warn'] }[GuideTask.verifyStage()] || ['已同步', 'ok'];
    const state = flowState().states[selected];
    if (state === 'stale') return ['建议复测', 'warn'];
    if (state === 'done') return ['已完成', 'ok'];
    if (blockerFor(selected)) return ['还差前置步骤', 'warn'];
    return { invalidated: ['已失效', 'warn'], skipped: ['已跳过', 'ok'] }[state] || ['可以开始', 'ok'];
  }

  /** 当前步骤此刻不需要填表时的说明与唯一的去处；可以执行时返回 null。 */
  function advice() {
    const { act } = guideUI;
    const gate = guideUI.gate();
    if (gate) return gate;
    const changes = GuideTask.pendingChanges().length;
    if (selected === 'save') return changes || GuideTask.dirtyKeys().length ? null : { text: 'RAM 与 Flash 一致，没有要保存的改动。' };
    if (selected === 'verify') {
      if (GuideTask.verifyStage() === 'ready') return null;
      if (!GuideTask.verifyStage()) return { text: '没有等待核对的保存记录。' };
      if (changes) return { text: `保存之后又有 ${changes} 项改动，断电就丢。先保存一次，再断电核对。`, label: '保存到 Flash', attr: act('ask:save') };
      return { text: '先断开连接，给板卡断电再上电，然后重新连接。连上同一块板卡后就能核对。', label: '断开，准备重启', attr: act('disconnect') };
    }
    const { states, reasons } = flowState();
    const done = ['done', 'stale'].includes(states[selected]);
    if (done && !redoing) {
      const next = IDS.find(id => STEPS[id].num > STEPS[selected].num && ['idle', 'invalidated'].includes(states[id])) || (changes ? 'save' : '');
      const refit = next && next !== 'save' && STEPS[next].phase !== STEPS[selected].phase
        ? `下一步要换工装：${PHASES.find(ph => ph.id === STEPS[next].phase).fixture}。` : '';
      return {
        text: (reasons[selected] || '结果已读回 RAM。') + refit, redo: true,
        label: next === 'save' ? '去保存到 Flash' : next ? '下一步：' + STEPS[next].title : '', attr: `data-cal-select="${next}"`
      };
    }
    const blocker = blockerFor(selected);
    if (!blocker) return null;
    return { text: blocker.reason + '。', label: blocker.step ? '去' + label(blocker.step) : '', attr: `data-cal-select="${blocker.step}"` };
  }

  function limitInputs(off) {
    const { limits } = STEPS[selected];
    if (!limits.length) return '';
    const dirty = GuideTask.dirtyKeys();
    return `<div class="cal-limits"><span>本步限值</span>${limits.map(key => {
      const meta = GuideTask.PARAM_META[key];
      return `<label>${LIMIT_NAMES[key]}<input type="number" data-cal-limit="${key}" min="${meta.min}" max="${meta.max}" step="any" value="${GuideTask.draftValue(key)}" class="${dirty.includes(key) ? 'is-dirty' : ''}" ${off ? 'disabled' : ''}>${meta.unit}</label>`;
    }).join('')}</div>`;
  }

  function options() {
    if (selected === 'sweep') return `<label class="cal-option"><input type="checkbox" data-cal-option="encoderTable" ${encoderTable ? 'checked' : ''}> 同时生成并启用 1×–4× 角度校正表</label>`;
    if (selected === 'identify') return `<div class="cal-option"><label><input type="checkbox" data-cal-option="applyLoopInit" ${applyLoopInit ? 'checked' : ''}> 同时写入速度环初值，并启用反电势前馈</label>
      <label>目标带宽 <input type="number" data-cal-option="targetVelBw" min="3" max="80" step="1" value="${targetVelBwHz}" ${applyLoopInit ? '' : 'disabled'}> Hz</label></div>`;
    if (selected === 'cogging' && !flowState().encoder_refined) return '<p class="cal-hint">建议先做第 6 步。之后再精修编码器，这张齿槽表会被停用。</p>';
    return '';
  }

  function redoImpact() {
    const names = ids => ids.map(id => STEPS[id].num).join('、');
    const dead = affected('invalidated'), stale = affected('stale');
    if (!dead.length && !stale.length) return '重跑会覆盖这一步现在的结果，不影响其他步骤。';
    return '重跑后' + [dead.length ? `第 ${names(dead)} 步的结果失效` : '', stale.length ? `第 ${names(stale)} 步建议复测` : ''].filter(Boolean).join('，') + '。';
  }

  function runForm() {
    const { button, act } = guideUI;
    const step = STEPS[selected];
    const { states, reasons } = flowState();
    if (selected === 'save') {
      const changes = GuideTask.pendingChanges().length;
      return `<div class="cal-row"><span>${changes ? `${changes} 项改动只在 RAM 里，断电就丢。` : '有新值还没写入 RAM。'}</span>${button(step.verb, act('ask:save'), 'primary gh-big')}</div>`;
    }
    const writing = GuideTask.writeState() === 'busy';
    const limitDirty = GuideTask.dirtyKeys().some(key => step.limits.includes(key));
    const main = writing ? button('写入中…', '', 'primary gh-big', true)
      : limitDirty ? button('先把限值写入 RAM', act('write'), 'primary gh-big')
        : button(redoing ? '确认重跑' : step.verb, 'data-cal-action="run"', 'primary gh-big', !confirmed);
    const warning = redoing ? redoImpact() : states[selected] === 'invalidated' ? reasons[selected] : '';
    return `${warning ? `<p class="cal-warn">${warning}</p>` : ''}${options()}
      <div class="cal-row"><label class="cal-confirm"><input type="checkbox" data-cal-confirm ${confirmed ? 'checked' : ''}>${step.setup}</label>
        ${step.optional && states[selected] === 'idle' ? button('跳过此步', 'data-cal-action="skip"', 'gh-big') : ''}
        ${redoing ? button('不重跑', 'data-cal-action="keep"', 'gh-big') : ''}${main}</div>`;
  }

  function actionBox() {
    const { button } = guideUI;
    const info = run ? null : advice();
    let content;
    if (run) {
      const text = Math.round(run.progress * 100) + '%';
      content = `<div class="cal-row"><div class="cal-progress"><div><strong>${run.stopping ? '正在停机并确认关桥…' : STEPS[selected].doing}</strong><span class="mono" data-cal-progress>${text}</span></div>
        <div class="cal-bar"><i style="width:${text}"></i></div></div>${button(run.stopping ? '停机中' : '取消动作', guideUI.act('stop'), 'gh-big', run.stopping)}</div>`;
    } else if (info) {
      content = `<div class="cal-row"><span>${esc(info.text)}</span>${info.redo ? button('重跑本步', 'data-cal-action="redo"', 'gh-big') : ''}${info.label ? button(info.label, info.attr, 'primary gh-big') : ''}</div>`;
    } else content = runForm();
    return `<div class="cal-box" data-danger="${Boolean(info?.danger)}">
      ${failure && !run ? `<p class="cal-error" role="alert"><strong>上次没有通过。</strong>${failure}</p>` : ''}${content}${limitInputs(Boolean(run || guideUI.gate()))}</div>`;
  }

  function impactText() {
    const rows = GuideTask.DOWNSTREAM[selected];
    if (STEPS[selected].impact) return STEPS[selected].impact;
    if (!rows) return selected === 'cogging' ? '这是最后一步标定，没有下游。' : '不影响角度表和齿槽表。';
    const pick = state => rows.filter(row => row[1] === state).map(([id]) => STEPS[id].num).join('、');
    return [['invalidated', '步失效'], ['stale', '步建议复测']].filter(([state]) => pick(state)).map(([state, text]) => `第 ${pick(state)} ${text}`).join('，') + '。';
  }

  function render() {
    const config = GuideTask.deviceState().readback?.configuration, p = config?.scalars;
    const step = STEPS[selected];
    const [state, tone] = headline(p);
    const plot = !p ? '' : selected === 'deadtime' ? deadtimePlot() : selected === 'identify' ? identifyPlot(p)
      : ['sweep', 'encoder_refine', 'cogging'].includes(selected) ? tablePlot(selected, config) : '';
    return `<div class="cal-page"><nav class="gh-card cal-list" aria-label="标定步骤">${stepList(p)}</nav>
      <article class="gh-card cal-detail" aria-label="当前步骤">
        <header><div class="cal-title"><h1>${Number(step.num) ? step.num + '. ' : ''}${step.title}</h1><span>${step.owner}</span><strong data-tone="${tone}">${state}</strong></div>
          <p>${step.description}</p></header>
        ${actionBox()}
        <dl class="cal-metrics">${metrics(selected, p).map(([name, value, unit]) => `<div><dt>${name}</dt><dd>${value} <small>${unit}</small></dd></div>`).join('')}</dl>
        ${plot}
        <footer><div><strong>执行期间</strong><p>${step.isolate}</p></div><div><strong>重跑的影响</strong><p>${impactText()}</p></div></footer>
      </article></div>`;
  }

  // ── 执行 ─────────────────────────────────────────────────────────────────

  function settle() {
    clearInterval(run?.timer);
    run = null; confirmed = false;
  }
  function begin() {
    failure = '';
    run = { progress: 0, stopping: false, timer: setInterval(tick, RUN_TICK_MS) };
    window.render();
  }
  function tick() {
    run.progress += RUN_STEP;
    if (run.progress > 0.6 && selected !== 'verify' && guideUI.takeDemoEvent('cal-fail')) {
      settle();
      failure = STEPS[selected].error;
      return window.render();
    }
    if (run.progress >= 1) return finish();
    const text = Math.round(run.progress * 100) + '%';
    const readout = document.querySelector('[data-cal-progress]');
    if (!readout) return;
    readout.textContent = text;
    document.querySelector('.cal-bar i').style.width = text;
  }
  function finish() {
    settle();
    redoing = false;
    if (selected === 'verify') {
      const differences = GuideTask.verifyConfiguration();
      guideUI.say(differences.length ? `有 ${differences.length} 项和保存快照不一致：${differences.join('、')}。重新保存后再核对一次。` : '重启后的配置和保存快照完全一致。');
    } else for (const kind of fwKinds(selected)) GuideTask.applyCalibration(kind, { applyLoopInit });
    window.render();
  }
  /** 停机并放弃本步，不写入任何结果。 */
  function cancel() {
    clearInterval(run.timer);
    run.stopping = true;
    window.render();
    setTimeout(() => {
      if (!run) return;
      settle();
      guideUI.say('已取消并确认关桥。本步没有写入结果，RAM 没有改动。');
      window.render();
    }, STOP_DELAY_MS);
  }
  /** 立即中止（急停、保护或断线），结果作废。 */
  function halt() {
    settle();
    redoing = false;
  }
  function select(id) {
    selected = id;
    confirmed = false; redoing = false; failure = '';
  }

  document.addEventListener('click', e => {
    const b = e.target.closest('[data-cal-select], [data-cal-action]');
    if (!b || b.disabled) return;
    if (b.dataset.calSelect) select(b.dataset.calSelect);
    else switch (b.dataset.calAction) {
      case 'run': return begin();
      case 'redo': redoing = true; confirmed = false; break;
      case 'keep': redoing = false; confirmed = false; break;
      case 'skip':
        GuideTask.skipCalibrationStep(selected);
        select(IDS[IDS.indexOf(selected) + 1]);
        break;
    }
    window.render();
  });

  document.addEventListener('change', e => {
    const input = e.target;
    if (input.matches('[data-cal-confirm]')) confirmed = input.checked;
    else if (input.matches('[data-cal-limit]')) {
      if (input.value !== '') GuideTask.setDraft(input.dataset.calLimit, input.value);
    } else if (input.matches('[data-cal-option="encoderTable"]')) encoderTable = input.checked;
    else if (input.matches('[data-cal-option="applyLoopInit"]')) applyLoopInit = input.checked;
    else if (input.matches('[data-cal-option="targetVelBw"]')) targetVelBwHz = Math.min(80, Math.max(3, Number(input.value) || 28.5));
    else return;
    window.render();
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

  window.CalibrationGuide = {
    render, select, cancel, halt,
    info: id => STEPS[id],
    /** 任务目录里的标定类任务对应哪一步；不是标定类任务时返回 undefined。 */
    stepOf: taskId => STEP_BY_TASK[taskId],
    running: () => Boolean(run),
    stopping: () => Boolean(run?.stopping),
    /** 当前动作是否真的给电机通电；校零和核对全程关桥。 */
    energized: () => Boolean(run) && selected !== 'zero' && selected !== 'verify'
  };
})();
