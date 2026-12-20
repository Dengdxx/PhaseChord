/**
 * @file 电机试转交互原型脚本。
 *
 * 三档联动结构（开环 / 电流 / 外环，外环含串联与单环两种实现）：左栏包含目标设定、往复阶跃激励器、
 * 电流/调制裕量与分组参数；右栏三轨同步示波器同时展示电流、转速与位置。
 */
(() => {
  'use strict';

  const DEFAULT_BENCH = Object.freeze({
    bus_voltage_v: 12.4,
    current_limit_a: 2.0,
    trip_current_a: 3.0,
    pole_pairs: 7,
    torque_constant_nm_per_a: 0.12,
  });

  const BENCH_META = Object.freeze({
    bus_voltage_v: { min: 6.0, max: 60.0, label: '母线电压', unit: 'V' },
    current_limit_a: { min: 0.2, max: 10.0, label: '运行限流', unit: 'A' },
    trip_current_a: { min: 0.5, max: 15.0, label: '过流跳闸', unit: 'A' },
    pole_pairs: { min: 1, max: 30, label: '极对数', unit: '', integer: true },
    torque_constant_nm_per_a: { min: 0, max: 5.0, label: '力矩常数 Kt', unit: 'N·m/A' },
  });

  const DEFAULT_INNER = Object.freeze({
    current_bandwidth_hz: 200,
    iq_slew_a_s: 0,
    deadtime_comp_v: 0.0,
    deadtime_blend_a: 0.1,
    ff_r: 0,
    ff_l: 0,
    ff_bemf: 0,
  });

  const INNER_NUM_META = Object.freeze({
    current_bandwidth_hz: { label: '电流带宽', unit: 'Hz', min: 20, max: 2000 },
    iq_slew_a_s: { label: 'Iq 变化率', unit: 'A/s', min: 0, max: 500 },
    deadtime_comp_v: { label: '死区补偿', unit: 'V', min: 0, max: 2.0 },
    deadtime_blend_a: { label: '补偿过渡', unit: 'A', min: 0.01, max: 2.0 },
  });

  // 串联与单环各自独有增益：只在本体系内写入 RAM 或重置，不触碰另一体系字段。
  const CASCADE_KEYS = Object.freeze([
    'velocity_kp',
    'velocity_ki',
    'velocity_integral_limit_nm',
    'cascade_position_kp',
  ]);
  const SINGLE_KEYS = Object.freeze([
    'position_kp',
    'position_ki',
    'position_kd',
    'position_integral_limit_nm',
  ]);
  // 两种外环共用的轨迹与保护约束：对应固件中的同一组配置字段。
  const SHARED_KEYS = Object.freeze([
    'trajectory_velocity_turns_s',
    'trajectory_accel_turns_s2',
    'torque_limit_nm',
    'velocity_limit_turns_s',
  ]);
  const IMP_KEYS = Object.freeze(['torque_limit_nm', 'velocity_limit_turns_s']);

  const DEFAULT_OUTER = Object.freeze({
    cascade_position_kp: 0,
    velocity_kp: 0,
    velocity_ki: 0,
    velocity_integral_limit_nm: 0,
    position_kp: 0.8,
    position_ki: 0.0,
    position_kd: 0.05,
    position_integral_limit_nm: 0.2,
    trajectory_velocity_turns_s: 20.0,
    trajectory_accel_turns_s2: 40.0,
    torque_limit_nm: 0.6,
    velocity_limit_turns_s: 20.0,
  });

  const OUTER_META = Object.freeze({
    velocity_kp: { label: '速度 Kp', unit: 'N·m/(rev/s)', min: 0, max: 50 },
    velocity_ki: { label: '速度 Ki', unit: 'N·m/rev', min: 0, max: 50 },
    velocity_integral_limit_nm: { label: '积分限幅', unit: 'N·m', min: 0, max: 10 },
    cascade_position_kp: { label: '位置 Kp', unit: 's⁻¹', min: 0, max: 50 },
    position_kp: { label: 'Kp', unit: 'N·m/rev', min: 0, max: 50 },
    position_ki: { label: 'Ki', unit: 'N·m/(rev·s)', min: 0, max: 50 },
    position_kd: { label: 'Kd', unit: 'N·m/(rev/s)', min: 0, max: 10 },
    position_integral_limit_nm: { label: '积分上限', unit: 'N·m', min: 0, max: 10 },
    trajectory_velocity_turns_s: { label: '移动限速', unit: 'rev/s', min: 0, max: 100 },
    trajectory_accel_turns_s2: { label: '轨迹加速度', unit: 'rev/s²', min: 0, max: 500 },
    torque_limit_nm: { label: '力矩上限', unit: 'N·m', min: 0, max: 10 },
    velocity_limit_turns_s: { label: '超速保护阈值', unit: 'rev/s', min: 0, max: 100 },
  });

  const SAMPLE_PERIOD_MS = 200;
  const CURVE_SAMPLE_DT_SEC = 0.02;
  const CURVE_TICK_MS = 40;
  const CURVE_SUBSTEPS = 20;
  const MAX_HISTORY_SAMPLES = 150;
  const HEARTBEAT_INTERVAL_MS = 75;
  const WATCHDOG_TIMEOUT_MS = 500;
  const STOP_RAMP_RATE_AS = 1.0;
  const STEP_PERIODS = [1.0, 2.0, 4.0];
  const CASCADE_EXAMPLE_GAINS = Object.freeze({
    velocity_kp: 0.08,
    velocity_ki: 0.35,
    velocity_integral_limit_nm: 0,
    cascade_position_kp: 6.0,
    trajectory_velocity_turns_s: 12.0,
    trajectory_accel_turns_s2: 60.0,
  });

  function getActiveKt() {
    return Math.max(0.01, uiState.benchApplied.torque_constant_nm_per_a || 0.12);
  }

  const esc = (text) =>
    typeof window.escapeHtml === 'function'
      ? window.escapeHtml(String(text ?? ''))
      : String(text ?? '')
          .replace(/&/g, '&amp;')
          .replace(/</g, '&lt;')
          .replace(/>/g, '&gt;');

  const escAttr = (text) =>
    typeof window.escapeAttr === 'function'
      ? window.escapeAttr(String(text ?? ''))
      : esc(text).replace(/"/g, '&quot;');

  const clamp = (val, min, max) => Math.min(max, Math.max(min, val));

  // 按实际有效位显示数值：按 7 位有效数字消除浮点尾差，去掉无意义尾零并避免科学计数法。
  const formatNumber = (val, opts) => {
    const n = Number(val);
    if (!Number.isFinite(n)) return '0';
    if (opts && opts.integer) return String(Math.round(n));
    if (n === 0) return '0';
    const cleaned = Number(n.toPrecision(7));
    if (cleaned === 0) return '0';
    const text = String(cleaned);
    if (!/[eE]/.test(text)) return text;
    const match = text.match(/^(-?)(\d+)(?:\.(\d+))?[eE]([+-]?\d+)$/);
    if (!match) return text;
    const [, sign, intPart, fracPart = '', expStr] = match;
    const exp = Number(expStr);
    const digits = intPart + fracPart;
    const dotPos = intPart.length + exp;
    if (dotPos <= 0) {
      return `${sign}0.${'0'.repeat(-dotPos)}${digits}`
        .replace(/(\.\d*?[1-9])0+$/, '$1')
        .replace(/\.0+$/, '');
    }
    if (dotPos >= digits.length) {
      return `${sign}${digits}${'0'.repeat(dotPos - digits.length)}`;
    }
    return `${sign}${digits.slice(0, dotPos)}.${digits.slice(dotPos)}`
      .replace(/(\.\d*?[1-9])0+$/, '$1')
      .replace(/\.0+$/, '');
  };

  const formatSigned = (val, digits = 2) => {
    const n = Number(val);
    if (!Number.isFinite(n)) return '0.' + '0'.repeat(digits);
    const absText = Math.abs(n).toFixed(digits);
    return n > 0.0005 ? `+${absText}` : n < -0.0005 ? `-${absText}` : '0.' + '0'.repeat(digits);
  };

  const SCOPE_WINDOWS = Object.freeze([5, 10, 30]);

  /** 统一坐标轴刻度格式：零值去尾零去符号，非零显式带 + / - 号（单位收纳至左栏通道信息）。 */
  const formatAxisTick = (val, decimals = 1) => {
    const n = Number(val);
    if (!Number.isFinite(n) || Math.abs(n) < 1e-6) return '0';
    const fixed = Math.abs(n).toFixed(decimals);
    if (Number(fixed) === 0) return '0';
    return `${n > 0 ? '+' : '-'}${fixed}`;
  };

  // 纯示波器视图交互状态，独立于模型状态 uiState 以便性能探针保持严格结构兼容。
  const scopeUi = {
    nonCurveWindowSec: 10, // 非曲线模式默认 10 s 视窗，适配默认 5 s 定时试转瞬态与停机斜坡
    streamRateHz: 200, // 串口精简推流频率（1–500 Hz），对齐 GuideSpinViewModel::streamRateHz
    frozen: false,
    frozenHistory: null,
    showRef: true,
    mutedTracks: { iq: false, speed: false, pos: false, err: false },
    hoverRatio: null, // 鼠标在画布内的相对横坐标 [0, 1]
    lockedRatio: null, // 点击锁定的游标相对横坐标 [0, 1]
  };

  function createEmptyHistory(iqRef = 0.5, speedRef = null, posRef = null, encoderValid = true, count = MAX_HISTORY_SAMPLES, windowSec = 30) {
    const arr = [];
    for (let i = 0; i < count; i += 1) {
      const t = count > 1 ? (i / (count - 1)) * windowSec : 0;
      arr.push({
        t,
        iq: 0,
        ref: iqRef,
        speedRps: encoderValid ? 0 : null,
        speedRef: encoderValid ? speedRef : null,
        posTurns: encoderValid ? 0 : null,
        posRef: encoderValid ? posRef : null,
        err: null,
      });
    }
    return arr;
  }

  const urlSearch = new URLSearchParams(location.search);
  const previewParam = urlSearch.get('spin');
  const outerParam = urlSearch.get('outer');
  const refDemoParam = urlSearch.get('refDemo') || '';
  const wantsImp = !refDemoParam && (urlSearch.has('impDemo') || previewParam === 'impedance' || outerParam === 'impedance');
  const initialMode = previewParam === 'open' || previewParam === 'current'
    ? previewParam
    : refDemoParam || wantsImp || previewParam === 'outer' || previewParam === 'cascade' || previewParam === 'single'
      ? 'outer'
      : 'current';
  const initialOuterView = wantsImp
    ? 'impedance'
    : previewParam === 'single' || outerParam === 'single'
      ? 'single'
      : 'cascade';
  const uiState = {
    scenarioId: 'verified',
    mode: initialMode,
    outerView: initialOuterView, // 'cascade' | 'single' | 'impedance'
    outerLoopMode: 1, // 设备 RAM 中生效的控制器：1 = 串联，0 = 单环
    outerCmd: 'pos', // 'pos' | 'vel'
    excitation: 'const', // 'const' | 'step' | 'sine' | 'triangle' | 'chirp'
    stepPeriodSec: 2.0,
    scopeWindowSec: 30,
    showErrorTrack: true,
    runSamples: [],
    lastMetrics: null,
    refDemoKind: refDemoParam,
    refDemoSeeded: false,

    iqTarget: 0.5,
    olVoltageV: 1.5,
    olSpeedRps: 6.0,
    olDir: 1,
    olUnit: 'rps', // 'rps' | 'rpm' | 'hz'
    velSpeedRps: 6.0,
    velDir: 1,
    velUnit: 'rps', // 'rps' | 'rpm'
    posMoveTurns: 1.0,
    durationMode: 'timed', // 'timed' | 'continuous'
    durationSec: 5.0,
    confirmed: false,

    benchApplied: { ...DEFAULT_BENCH },
    benchDraft: { ...DEFAULT_BENCH },
    innerApplied: { ...DEFAULT_INNER },
    innerDraft: { ...DEFAULT_INNER },
    outerApplied: { ...DEFAULT_OUTER },
    outerDraft: { ...DEFAULT_OUTER },

    phase: 'idle', // 'idle' | 'running' | 'stopping' | 'fault' | 'uncertain'
    activeMode: null,
    faultReason: '',
    uncertainReason: '',
    elapsedSec: 0,
    runStartMs: 0,
    heartbeatCount: 0,
    lastHeartbeatAgoMs: 0,
    currentIq: 0,
    currentIqRef: 0.5,
    currentId: 0,
    currentVq: 0,
    currentTorqueNm: 0,
    currentSpeedRps: 0,
    simRefVelRps: 0,
    simPosTurns: 0,
    simRefPosTurns: 0,
    simPosGoalTurns: 0,
    simIntegralNm: 0,
    busVoltageRead: DEFAULT_BENCH.bus_voltage_v,
    limitActive: false,
    hasRunTrace: false,

    simFlags: {
      remoteActive: false,
      encoderInvalid: false,
      cmdTimeout: false,
      linkLost: false,
      driveFault: false,
    },

    history: createEmptyHistory(0.5, null, null, true),
    tickTimer: null,
    tickIntervalMs: SAMPLE_PERIOD_MS,
    stopTimer: null,
  };

  // ── 外部上下文与阻断判定 ───────────────────────────────────────────────────

  function getHostContext() {
    const deviceState =
      window.GuideTask && typeof window.GuideTask.deviceState === 'function'
        ? window.GuideTask.deviceState()
        : { disconnected: false, initialChecks: [], linkFailed: false, unknown: false };
    const linkMode =
      window.guideUI && typeof window.guideUI.linkMode === 'function'
        ? window.guideUI.linkMode()
        : 'serial';
    const dailyBusy = false;
    const isUnknown =
      (window.guideUI && typeof window.guideUI.isUnknown === 'function' && window.guideUI.isUnknown()) ||
      Boolean(deviceState.unknown);
    const swapBlockers =
      window.GuideTask && typeof window.GuideTask.configurationBlockers === 'function'
        ? window.GuideTask.configurationBlockers('current')
        : [];
    const hasSwapBlocker = Array.isArray(swapBlockers) && swapBlockers.length > 0;
    const needsCalibration = deviceState.initialChecks.length > 0 || hasSwapBlocker;
    const disconnected = Boolean(deviceState.disconnected);
    const linkDown = Boolean(deviceState.linkFailed) || uiState.simFlags.linkLost;
    const wireStatus = deviceState.readback?.status;

    return {
      linkMode,
      disconnected,
      linkDown,
      offline: disconnected || linkDown,
      unknown: isUnknown,
      wireStatus,
      protection: window.DeviceStatus?.wireProtection(wireStatus) ?? 'unknown',
      dailyBusy,
      needsCalibration,
      hasSwapBlocker,
      encoderValid: !uiState.simFlags.encoderInvalid,
    };
  }

  function isLocked() {
    return (window.guideUI && !window.guideUI.isConnected()) || Boolean(uiState.simFlags.linkLost);
  }

  function isBusyPhase() {
    return uiState.phase === 'running' || uiState.phase === 'stopping';
  }

  function canEditRam(ctx = getHostContext()) {
    const off = value => value === 0 || value === false;
    return uiState.phase === 'idle' && !ctx.offline && !ctx.unknown &&
      !ctx.dailyBusy && !uiState.simFlags.remoteActive && ctx.protection === 'normal' &&
      ctx.wireStatus.state === 'idle' && off(ctx.wireStatus.pwm) &&
      off(ctx.wireStatus.armed) && off(ctx.wireStatus.zero_active);
  }

  function isBenchDirty() {
    return Object.keys(BENCH_META).some(
      (k) => Math.abs(uiState.benchDraft[k] - uiState.benchApplied[k]) > 1e-9,
    );
  }

  function isInnerDirty() {
    const innerChanged = Object.keys(DEFAULT_INNER).some(
      (k) => Math.abs(uiState.innerDraft[k] - uiState.innerApplied[k]) > 1e-9,
    );
    const curLimChanged =
      Math.abs(uiState.benchDraft.current_limit_a - uiState.benchApplied.current_limit_a) > 1e-9;
    return innerChanged || curLimChanged;
  }

  function isCurveExcitation(ex = uiState.excitation) {
    return Boolean(window.RefCurveGuide?.isCurveExcitation?.(ex));
  }

  function isOuterCurveSelected() {
    return uiState.mode === 'outer' && !isImpSelected() && isCurveExcitation(uiState.excitation);
  }

  function isImpSelected() {
    return uiState.mode === 'outer' && uiState.outerView === 'impedance';
  }

  function ownOuterKeys(view = uiState.outerView) {
    if (view === 'impedance') return IMP_KEYS;
    return (view === 'cascade' ? CASCADE_KEYS : SINGLE_KEYS).concat(SHARED_KEYS);
  }

  function isOuterDirty(view = uiState.outerView) {
    return ownOuterKeys(view).some(
      (k) => Math.abs(uiState.outerDraft[k] - uiState.outerApplied[k]) > 1e-9,
    );
  }

  function isCurrentModeDirty() {
    if (uiState.mode === 'open') return isBenchDirty();
    if (uiState.mode === 'current') return isInnerDirty();
    return isOuterDirty();
  }

  function validCascadeMoveLimit(moveLimit, hardLimit) {
    return Math.fround(moveLimit) > 0 && Math.fround(moveLimit) < Math.fround(hardLimit);
  }

  function validCascadeVelocity(target, hardLimit) {
    return Math.fround(Math.abs(target)) < Math.fround(hardLimit);
  }

  function getOuterParameterBlocker(command = uiState.outerCmd) {
    if (uiState.mode !== 'outer' || isImpSelected()) return null;
    const viewMode = uiState.outerView === 'cascade' ? 1 : 0;
    if (viewMode !== uiState.outerLoopMode) {
      const currentLabel = uiState.outerLoopMode === 1 ? '串联' : '单环';
      const targetLabel = viewMode === 1 ? '串联' : '单环';
      return {
        tone: 'warn',
        title: `设备当前使用${currentLabel}`,
        detail: '切换会重配轴控制器，原有机械参考失效。',
        action: { id: 'switch-controller', label: `切换到${targetLabel}` },
      };
    }

    const missingLabels = [];
    const missingKt = !(uiState.benchApplied.torque_constant_nm_per_a > 0);
    if (missingKt) missingLabels.push('力矩常数 Kt');
    if (!(uiState.outerApplied.torque_limit_nm > 0)) missingLabels.push('力矩上限');
    if (!(uiState.outerApplied.velocity_limit_turns_s > 0)) missingLabels.push('超速保护阈值');

    if (uiState.outerView === 'cascade') {
      if (!(uiState.outerApplied.velocity_kp > 0)) missingLabels.push('速度 Kp');
      if (command === 'pos' && !(uiState.outerApplied.cascade_position_kp > 0)) {
        missingLabels.push('位置 Kp');
      }
    } else if (!(uiState.outerApplied.position_kp > 0)) {
      missingLabels.push('Kp');
    }

    if (missingLabels.length > 0) {
      const canSeedCascade = uiState.outerView === 'cascade' && !missingKt;
      return {
        tone: 'warn',
        title: `未就绪：缺 ${missingLabels.length} 项`,
        detail: `需配置 ${missingLabels.join('、')}，再写入 RAM。`,
        action: missingKt
          ? { id: 'open-bench', label: '台架参数…' }
          : canSeedCascade
            ? { id: 'seed-cascade-gains', label: '填入示例增益' }
            : null,
      };
    }

    const applied = uiState.outerApplied;
    const isCurve = isCurveExcitation(uiState.excitation);
    if (uiState.outerView === 'cascade') {
      if (command === 'pos' &&
          !validCascadeMoveLimit(applied.trajectory_velocity_turns_s, applied.velocity_limit_turns_s)) {
        return {
          tone: 'warn',
          title: '未就绪：移动限速',
          detail: '串联位移的移动限速须大于 0，且低于超速保护阈值。',
          action: { id: 'seed-cascade-gains', label: '填入示例增益' },
        };
      }
      if (!isCurve && command === 'vel' &&
          !validCascadeVelocity(uiState.velSpeedRps, applied.velocity_limit_turns_s)) {
        return {
          tone: 'warn',
          title: '定速目标超出范围',
          detail: '串联定速的目标速度绝对值须低于超速保护阈值。',
          action: null,
        };
      }
    }
    if (isCurve && window.RefCurveGuide) {
      const check = window.RefCurveGuide.validate(
        uiState.excitation,
        command,
        applied,
        uiState.outerLoopMode,
        uiState.durationSec,
      );
      if (!check.ok) {
        return {
          tone: 'danger',
          title: '参考曲线超出边界',
          detail: check.message,
          action: null,
        };
      }
    }
    return null;
  }

  function getStartBlocker() {
    const ctx = getHostContext();
    if (ctx.linkDown) {
      return {
        tone: 'danger',
        title: '连接已断开',
        detail: '请重新连接设备',
        action: { id: 'recover-host', label: '恢复连接' },
      };
    }
    if (ctx.disconnected) {
      return {
        tone: 'info',
        title: '尚未连接设备',
        detail: '请在上方连接串口或 CAN，或切换到「模拟」',
        action: null,
      };
    }
    if (uiState.simFlags.remoteActive) {
      return {
        tone: 'info',
        title: '其他客户端正在控制',
        detail: '当前仅可查看状态或急停',
        action: null,
      };
    }
    if (ctx.unknown) {
      return {
        tone: 'warn',
        title: '状态未确认',
        detail: '请先重新读取设备状态',
        action: { id: 'recover-host', label: '读取状态' },
      };
    }
    if (ctx.dailyBusy) {
      return {
        tone: 'warn',
        title: '其他任务运行中',
        detail: '请待当前流程结束后操作',
        action: null,
      };
    }
    if (uiState.phase === 'uncertain') {
      return {
        tone: 'warn',
        title: '指令超时',
        detail: uiState.uncertainReason || '未收到应答，请读取状态或急停',
        action: { id: 'reprobe-state', label: '读取状态' },
      };
    }
    if (uiState.phase === 'fault' || ctx.protection === 'fault') {
      return {
        tone: 'danger',
        title: '故障锁存',
        detail: uiState.faultReason || '排查异常后清除故障',
        action: uiState.phase === 'fault' ? { id: 'clear-fault', label: '清除故障' } : null,
      };
    }
    if (isImpSelected()) {
      const impPre = window.ImpedanceGuide?.getBlocker?.(ctx, uiState.benchApplied, uiState.outerApplied);
      if (impPre && urlSearch.get('impCap') === '0') return impPre;
      if (ctx.needsCalibration) {
        return {
          tone: 'warn',
          title: ctx.hasSwapBlocker ? '需重做换相标定' : '未完成闭环标定',
          detail: '闭环需先标定，开环可直接运行',
          action: { id: 'switch-open', label: '切到开环' },
        };
      }
      if (!ctx.encoderValid) {
        return {
          tone: 'warn',
          title: '无编码器反馈',
          detail: '闭环需要编码器，可切到开环',
          action: { id: 'switch-open', label: '切到开环' },
        };
      }
      if (impPre) return impPre;
    }
    if (uiState.mode !== 'open' && ctx.needsCalibration) {
      return {
        tone: 'warn',
        title: ctx.hasSwapBlocker ? '需重做换相标定' : '未完成闭环标定',
        detail: '闭环需先标定，开环可直接运行',
        action: { id: 'switch-open', label: '切到开环' },
      };
    }
    if (uiState.mode !== 'open' && !ctx.encoderValid) {
      return {
        tone: 'warn',
        title: '无编码器反馈',
        detail: '闭环需要编码器，可切到开环',
        action: { id: 'switch-open', label: '切到开环' },
      };
    }
    const outerBlocker = getOuterParameterBlocker();
    if (outerBlocker) return outerBlocker;
    if (uiState.phase === 'stopping') {
      return {
        tone: 'info',
        title: '正在停机',
        detail: '按 1.0 A/s 降流关桥',
        action: null,
      };
    }
    if (uiState.mode === 'open' && !ctx.encoderValid) {
      return {
        tone: 'info',
        title: '无编码器反馈',
        detail: '开环正常输出，无实测转速与位置',
        action: null,
      };
    }
    return null;
  }

  function canStartSpin() {
    const ctx = getHostContext();
    if (isBusyPhase() || uiState.phase === 'fault' || uiState.phase === 'uncertain') return false;
    if (!canEditRam(ctx)) return false;
    if (!uiState.confirmed) return false;
    if (isImpSelected()) {
      if (ctx.needsCalibration || !ctx.encoderValid) return false;
      return window.ImpedanceGuide?.canStart?.(ctx, uiState.benchApplied, uiState.outerApplied) !== false;
    }
    if (uiState.mode !== 'open' && (ctx.needsCalibration || !ctx.encoderValid)) return false;
    if (getOuterParameterBlocker()) return false;
    return true;
  }

  // ── 单位换算 ───────────────────────────────────────────────────────────────

  function getActivePolePairs() {
    return clamp(Math.round(uiState.benchDraft.pole_pairs || DEFAULT_BENCH.pole_pairs), 1, 30);
  }

  function getSpeedBounds(unit, allowHz) {
    const pp = getActivePolePairs();
    const min = !allowHz && uiState.outerView === 'cascade' ? 0 : 0.5;
    if (unit === 'rpm') return { min: min * 60, max: 3000, step: 30, label: 'RPM' };
    if (allowHz && unit === 'hz') return { min: 1, max: 50 * pp, step: 1, label: 'eHz' };
    return { min, max: 50.0, step: 0.5, label: 'rev/s' };
  }

  function rpsToDisplayUnit(rps, unit) {
    const pp = getActivePolePairs();
    if (unit === 'rpm') return rps * 60;
    if (unit === 'hz') return rps * pp;
    return rps;
  }

  function displayUnitToRps(val, unit) {
    const pp = getActivePolePairs();
    if (unit === 'rpm') return val / 60;
    if (unit === 'hz') return val / pp;
    return val;
  }

  function updateVelocityTarget(v) {
    const bounds = getSpeedBounds(uiState.velUnit, false);
    const value = displayUnitToRps(clamp(v, bounds.min, bounds.max), uiState.velUnit);
    if (uiState.phase === 'running' && uiState.outerLoopMode === 1 &&
        !validCascadeVelocity(value, uiState.outerApplied.velocity_limit_turns_s)) return;
    uiState.velSpeedRps = value;
  }

  function formatSpeedValue(rps, unit) {
    return formatNumber(rpsToDisplayUnit(rps, unit));
  }

  function buildOlEquivText() {
    const signedRps = uiState.olDir * uiState.olSpeedRps;
    const pp = getActivePolePairs();
    const rpm = Math.round(signedRps * 60);
    const hz = (signedRps * pp).toFixed(1);
    return `= ${formatSigned(signedRps, 1)} rev/s · ${rpm > 0 ? `+${rpm}` : rpm} RPM · ${formatSigned(Number(hz), 1)} eHz · ${pp} pp`;
  }

  function getIdleTargets() {
    if (isImpSelected() && window.ImpedanceGuide) {
      const g = window.ImpedanceGuide;
      const linkMode = window.guideUI?.linkMode?.() || 'serial';
      const check = g.validate(g.state.draft, uiState.benchApplied, uiState.outerApplied, uiState.simPosTurns * g.TWO_PI, uiState.currentSpeedRps * g.TWO_PI, linkMode);
      return {
        iqRef: check.ok ? check.predictedIqA : 0,
        speedRef: g.state.draft.omega_ref / g.TWO_PI,
        posRef: g.state.draft.q_ref / g.TWO_PI,
      };
    }
    if (uiState.mode === 'open') {
      return {
        iqRef: uiState.olDir * uiState.olVoltageV,
        speedRef: uiState.olDir * uiState.olSpeedRps,
        posRef: null,
      };
    }
    if (uiState.mode === 'outer') {
      if (isCurveExcitation(uiState.excitation) && window.RefCurveGuide) {
        const ref0 = window.RefCurveGuide.evaluate(uiState.excitation, uiState.outerCmd, 0, uiState.durationSec);
        return {
          iqRef: 0,
          speedRef: ref0.vel,
          posRef: ref0.pos,
        };
      }
      return {
        iqRef: 0,
        speedRef: uiState.outerCmd === 'vel' ? uiState.velDir * uiState.velSpeedRps : 0,
        posRef: uiState.outerCmd === 'pos' ? uiState.posMoveTurns : null,
      };
    }
    return { iqRef: uiState.iqTarget, speedRef: null, posRef: null };
  }

  // ── 定时器与物理步进 ───────────────────────────────────────────────────────

  function clearTimers() {
    if (uiState.tickTimer) {
      clearInterval(uiState.tickTimer);
      uiState.tickTimer = null;
    }
    if (uiState.stopTimer) {
      clearTimeout(uiState.stopTimer);
      uiState.stopTimer = null;
    }
  }

  function isCurveModeNow() {
    const activeMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    return activeMode === 'outer' && isCurveExcitation(uiState.excitation) && Boolean(window.RefCurveGuide);
  }

  function getActiveScopeWindowSec(isCurve = isCurveModeNow()) {
    return isCurve ? (uiState.scopeWindowSec || 10) : (scopeUi.nonCurveWindowSec || 10);
  }

  function clearScopeInspect(resetFrozen = true) {
    if (resetFrozen) {
      scopeUi.frozen = false;
      scopeUi.frozenHistory = null;
    }
    scopeUi.lockedRatio = null;
    scopeUi.hoverRatio = null;
  }

  function pushSample(iq, ref, speedRps, speedRef, posTurns = null, posRef = null, err = null, t = uiState.elapsedSec) {
    const runningCurve = (uiState.activeMode === 'outer' && isCurveExcitation(uiState.excitation)) || isOuterCurveSelected();
    const maxSamples = runningCurve ? Math.max(100, Math.round(uiState.scopeWindowSec / CURVE_SAMPLE_DT_SEC)) : MAX_HISTORY_SAMPLES;
    uiState.history.push({ t, iq, ref, speedRps, speedRef, posTurns, posRef, err });
    while (uiState.history.length > maxSamples) {
      uiState.history.shift();
    }
  }

  function syncIdleRefPreview() {
    if (uiState.phase !== 'idle' || uiState.simFlags.remoteActive) return;
    const ctx = getHostContext();
    if (isOuterCurveSelected() && window.RefCurveGuide) {
      if (!uiState.hasRunTrace) {
        const win = Math.max(5, getActiveScopeWindowSec(true));
        const refState = window.RefCurveGuide.state;
        const peakHz =
          uiState.excitation === 'chirp'
            ? Math.max(0.05, refState.chirpStartHz || 0.2, refState.chirpEndHz || 2.0)
            : Math.max(0.05, refState.freqHz || 0.5);
        const count = clamp(Math.ceil(win * peakHz * 32) + 1, 240, 2400);
        const kt = getActiveKt();
        const curLim = Math.max(0.2, uiState.benchApplied.current_limit_a);
        const ffOn = window.RefCurveGuide.state.feedforward;
        const arr = [];
        for (let i = 0; i < count; i += 1) {
          const t = count > 1 ? (i / (count - 1)) * win : 0;
          const ref = window.RefCurveGuide.evaluate(uiState.excitation, uiState.outerCmd, t, uiState.durationSec);
          const fBlend = Math.abs(ref.vel) < 1e-4 ? 0 : ref.vel / (Math.abs(ref.vel) + 0.05);
          const estTorque = ffOn ? 0.00075 * Math.PI * 2 * ref.acc + 0.006 * fBlend : 0;
          const estIq = clamp(estTorque / kt, -curLim, curLim);
          arr.push({
            t,
            iq: null,
            ref: estIq,
            speedRps: null,
            speedRef: ctx.encoderValid ? ref.vel : null,
            posTurns: null,
            posRef: ctx.encoderValid && uiState.outerCmd === 'pos' ? ref.pos : null,
            err: null,
          });
        }
        uiState.history = arr;
        uiState.currentIqRef = arr[0]?.ref || 0;
        uiState.lastMetrics = null;
      }
      return;
    }
    const targets = getIdleTargets();
    uiState.currentIqRef = targets.iqRef;
    if (!uiState.hasRunTrace) {
      uiState.history = [];
    }
  }

  function stepOuterCurveSample(dtSampleSec, ctx) {
    const o = uiState.outerApplied;
    const kt = getActiveKt();
    const curLimit = Math.max(0.2, uiState.benchApplied.current_limit_a);
    const cascade = uiState.outerLoopMode === 1;
    const maxSpd = cascade ? o.velocity_limit_turns_s : Math.max(1, o.velocity_limit_turns_s);
    const iMax = Math.max(
      0,
      cascade
        ? (o.velocity_integral_limit_nm > 0
            ? Math.min(o.velocity_integral_limit_nm, o.torque_limit_nm)
            : o.torque_limit_nm)
        : o.position_integral_limit_nm,
    );
    const isVelCmd = uiState.outerCmd === 'vel';
    const subSteps = Math.max(1, Math.round(dtSampleSec * 1000));
    const subDt = dtSampleSec / subSteps;
    const bwHz = clamp(uiState.innerApplied.current_bandwidth_hz || 200, 20, 2000);
    const alphaI = 1 - Math.exp(-Math.PI * 2 * bwHz * subDt);
    const ffOn = window.RefCurveGuide.state.feedforward;
    const moveLimit = cascade ? (o.trajectory_velocity_turns_s > 0 ? o.trajectory_velocity_turns_s : maxSpd) : maxSpd;

    let clampedIqRef = 0;
    let lastTorque = 0;
    let saturated = false;
    let lastRef = null;

    for (let step = 0; step < subSteps; step += 1) {
      const simT = uiState.elapsedSec + step * subDt;
      const ref = window.RefCurveGuide.evaluate(uiState.excitation, uiState.outerCmd, simT, uiState.durationSec);
      lastRef = ref;
      const posErr = isVelCmd ? 0 : uiState.simPosTurns - ref.pos;
      const desiredVel = ffOn ? ref.vel : 0;
      const desiredAcc = ffOn ? ref.acc : 0;
      const speedRef = isVelCmd
        ? ref.vel
        : cascade
          ? clamp(desiredVel - o.cascade_position_kp * posErr, -moveLimit, moveLimit)
          : ref.vel;
      const velErr = uiState.currentSpeedRps - speedRef;
      const pdNm = cascade ? o.velocity_kp * velErr : o.position_kp * posErr + o.position_kd * velErr;
      const integralRate = cascade ? velErr * o.velocity_ki : posErr * o.position_ki;
      const nextInt = clamp(uiState.simIntegralNm + integralRate * subDt, -iMax, iMax);

      const jFf = ffOn ? 0.00075 * Math.PI * 2 * desiredAcc : 0;
      const fBlend = Math.abs(speedRef) < 1e-4 ? 0 : speedRef / (Math.abs(speedRef) + 0.05);
      const fFf = ffOn ? 0.006 * fBlend : 0;
      const ffNm = jFf + fFf;

      const minT = Math.max(-o.torque_limit_nm, -curLimit * kt);
      const maxT = Math.min(o.torque_limit_nm, curLimit * kt);
      const prevTorque = ffNm - (pdNm + uiState.simIntegralNm);
      const dT = clamp(
        uiState.simIntegralNm - nextInt,
        Math.min(0, minT - prevTorque),
        Math.max(0, maxT - prevTorque),
      );
      uiState.simIntegralNm -= dT;
      const rawTorque = ffNm - (pdNm + uiState.simIntegralNm);
      const cmdTorque = clamp(rawTorque, -o.torque_limit_nm, o.torque_limit_nm);
      lastTorque = cmdTorque;
      const rawIqRef = cmdTorque / kt;
      clampedIqRef = clamp(rawIqRef, -curLimit, curLimit);
      if (Math.abs(rawTorque) > o.torque_limit_nm + 1e-4 || Math.abs(rawIqRef) > curLimit + 1e-4) {
        saturated = true;
      }

      uiState.currentIq += (clampedIqRef - uiState.currentIq) * alphaI;
      const wRad = uiState.currentSpeedRps * Math.PI * 2;
      const fric = 0.008 * (uiState.currentSpeedRps / (Math.abs(uiState.currentSpeedRps) + 0.05));
      const netTorque = uiState.currentIq * kt - 0.00025 * wRad - fric;
      uiState.currentSpeedRps = clamp(
        uiState.currentSpeedRps + ((netTorque / 0.0008) * subDt) / (Math.PI * 2),
        -maxSpd,
        maxSpd,
      );
      uiState.simPosTurns += uiState.currentSpeedRps * subDt;
    }

    const tEnd = uiState.elapsedSec + dtSampleSec;
    uiState.elapsedSec = tEnd;
    const refEnd = window.RefCurveGuide.evaluate(uiState.excitation, uiState.outerCmd, tEnd, uiState.durationSec);
    uiState.simRefVelRps = refEnd.vel;
    uiState.simRefPosTurns = isVelCmd ? uiState.simPosTurns : refEnd.pos;
    uiState.simPosGoalTurns = uiState.simRefPosTurns;
    uiState.currentIqRef = clampedIqRef;
    uiState.currentTorqueNm = Math.abs(lastTorque);
    uiState.limitActive = saturated;
    uiState.currentId = Math.sin(tEnd * 4.0) * 0.015;
    uiState.currentVq = uiState.currentSpeedRps * 0.095 + uiState.currentIq * 0.42;
    uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v - Math.abs(uiState.currentIq) * 0.1;

    const valNow = isVelCmd ? uiState.currentSpeedRps : uiState.simPosTurns;
    const refNow = isVelCmd ? refEnd.vel : refEnd.pos;
    const errVal = valNow - refNow;
    uiState.runSamples.push({ t: tEnd, val: valNow, ref: refNow, limited: saturated });
    if (uiState.runSamples.length > 1500) {
      uiState.runSamples.shift();
    }
    pushSample(
      uiState.currentIq,
      clampedIqRef,
      ctx.encoderValid ? uiState.currentSpeedRps : null,
      ctx.encoderValid ? refEnd.vel : null,
      ctx.encoderValid ? uiState.simPosTurns : null,
      ctx.encoderValid && !isVelCmd ? refEnd.pos : null,
      ctx.encoderValid ? errVal : null,
      tEnd,
    );
  }

  function recordTelemetrySample() {
    const ctx = getHostContext();
    const runningMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    const targets = getIdleTargets();

    if (uiState.phase === 'idle' || uiState.phase === 'fault') {
      if (uiState.simFlags.remoteActive && uiState.phase !== 'fault') {
        uiState.elapsedSec += SAMPLE_PERIOD_MS / 1000;
        const ripple = Math.sin(uiState.elapsedSec * 2.1) * 0.03;
        uiState.currentIq = 0.6 + ripple;
        uiState.currentIqRef = 0.6;
        uiState.currentVq = 1.65;
        uiState.currentTorqueNm = Math.abs(uiState.currentIq) * getActiveKt();
        uiState.currentSpeedRps = ctx.encoderValid ? 11.4 + ripple * 4 : 0;
        if (ctx.encoderValid) uiState.simPosTurns += uiState.currentSpeedRps * (SAMPLE_PERIOD_MS / 1000);
        pushSample(
          uiState.currentIq,
          0.6,
          ctx.encoderValid ? uiState.currentSpeedRps : null,
          ctx.encoderValid ? 11.4 : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          ctx.encoderValid ? targets.posRef : null,
        );
      } else {
        uiState.currentIq = 0;
        uiState.currentId = 0;
        uiState.currentVq = 0;
        uiState.currentTorqueNm = 0;
        uiState.currentSpeedRps = 0;
        uiState.limitActive = false;
        uiState.currentIqRef = targets.iqRef;
        pushSample(
          0,
          targets.iqRef,
          ctx.encoderValid ? 0 : null,
          ctx.encoderValid ? targets.speedRef : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          ctx.encoderValid ? targets.posRef : null,
        );
      }
      return;
    }

    if (uiState.phase === 'uncertain') {
      pushSample(
        uiState.currentIq,
        uiState.currentIqRef,
        ctx.encoderValid ? uiState.currentSpeedRps : null,
        ctx.encoderValid ? uiState.currentSpeedRps : null,
        ctx.encoderValid ? uiState.simPosTurns : null,
        ctx.encoderValid ? uiState.simPosGoalTurns : null,
      );
      return;
    }

    const curveActive = runningMode === 'outer' && isCurveExcitation(uiState.excitation) && window.RefCurveGuide;
    const dtSec = curveActive ? CURVE_SAMPLE_DT_SEC : SAMPLE_PERIOD_MS / 1000;
    const curLimit = uiState.benchApplied.current_limit_a;

    if (uiState.phase === 'running') {
      if (curveActive) {
        if (uiState.simFlags.driveFault && uiState.elapsedSec > 1.2) {
          triggerFaultLatch('过流跳闸');
          return;
        }
        const stepsPerTick = Math.max(1, Math.round(CURVE_TICK_MS / (CURVE_SAMPLE_DT_SEC * 1000)));
        for (let s = 0; s < stepsPerTick; s += 1) {
          stepOuterCurveSample(CURVE_SAMPLE_DT_SEC, ctx);
        }
        uiState.lastMetrics = window.RefCurveGuide.computeMetrics(uiState.runSamples, uiState.excitation, uiState.outerCmd);
        uiState.heartbeatCount = Math.max(1, Math.floor(uiState.elapsedSec / (HEARTBEAT_INTERVAL_MS / 1000)));
        uiState.lastHeartbeatAgoMs = Math.round((uiState.elapsedSec * 1000) % HEARTBEAT_INTERVAL_MS) + 6;
        if (uiState.durationMode === 'timed' && uiState.elapsedSec >= uiState.durationSec) {
          beginRampStop('定时时间到');
        }
        return;
      }

      uiState.elapsedSec = (Date.now() - uiState.runStartMs) / 1000;
      uiState.heartbeatCount += Math.round(SAMPLE_PERIOD_MS / HEARTBEAT_INTERVAL_MS);
      uiState.lastHeartbeatAgoMs = ((Date.now() - uiState.runStartMs) % HEARTBEAT_INTERVAL_MS) + 12;

      if (uiState.simFlags.driveFault && uiState.elapsedSec > 1.2) {
        triggerFaultLatch('过流跳闸');
        return;
      }

      const stepSign =
        uiState.excitation === 'step' && Math.floor(uiState.elapsedSec / uiState.stepPeriodSec) % 2 === 1
          ? -1
          : 1;

      if (runningMode === 'current') {
        const effTarget = stepSign * uiState.iqTarget;
        const clampedGoal = clamp(effTarget, -curLimit, curLimit);
        const slew = uiState.innerApplied.iq_slew_a_s;
        if (slew > 0) {
          const maxDelta = slew * dtSec;
          const diff = clampedGoal - uiState.currentIqRef;
          uiState.currentIqRef =
            Math.abs(diff) <= maxDelta ? clampedGoal : uiState.currentIqRef + Math.sign(diff) * maxDelta;
        } else {
          uiState.currentIqRef = clampedGoal;
        }
        uiState.limitActive = Math.abs(effTarget) > curLimit + 1e-4;
        const bwAlpha = clamp(0.22 + uiState.innerApplied.current_bandwidth_hz / 600, 0.25, 0.85);
        const ripple = Math.sin(uiState.elapsedSec * 7.2) * (uiState.innerApplied.deadtime_comp_v > 0 ? 0.015 : 0.03);
        uiState.currentIq += (uiState.currentIqRef - uiState.currentIq) * bwAlpha + ripple;
        uiState.currentId = Math.sin(uiState.elapsedSec * 4.5) * 0.025;
        uiState.currentTorqueNm = Math.abs(uiState.currentIq) * getActiveKt();
        const freeTargetRps = uiState.currentIq * 24;
        uiState.currentSpeedRps += (freeTargetRps - uiState.currentSpeedRps) * 0.14;
        uiState.simPosTurns += uiState.currentSpeedRps * dtSec;
        uiState.currentVq = uiState.currentSpeedRps * 0.095 + uiState.currentIq * 0.42;
        uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v - Math.abs(uiState.currentIq) * 0.12;
        pushSample(
          uiState.currentIq,
          uiState.currentIqRef,
          ctx.encoderValid ? uiState.currentSpeedRps : null,
          null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          null,
        );
      } else if (runningMode === 'open') {
        const effDir = stepSign * uiState.olDir;
        const targetV = effDir * uiState.olVoltageV;
        const targetRps = effDir * uiState.olSpeedRps;
        uiState.currentIqRef = targetV;
        uiState.currentVq += (targetV - uiState.currentVq) * 0.45;
        const rawIq = targetV * 0.38 + Math.sin(uiState.elapsedSec * 5.0) * 0.03;
        uiState.limitActive = Math.abs(rawIq) > curLimit;
        uiState.currentIq = clamp(rawIq, -curLimit, curLimit);
        uiState.currentId = Math.abs(targetV) * 0.14;
        uiState.currentTorqueNm = Math.abs(uiState.currentIq) * getActiveKt();
        uiState.currentSpeedRps += (targetRps - uiState.currentSpeedRps) * 0.28;
        uiState.simPosTurns += uiState.currentSpeedRps * dtSec;
        uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v - Math.abs(uiState.currentIq) * 0.1;
        pushSample(
          uiState.currentIq,
          targetV,
          ctx.encoderValid ? uiState.currentSpeedRps : null,
          ctx.encoderValid ? targetRps : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          null,
        );
      } else if (runningMode === 'impedance' && window.ImpedanceGuide) {
        const pt = window.ImpedanceGuide.stepPhysics(
          uiState,
          dtSec,
          uiState.benchApplied,
          uiState.outerApplied,
          stepSign,
          ctx,
        );
        pushSample(pt.iq, pt.ref, pt.speedRps, pt.speedRef, pt.posTurns, pt.posRef);
      } else {
        const o = uiState.outerApplied;
        const kt = getActiveKt();
        const subSteps = 4;
        const subDt = dtSec / subSteps;
        const cascade = uiState.outerLoopMode === 1;
        const maxSpd = cascade ? o.velocity_limit_turns_s : Math.max(1, o.velocity_limit_turns_s);
        const iMax = Math.max(
          0,
          cascade
            ? (o.velocity_integral_limit_nm > 0
                ? Math.min(o.velocity_integral_limit_nm, o.torque_limit_nm)
                : o.torque_limit_nm)
            : o.position_integral_limit_nm,
        );
        const isVelCmd = uiState.outerCmd === 'vel';

        if (!isVelCmd && uiState.excitation === 'step') {
          uiState.simPosGoalTurns = stepSign > 0 ? uiState.posMoveTurns : 0;
        }

        const reqVel = isVelCmd ? clamp(stepSign * uiState.velDir * uiState.velSpeedRps, -maxSpd, maxSpd) : 0;
        let clampedIqRef = 0;
        let lastTorque = 0;
        let lastSpeedRef = uiState.simRefVelRps;
        let saturated = isVelCmd && Math.abs(uiState.velSpeedRps) > maxSpd + 1e-4;

        for (let step = 0; step < subSteps; step += 1) {
          if (isVelCmd) {
            if (o.trajectory_accel_turns_s2 > 0) {
              const prevV = uiState.simRefVelRps;
              const maxDv = o.trajectory_accel_turns_s2 * subDt;
              const nextV = prevV + clamp(reqVel - prevV, -maxDv, maxDv);
              uiState.simRefVelRps = nextV;
              if (!cascade) uiState.simRefPosTurns += 0.5 * (prevV + nextV) * subDt;
            } else {
              uiState.simRefVelRps = reqVel;
              if (!cascade) uiState.simRefPosTurns += reqVel * subDt;
            }
            uiState.simPosGoalTurns = uiState.simRefPosTurns;
          } else {
            const remaining = uiState.simPosGoalTurns - uiState.simRefPosTurns;
            if (o.trajectory_velocity_turns_s > 0 && o.trajectory_accel_turns_s2 > 0) {
              const accel = o.trajectory_accel_turns_s2;
              const speed = o.trajectory_velocity_turns_s;
              const prevV = uiState.simRefVelRps;
              const halfStep = 0.5 * accel * subDt;
              const signedPrev = remaining < 0 ? -prevV : prevV;
              const radicand = halfStep * halfStep + 2 * accel * Math.abs(remaining) - accel * subDt * signedPrev;
              const brakingSpeed = Math.max(0, Math.sqrt(Math.max(0, radicand)) - halfStep);
              const velGoal = Math.abs(remaining) < 1e-7 ? 0 : Math.sign(remaining) * Math.min(speed, brakingSpeed);
              const maxDv = accel * subDt;
              let nextV = prevV + clamp(velGoal - prevV, -maxDv, maxDv);
              let delta = 0.5 * (prevV + nextV) * subDt;
              if (Math.abs(prevV) <= maxDv && Math.abs(remaining) <= 0.5 * accel * subDt * subDt) {
                delta = remaining;
                nextV = 0;
              }
              uiState.simRefPosTurns += delta;
              uiState.simRefVelRps = nextV;
            } else {
              uiState.simRefPosTurns = uiState.simPosGoalTurns;
              uiState.simRefVelRps = 0;
            }
          }

          const posErr = uiState.simPosTurns - uiState.simRefPosTurns;
          const moveLimit = cascade ? o.trajectory_velocity_turns_s : maxSpd;
          const speedRef = cascade && !isVelCmd
            ? clamp(uiState.simRefVelRps - o.cascade_position_kp * posErr, -moveLimit, moveLimit)
            : uiState.simRefVelRps;
          lastSpeedRef = speedRef;
          const velErr = uiState.currentSpeedRps - speedRef;
          const pdNm = cascade ? o.velocity_kp * velErr : o.position_kp * posErr + o.position_kd * velErr;
          const integralRate = cascade ? velErr * o.velocity_ki : posErr * o.position_ki;
          const nextInt = clamp(uiState.simIntegralNm + integralRate * subDt, -iMax, iMax);
          const minT = Math.max(-o.torque_limit_nm, -curLimit * kt);
          const maxT = Math.min(o.torque_limit_nm, curLimit * kt);
          const prevTorque = -(pdNm + uiState.simIntegralNm);
          const dT = clamp(
            uiState.simIntegralNm - nextInt,
            Math.min(0, minT - prevTorque),
            Math.max(0, maxT - prevTorque),
          );
          uiState.simIntegralNm -= dT;
          const rawTorque = -(pdNm + uiState.simIntegralNm);
          const cmdTorque = clamp(rawTorque, -o.torque_limit_nm, o.torque_limit_nm);

          lastTorque = cmdTorque;
          const rawIqRef = cmdTorque / kt;
          clampedIqRef = clamp(rawIqRef, -curLimit, curLimit);
          if (Math.abs(rawTorque) > o.torque_limit_nm + 1e-4 || Math.abs(rawIqRef) > curLimit + 1e-4) {
            saturated = true;
          }
          uiState.currentIq += (clampedIqRef - uiState.currentIq) * 0.28;
          uiState.currentSpeedRps = clamp(
            uiState.currentSpeedRps + (uiState.currentIq * 12.0 - uiState.currentSpeedRps * 1.1) * subDt,
            -maxSpd,
            maxSpd,
          );
          uiState.simPosTurns += uiState.currentSpeedRps * subDt;
        }

        uiState.currentIqRef = clampedIqRef;
        uiState.currentTorqueNm = Math.abs(lastTorque);
        uiState.limitActive = saturated;
        uiState.currentId = Math.sin(uiState.elapsedSec * 4.0) * 0.02;
        uiState.currentVq = uiState.currentSpeedRps * 0.095 + uiState.currentIq * 0.42;
        uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v - Math.abs(uiState.currentIq) * 0.1;
        pushSample(
          uiState.currentIq,
          clampedIqRef,
          ctx.encoderValid ? uiState.currentSpeedRps : null,
          ctx.encoderValid ? (cascade ? lastSpeedRef : uiState.simRefVelRps) : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          ctx.encoderValid && !(cascade && isVelCmd) ? uiState.simRefPosTurns : null,
        );
      }

      if (runningMode !== 'impedance' && uiState.durationMode === 'timed' && uiState.elapsedSec >= uiState.durationSec) {
        beginRampStop('定时时间到');
      }
      return;
    }

    if (uiState.phase === 'stopping') {
      const steps = curveActive ? Math.max(1, Math.round(CURVE_TICK_MS / (CURVE_SAMPLE_DT_SEC * 1000))) : 1;
      const stepDt = curveActive ? CURVE_SAMPLE_DT_SEC : dtSec;
      const stepDown = STOP_RAMP_RATE_AS * stepDt;
      const dampFactor = curveActive ? 0.95 : 0.78;
      for (let s = 0; s < steps; s += 1) {
        uiState.elapsedSec += stepDt;
        uiState.currentIqRef = 0;
        if (Math.abs(uiState.currentIq) <= stepDown) {
          uiState.currentIq = 0;
        } else {
          uiState.currentIq -= Math.sign(uiState.currentIq) * stepDown;
        }
        uiState.currentVq *= curveActive ? 0.92 : 0.65;
        uiState.currentTorqueNm = Math.abs(uiState.currentIq) * getActiveKt();
        uiState.currentSpeedRps *= dampFactor;
        if (Math.abs(uiState.currentSpeedRps) < 0.05) uiState.currentSpeedRps = 0;
        uiState.simPosTurns += uiState.currentSpeedRps * stepDt;
        pushSample(
          uiState.currentIq,
          0,
          ctx.encoderValid ? uiState.currentSpeedRps : null,
          ctx.encoderValid ? 0 : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          ctx.encoderValid && (runningMode === 'outer' || runningMode === 'impedance') ? uiState.simRefPosTurns : null,
          null,
          uiState.elapsedSec,
        );
      }
    }
  }

  function ensureTickerRunning() {
    const intervalMs = (uiState.activeMode === 'outer' && isCurveExcitation(uiState.excitation)) ? CURVE_TICK_MS : SAMPLE_PERIOD_MS;
    if (uiState.tickTimer && uiState.tickIntervalMs === intervalMs) return;
    if (uiState.tickTimer) {
      clearInterval(uiState.tickTimer);
      uiState.tickTimer = null;
    }
    uiState.tickIntervalMs = intervalMs;
    uiState.tickTimer = setInterval(() => {
      recordTelemetrySample();
      if (document.querySelector('.spin-workspace')) {
        patchLiveDom();
      }
    }, intervalMs);
  }

  function stopTickerIfIdle() {
    if (uiState.phase === 'idle' || uiState.phase === 'fault') {
      clearTimers();
    }
  }

  function logEvent(title, detail, outcome) {
    if (window.guideUI && typeof window.guideUI.log === 'function') {
      window.guideUI.log(title, detail, outcome || 'ok');
    }
  }

  function triggerFaultLatch(reason) {
    clearTimers();
    uiState.phase = 'fault';
    uiState.faultReason = reason;
    uiState.currentIq = 0;
    uiState.currentVq = 0;
    uiState.currentTorqueNm = 0;
    uiState.confirmed = false;
    logEvent('故障锁存', reason, 'danger');
    if (typeof window.render === 'function') window.render();
  }

  function beginStartSpin() {
    if (!canStartSpin()) return;
    if (uiState.simFlags.cmdTimeout) {
      clearTimers();
      uiState.phase = 'uncertain';
      uiState.activeMode = uiState.mode;
      uiState.uncertainReason = '启动指令未收到应答，请读取状态或急停';
      uiState.confirmed = false;
      logEvent('试转指令超时', uiState.uncertainReason, 'warn');
      if (typeof window.render === 'function') window.render();
      return;
    }

    clearTimers();
    clearScopeInspect(true);
    const ctx = getHostContext();
    const impSelected = isImpSelected();
    uiState.hasRunTrace = true;
    uiState.activeMode = impSelected ? 'impedance' : uiState.mode;
    uiState.phase = 'running';
    uiState.faultReason = '';
    uiState.uncertainReason = '';
    uiState.elapsedSec = 0;
    uiState.runStartMs = Date.now();
    uiState.heartbeatCount = 1;
    uiState.lastHeartbeatAgoMs = 0;
    uiState.simIntegralNm = 0;
    uiState.simRefVelRps = 0;
    uiState.simPosTurns = 0;
    uiState.simRefPosTurns = 0;
    uiState.simPosGoalTurns =
      !impSelected && uiState.mode === 'outer' && uiState.outerCmd === 'pos' && !isCurveExcitation(uiState.excitation) ? uiState.posMoveTurns : 0;
    uiState.runSamples = [];
    uiState.lastMetrics = null;
    uiState.history = [];
    const startTargets = getIdleTargets();

    let targetDesc = '';
    if (impSelected && window.ImpedanceGuide) {
      const g = window.ImpedanceGuide;
      const check = g.validate(g.state.draft, uiState.benchApplied, uiState.outerApplied, 0, 0, ctx.linkMode);
      if (check.ok) {
        g.state.applied = { ...check.effective };
        g.state.feedback.accepted = true;
      }
      targetDesc = ctx.linkMode === 'can'
        ? `CAN 阻抗 Kp ${g.state.applied.kp} · Kd ${g.state.applied.kd}`
        : `串口阻抗 Kp ${g.state.applied.kp} · Kd ${g.state.applied.kd}`;
    } else if (uiState.mode === 'current') {
      targetDesc = `电流 Iq ${formatSigned(uiState.iqTarget, 2)} A`;
      uiState.currentIqRef = 0;
    } else if (uiState.mode === 'open') {
      targetDesc = `开环 ${formatNumber(uiState.olDir * uiState.olVoltageV)} V @ ${formatSpeedValue(uiState.olSpeedRps, uiState.olUnit)} ${getSpeedBounds(uiState.olUnit, true).label}`;
    } else if (uiState.outerCmd === 'vel') {
      const outerName = uiState.outerLoopMode === 1 ? '串联' : '单环';
      targetDesc = isCurveExcitation(uiState.excitation)
        ? `${outerName}定速参考曲线`
        : `${outerName}定速 ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} rev/s`;
    } else {
      const outerName = uiState.outerLoopMode === 1 ? '串联' : '单环';
      targetDesc = isCurveExcitation(uiState.excitation)
        ? `${outerName}位置参考曲线`
        : `${outerName}位移 ${formatSigned(uiState.posMoveTurns, 2)} rev`;
    }

    // 立即在 t = 0 锚入首帧，确保任何模式都从时间轴左端 0s 起笔绘制。
    const initCurLim = Math.max(0.2, uiState.benchApplied.current_limit_a);
    const isOuterCurve = !impSelected && uiState.mode === 'outer' && isCurveExcitation(uiState.excitation);
    const initIqRef = impSelected
      ? startTargets.iqRef
      : uiState.mode === 'current'
        ? (uiState.innerApplied.iq_slew_a_s > 0 ? 0 : clamp(uiState.iqTarget, -initCurLim, initCurLim))
        : uiState.mode === 'open'
          ? uiState.olDir * uiState.olVoltageV
          : isOuterCurve
            ? startTargets.iqRef
            : 0;
    const initSpdRef = !ctx.encoderValid
      ? null
      : impSelected || uiState.mode === 'open' || isOuterCurve
        ? startTargets.speedRef
        : uiState.mode === 'outer' && uiState.outerCmd === 'vel'
          ? (uiState.outerApplied.trajectory_accel_turns_s2 > 0
              ? 0
              : clamp(uiState.velDir * uiState.velSpeedRps, -uiState.outerApplied.velocity_limit_turns_s, uiState.outerApplied.velocity_limit_turns_s))
          : null;
    const initPosRef = !ctx.encoderValid
      ? null
      : impSelected
        ? startTargets.posRef
        : isOuterCurve
          ? (uiState.outerCmd === 'pos' ? startTargets.posRef : null)
          : uiState.mode === 'outer' && uiState.outerCmd === 'pos'
            ? 0
            : null;
    pushSample(
      uiState.currentIq,
      initIqRef,
      ctx.encoderValid ? 0 : null,
      initSpdRef,
      ctx.encoderValid ? 0 : null,
      initPosRef,
      isOuterCurve && ctx.encoderValid ? 0 : null,
      0,
    );

    const curveExciteNames = { sine: '正弦', triangle: '三角', chirp: '扫频' };
    const exciteLabel = uiState.excitation === 'step'
      ? `，往复 ${uiState.stepPeriodSec} s`
      : curveExciteNames[uiState.excitation]
        ? `，${curveExciteNames[uiState.excitation]}（${window.RefCurveGuide?.state?.feedforward ? '前馈开' : '纯反馈'}）`
        : '';
    const cadenceDesc = impSelected && window.ImpedanceGuide
      ? (ctx.linkMode === 'can'
          ? `CAN ${window.ImpedanceGuide.state.txHz} Hz 连续续期`
          : `串口 921600 ${window.ImpedanceGuide.state.txHz} Hz 续期 + 200 Hz 推流`)
      : uiState.durationMode === 'timed' ? `${formatNumber(uiState.durationSec)} s 定时` : '连续运行（75 ms 心跳）';
    logEvent(
      impSelected ? '启动阻抗控制' : '开始试转',
      `${targetDesc}${exciteLabel}，${cadenceDesc}`,
      'ok',
    );
    ensureTickerRunning();
    if (typeof window.render === 'function') window.render();
  }

  function beginRampStop(triggerLabel) {
    if (uiState.phase !== 'running') return;
    if (uiState.simFlags.cmdTimeout) {
      clearTimers();
      uiState.phase = 'uncertain';
      uiState.uncertainReason = '停止指令未收到应答，请读取状态或急停';
      uiState.confirmed = false;
      logEvent('停机确认超时', uiState.uncertainReason, 'warn');
      if (typeof window.render === 'function') window.render();
      return;
    }

    uiState.phase = 'stopping';
    if (typeof window.render === 'function') window.render();
    ensureTickerRunning();

    const rampMs = Math.max(450, Math.round((Math.abs(uiState.currentIq) / STOP_RAMP_RATE_AS) * 650));
    uiState.stopTimer = setTimeout(() => {
      uiState.stopTimer = null;
      uiState.phase = 'idle';
      uiState.activeMode = null;
      uiState.currentIq = 0;
      uiState.currentVq = 0;
      uiState.currentTorqueNm = 0;
      uiState.currentSpeedRps = 0;
      uiState.simRefVelRps = 0;
      uiState.confirmed = false;
      stopTickerIfIdle();
      logEvent('已停止', `${triggerLabel}，已关桥`, 'ok');
      if (typeof window.render === 'function') window.render();
    }, rampMs);
  }

  function triggerEmergencyStop() {
    const ctx = getHostContext();
    if (ctx.offline) return;
    clearTimers();
    uiState.phase = 'fault';
    uiState.activeMode = null;
    uiState.faultReason = '已急停，PWM 已关断';
    uiState.uncertainReason = '';
    uiState.currentIq = 0;
    uiState.currentId = 0;
    uiState.currentVq = 0;
    uiState.currentTorqueNm = 0;
    uiState.currentSpeedRps = 0;
    uiState.simRefVelRps = 0;
    uiState.confirmed = false;
    pushSample(
      0,
      0,
      ctx.encoderValid ? 0 : null,
      ctx.encoderValid ? 0 : null,
      ctx.encoderValid ? uiState.simPosTurns : null,
      ctx.encoderValid && uiState.mode === 'outer' ? uiState.simRefPosTurns : null,
    );
    logEvent('急停', '已发送急停并关断 PWM', 'danger');
    if (typeof window.render === 'function') window.render();
  }

  let writtenInlineMode = '';
  let writtenBench = false;

  function inlineParameterMode() {
    return uiState.mode === 'outer' ? uiState.outerView : uiState.mode;
  }

  function voltageLimit() {
    return clamp(Number((uiState.benchApplied.bus_voltage_v * 0.55).toFixed(1)), 3.0, 12.0);
  }

  function targetPresets(voltage, limit, locked) {
    const presets = voltage ? [0.8, 1.5, 2.5, 4.0] : [-1.0, -0.5, 0.3, 0.5, 1.0, 1.5];
    const target = voltage ? uiState.olVoltageV : uiState.iqTarget;
    return presets.filter(v => Math.abs(v) <= limit + 1e-4).map(v => {
      const active = Math.abs(target - v) < (voltage ? 0.08 : 0.025) ? 'is-active' : '';
      const text = voltage ? `${v.toFixed(1)}V` : `${v > 0 ? '+' : ''}${v.toFixed(1)} A`;
      return `<button type="button" class="spin-chip-btn ${active}" data-spin-preset="${voltage ? 'olVoltage' : 'iq'}" data-spin-val="${v}"${locked ? ' disabled' : ''}>${text}</button>`;
    }).join('');
  }

  function patchAfterRamWrite() {
    const voltage = uiState.mode === 'open';
    if (voltage || uiState.mode === 'current') {
      const key = voltage ? 'olVoltage' : 'iqTarget';
      const limit = voltage ? voltageLimit() : Math.max(0.2, uiState.benchApplied.current_limit_a);
      const min = voltage ? 0.2 : -limit;
      const value = voltage ? uiState.olVoltageV : uiState.iqTarget;
      for (const field of document.querySelectorAll(`[data-spin-input="${key}"], [data-spin-slider="${key}"]`)) {
        field.min = min;
        field.max = limit;
        field.value = formatNumber(value);
      }
      const presets = document.querySelector('[data-spin-target-presets]');
      const markup = targetPresets(voltage, limit, false);
      if (presets && presets.innerHTML !== markup) presets.innerHTML = markup;
      setLiveText('iqScaleMin', `-${formatNumber(limit)} A`);
      setLiveText('iqScaleMax', `+${formatNumber(limit)} A`);
    }
    for (const field of document.querySelectorAll('[data-spin-ram], [data-spin-inner], [data-spin-outer]')) {
      const {spinRam, spinInner, spinOuter} = field.dataset;
      const draft = spinRam ? uiState.benchDraft : spinInner ? uiState.innerDraft : uiState.outerDraft;
      field.value = formatNumber(draft[spinRam || spinInner || spinOuter]);
    }
    const alert = document.querySelector('[data-spin-alert]');
    const markup = renderAlert().trim();
    if (alert && alert.innerHTML.trim() !== markup) alert.innerHTML = markup;
    setLiveText('velocityLimit', `超速保护阈值 ${formatNumber(uiState.outerApplied.velocity_limit_turns_s)} rev/s`);
    syncIdleRefPreview();
    patchLiveDom();
  }

  function applyBenchRam(fromDialog = false) {
    if (!canEditRam() || !isBenchDirty()) return;
    if (uiState.benchDraft.trip_current_a < uiState.benchDraft.current_limit_a) {
      uiState.benchDraft.trip_current_a = uiState.benchDraft.current_limit_a;
    }
    uiState.benchApplied = { ...uiState.benchDraft };
    uiState.iqTarget = clamp(uiState.iqTarget, -uiState.benchApplied.current_limit_a, uiState.benchApplied.current_limit_a);
    uiState.olVoltageV = clamp(uiState.olVoltageV, 0.2, voltageLimit());
    uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v;
    logEvent(
      '写入台架参数',
      `母线 ${formatNumber(uiState.benchApplied.bus_voltage_v)} V · 限流 ${formatNumber(uiState.benchApplied.current_limit_a)} A · 跳闸 ${formatNumber(uiState.benchApplied.trip_current_a)} A · ${formatNumber(uiState.benchApplied.pole_pairs, { integer: true })} pp · Kt ${formatNumber(uiState.benchApplied.torque_constant_nm_per_a)} N·m/A`,
      'ok',
    );
    writtenInlineMode = fromDialog ? '' : 'open';
    writtenBench = fromDialog;
    patchAfterRamWrite();
  }

  function applyInnerRam() {
    if (!canEditRam() || !isInnerDirty()) return;
    if (uiState.benchDraft.trip_current_a < uiState.benchDraft.current_limit_a) {
      uiState.benchDraft.trip_current_a = uiState.benchDraft.current_limit_a;
    }
    uiState.benchApplied.current_limit_a = uiState.benchDraft.current_limit_a;
    uiState.benchApplied.trip_current_a = uiState.benchDraft.trip_current_a;
    uiState.innerApplied = { ...uiState.innerDraft };
    uiState.iqTarget = clamp(uiState.iqTarget, -uiState.benchApplied.current_limit_a, uiState.benchApplied.current_limit_a);
    const ffTags = [
      uiState.innerApplied.ff_r ? 'R' : '',
      uiState.innerApplied.ff_l ? 'L' : '',
      uiState.innerApplied.ff_bemf ? '反电势' : '',
    ].filter(Boolean);
    logEvent(
      '写入电流环参数',
      `带宽 ${formatNumber(uiState.innerApplied.current_bandwidth_hz)} Hz · 斜率 ${formatNumber(uiState.innerApplied.iq_slew_a_s)} A/s · 限流 ${formatNumber(uiState.benchApplied.current_limit_a)} A${ffTags.length ? ` · 前馈(${ffTags.join('/')})` : ''}`,
      'ok',
    );
    writtenInlineMode = 'current';
    patchAfterRamWrite();
  }

  function applyOuterRam() {
    if (!canEditRam() || !isOuterDirty()) return;
    const keys = ownOuterKeys();
    for (let i = 0; i < keys.length; i += 1) {
      const k = keys[i];
      uiState.outerApplied[k] = uiState.outerDraft[k];
    }
    const o = uiState.outerApplied;
    const title = isImpSelected() ? '写入阻抗边界' : uiState.outerView === 'cascade' ? '写入串联参数' : '写入单环参数';
    const summary = isImpSelected()
      ? `力矩上限 ${formatNumber(o.torque_limit_nm)} N·m · 超速保护 ${formatNumber(o.velocity_limit_turns_s)} rev/s`
      : uiState.outerView === 'cascade'
      ? `速度 Kp=${formatNumber(o.velocity_kp)}，速度 Ki=${formatNumber(o.velocity_ki)}，积分限幅=${formatNumber(o.velocity_integral_limit_nm)}，位置 Kp=${formatNumber(o.cascade_position_kp)}`
      : `Kp=${formatNumber(o.position_kp)}，Ki=${formatNumber(o.position_ki)}，Kd=${formatNumber(o.position_kd)}，积分上限=${formatNumber(o.position_integral_limit_nm)}`;
    logEvent(title, summary, 'ok');
    writtenInlineMode = inlineParameterMode();
    patchAfterRamWrite();
  }

  // ── SVG 三轨同步示波器计算（电流 + 转速 + 位置同时绘制） ──────────────────

  function computeChartGeometry() {
    const ctx = getHostContext();
    const activeMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    const isOpenView = activeMode === 'open';
    const isImpView = activeMode === 'impedance';
    const isCurve = activeMode === 'outer' && isCurveExcitation(uiState.excitation) && Boolean(window.RefCurveGuide);
    const hasErrTrack = isCurve && uiState.showErrorTrack;
    const twoPi = Math.PI * 2;
    const spdScale = isImpView ? twoPi : 1;
    const posScale = isImpView ? twoPi : 1;
    const winSec = getActiveScopeWindowSec(isCurve);
    const muted = scopeUi.mutedTracks;

    let scopeMode = 'preview';
    if (scopeUi.frozen && Array.isArray(scopeUi.frozenHistory)) {
      scopeMode = 'frozen';
    } else if (isBusyPhase() || uiState.simFlags.remoteActive || uiState.hasRunTrace) {
      scopeMode = 'trace';
    } else if (ctx.offline) {
      scopeMode = 'offline';
    }

    const evalNonCurvePreview = (t) => {
      const period = Math.max(0.2, uiState.stepPeriodSec);
      const sign = uiState.excitation === 'step' && Math.floor(t / period) % 2 === 1 ? -1 : 1;
      const curLim = Math.max(0.2, uiState.benchApplied.current_limit_a);
      if (activeMode === 'open') {
        return {
          t,
          iq: null,
          ref: null,
          speedRps: null,
          speedRef: ctx.encoderValid ? sign * uiState.olDir * uiState.olSpeedRps : null,
          posTurns: null,
          posRef: null,
          err: null,
        };
      }
      if (activeMode === 'current') {
        return {
          t,
          iq: null,
          ref: clamp(sign * uiState.iqTarget, -curLim, curLim),
          speedRps: null,
          speedRef: null,
          posTurns: null,
          posRef: null,
          err: null,
        };
      }
      if (isImpView && window.ImpedanceGuide) {
        const g = window.ImpedanceGuide;
        const baseQ = g.state.draft.q_ref / twoPi;
        const effQ = sign * baseQ;
        const kt = getActiveKt();
        const tMax = Math.max(0.01, Number(uiState.outerApplied.torque_limit_nm) || 0.6);
        const tauCmd = clamp(
          -g.state.draft.kp * (0 - effQ * twoPi) + g.state.draft.kd * g.state.draft.omega_ref + g.state.draft.tau_ff,
          -tMax,
          tMax,
        );
        return {
          t,
          iq: null,
          ref: clamp(tauCmd / kt, -curLim, curLim),
          speedRps: null,
          speedRef: ctx.encoderValid ? g.state.draft.omega_ref / twoPi : null,
          posTurns: null,
          posRef: ctx.encoderValid ? effQ : null,
          err: null,
        };
      }
      if (uiState.outerCmd === 'vel') {
        const maxSpd = Math.max(1, uiState.outerApplied.velocity_limit_turns_s || 20);
        return {
          t,
          iq: null,
          ref: null,
          speedRps: null,
          speedRef: ctx.encoderValid ? clamp(sign * uiState.velDir * uiState.velSpeedRps, -maxSpd, maxSpd) : null,
          posTurns: null,
          posRef: null,
          err: null,
        };
      }
      return {
        t,
        iq: null,
        ref: null,
        speedRps: null,
        speedRef: null,
        posTurns: null,
        posRef: ctx.encoderValid ? (uiState.excitation === 'step' ? (sign > 0 ? uiState.posMoveTurns : 0) : uiState.posMoveTurns) : null,
        err: null,
      };
    };

    let samples = [];
    let startS = 0;
    let endS = winSec;
    let firstSampleT = 0;
    let lastSampleT = 0;

    if (scopeMode === 'frozen' || scopeMode === 'trace') {
      samples = scopeMode === 'frozen' ? scopeUi.frozenHistory : uiState.history;
      firstSampleT = samples.length ? Number(samples[0].t) || 0 : 0;
      lastSampleT = samples.length ? Number(samples[samples.length - 1].t) || 0 : 0;
      endS = Math.max(winSec, lastSampleT);
      startS = endS - winSec;
    } else if (scopeMode === 'preview') {
      if (isCurve) {
        samples = uiState.history;
      } else if (uiState.excitation === 'step') {
        const period = Math.max(0.2, uiState.stepPeriodSec);
        samples.push(evalNonCurvePreview(0));
        for (let edge = period; edge < winSec - 1e-6; edge += period) {
          samples.push({ ...evalNonCurvePreview(edge - 1e-4), t: edge });
          samples.push({ ...evalNonCurvePreview(edge + 1e-4), t: edge });
        }
        samples.push({ ...evalNonCurvePreview(Math.max(0, winSec - 1e-4)), t: winSec });
      } else {
        samples.push(evalNonCurvePreview(0));
        samples.push(evalNonCurvePreview(winSec));
      }
      firstSampleT = 0;
      lastSampleT = winSec;
    }

    const evalPreviewAt = (tSec) => {
      if (!isCurve) return evalNonCurvePreview(tSec);
      const ref = window.RefCurveGuide.evaluate(uiState.excitation, uiState.outerCmd, tSec, uiState.durationSec);
      const kt = getActiveKt();
      const curLim = Math.max(0.2, uiState.benchApplied.current_limit_a);
      const ffOn = window.RefCurveGuide.state.feedforward;
      const fBlend = Math.abs(ref.vel) < 1e-4 ? 0 : ref.vel / (Math.abs(ref.vel) + 0.05);
      const estTorque = ffOn ? 0.00075 * twoPi * ref.acc + 0.006 * fBlend : 0;
      return {
        t: tSec,
        iq: null,
        ref: clamp(estTorque / kt, -curLim, curLim),
        speedRps: null,
        speedRef: ctx.encoderValid ? ref.vel : null,
        posTurns: null,
        posRef: ctx.encoderValid && uiState.outerCmd === 'pos' ? ref.pos : null,
        err: null,
      };
    };

    const limit = Math.max(0.5, uiState.benchApplied.current_limit_a, Math.abs(uiState.iqTarget) * 1.15);
    let iqMax = Math.max(limit, 1.5);
    let spdMax =
      activeMode === 'open'
        ? Math.max(uiState.olSpeedRps * 1.25, 10)
        : isCurve
          ? Math.max(window.RefCurveGuide.validate(uiState.excitation, uiState.outerCmd, uiState.outerApplied, uiState.outerLoopMode, uiState.durationSec).peakVel * 1.25, 2)
          : activeMode === 'outer' && uiState.outerCmd === 'vel'
            ? Math.max(uiState.velSpeedRps * 1.25, 10)
            : isImpView
              ? 4
              : 15;

    let minPos = 0;
    let maxPos = 0;
    if (scopeMode !== 'offline') {
      if (isCurve && uiState.outerCmd === 'pos') {
        const amp = Math.max(0.05, Number(window.RefCurveGuide.state.posAmpTurns) || 0.5);
        minPos = -amp;
        maxPos = amp;
      } else if (activeMode === 'outer' && uiState.outerCmd === 'pos') {
        minPos = Math.min(0, uiState.posMoveTurns, uiState.simPosGoalTurns);
        maxPos = Math.max(0, uiState.posMoveTurns, uiState.simPosGoalTurns);
      } else if (isImpView && window.ImpedanceGuide) {
        const qRef = window.ImpedanceGuide.state.draft.q_ref;
        minPos = uiState.excitation === 'step' ? Math.min(0, -Math.abs(qRef)) : Math.min(0, qRef);
        maxPos = uiState.excitation === 'step' ? Math.max(0, Math.abs(qRef)) : Math.max(0, qRef);
      }
    }

    let errMaxRaw = uiState.outerCmd === 'vel' ? 0.15 : 0.04;
    for (let i = 0; i < samples.length; i += 1) {
      const it = samples[i];
      if (it.iq !== null && Number.isFinite(it.iq) && Math.abs(it.iq) * 1.15 > iqMax) {
        iqMax = Math.abs(it.iq) * 1.15;
      }
      if (!isOpenView && it.ref !== null && Number.isFinite(it.ref) && Math.abs(it.ref) * 1.1 > iqMax) {
        iqMax = Math.abs(it.ref) * 1.1;
      }
      if (it.speedRps !== null && Number.isFinite(it.speedRps) && Math.abs(it.speedRps * spdScale) * 1.15 > spdMax) {
        spdMax = Math.abs(it.speedRps * spdScale) * 1.15;
      }
      if (it.speedRef !== null && Number.isFinite(it.speedRef) && Math.abs(it.speedRef * spdScale) * 1.15 > spdMax) {
        spdMax = Math.abs(it.speedRef * spdScale) * 1.15;
      }
      if (it.posTurns !== null && Number.isFinite(it.posTurns)) {
        const pv = it.posTurns * posScale;
        if (pv < minPos) minPos = pv;
        if (pv > maxPos) maxPos = pv;
      }
      if (it.posRef !== null && Number.isFinite(it.posRef)) {
        const prv = it.posRef * posScale;
        if (prv < minPos) minPos = prv;
        if (prv > maxPos) maxPos = prv;
      }
      if (it.err !== null && Number.isFinite(it.err) && Math.abs(it.err) * 1.25 > errMaxRaw) {
        errMaxRaw = Math.abs(it.err) * 1.25;
      }
    }

    const iqRounded = Math.ceil(iqMax * 2) / 2;
    const spdRounded = isImpView
      ? Math.max(2, Math.ceil(spdMax / 2) * 2)
      : isCurve
        ? (spdMax <= 2.5 ? Math.ceil(spdMax * 2) / 2 : spdMax <= 10 ? Math.ceil(spdMax) : Math.ceil(spdMax / 5) * 5)
        : Math.ceil(spdMax / 5) * 5;
    const errSteps = [0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0];
    const errRounded = errSteps.find((s) => s >= errMaxRaw) || Math.ceil(errMaxRaw);

    let posLo = -1.0;
    let posHi = 1.0;
    if (Math.abs(minPos) > 0.05 || Math.abs(maxPos) > 0.05) {
      const span = Math.max(0.2, maxPos - minPos);
      const rawLo = minPos - 0.15 * span;
      const rawHi = maxPos + 0.15 * span;
      const rawSpan = Math.max(0.2, rawHi - rawLo);
      const step = rawSpan <= 0.6 ? 0.1 : rawSpan <= 1.2 ? 0.2 : rawSpan <= 2.5 ? 0.5 : rawSpan <= 10 ? 1 : rawSpan <= 30 ? 5 : 10;
      posLo = Math.floor(rawLo / step) * step;
      posHi = Math.ceil(rawHi / step) * step;
      if (posHi - posLo < step) posHi = posLo + step;
    }
    const posMid = (posLo + posHi) / 2;

    const w = 600;
    const h = 84;
    const padY = 7;
    const midY = h / 2;
    const spanY = midY - padY;

    const toYIq = (v) => clamp(midY - (v / iqRounded) * spanY, padY, h - padY);
    const toYSpd = (v) => clamp(midY - (v / spdRounded) * spanY, padY, h - padY);
    const toYPos = (v) => clamp(h - padY - ((v - posLo) / Math.max(0.1, posHi - posLo)) * (h - 2 * padY), padY, h - padY);
    const toYErr = (v) => clamp(midY - (v / errRounded) * spanY, padY, h - padY);

    const buildSeries = (getter, toY, enabled = true) => {
      if (!enabled || !samples.length) return { points: '', last: null };
      const pts = [];
      let prevValid = null;
      let insertedLeftEdge = false;
      let last = null;
      for (let i = 0; i < samples.length; i += 1) {
        const item = samples[i];
        const v = getter(item);
        if (v === null || v === undefined || !Number.isFinite(v)) continue;
        const t = Number(item.t);
        if (!Number.isFinite(t)) continue;
        if (t < startS - 1e-9) {
          prevValid = { t, v };
          continue;
        }
        if (!insertedLeftEdge && prevValid !== null && t > startS + 1e-9 && t > prevValid.t + 1e-9) {
          const alpha = clamp((startS - prevValid.t) / (t - prevValid.t), 0, 1);
          const v0 = prevValid.v + (v - prevValid.v) * alpha;
          pts.push(`0.0,${toY(v0).toFixed(1)}`);
        }
        insertedLeftEdge = true;
        const x = clamp(((t - startS) / winSec) * w, 0, w);
        const y = toY(v);
        pts.push(`${x.toFixed(1)},${y.toFixed(1)}`);
        last = {
          xPct: (x / w) * 100,
          yPct: (y / h) * 100,
          t,
          v,
        };
      }
      return { points: pts.join(' '), last };
    };

    const drawLive = scopeMode === 'trace' || scopeMode === 'frozen';
    const drawRef = scopeMode !== 'offline' && scopeUi.showRef;
    const iqSeries = buildSeries((it) => it.iq, toYIq, drawLive && !muted.iq);
    const refSeries = buildSeries((it) => it.ref, toYIq, drawRef && !isOpenView && !muted.iq);
    const spdSeries = buildSeries((it) => (it.speedRps !== null ? it.speedRps * spdScale : null), toYSpd, drawLive && !muted.speed);
    const spdRefSeries = buildSeries((it) => (it.speedRef !== null ? it.speedRef * spdScale : null), toYSpd, drawRef && !muted.speed);
    const posSeries = buildSeries((it) => (it.posTurns !== null ? it.posTurns * posScale : null), toYPos, drawLive && !muted.pos);
    const posRefSeries = buildSeries((it) => (it.posRef !== null ? it.posRef * posScale : null), toYPos, drawRef && !muted.pos);
    const errSeries = buildSeries((it) => it.err, toYErr, hasErrTrack && drawLive && !muted.err);

    const isZeroBased = Math.abs(startS) < 1e-4;
    const xLabels = [];
    for (let k = 0; k <= 5; k += 1) {
      const tk = startS + (winSec * k) / 5;
      xLabels.push(isZeroBased && Math.abs(tk - Math.round(tk)) < 0.05 ? `${Math.round(tk)}s` : `${tk.toFixed(1)}s`);
    }

    const spdDec = spdRounded < 3 && !Number.isInteger(spdRounded) ? 1 : 0;
    const errDec = errRounded < 0.1 ? 2 : errRounded < 1 ? 1 : 0;
    const showPosZero = posLo <= 1e-6 && posHi >= -1e-6;
    const posZeroY = clamp(toYPos(0), padY, h - padY);
    const isLiveSweep = scopeMode === 'trace' && (isBusyPhase() || uiState.simFlags.remoteActive);

    return {
      scopeMode,
      isOpenView,
      isImpView,
      isCurve,
      hasErrTrack,
      encoderValid: ctx.encoderValid,
      spdScale,
      posScale,
      spdUnit: isImpView ? 'rad/s' : 'rev/s',
      posUnit: isImpView ? 'rad' : 'rev',
      errUnit: uiState.outerCmd === 'vel' ? 'rev/s' : 'rev',
      winSec,
      startS,
      endS,
      firstSampleT,
      lastSampleT,
      samples,
      evalPreviewAt,
      iqMax: iqRounded,
      spdMax: spdRounded,
      posLo,
      posMid,
      posHi,
      showPosZero,
      posZeroY,
      errMax: errRounded,
      axisIqTop: formatAxisTick(iqRounded, 1),
      axisIqMid: '0',
      axisIqBot: formatAxisTick(-iqRounded, 1),
      axisSpdTop: formatAxisTick(spdRounded, spdDec),
      axisSpdMid: '0',
      axisSpdBot: formatAxisTick(-spdRounded, spdDec),
      axisPosTop: formatAxisTick(posHi, 1),
      axisPosMid: formatAxisTick(posMid, 1),
      axisPosBot: formatAxisTick(posLo, 1),
      axisErrTop: formatAxisTick(errRounded, errDec),
      axisErrBot: formatAxisTick(-errRounded, errDec),
      toYIq,
      toYSpd,
      toYPos,
      toYErr,
      h,
      xLabels,
      iqPoints: iqSeries.points,
      refPoints: refSeries.points,
      spdPoints: spdSeries.points,
      spdRefPoints: spdRefSeries.points,
      posPoints: posSeries.points,
      posRefPoints: posRefSeries.points,
      errPoints: errSeries.points,
      liveHeads: isLiveSweep
        ? {
            iq: iqSeries.last,
            speed: spdSeries.last,
            pos: posSeries.last,
            err: errSeries.last,
          }
        : { iq: null, speed: null, pos: null, err: null },
      emptyTitle: ctx.linkDown ? '通信已断开' : '未连接设备',
      emptyDesc: ctx.linkDown ? '请恢复链路后继续观测波形' : '连接串口 / CAN，或将上方数据来源切换为「模拟」',
    };
  }

  // ── DOM 就地更新（拖动、数字输入、200 ms 采样无闪动更新） ─────────────────

  function setLiveText(key, text) {
    const nodes = document.querySelectorAll(`[data-spin-live="${key}"]`);
    for (let i = 0; i < nodes.length; i += 1) {
      if (nodes[i].textContent !== text) nodes[i].textContent = text;
    }
  }

  function buildStatusSnapshot() {
    const ctx = getHostContext();
    const runningMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    const kpiIq = ctx.offline ? '--' : `${formatSigned(uiState.currentIq, 2)} A`;
    let kpiIqSub = '';
    if (runningMode === 'open') {
      kpiIqSub = `电压目标 ${formatSigned(uiState.olDir * uiState.olVoltageV, 1)} V`;
    } else if (runningMode === 'current') {
      kpiIqSub = `目标 ${formatSigned(uiState.iqTarget, 2)} A`;
    } else if (runningMode === 'impedance') {
      kpiIqSub = `目标 Iq ${formatSigned(uiState.currentIqRef, 2)} A`;
    } else {
      kpiIqSub = `外环参考 ${formatSigned(uiState.currentIqRef, 2)} A`;
    }

    const isImp = runningMode === 'impedance';
    const twoPi = Math.PI * 2;
    let kpiSpeed = '--';
    let kpiSpeedSub = '待机';
    let kpiPos = '--';
    let kpiPosSub = '待机';
    if (!ctx.offline) {
      if (!ctx.encoderValid) {
        kpiSpeed = '无编码器';
        kpiSpeedSub = uiState.phase === 'running' ? '开环无转速反馈' : '无反馈';
        kpiPos = '无编码器';
        kpiPosSub = '无反馈';
      } else if (isImp && window.ImpedanceGuide) {
        const g = window.ImpedanceGuide;
        const velRad = uiState.currentSpeedRps * twoPi;
        const posRad = uiState.simPosTurns * twoPi;
        kpiSpeed = `${formatSigned(velRad, Math.abs(velRad) >= 10 ? 1 : 2)} rad/s`;
        kpiSpeedSub = `ω_ref ${formatSigned(g.state.draft.omega_ref, 2)} rad/s`;
        kpiPos = `${formatSigned(posRad, 2)} rad`;
        kpiPosSub = `q_ref ${formatSigned(g.state.draft.q_ref, 2)} rad`;
      } else {
        const lastPt = uiState.history.length ? uiState.history[uiState.history.length - 1] : null;
        const hasErr = lastPt && Number.isFinite(lastPt.err);
        kpiSpeed = `${formatSigned(uiState.currentSpeedRps, 1)} rev/s`;
        if (runningMode === 'outer' && uiState.outerCmd === 'vel' && isCurveExcitation(uiState.excitation) && hasErr && uiState.phase === 'running') {
          kpiSpeedSub = `误差 ${formatSigned(lastPt.err, 2)} rev/s`;
        } else {
          kpiSpeedSub = `${Math.round(uiState.currentSpeedRps * 60)} RPM`;
        }
        kpiPos = `${formatSigned(uiState.simPosTurns, 2)} rev`;
        if (runningMode === 'outer' && uiState.outerCmd === 'pos') {
          if (isCurveExcitation(uiState.excitation) && hasErr && uiState.phase === 'running') {
            kpiPosSub = `误差 ${formatSigned(lastPt.err, 3)} rev`;
          } else if (isCurveExcitation(uiState.excitation)) {
            kpiPosSub = `幅值 ±${formatNumber(window.RefCurveGuide?.state?.posAmpTurns || 0.5)} rev`;
          } else {
            const goalShown = uiState.phase === 'running' ? uiState.simPosGoalTurns : uiState.posMoveTurns;
            kpiPosSub = `目标 ${formatSigned(goalShown, 2)} rev`;
          }
        } else {
          kpiPosSub = uiState.phase === 'running' ? '累计多圈行程' : '起始参考 0';
        }
      }
    }

    let kpiBridge = '待机';
    let kpiBridgeTone = '';
    if (ctx.linkDown) {
      kpiBridge = '链路断开';
      kpiBridgeTone = 'is-danger';
    } else if (ctx.disconnected) {
      kpiBridge = '未连接';
    } else if (uiState.phase === 'fault') {
      kpiBridge = '故障锁存';
      kpiBridgeTone = 'is-danger';
    } else if (uiState.phase === 'uncertain') {
      kpiBridge = '状态未知';
      kpiBridgeTone = 'is-warn';
    } else if (uiState.phase === 'stopping') {
      kpiBridge = '停机中';
      kpiBridgeTone = 'is-warn';
    } else if (uiState.phase === 'running' || uiState.simFlags.remoteActive) {
      kpiBridge = '输出中';
      kpiBridgeTone = 'is-accent';
    }

    let kpiBridgeSub = uiState.durationMode === 'timed' ? `${formatNumber(uiState.durationSec)} s 定时` : '连续模式';
    if (uiState.phase === 'running') {
      kpiBridgeSub = isImp && window.ImpedanceGuide
        ? `${window.ImpedanceGuide.state.txHz} Hz · 余 ${window.ImpedanceGuide.state.watchdogRemainMs} ms`
        : uiState.durationMode === 'timed'
          ? `${uiState.elapsedSec.toFixed(1)} / ${formatNumber(uiState.durationSec)} s`
          : `${uiState.elapsedSec.toFixed(1)} s · 心跳 ${uiState.heartbeatCount}`;
    } else if (isImp && window.ImpedanceGuide) {
      kpiBridgeSub = `${window.ImpedanceGuide.state.txHz} Hz / ${window.ImpedanceGuide.WATCHDOG_MS} ms`;
    } else if (uiState.phase === 'stopping') {
      kpiBridgeSub = `降流 ${STOP_RAMP_RATE_AS.toFixed(1)} A/s`;
    } else if (uiState.simFlags.remoteActive) {
      kpiBridgeSub = '远程控制中';
    }

    // 裕量与负载仪条计算
    const trip = Math.max(0.5, uiState.benchApplied.trip_current_a);
    const lim = Math.max(0.2, uiState.benchApplied.current_limit_a);
    const absIq = Math.abs(uiState.currentIq);
    const iqMeterPct = clamp((absIq / trip) * 100, 0, 100);
    const iqNotchPct = clamp((lim / trip) * 100, 5, 96);
    const iqMeterCls = absIq >= trip * 0.92 ? 'is-danger' : absIq >= lim * 0.85 ? 'is-warn' : '';
    const iqMeterVal = `${absIq.toFixed(2)} / ${formatNumber(lim)} A`;

    let auxLabel = '调制深度';
    let auxPct = 0;
    let auxVal = '0% · 0.0 V';
    let auxCls = 'is-aux';
    if (runningMode === 'outer' || runningMode === 'impedance') {
      auxLabel = '力矩占比';
      const tMax = Math.max(0.05, uiState.outerApplied.torque_limit_nm);
      auxPct = clamp((uiState.currentTorqueNm / tMax) * 100, 0, 100);
      auxVal = `${uiState.currentTorqueNm.toFixed(3)} / ${formatNumber(tMax)} N·m`;
      if (auxPct >= 90) auxCls = 'is-warn';
    } else {
      const bus = Math.max(6, uiState.busVoltageRead);
      const absVq = Math.abs(uiState.currentVq);
      auxPct = clamp((absVq / bus) * 100, 0, 100);
      auxVal = `${Math.round(auxPct)}% · ${absVq.toFixed(1)} V`;
      if (auxPct >= 85) auxCls = 'is-warn';
    }

    const impG = isImp && window.ImpedanceGuide ? window.ImpedanceGuide : null;
    const progressPct =
      !impG && uiState.phase === 'running' && uiState.durationMode === 'timed'
        ? clamp((uiState.elapsedSec / Math.max(0.5, uiState.durationSec)) * 100, 0, 100)
        : 0;

    const isCanImp = ctx.linkMode === 'can';
    const presetDurDesc = uiState.durationMode === 'timed' ? `定时 ${formatNumber(uiState.durationSec)} s` : '连续模式';
    const progressLeft = ctx.linkDown
      ? '通信已断开 · 请恢复链路'
      : ctx.disconnected
        ? `未连接 · 预设${presetDurDesc}`
        : impG
          ? uiState.phase === 'running'
            ? (isCanImp
                ? `运行中 · CAN ${impG.state.txHz} Hz 续期（余 ${impG.state.watchdogRemainMs} ms）`
                : `运行中 · 串口 ${impG.state.txHz} Hz 续期 + 200 Hz 推流`)
            : uiState.phase === 'stopping'
              ? '降流停机中'
              : (isCanImp
                  ? `待机 · CAN ${impG.state.txHz} Hz 续期（${impG.WATCHDOG_MS} ms 超时）`
                  : `待机 · 串口 ${impG.state.txHz} Hz 续期 + 200 Hz 推流`)
          : uiState.phase === 'running'
            ? uiState.durationMode === 'timed'
              ? `运行中 · ${Math.round(progressPct)}%`
              : `运行中 · 心跳间隔 ${uiState.lastHeartbeatAgoMs} ms`
            : uiState.phase === 'stopping'
              ? '降流停机中'
              : `待机 · ${presetDurDesc}`;

    const progressRight = impG
      ? `${formatNumber(uiState.benchApplied.current_limit_a)} A 限流 / ${formatNumber(uiState.outerApplied.torque_limit_nm)} N·m 限矩`
      : uiState.phase === 'running' && uiState.durationMode === 'timed'
        ? `剩余 ${Math.max(0, uiState.durationSec - uiState.elapsedSec).toFixed(1)} s`
        : `${formatNumber(uiState.benchApplied.current_limit_a)} A 限流 / ${formatNumber(uiState.benchApplied.trip_current_a)} A 跳闸`;

    const modeTag =
      runningMode === 'open'
        ? '开环'
        : runningMode === 'current'
          ? '电流'
          : runningMode === 'impedance'
            ? '阻抗'
            : uiState.outerLoopMode === 1
              ? '串联'
              : '单环';

    const axisText =
      ctx.linkDown
        ? '连接断开'
        : ctx.disconnected
          ? '未连接'
          : uiState.phase === 'fault'
            ? '故障锁存'
            : uiState.phase === 'uncertain'
              ? '输出未知'
              : uiState.phase === 'stopping'
                ? '降流停机'
                : uiState.phase === 'running'
                  ? `${modeTag}运行 · 已开桥`
                  : uiState.simFlags.remoteActive
                    ? '其他客户端控制'
                    : '待机 · 已关桥';

    const busIdText = ctx.offline
      ? '--'
      : `${uiState.busVoltageRead.toFixed(1)} V · Id ${formatSigned(uiState.currentId, 2)} A`;

    const faultLimitText =
      ctx.offline || ctx.unknown || uiState.phase === 'uncertain' ? '未知' :
        uiState.phase === 'fault' || ctx.protection === 'fault' ? '故障锁存' :
          ctx.protection === 'unknown' ? '未知' : uiState.limitActive ? '限流中' : '正常';

    const linkTextMap = { can: 'CAN', serial: '串口', demo: '模拟' };
    const linkEncText = ctx.disconnected
      ? `${linkTextMap[ctx.linkMode] || '串口'} · 未连接`
      : `${linkTextMap[ctx.linkMode] || '串口'} · ${ctx.encoderValid ? '编码有效' : '无编码'}`;

    const benchSuffix = isBenchDirty() ? '（待写入）' : '';
    const benchSummary =
      uiState.mode === 'current'
        ? `台架 ${formatNumber(uiState.benchApplied.bus_voltage_v)} V · 跳闸 ${formatNumber(uiState.benchApplied.trip_current_a)} A · ${formatNumber(uiState.benchApplied.pole_pairs, { integer: true })} pp${benchSuffix}`
        : `台架 ${formatNumber(uiState.benchApplied.bus_voltage_v)} V · 限流 ${formatNumber(uiState.benchApplied.current_limit_a)} A · 跳闸 ${formatNumber(uiState.benchApplied.trip_current_a)} A · ${formatNumber(uiState.benchApplied.pole_pairs, { integer: true })} pp · Kt ${formatNumber(uiState.benchApplied.torque_constant_nm_per_a)} N·m/A${benchSuffix}`;

    const activeCurve = runningMode === 'outer' && isCurveExcitation(uiState.excitation) && Boolean(window.RefCurveGuide);
    const impTxHz = window.ImpedanceGuide?.state?.txHz || 50;
    const scopeSample = ctx.linkDown
      ? `${linkTextMap[ctx.linkMode] || '串口'}已断开`
      : ctx.disconnected
        ? `${linkTextMap[ctx.linkMode] || '串口'}未连接`
        : activeCurve
          ? (ctx.linkMode === 'demo' ? '50 Hz 演练 · 1 kHz 外环' : '1 kHz 板载外环')
          : isImp
            ? (ctx.linkMode === 'demo' ? '5 Hz 演练' : ctx.linkMode === 'can' ? `CAN ${impTxHz} Hz` : `串口 ${scopeUi.streamRateHz} Hz 推流`)
            : (ctx.linkMode === 'demo' ? '5 Hz 演练' : ctx.linkMode === 'can' ? 'CAN 遥测' : `串口 ${scopeUi.streamRateHz} Hz 推流`);

    const scopeTitle = ctx.linkDown
      ? (uiState.hasRunTrace ? '连接断开 · 保留波形' : '连接断开')
      : ctx.disconnected
        ? '未连接'
        : scopeUi.frozen
          ? '已定格'
          : ctx.unknown || uiState.phase === 'uncertain'
            ? '状态未知 · 保留波形'
            : isBusyPhase() || uiState.simFlags.remoteActive
              ? '采集中'
              : uiState.hasRunTrace
                ? '上次运行'
                : '待机 · 目标预览';

    const scopeDotState = ctx.linkDown || uiState.phase === 'fault'
      ? 'is-fault'
      : scopeUi.frozen
        ? 'is-frozen'
        : isBusyPhase() || uiState.simFlags.remoteActive
          ? 'is-running'
          : !ctx.disconnected && !ctx.unknown && uiState.phase === 'idle' && !uiState.hasRunTrace
            ? 'is-preview'
            : '';

    return {
      scopeTitle,
      scopeSample,
      scopeDotState,
      kpiIq,
      kpiIqSub,
      kpiSpeed,
      kpiSpeedSub,
      kpiPos,
      kpiPosSub,
      kpiBridge,
      kpiBridgeTone,
      kpiBridgeSub,
      iqMeterPct,
      iqNotchPct,
      iqMeterCls,
      iqMeterVal,
      auxLabel,
      auxPct,
      auxVal,
      auxCls,
      progressPct,
      progressLeft,
      progressRight,
      axisText,
      busIdText,
      faultLimitText,
      linkEncText,
      benchSummary,
    };
  }

  /** 根据悬停或锁定比例刷新三轨同步游标、采样圆点与不遮挡读数徽章。 */
  function updateScopeCursorDom(geomArg, snapArg) {
    const scopeEl = document.querySelector('.spin-scope');
    if (!scopeEl) return;
    const geom = geomArg || computeChartGeometry();
    const snap = snapArg || buildStatusSnapshot();
    const rawRatio = scopeUi.lockedRatio !== null ? scopeUi.lockedRatio : scopeUi.hoverRatio;
    const cursorActive = geom.scopeMode !== 'offline' && rawRatio !== null && Number.isFinite(rawRatio);

    const footNormal = scopeEl.querySelector('[data-spin-live="progressLeft"]');
    const footCursor = scopeEl.querySelector('[data-scope-cursor-status]');
    const hairNodes = scopeEl.querySelectorAll('[data-scope-hair]');
    const dotNodes = scopeEl.querySelectorAll('[data-scope-dot]');
    const badgeNodes = scopeEl.querySelectorAll('[data-scope-badge]');

    if (!cursorActive) {
      if (footNormal) {
        footNormal.hidden = false;
        if (footNormal.textContent !== snap.progressLeft) footNormal.textContent = snap.progressLeft;
      }
      if (footCursor) footCursor.hidden = true;
      for (let i = 0; i < hairNodes.length; i += 1) hairNodes[i].hidden = true;
      for (let i = 0; i < dotNodes.length; i += 1) dotNodes[i].hidden = true;
      for (let i = 0; i < badgeNodes.length; i += 1) badgeNodes[i].hidden = true;
      return;
    }

    const ratio = clamp(rawRatio, 0, 1);
    const tCursor = geom.startS + ratio * geom.winSec;
    let xPct = ratio * 100;
    let tDisplay = tCursor;
    let pt = null;
    let sampled = false;

    if (geom.scopeMode === 'preview') {
      pt = geom.evalPreviewAt(tCursor);
      sampled = true;
    } else if (geom.samples.length > 0) {
      const tol = Math.max(0.18, geom.winSec * 0.025);
      if (tCursor >= geom.firstSampleT - tol && tCursor <= geom.lastSampleT + tol) {
        // 样点按时间戳单调排列，二分查找最接近指针时刻的采样点。
        const arr = geom.samples;
        let lo = 0;
        let hi = arr.length - 1;
        while (lo < hi) {
          const mid = (lo + hi) >> 1;
          if (arr[mid].t < tCursor) lo = mid + 1;
          else hi = mid;
        }
        let bestIdx = lo;
        if (lo > 0 && Math.abs(arr[lo - 1].t - tCursor) < Math.abs(arr[lo].t - tCursor)) {
          bestIdx = lo - 1;
        }
        pt = arr[bestIdx];
        tDisplay = Number(pt.t) || 0;
        xPct = clamp(((tDisplay - geom.startS) / geom.winSec) * 100, 0, 100);
        sampled = true;
      }
    }

    const isLocked = scopeUi.lockedRatio !== null;
    const isFlipLeft = xPct > 60;
    const xPctText = `${xPct.toFixed(3)}%`;

    if (footNormal) footNormal.hidden = true;
    if (footCursor) {
      footCursor.hidden = false;
      footCursor.className = `spin-cursor-chip${isLocked ? ' is-locked' : ''}`;
      const suffix = geom.scopeMode === 'preview'
        ? '目标预览'
        : sampled
          ? (isLocked ? '点击解锁 (Esc)' : '点击画布锁定')
          : '待采样';
      footCursor.textContent = `${isLocked ? '锁定' : '游标'} t = ${tDisplay.toFixed(2)} s · ${suffix}`;
    }

    const tracks = [
      {
        key: 'iq',
        muted: Boolean(scopeUi.mutedTracks.iq),
        encOk: true,
        meas: pt && pt.iq !== null && Number.isFinite(pt.iq) ? pt.iq : null,
        ref: !geom.isOpenView && scopeUi.showRef && pt && pt.ref !== null && Number.isFinite(pt.ref) ? pt.ref : null,
        vq: geom.isOpenView && pt && pt.ref !== null && Number.isFinite(pt.ref) ? pt.ref : null,
        toY: geom.toYIq,
        digits: 2,
        refDigits: 2,
        unit: 'A',
      },
      {
        key: 'speed',
        muted: Boolean(scopeUi.mutedTracks.speed),
        encOk: geom.encoderValid,
        meas: pt && pt.speedRps !== null && Number.isFinite(pt.speedRps) ? pt.speedRps * geom.spdScale : null,
        ref: scopeUi.showRef && pt && pt.speedRef !== null && Number.isFinite(pt.speedRef) ? pt.speedRef * geom.spdScale : null,
        toY: geom.toYSpd,
        digits: 1,
        refDigits: 1,
        unit: geom.spdUnit,
      },
      {
        key: 'pos',
        muted: Boolean(scopeUi.mutedTracks.pos),
        encOk: geom.encoderValid,
        meas: pt && pt.posTurns !== null && Number.isFinite(pt.posTurns) ? pt.posTurns * geom.posScale : null,
        ref: scopeUi.showRef && pt && pt.posRef !== null && Number.isFinite(pt.posRef) ? pt.posRef * geom.posScale : null,
        toY: geom.toYPos,
        digits: 2,
        refDigits: 2,
        unit: geom.posUnit,
      },
      {
        key: 'err',
        muted: Boolean(scopeUi.mutedTracks.err),
        encOk: geom.encoderValid,
        meas: pt && pt.err !== null && Number.isFinite(pt.err) ? pt.err : null,
        ref: null,
        toY: geom.toYErr,
        digits: uiState.outerCmd === 'vel' ? 2 : 3,
        refDigits: 2,
        unit: geom.errUnit,
      },
    ];

    for (let i = 0; i < tracks.length; i += 1) {
      const tr = tracks[i];
      const canvas = scopeEl.querySelector(`[data-scope-canvas="${tr.key}"]`);
      if (!canvas) continue;
      const hair = canvas.querySelector('[data-scope-hair]');
      const dot = canvas.querySelector(`[data-scope-dot="${tr.key}"]`);
      const badge = canvas.querySelector(`[data-scope-badge="${tr.key}"]`);

      if (hair) {
        hair.hidden = tr.muted;
        hair.classList.toggle('is-locked', isLocked);
        hair.style.left = xPctText;
      }

      const dotVal = !tr.muted && sampled ? (tr.meas !== null ? tr.meas : tr.ref) : null;
      if (dot) {
        if (dotVal !== null && Number.isFinite(dotVal)) {
          dot.hidden = false;
          dot.classList.toggle('is-ref', tr.meas === null);
          dot.style.left = xPctText;
          dot.style.top = `${((tr.toY(dotVal) / geom.h) * 100).toFixed(3)}%`;
        } else {
          dot.hidden = true;
        }
      }

      if (badge) {
        badge.hidden = tr.muted;
        badge.classList.toggle('is-left', isFlipLeft);
        if (isFlipLeft) {
          badge.style.left = '';
          badge.style.right = `calc(100% - ${xPctText} + 8px)`;
        } else {
          badge.style.right = '';
          badge.style.left = `calc(${xPctText} + 8px)`;
        }
        let text = '--';
        if (!tr.encOk) {
          text = '无编码器';
        } else if (!sampled) {
          text = '待采样';
        } else if (tr.meas !== null) {
          text = `${formatSigned(tr.meas, tr.digits)} ${tr.unit}`;
          if (tr.ref !== null) text += ` · 目标 ${formatSigned(tr.ref, tr.refDigits)}`;
          else if (tr.vq !== null && Number.isFinite(tr.vq)) text += ` · Vq ${formatSigned(tr.vq, 1)} V`;
        } else if (tr.ref !== null) {
          text = `目标预览 ${formatSigned(tr.ref, tr.refDigits)} ${tr.unit}`;
        }
        if (badge.textContent !== text) badge.textContent = text;
      }
    }
  }

  function getParamsBadgeInfo() {
    const dirty = isCurrentModeDirty();
    const mode = inlineParameterMode();
    if (dirty && writtenInlineMode === mode) writtenInlineMode = '';
    return { text: dirty ? '待写入 RAM' : writtenInlineMode === mode ? '已写入 RAM' : 'RAM 已读回', cls: dirty ? 'is-dirty' : '' };
  }

  function patchLiveDom() {
    const snap = buildStatusSnapshot();
    const geom = computeChartGeometry();
    const liveActive = isBusyPhase() || uiState.simFlags.remoteActive;
    const runningMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    const showKpiProg = uiState.durationMode === 'timed' && runningMode !== 'impedance';

    setLiveText('scopeTitle', snap.scopeTitle);
    setLiveText('scopeSample', snap.scopeSample);
    setLiveText('kpiIq', snap.kpiIq);
    setLiveText('kpiIqSub', snap.kpiIqSub);
    setLiveText('kpiSpeed', snap.kpiSpeed);
    setLiveText('kpiSpeedSub', snap.kpiSpeedSub);
    setLiveText('kpiPos', snap.kpiPos);
    setLiveText('kpiPosSub', snap.kpiPosSub);
    setLiveText('kpiBridge', snap.kpiBridge);
    setLiveText('kpiBridgeSub', snap.kpiBridgeSub);
    setLiveText('iqMeterVal', snap.iqMeterVal);
    setLiveText('auxMeterLabel', snap.auxLabel);
    setLiveText('auxMeterVal', snap.auxVal);
    setLiveText('progressLeft', snap.progressLeft);
    setLiveText('progressRight', snap.progressRight);
    setLiveText('axisText', snap.axisText);
    setLiveText('busIdText', snap.busIdText);
    setLiveText('faultLimitText', snap.faultLimitText);
    setLiveText('linkEncText', snap.linkEncText);
    setLiveText('benchSummary', snap.benchSummary);
    setLiveText('olEquiv', buildOlEquivText());
    setLiveText(
      'velEquiv',
      `= ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} rev/s · ${uiState.velDir * Math.round(uiState.velSpeedRps * 60)} RPM`,
    );

    const bridgeNode = document.querySelector('[data-spin-live="kpiBridge"]');
    if (bridgeNode) {
      bridgeNode.className = `spin-metric-val ${snap.kpiBridgeTone}`.trim();
    }

    const kpiProg = document.querySelector('[data-spin-live="kpiProgress"]');
    const kpiProgFill = document.querySelector('[data-spin-live="kpiProgressFill"]');
    if (kpiProg) kpiProg.hidden = !showKpiProg;
    if (kpiProgFill) kpiProgFill.style.width = `${snap.progressPct.toFixed(1)}%`;

    const scopeDot = document.querySelector('[data-spin-live="scopeDot"]');
    if (scopeDot) {
      scopeDot.className = `spin-live-dot ${snap.scopeDotState}`.trim();
    }

    const refBtn = document.querySelector('[data-scope-action="toggle-ref"]');
    if (refBtn) {
      refBtn.classList.toggle('is-on', scopeUi.showRef);
      refBtn.setAttribute('aria-pressed', String(scopeUi.showRef));
    }

    const freezeBtn = document.querySelector('[data-scope-action="toggle-freeze"]');
    if (freezeBtn) {
      freezeBtn.disabled = !(liveActive || scopeUi.frozen);
      freezeBtn.classList.toggle('is-frozen', scopeUi.frozen);
      freezeBtn.textContent = scopeUi.frozen ? '继续' : '定格';
    }

    const clearBtn = document.querySelector('[data-scope-action="clear-trace"]');
    if (clearBtn) {
      clearBtn.disabled = !(uiState.hasRunTrace || scopeUi.frozen || scopeUi.lockedRatio !== null);
    }

    const winBtns = document.querySelectorAll('[data-scope-window]');
    for (let i = 0; i < winBtns.length; i += 1) {
      const sec = Number(winBtns[i].getAttribute('data-scope-window'));
      winBtns[i].classList.toggle('active', sec === geom.winSec);
    }

    // 裕量仪条更新
    const iqFill = document.querySelector('[data-spin-meter="iqFill"]');
    const iqNotch = document.querySelector('[data-spin-meter="iqNotch"]');
    const auxFill = document.querySelector('[data-spin-meter="auxFill"]');
    if (iqFill) {
      iqFill.style.width = `${snap.iqMeterPct.toFixed(1)}%`;
      iqFill.className = `spin-meter-fill ${snap.iqMeterCls}`.trim();
    }
    if (iqNotch) iqNotch.style.left = `${snap.iqNotchPct.toFixed(1)}%`;
    if (auxFill) {
      auxFill.style.width = `${snap.auxPct.toFixed(1)}%`;
      auxFill.className = `spin-meter-fill ${snap.auxCls}`.trim();
    }

    const pInfo = getParamsBadgeInfo();
    const pBadge = document.querySelector('[data-spin-live="paramsStatus"]');
    if (pBadge) {
      pBadge.className = `spin-sync-tag ${pInfo.cls}`.trim();
      pBadge.innerHTML = `<i></i><span>${esc(pInfo.text)}</span>`;
    }

    const applyParamsBtn = document.querySelector('[data-spin-action="apply-params"]');
    const currentDirty = isCurrentModeDirty();
    if (applyParamsBtn) {
      applyParamsBtn.disabled = !canEditRam() || !currentDirty;
    }

    const saveFlashBtn = document.querySelector('[data-spin-action="save-flash"]');
    const benchDirty = isBenchDirty();
    if (benchDirty) writtenBench = false;
    if (saveFlashBtn) {
      const anyDirty = currentDirty || benchDirty;
      saveFlashBtn.disabled = !canEditRam() || anyDirty;
      saveFlashBtn.title = anyDirty
        ? '存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash'
        : '将当前 RAM 全部参数与补偿表保存到模拟 Flash';
    }
    const dlgBadge = document.querySelector('[data-spin-live="ramStatus"]');
    if (dlgBadge) {
      dlgBadge.className = `spin-sync-tag ${benchDirty ? 'is-dirty' : ''}`.trim();
      dlgBadge.innerHTML = `<i></i><span>${benchDirty ? '待写入 RAM' : writtenBench ? '已写入 RAM' : 'RAM 已读回'}</span>`;
    }
    const applyRamBtn = document.querySelector('[data-spin-action="apply-ram"]');
    if (applyRamBtn) {
      applyRamBtn.disabled = !canEditRam() || !benchDirty;
    }

    setLiveText('axisIqTop', geom.axisIqTop);
    setLiveText('axisIqMid', geom.axisIqMid);
    setLiveText('axisIqBot', geom.axisIqBot);
    setLiveText('axisSpdTop', geom.axisSpdTop);
    setLiveText('axisSpdMid', geom.axisSpdMid);
    setLiveText('axisSpdBot', geom.axisSpdBot);
    setLiveText('axisSpdUnit', geom.spdUnit);
    setLiveText('axisPosTop', geom.axisPosTop);
    setLiveText('axisPosMid', geom.axisPosMid);
    setLiveText('axisPosBot', geom.axisPosBot);
    setLiveText('axisPosUnit', geom.posUnit);
    setLiveText('axisErrTop', geom.axisErrTop);
    setLiveText('axisErrBot', geom.axisErrBot);
    setLiveText('axisErrUnit', geom.errUnit);
    for (let i = 0; i < 6; i += 1) {
      setLiveText(`xAxis${i}`, geom.xLabels[i] ?? '');
    }

    const trackKeys = ['iq', 'speed', 'pos', 'err'];
    for (let i = 0; i < trackKeys.length; i += 1) {
      const tk = trackKeys[i];
      const muted = Boolean(scopeUi.mutedTracks[tk]);
      const row = document.querySelector(`[data-scope-track="${tk}"]`);
      if (row) row.classList.toggle('is-muted', muted);
      const muteBtn = document.querySelector(`[data-scope-mute="${tk}"]`);
      if (muteBtn) {
        muteBtn.classList.toggle('is-muted', muted);
        muteBtn.setAttribute('aria-pressed', String(!muted));
      }
      const headDot = document.querySelector(`[data-scope-head="${tk}"]`);
      const pt = geom.liveHeads[tk];
      if (headDot) {
        if (pt && !muted) {
          headDot.hidden = false;
          headDot.style.left = `${clamp(pt.xPct, 0.7, 99.3).toFixed(3)}%`;
          headDot.style.top = `${pt.yPct.toFixed(3)}%`;
        } else {
          headDot.hidden = true;
        }
      }
    }

    const noEncSpd = document.querySelector('[data-scope-noenc="speed"]');
    const noEncPos = document.querySelector('[data-scope-noenc="pos"]');
    const showNoEnc = geom.scopeMode !== 'offline' && !geom.encoderValid;
    if (noEncSpd) noEncSpd.hidden = !showNoEnc;
    if (noEncPos) noEncPos.hidden = !showNoEnc;

    const emptyBox = document.querySelector('[data-scope-empty]');
    if (emptyBox) emptyBox.hidden = geom.scopeMode !== 'offline';
    setLiveText('emptyTitle', geom.emptyTitle);
    setLiveText('emptyDesc', geom.emptyDesc);

    const ctx = getHostContext();
    if (isImpSelected() && window.ImpedanceGuide) {
      window.ImpedanceGuide.patchLiveDom({
        phase: uiState.phase,
        remoteActive: uiState.simFlags.remoteActive,
        offline: ctx.offline,
        linkMode: ctx.linkMode,
        excitation: uiState.excitation,
        posTurns: uiState.simPosTurns,
        speedRps: uiState.currentSpeedRps,
        iq: uiState.currentIq,
        torqueNm: uiState.currentTorqueNm,
        benchApplied: uiState.benchApplied,
        outerApplied: uiState.outerApplied,
      });
    } else if (geom.isCurve && window.RefCurveGuide) {
      window.RefCurveGuide.patchLiveDom({
        excitation: uiState.excitation,
        outerCmd: uiState.outerCmd,
        outerApplied: uiState.outerApplied,
        outerLoopMode: uiState.outerLoopMode,
        durationSec: uiState.durationSec,
        scopeWindowSec: uiState.scopeWindowSec,
        showErrorTrack: uiState.showErrorTrack,
        metrics: uiState.lastMetrics,
      });
    }

    const alertNode = document.querySelector('[data-spin-alert]');
    if (alertNode) {
      const nextAlert = renderAlert().trim();
      if (alertNode.innerHTML.trim() !== nextAlert) alertNode.innerHTML = nextAlert;
    }

    const iqLine = document.querySelector('[data-spin-svg="iq"]');
    const refLine = document.querySelector('[data-spin-svg="ref"]');
    const spdLine = document.querySelector('[data-spin-svg="speed"]');
    const spdRefLine = document.querySelector('[data-spin-svg="speedRef"]');
    const posLine = document.querySelector('[data-spin-svg="pos"]');
    const posRefLine = document.querySelector('[data-spin-svg="posRef"]');
    const posZero = document.querySelector('[data-spin-svg="posZero"]');
    const errLine = document.querySelector('[data-spin-svg="err"]');

    if (iqLine) iqLine.setAttribute('points', geom.iqPoints);
    if (refLine) refLine.setAttribute('points', geom.refPoints);
    if (spdLine) spdLine.setAttribute('points', geom.spdPoints);
    if (spdRefLine) spdRefLine.setAttribute('points', geom.spdRefPoints);
    if (posLine) posLine.setAttribute('points', geom.posPoints);
    if (posRefLine) posRefLine.setAttribute('points', geom.posRefPoints);
    if (posZero) {
      posZero.style.display = geom.showPosZero ? '' : 'none';
      posZero.setAttribute('y1', geom.posZeroY.toFixed(1));
      posZero.setAttribute('y2', geom.posZeroY.toFixed(1));
    }
    if (errLine) errLine.setAttribute('points', geom.errPoints);

    updateScopeCursorDom(geom, snap);

    const startBtn = document.querySelector('[data-spin-action="start"]');
    if (startBtn) {
      startBtn.disabled = !canStartSpin();
    }
  }

  // ── HTML 渲染片段 ──────────────────────────────────────────────────────────

  function renderModeBar() {
    const busy = isBusyPhase();
    const outerLive = uiState.outerLoopMode;
    const cascadeDot = outerLive === 1 ? '<i class="spin-impl-live" title="设备当前生效"></i>' : '';
    const singleDot = outerLive === 0 ? '<i class="spin-impl-live" title="设备当前生效"></i>' : '';
    const rightSlot =
      uiState.mode === 'outer'
        ? `<div class="segmented spin-compact-seg spin-outer-impl" role="group" aria-label="外环形态">
             <button type="button" class="${uiState.outerView === 'cascade' ? 'active' : ''}" data-spin-outer-view="cascade" ${busy ? 'disabled' : ''}>串联${cascadeDot}</button>
             <button type="button" class="${uiState.outerView === 'single' ? 'active' : ''}" data-spin-outer-view="single" ${busy ? 'disabled' : ''}>单环${singleDot}</button>
             <button type="button" class="${uiState.outerView === 'impedance' ? 'active' : ''}" data-spin-outer-view="impedance" title="独立启动模式（start impedance），不改写板端 outer_loop_mode" ${busy ? 'disabled' : ''}>阻抗</button>
           </div>`
        : uiState.mode === 'open'
          ? '<span class="spin-mode-tag is-open"><span>电压矢量</span></span>'
          : '<span class="spin-mode-tag"><span>电流内环</span></span>';
    return `
      <div class="spin-mode-bar">
        <div class="segmented" role="tablist" aria-label="试转层级">
          <button type="button" class="${uiState.mode === 'open' ? 'active' : ''}" data-spin-mode="open" ${busy ? 'disabled' : ''}>开环</button>
          <button type="button" class="${uiState.mode === 'current' ? 'active' : ''}" data-spin-mode="current" ${busy ? 'disabled' : ''}>电流</button>
          <button type="button" class="${uiState.mode === 'outer' ? 'active' : ''}" data-spin-mode="outer" ${busy ? 'disabled' : ''}>外环</button>
        </div>
        ${rightSlot}
      </div>
    `;
  }

  function renderAlert() {
    const blocker = getStartBlocker();
    if (!blocker) return '';
    const toneClass = `is-${blocker.tone}`;
    const btn = blocker.action
      ? `<button type="button" data-spin-action="${escAttr(blocker.action.id)}">${esc(blocker.action.label)}</button>`
      : '';
    return `
      <div class="spin-alert ${toneClass}" role="status">
        <div class="spin-alert-copy">
          <strong>${esc(blocker.title)}</strong>${esc(blocker.detail)}
        </div>
        ${btn}
      </div>
    `;
  }

  function renderDurationBar(hideExcite = false) {
    const busy = isBusyPhase() || uiState.simFlags.remoteActive;
    const stepOn = uiState.excitation === 'step';
    const isCurve = isCurveExcitation(uiState.excitation);
    const rightBlock = hideExcite
      ? (isCurve
          ? '<span class="spin-sub-note">软起振 0.4 s · C² 无冲击</span>'
          : '')
      : `
        <div class="spin-inline">
          <span class="spin-zone-title">激励</span>
          <div class="segmented spin-compact-seg" role="group" aria-label="激励方式">
            <button type="button" class="${!stepOn ? 'active' : ''}" data-spin-excite="const" ${busy ? 'disabled' : ''}>恒定</button>
            <button type="button" class="${stepOn ? 'active' : ''}" data-spin-excite="step" ${busy ? 'disabled' : ''}>往复</button>
          </div>
          ${
            stepOn
              ? `<button type="button" class="spin-chip-btn is-active" data-spin-action="cycle-step-period" title="点击切换半周期" ${busy ? 'disabled' : ''}>${uiState.stepPeriodSec.toFixed(0)}s</button>`
              : ''
          }
        </div>
      `;
    return `
      <div class="spin-duration-bar">
        <div class="spin-inline">
          <span class="spin-zone-title">时长</span>
          <div class="segmented spin-compact-seg" role="group" aria-label="试转时长模式">
            <button type="button" class="${uiState.durationMode === 'timed' ? 'active' : ''}" data-spin-dur-mode="timed" ${busy ? 'disabled' : ''}>定时</button>
            <button type="button" class="${uiState.durationMode === 'continuous' ? 'active' : ''}" data-spin-dur-mode="continuous" ${busy ? 'disabled' : ''}>连续</button>
          </div>
          ${
            uiState.durationMode === 'timed'
              ? `<input type="number" class="spin-mini-input" data-spin-input="durationSec" min="0.5" max="60" step="any" value="${formatNumber(uiState.durationSec)}" aria-label="试转时长" ${busy ? 'disabled' : ''} /><span class="spin-unit">s</span>`
              : `<span class="spin-duration-chip">心跳 ${HEARTBEAT_INTERVAL_MS}ms</span>`
          }
        </div>
        ${rightBlock}
      </div>
    `;
  }

  function renderOuterExciteRow(targetLocked) {
    const busy = isBusyPhase() || uiState.simFlags.remoteActive;
    const isCurve = isCurveExcitation(uiState.excitation);
    const ffOn = Boolean(window.RefCurveGuide?.state?.feedforward);
    const ffDisabled = uiState.phase === 'stopping' || uiState.simFlags.remoteActive || targetLocked;
    const stepOn = uiState.excitation === 'step';
    const items = [
      ['const', '恒定'],
      ['step', '往复'],
      ['sine', '正弦'],
      ['triangle', '三角'],
      ['chirp', '扫频'],
    ];
    const btns = items
      .map(
        ([key, label]) =>
          `<button type="button" class="${uiState.excitation === key ? 'active' : ''}" data-spin-excite="${key}" ${busy ? 'disabled' : ''}>${label}</button>`,
      )
      .join('');
    const rightSlot = isCurve
      ? `<button type="button" class="spin-ff-btn ref-ff-toggle ${ffOn ? 'is-on' : ''}" data-ref-action="toggle-ff" title="开启后向外环注入解析速度与惯量/摩擦前馈，可运行中实时切换对比" ${ffDisabled ? 'disabled' : ''}>v/a 前馈</button>`
      : stepOn
        ? `<button type="button" class="spin-chip-btn is-active" data-spin-action="cycle-step-period" title="点击切换半周期" ${busy ? 'disabled' : ''}>半周期 ${uiState.stepPeriodSec.toFixed(0)}s</button>`
        : '';
    return `
      <div class="spin-row-between ref-excite-row">
        <div class="spin-inline">
          <span class="spin-zone-title">激励</span>
          <div class="segmented spin-compact-seg" role="group" aria-label="外环激励方式">${btns}</div>
        </div>
        ${rightSlot}
      </div>
    `;
  }

  function renderHeroBand() {
    const ctx = getHostContext();
    const targetLocked = uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.offline;
    let controlsHtml = '';

    if (isImpSelected() && window.ImpedanceGuide) {
      controlsHtml = window.ImpedanceGuide.renderHero({
        phase: uiState.phase,
        isBusy: isBusyPhase(),
        remoteActive: uiState.simFlags.remoteActive,
        offline: ctx.offline,
        linkMode: ctx.linkMode,
        excitation: uiState.excitation,
        posTurns: uiState.simPosTurns,
        speedRps: uiState.currentSpeedRps,
        iq: uiState.currentIq,
        torqueNm: uiState.currentTorqueNm,
        benchApplied: uiState.benchApplied,
        outerApplied: uiState.outerApplied,
      });
    } else if (uiState.mode === 'open') {
      const vMax = voltageLimit();
      const uMeta = getSpeedBounds(uiState.olUnit, true);
      const dispSpd = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
      const dirLabel = uiState.olDir > 0 ? '正转' : '反转';

      controlsHtml = `
        <div class="spin-row-between">
          <span class="spin-zone-title">电压</span>
          <div class="spin-presets" data-spin-target-presets>${targetPresets(true, vMax, targetLocked)}</div>
          <div class="spin-inline">
            <input type="number" class="spin-hero-input" data-spin-input="olVoltage" min="0.2" max="${formatNumber(vMax)}" step="any" value="${formatNumber(uiState.olVoltageV)}" aria-label="开环电压幅值" ${targetLocked ? 'disabled' : ''} />
            <span class="spin-unit">V</span>
          </div>
        </div>
        <input type="range" class="spin-slider" data-spin-slider="olVoltage" min="0.2" max="${vMax.toFixed(1)}" step="0.1" value="${clamp(uiState.olVoltageV, 0.2, vMax).toFixed(1)}" aria-label="开环电压滑条" ${targetLocked ? 'disabled' : ''} />
        <div class="spin-row-between">
          <div class="spin-inline">
            <span class="spin-zone-title">速度</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="开环转速单位">
              <button type="button" class="${uiState.olUnit === 'rps' ? 'active' : ''}" data-spin-unit="ol:rps">rev/s</button>
              <button type="button" class="${uiState.olUnit === 'rpm' ? 'active' : ''}" data-spin-unit="ol:rpm">RPM</button>
              <button type="button" class="${uiState.olUnit === 'hz' ? 'active' : ''}" data-spin-unit="ol:hz">eHz</button>
            </div>
          </div>
          <div class="spin-inline">
            <button type="button" class="spin-dir-btn" data-spin-action="toggle-ol-dir" ${targetLocked ? 'disabled' : ''}>${esc(dirLabel)}</button>
            <input type="number" class="spin-hero-input" data-spin-input="olSpeed" min="${uMeta.min}" max="${uMeta.max}" step="any" value="${escAttr(dispSpd)}" aria-label="开环转速" ${targetLocked ? 'disabled' : ''} />
            <span class="spin-unit">${esc(uMeta.label)}</span>
          </div>
        </div>
        <div>
          <input type="range" class="spin-slider" data-spin-slider="olSpeed" min="${uMeta.min}" max="${uMeta.max}" step="${uMeta.step}" value="${escAttr(dispSpd)}" aria-label="开环转速滑条" ${targetLocked ? 'disabled' : ''} />
          <div class="spin-sub-note"><span data-spin-live="olEquiv">${esc(buildOlEquivText())}</span></div>
        </div>
        ${renderDurationBar()}
      `;
    } else if (uiState.mode === 'outer') {
      const isCurve = isCurveExcitation(uiState.excitation) && Boolean(window.RefCurveGuide);
      const curveLocked = targetLocked || isBusyPhase();
      const cmdLocked = targetLocked || (isCurve && isBusyPhase());
      const cmdHeader = `
        <div class="spin-row-between">
          <div class="spin-inline">
            <span class="spin-zone-title">给定</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="外环给定方式">
              <button type="button" class="${uiState.outerCmd === 'pos' ? 'active' : ''}" data-spin-outer-cmd="pos" ${cmdLocked ? 'disabled' : ''}>位移</button>
              <button type="button" class="${uiState.outerCmd === 'vel' ? 'active' : ''}" data-spin-outer-cmd="vel" ${cmdLocked ? 'disabled' : ''}>定速</button>
            </div>
            ${
              !isCurve && uiState.outerCmd === 'vel'
                ? `<div class="segmented spin-compact-seg" role="group" aria-label="速度单位">
                     <button type="button" class="${uiState.velUnit === 'rps' ? 'active' : ''}" data-spin-unit="vel:rps">rev/s</button>
                     <button type="button" class="${uiState.velUnit === 'rpm' ? 'active' : ''}" data-spin-unit="vel:rpm">RPM</button>
                   </div>`
                : ''
            }
          </div>
          ${
            isCurve
              ? `<div class="spin-presets" data-ref-presets>${window.RefCurveGuide.renderPresetButtons(uiState.excitation, uiState.outerCmd, curveLocked)}</div>`
              : uiState.outerCmd === 'vel'
                ? `<div class="spin-inline">
                     <button type="button" class="spin-dir-btn" data-spin-action="toggle-vel-dir" ${targetLocked ? 'disabled' : ''}>${uiState.velDir > 0 ? '正转' : '反转'}</button>
                     <input type="number" class="spin-hero-input" data-spin-input="velSpeed" min="${getSpeedBounds(uiState.velUnit, false).min}" max="${getSpeedBounds(uiState.velUnit, false).max}" step="any" value="${escAttr(formatSpeedValue(uiState.velSpeedRps, uiState.velUnit))}" aria-label="目标速度" ${targetLocked ? 'disabled' : ''} />
                     <span class="spin-unit">${esc(getSpeedBounds(uiState.velUnit, false).label)}</span>
                   </div>`
                : `<div class="spin-inline">
                     <input type="number" class="spin-hero-input" data-spin-input="posMove" min="-5.0" max="5.0" step="any" value="${formatNumber(uiState.posMoveTurns)}" aria-label="相对位移" ${targetLocked ? 'disabled' : ''} />
                     <span class="spin-unit">rev</span>
                     ${uiState.phase === 'running' ? '<button type="button" class="spin-step-btn" data-spin-action="send-move">发送</button>' : ''}
                   </div>`
          }
        </div>
      `;

      if (isCurve) {
        controlsHtml = `
          ${cmdHeader}
          ${renderOuterExciteRow(targetLocked)}
          ${window.RefCurveGuide.renderCurveHero({
            excitation: uiState.excitation,
            outerCmd: uiState.outerCmd,
            outerApplied: uiState.outerApplied,
            outerLoopMode: uiState.outerLoopMode,
            durationSec: uiState.durationSec,
            locked: curveLocked,
          })}
          ${renderDurationBar(true)}
        `;
      } else if (uiState.outerCmd === 'vel') {
        const uMeta = getSpeedBounds(uiState.velUnit, false);
        const dispSpd = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);

        controlsHtml = `
          ${cmdHeader}
          ${renderOuterExciteRow(targetLocked)}
          <div>
            <input type="range" class="spin-slider" data-spin-slider="velSpeed" min="${uMeta.min}" max="${uMeta.max}" step="${uMeta.step}" value="${escAttr(dispSpd)}" aria-label="速度滑条" ${targetLocked ? 'disabled' : ''} />
            <div class="spin-sub-note">
              <span data-spin-live="velEquiv">= ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} rev/s · ${uiState.velDir * Math.round(uiState.velSpeedRps * 60)} RPM</span>
              <span data-spin-live="velocityLimit">超速保护阈值 ${formatNumber(uiState.outerApplied.velocity_limit_turns_s)} rev/s</span>
            </div>
          </div>
          ${renderDurationBar(true)}
        `;
      } else {
        controlsHtml = `
          ${cmdHeader}
          ${renderOuterExciteRow(targetLocked)}
          <div>
            <input type="range" class="spin-slider" data-spin-slider="posMove" min="-5.0" max="5.0" step="0.1" value="${clamp(uiState.posMoveTurns, -5.0, 5.0).toFixed(2)}" aria-label="相对位移滑条" ${targetLocked ? 'disabled' : ''} />
            <div class="spin-slider-scale">
              <span>-5 rev</span>
              <span>起点 0</span>
              <span>+5 rev</span>
            </div>
          </div>
          ${renderDurationBar(true)}
        `;
      }
    } else {
      const limit = Math.max(0.2, uiState.benchApplied.current_limit_a);

      controlsHtml = `
        <div class="spin-row-between">
          <span class="spin-zone-title">目标电流 Iq</span>
          <div class="spin-inline">
            <input type="number" class="spin-hero-input" data-spin-input="iqTarget" min="${formatNumber(-limit)}" max="${formatNumber(limit)}" step="any" value="${formatNumber(uiState.iqTarget)}" aria-label="目标电流 Iq" ${targetLocked ? 'disabled' : ''} />
            <span class="spin-unit">A</span>
          </div>
        </div>
        <div class="spin-presets" data-spin-target-presets>${targetPresets(false, limit, targetLocked)}</div>
        <div>
          <input type="range" class="spin-slider" data-spin-slider="iqTarget" min="${(-limit).toFixed(2)}" max="${limit.toFixed(2)}" step="0.05" value="${clamp(uiState.iqTarget, -limit, limit).toFixed(2)}" aria-label="目标电流滑条" ${targetLocked ? 'disabled' : ''} />
          <div class="spin-slider-scale">
            <span data-spin-live="iqScaleMin">-${formatNumber(limit)} A</span>
            <span>0 A</span>
            <span data-spin-live="iqScaleMax">+${formatNumber(limit)} A</span>
          </div>
        </div>
        ${renderDurationBar()}
      `;
    }

    return `
      <div class="spin-hero-band">
        ${controlsHtml}
      </div>
    `;
  }

  function renderMetersBand() {
    const snap = buildStatusSnapshot();
    return `
      <div class="spin-meters-band">
        <div class="spin-meter">
          <div class="spin-meter-head">
            <span>电流裕量</span>
            <strong data-spin-live="iqMeterVal">${esc(snap.iqMeterVal)}</strong>
          </div>
          <div class="spin-meter-track">
            <div data-spin-meter="iqFill" class="spin-meter-fill ${snap.iqMeterCls}" style="width: ${snap.iqMeterPct.toFixed(1)}%"></div>
            <i data-spin-meter="iqNotch" class="spin-meter-notch" title="运行限流门槛" style="left: ${snap.iqNotchPct.toFixed(1)}%"></i>
          </div>
        </div>
        <div class="spin-meter">
          <div class="spin-meter-head">
            <span data-spin-live="auxMeterLabel">${esc(snap.auxLabel)}</span>
            <strong data-spin-live="auxMeterVal">${esc(snap.auxVal)}</strong>
          </div>
          <div class="spin-meter-track">
            <div data-spin-meter="auxFill" class="spin-meter-fill ${snap.auxCls}" style="width: ${snap.auxPct.toFixed(1)}%"></div>
          </div>
        </div>
      </div>
    `;
  }

  function renderLedgerCell(scope, key, cfg, valueNum, disabled, title = '') {
    const val = formatNumber(valueNum, cfg);
    const stepAttr = cfg.integer ? '1' : 'any';
    const inputAttr =
      scope === 'ram' ? `data-spin-ram="${key}"` : scope === 'inner' ? `data-spin-inner="${key}"` : `data-spin-outer="${key}"`;
    const titleAttr = title ? ` title="${escAttr(title)}"` : '';

    return `
      <div class="spin-cell"${titleAttr}>
        <div class="spin-cell-head">
          <label for="spin-${scope}-${key}">${esc(cfg.label)}</label>
        </div>
        <div class="spin-cell-ctrl">
          <input id="spin-${scope}-${key}" type="number" ${inputAttr} min="${cfg.min}" max="${cfg.max}" step="${stepAttr}" value="${val}" ${disabled ? 'disabled' : ''} />
          ${cfg.unit ? `<small>${esc(cfg.unit)}</small>` : ''}
        </div>
      </div>
    `;
  }

  function renderParamsZone() {
    const pInfo = getParamsBadgeInfo();

    if (isImpSelected() && window.ImpedanceGuide) {
      return window.ImpedanceGuide.renderParams({
        canEditRam: canEditRam(),
        linkMode: getHostContext().linkMode,
        isOuterDirty: isOuterDirty(),
        isBenchDirty: isBenchDirty(),
        pInfo,
        outerDraft: uiState.outerDraft,
        benchApplied: uiState.benchApplied,
      });
    }

    if (uiState.mode === 'open') {
      const busy = !canEditRam();
      const dirty = isBenchDirty();
      const anyDirty = dirty;
      const saveTitle = anyDirty
        ? '存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash'
        : '将当前 RAM 全部参数与补偿表保存到模拟 Flash';
      const cells = Object.entries(BENCH_META)
        .map(([key, cfg]) => renderLedgerCell('ram', key, cfg, uiState.benchDraft[key], busy))
        .join('');

      return `
        <div class="spin-params-zone">
          <div class="spin-zone-head">
            <div class="spin-inline">
              <span class="spin-zone-title">台架参数</span>
              <span class="spin-sync-tag ${pInfo.cls}" data-spin-live="paramsStatus"><i></i><span>${esc(pInfo.text)}</span></span>
            </div>
            <div class="spin-zone-actions">
              <button type="button" class="quiet" data-spin-action="reset-params" ${busy ? 'disabled' : ''}>重置</button>
              <button type="button" data-spin-action="apply-params" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
              <button type="button" data-spin-action="save-flash" ${busy || anyDirty ? 'disabled' : ''} title="${escAttr(saveTitle)}">保存到 Flash</button>
            </div>
          </div>
          <div class="spin-ledger">
            ${cells}
            <div class="spin-cell is-readonly">
              <div class="spin-cell-head"><span>停机斜坡</span></div>
              <strong>${STOP_RAMP_RATE_AS.toFixed(1)} A/s</strong>
            </div>
            <div class="spin-cell is-readonly">
              <div class="spin-cell-head"><span>看门狗</span></div>
              <strong>${WATCHDOG_TIMEOUT_MS} ms</strong>
            </div>
          </div>
        </div>
      `;
    }

    if (uiState.mode === 'current') {
      const busy = !canEditRam();
      const dirty = isInnerDirty();
      const anyDirty = dirty || isBenchDirty();
      const saveTitle = anyDirty
        ? '存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash'
        : '将当前 RAM 全部参数与补偿表保存到模拟 Flash';
      const innerCells = Object.entries(INNER_NUM_META)
        .map(([key, cfg]) => renderLedgerCell('inner', key, cfg, uiState.innerDraft[key], busy))
        .join('');
      const limCell = renderLedgerCell('ram', 'current_limit_a', BENCH_META.current_limit_a, uiState.benchDraft.current_limit_a, busy);
      const benchSummary = `台架 ${formatNumber(uiState.benchApplied.bus_voltage_v)} V · 跳闸 ${formatNumber(uiState.benchApplied.trip_current_a)} A · ${formatNumber(uiState.benchApplied.pole_pairs, { integer: true })} pp${isBenchDirty() ? '（待写入）' : ''}`;

      return `
        <div class="spin-params-zone">
          <div class="spin-zone-head">
            <div class="spin-inline">
              <span class="spin-zone-title">电流环参数</span>
              <span class="spin-sync-tag ${pInfo.cls}" data-spin-live="paramsStatus"><i></i><span>${esc(pInfo.text)}</span></span>
            </div>
            <div class="spin-zone-actions">
              <button type="button" class="quiet" data-spin-action="reset-params" ${busy ? 'disabled' : ''}>重置</button>
              <button type="button" data-spin-action="apply-params" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
              <button type="button" data-spin-action="save-flash" ${busy || anyDirty ? 'disabled' : ''} title="${escAttr(saveTitle)}">保存到 Flash</button>
            </div>
          </div>
          <div class="spin-ledger">
            ${innerCells}
            ${limCell}
            <div class="spin-cell">
              <div class="spin-cell-head"><span>电压前馈</span></div>
              <div class="spin-ff-group">
                <button type="button" class="spin-ff-btn ${uiState.innerDraft.ff_r ? 'is-on' : ''}" data-spin-ff="ff_r" ${busy ? 'disabled' : ''}>R</button>
                <button type="button" class="spin-ff-btn ${uiState.innerDraft.ff_l ? 'is-on' : ''}" data-spin-ff="ff_l" ${busy ? 'disabled' : ''}>L</button>
                <button type="button" class="spin-ff-btn ${uiState.innerDraft.ff_bemf ? 'is-on' : ''}" data-spin-ff="ff_bemf" ${busy ? 'disabled' : ''}>反电势</button>
              </div>
            </div>
          </div>
          <div class="spin-bench-line">
            <span class="spin-bench-summary" data-spin-live="benchSummary">${esc(benchSummary)}</span>
            <button type="button" class="quiet" data-spin-action="open-bench">台架参数…</button>
          </div>
        </div>
      `;
    }

    const busy = !canEditRam();
    const cascade = uiState.outerView === 'cascade';
    const dirty = isOuterDirty();
    const pos = uiState.outerCmd === 'pos';
    const zoneTitle = cascade ? '串联参数' : '单环参数';
    const renderCell = (key, extraDisabled = false, title = '') =>
      renderLedgerCell('outer', key, OUTER_META[key], uiState.outerDraft[key], busy || extraDisabled, title);

    const sharedGroup = `
      <section class="spin-param-group" aria-label="共用">
        <h4 title="两种外环共用这组固件字段">共用</h4>
        <div class="spin-ledger has-four">
          ${renderCell('trajectory_velocity_turns_s', !pos)}
          ${renderCell('trajectory_accel_turns_s2')}
          ${renderCell('torque_limit_nm')}
          ${renderCell('velocity_limit_turns_s')}
        </div>
      </section>
    `;

    const outerGroups = cascade
      ? `
        <section class="spin-param-group" aria-label="速度环">
          <h4>速度环</h4>
          <div class="spin-ledger">
            ${renderCell('velocity_kp')}
            ${renderCell('velocity_ki')}
            ${renderCell('velocity_integral_limit_nm', false, '0 表示沿用力矩上限；大于 0 时取它与力矩上限中较小者')}
          </div>
        </section>
        <section class="spin-param-group ${pos ? '' : 'is-inactive'}" aria-label="位置环">
          <h4>位置环</h4>
          <div class="spin-ledger">
            ${renderCell('cascade_position_kp', !pos)}
            ${pos ? '' : '<span class="spin-param-note">定速时不经过位置环</span>'}
          </div>
        </section>
        ${sharedGroup}
      `
      : `
        <section class="spin-param-group" aria-label="位置 PID">
          <h4>位置 PID</h4>
          <div class="spin-ledger has-four">
            ${SINGLE_KEYS.map((key) => renderCell(key)).join('')}
          </div>
        </section>
        ${sharedGroup}
      `;

    const benchSummary = `台架 ${formatNumber(uiState.benchApplied.bus_voltage_v)} V · 限流 ${formatNumber(uiState.benchApplied.current_limit_a)} A · 跳闸 ${formatNumber(uiState.benchApplied.trip_current_a)} A · ${formatNumber(uiState.benchApplied.pole_pairs, { integer: true })} pp · Kt ${formatNumber(uiState.benchApplied.torque_constant_nm_per_a)} N·m/A${isBenchDirty() ? '（待写入）' : ''}`;
    const anyDirty = dirty || isBenchDirty();
    const saveTitle = anyDirty
      ? '存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash'
      : '将当前 RAM 全部参数与补偿表保存到模拟 Flash';

    return `
      <div class="spin-params-zone">
        <div class="spin-zone-head">
          <div class="spin-inline">
            <span class="spin-zone-title">${zoneTitle}</span>
            <span class="spin-sync-tag ${pInfo.cls}" data-spin-live="paramsStatus"><i></i><span>${esc(pInfo.text)}</span></span>
          </div>
          <div class="spin-zone-actions">
            <button type="button" class="quiet" data-spin-action="reset-params" ${busy ? 'disabled' : ''}>重置</button>
            <button type="button" data-spin-action="apply-params" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
            <button type="button" data-spin-action="save-flash" ${busy || anyDirty ? 'disabled' : ''} title="${escAttr(saveTitle)}">保存到 Flash</button>
          </div>
        </div>
        <div class="spin-param-groups">${outerGroups}</div>
        <div class="spin-bench-line">
          <span class="spin-bench-summary" data-spin-live="benchSummary">${esc(benchSummary)}</span>
          <button type="button" class="quiet" data-spin-action="open-bench">台架参数…</button>
        </div>
      </div>
    `;
  }

  function renderDock() {
    const ctx = getHostContext();
    const canStop = uiState.phase === 'running';
    const estopDisabled = ctx.offline;
    const chkDisabled = isBusyPhase() || uiState.simFlags.remoteActive || ctx.offline;
    return `
      <div class="spin-dock">
        <label class="spin-confirm" for="spin-confirm-chk">
          <input id="spin-confirm-chk" type="checkbox" data-spin-action="toggle-confirm" ${uiState.confirmed ? 'checked' : ''} ${chkDisabled ? 'disabled' : ''} />
          <span>转轴无卡阻，可随时断电</span>
        </label>
        <div class="spin-actions">
          <div class="spin-actions-main">
            <button type="button" class="primary" data-spin-action="start" ${canStartSpin() ? '' : 'disabled'}>${isImpSelected() ? '开始阻抗' : '开始试转'}</button>
            <button type="button" class="quiet" data-spin-action="stop" ${canStop ? '' : 'disabled'}>停止</button>
          </div>
          <button type="button" class="danger" data-spin-action="estop" ${estopDisabled ? 'disabled' : ''}>急停</button>
        </div>
      </div>
    `;
  }

  function renderScopePane() {
    const snap = buildStatusSnapshot();
    const geom = computeChartGeometry();
    const runningMode = uiState.activeMode || (isImpSelected() ? 'impedance' : uiState.mode);
    const liveActive = isBusyPhase() || uiState.simFlags.remoteActive;
    const showKpiProg = uiState.durationMode === 'timed' && runningMode !== 'impedance';
    const canFreeze = liveActive || scopeUi.frozen;
    const canClear = uiState.hasRunTrace || scopeUi.frozen || scopeUi.lockedRatio !== null;
    const showNoEnc = geom.scopeMode !== 'offline' && !geom.encoderValid;

    const winButtonsHtml = SCOPE_WINDOWS.map(
      (sec) =>
        `<button type="button" class="${geom.winSec === sec ? 'active' : ''}" data-scope-window="${sec}">${sec}s</button>`,
    ).join('');

    const renderTrackHtml = (opts) => {
      const muted = Boolean(scopeUi.mutedTracks[opts.key]);
      const head = opts.head;
      const headHidden = !head || muted ? ' hidden' : '';
      const headStyle = head && !muted ? ` style="left:${clamp(head.xPct, 0.7, 99.3).toFixed(3)}%;top:${head.yPct.toFixed(3)}%"` : '';
      const extraNoEnc = opts.noEncTag
        ? `<span class="spin-track-hint" data-scope-noenc="${opts.key}"${showNoEnc ? '' : ' hidden'}>无编码器反馈</span>`
        : '';
      return `
        <div class="spin-track${muted ? ' is-muted' : ''}" data-scope-track="${opts.key}">
          <div class="spin-track-axis is-${opts.key}">
            <button type="button" class="spin-axis-meta${muted ? ' is-muted' : ''}" data-scope-mute="${opts.key}" aria-pressed="${!muted}" title="点击隐藏或恢复「${escAttr(opts.label)}」通道">
              <strong>${esc(opts.label)}</strong>
              <small data-spin-live="${opts.unitKey}">${esc(opts.unit)}</small>
            </button>
            <div class="spin-axis-ticks">
              <span data-spin-live="${opts.topKey}">${esc(opts.topVal)}</span>
              <span data-spin-live="${opts.midKey}">${esc(opts.midVal)}</span>
              <span data-spin-live="${opts.botKey}">${esc(opts.botVal)}</span>
            </div>
          </div>
          <div class="spin-track-canvas" data-scope-canvas="${opts.key}">
            <svg class="spin-svg" viewBox="0 0 600 84" preserveAspectRatio="none" aria-label="${escAttr(opts.ariaLabel)}">
              <line class="spin-grid-line" x1="0" y1="7" x2="600" y2="7" />
              ${
                opts.customZero
                  ? `<line class="spin-grid-line" x1="0" y1="42" x2="600" y2="42" />
                     <line data-spin-svg="posZero" class="spin-zero-line" x1="0" y1="${geom.posZeroY.toFixed(1)}" x2="600" y2="${geom.posZeroY.toFixed(1)}" style="${geom.showPosZero ? '' : 'display:none'}" />`
                  : '<line class="spin-zero-line" x1="0" y1="42" x2="600" y2="42" />'
              }
              <line class="spin-grid-line" x1="0" y1="77" x2="600" y2="77" />
              <line class="spin-grid-line" x1="120" y1="0" x2="120" y2="84" />
              <line class="spin-grid-line" x1="240" y1="0" x2="240" y2="84" />
              <line class="spin-grid-line" x1="360" y1="0" x2="360" y2="84" />
              <line class="spin-grid-line" x1="480" y1="0" x2="480" y2="84" />
              ${opts.refSvg ? `<polyline data-spin-svg="${opts.refSvg}" class="${opts.refCls}" points="${escAttr(opts.refPoints)}" />` : ''}
              <polyline data-spin-svg="${opts.svg}" class="${opts.lineCls}" points="${escAttr(opts.points)}" />
            </svg>
            ${extraNoEnc}
            <i class="spin-head-dot is-${opts.key}" data-scope-head="${opts.key}"${headHidden}${headStyle}></i>
            <div class="spin-cursor-hair" data-scope-hair hidden></div>
            <i class="spin-cursor-dot is-${opts.key}" data-scope-dot="${opts.key}" hidden></i>
            <div class="spin-cursor-badge is-${opts.key}" data-scope-badge="${opts.key}" hidden></div>
          </div>
        </div>
      `;
    };

    const tracksHtml = [
      renderTrackHtml({
        key: 'iq',
        label: '电流 Iq',
        unit: 'A',
        unitKey: 'axisIqUnit',
        topKey: 'axisIqTop',
        midKey: 'axisIqMid',
        botKey: 'axisIqBot',
        topVal: geom.axisIqTop,
        midVal: geom.axisIqMid,
        botVal: geom.axisIqBot,
        ariaLabel: '电流波形',
        svg: 'iq',
        lineCls: 'spin-line-iq',
        points: geom.iqPoints,
        refSvg: 'ref',
        refCls: 'spin-line-ref',
        refPoints: geom.refPoints,
        head: geom.liveHeads.iq,
        customZero: false,
        noEncTag: false,
      }),
      renderTrackHtml({
        key: 'speed',
        label: '转速',
        unit: geom.spdUnit,
        unitKey: 'axisSpdUnit',
        topKey: 'axisSpdTop',
        midKey: 'axisSpdMid',
        botKey: 'axisSpdBot',
        topVal: geom.axisSpdTop,
        midVal: geom.axisSpdMid,
        botVal: geom.axisSpdBot,
        ariaLabel: '转速波形',
        svg: 'speed',
        lineCls: 'spin-line-speed',
        points: geom.spdPoints,
        refSvg: 'speedRef',
        refCls: 'spin-line-speed-ref',
        refPoints: geom.spdRefPoints,
        head: geom.liveHeads.speed,
        customZero: false,
        noEncTag: true,
      }),
      renderTrackHtml({
        key: 'pos',
        label: geom.isImpView ? '位置 q' : '位置',
        unit: geom.posUnit,
        unitKey: 'axisPosUnit',
        topKey: 'axisPosTop',
        midKey: 'axisPosMid',
        botKey: 'axisPosBot',
        topVal: geom.axisPosTop,
        midVal: geom.axisPosMid,
        botVal: geom.axisPosBot,
        ariaLabel: '位置波形',
        svg: 'pos',
        lineCls: 'spin-line-pos',
        points: geom.posPoints,
        refSvg: 'posRef',
        refCls: 'spin-line-pos-ref',
        refPoints: geom.posRefPoints,
        head: geom.liveHeads.pos,
        customZero: true,
        noEncTag: true,
      }),
      geom.hasErrTrack
        ? renderTrackHtml({
            key: 'err',
            label: uiState.outerCmd === 'vel' ? '速度误差' : '位置误差',
            unit: geom.errUnit,
            unitKey: 'axisErrUnit',
            topKey: 'axisErrTop',
            midKey: 'axisErrMid',
            botKey: 'axisErrBot',
            topVal: geom.axisErrTop,
            midVal: '0',
            botVal: geom.axisErrBot,
            ariaLabel: '跟随误差波形',
            svg: 'err',
            lineCls: 'spin-line-err',
            points: geom.errPoints,
            refSvg: '',
            refCls: '',
            refPoints: '',
            head: geom.liveHeads.err,
            customZero: false,
            noEncTag: false,
          })
        : '',
    ].join('');

    const scopeHtml = `
      <div class="spin-pane-scope">
        <div class="spin-readout-bar">
          <div class="spin-metric">
            <div class="spin-metric-label"><span>电流 Iq</span></div>
            <div class="spin-metric-val" data-spin-live="kpiIq">${esc(snap.kpiIq)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiIqSub">${esc(snap.kpiIqSub)}</div>
          </div>
          <div class="spin-metric">
            <div class="spin-metric-label"><span>转速</span></div>
            <div class="spin-metric-val" data-spin-live="kpiSpeed">${esc(snap.kpiSpeed)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiSpeedSub">${esc(snap.kpiSpeedSub)}</div>
          </div>
          <div class="spin-metric">
            <div class="spin-metric-label"><span>位置</span></div>
            <div class="spin-metric-val" data-spin-live="kpiPos">${esc(snap.kpiPos)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiPosSub">${esc(snap.kpiPosSub)}</div>
          </div>
          <div class="spin-metric is-bridge">
            <div class="spin-metric-label"><span>输出与计时</span></div>
            <div class="spin-metric-val ${escAttr(snap.kpiBridgeTone)}" data-spin-live="kpiBridge">${esc(snap.kpiBridge)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiBridgeSub">${esc(snap.kpiBridgeSub)}</div>
            <div class="spin-kpi-progress" data-spin-live="kpiProgress"${showKpiProg ? '' : ' hidden'}>
              <div class="spin-kpi-progress-fill" data-spin-live="kpiProgressFill" style="width:${snap.progressPct.toFixed(1)}%"></div>
            </div>
          </div>
        </div>

        <div class="spin-scope">
          <div class="spin-scope-head">
            <div class="spin-scope-title">
              <i class="spin-live-dot ${escAttr(snap.scopeDotState)}" data-spin-live="scopeDot"></i>
              <span data-spin-live="scopeTitle">${esc(snap.scopeTitle)}</span>
              <span class="spin-scope-sample" data-spin-live="scopeSample">${esc(snap.scopeSample)}</span>
            </div>
            <div class="spin-scope-tools">
              <label class="spin-rate-wrap" title="${getHostContext().linkMode === 'serial' && !getHostContext().disconnected ? '串口遥测推流频率（1–500 Hz）' : '仅串口连接下可调整遥测推流频率'}">
                <span>遥测</span>
                <span class="spin-rate-field${getHostContext().linkMode === 'serial' && !getHostContext().disconnected ? '' : ' is-disabled'}">
                  <input type="number" min="1" max="500" step="50" value="${scopeUi.streamRateHz}" data-scope-stream-rate aria-label="遥测推流频率" ${getHostContext().linkMode === 'serial' && !getHostContext().disconnected ? '' : 'disabled'} />
                  <small>Hz</small>
                </span>
              </label>
              <div class="segmented spin-scope-seg" role="group" aria-label="时间窗长度">${winButtonsHtml}</div>
              <button type="button" class="spin-scope-btn${scopeUi.showRef ? ' is-on' : ''}" data-scope-action="toggle-ref" aria-pressed="${scopeUi.showRef}" title="显示或隐藏各轨目标参考虚线">
                <i class="spin-swatch is-target"></i>
                <span>参考线</span>
              </button>
              <button type="button" class="spin-scope-btn${scopeUi.frozen ? ' is-frozen' : ''}" data-scope-action="toggle-freeze" ${canFreeze ? '' : 'disabled'} title="冻结当前采集画面，不中断电机运行">${scopeUi.frozen ? '继续' : '定格'}</button>
              <button type="button" class="spin-scope-btn" data-scope-action="clear-trace" ${canClear ? '' : 'disabled'} title="清除当前保留的波形记录">清空</button>
            </div>
          </div>

          ${
            geom.isImpView && window.ImpedanceGuide
              ? window.ImpedanceGuide.renderFeedbackBar({
                  linkMode: getHostContext().linkMode,
                  benchApplied: uiState.benchApplied,
                  iq: uiState.currentIq,
                  torqueNm: uiState.currentTorqueNm,
                })
              : geom.isCurve && window.RefCurveGuide
                ? window.RefCurveGuide.renderMetricsBar({
                    excitation: uiState.excitation,
                    outerCmd: uiState.outerCmd,
                    scopeWindowSec: uiState.scopeWindowSec,
                    showErrorTrack: uiState.showErrorTrack,
                    metrics: uiState.lastMetrics,
                  })
                : ''
          }

          <div class="spin-tracks ${geom.hasErrTrack ? 'has-error-track' : ''}">
            ${tracksHtml}
            <div class="spin-scope-empty" data-scope-empty${geom.scopeMode === 'offline' ? '' : ' hidden'}>
              <strong data-spin-live="emptyTitle">${esc(geom.emptyTitle)}</strong>
              <span data-spin-live="emptyDesc">${esc(geom.emptyDesc)}</span>
            </div>
          </div>

          <div class="spin-x-row">
            <span class="spin-x-label">时间 (s)</span>
            <div class="spin-x-ticks">
              <span class="spin-x-tick is-start" data-spin-live="xAxis0">${esc(geom.xLabels[0])}</span>
              <span class="spin-x-tick is-mid" style="left:20%" data-spin-live="xAxis1">${esc(geom.xLabels[1])}</span>
              <span class="spin-x-tick is-mid" style="left:40%" data-spin-live="xAxis2">${esc(geom.xLabels[2])}</span>
              <span class="spin-x-tick is-mid" style="left:60%" data-spin-live="xAxis3">${esc(geom.xLabels[3])}</span>
              <span class="spin-x-tick is-mid" style="left:80%" data-spin-live="xAxis4">${esc(geom.xLabels[4])}</span>
              <span class="spin-x-tick is-end" data-spin-live="xAxis5">${esc(geom.xLabels[5])}</span>
            </div>
          </div>

          <div class="spin-scope-foot">
            <div class="spin-scope-foot-left">
              <span data-spin-live="progressLeft">${esc(snap.progressLeft)}</span>
              <button type="button" class="spin-cursor-chip" data-scope-action="unlock-cursor" data-scope-cursor-status hidden></button>
            </div>
            <span class="spin-scope-foot-right" data-spin-live="progressRight">${esc(snap.progressRight)}</span>
          </div>
        </div>

        <div class="spin-scope-meta">
          <div class="spin-meta-items">
            <span>状态<strong data-spin-live="axisText">${esc(snap.axisText)}</strong></span>
            <span>母线/Id<strong data-spin-live="busIdText">${esc(snap.busIdText)}</strong></span>
            <span>保护<strong data-spin-live="faultLimitText">${esc(snap.faultLimitText)}</strong></span>
            <span>链路<strong data-spin-live="linkEncText">${esc(snap.linkEncText)}</strong></span>
          </div>
          <button type="button" class="quiet" data-spin-action="open-sim">模拟工况…</button>
        </div>
      </div>
    `;
    queueMicrotask(() => updateScopeCursorDom(geom, snap));
    return scopeHtml;
  }

  function renderBenchDialog() {
    const busy = !canEditRam();
    const dirty = isBenchDirty();
    const cells = Object.entries(BENCH_META)
      .map(([key, cfg]) => {
        const val = formatNumber(uiState.benchDraft[key], cfg);
        const stepAttr = cfg.integer ? '1' : 'any';
        return `
          <div class="spin-cell">
            <div class="spin-cell-head"><label for="spin-ram-${key}">${esc(cfg.label)}</label></div>
            <div class="spin-cell-ctrl">
              <input id="spin-ram-${key}" type="number" data-spin-ram="${key}" min="${cfg.min}" max="${cfg.max}" step="${stepAttr}" value="${val}" ${busy ? 'disabled' : ''} />
              ${cfg.unit ? `<small>${esc(cfg.unit)}</small>` : ''}
            </div>
          </div>
        `;
      })
      .join('');

    return `
      <dialog id="spin-bench-dialog" aria-labelledby="spin-bench-title">
        <div class="gh-dialog-head">
          <h3 id="spin-bench-title">台架参数</h3>
          <button type="button" class="quiet" data-spin-action="close-bench">关闭</button>
        </div>
        <div class="spin-dialog-body">
          <p class="spin-dialog-note">关桥空闲时可写入演练 RAM；停机斜坡与看门狗仅供读回。</p>
          <div class="spin-ledger">
            ${cells}
            <div class="spin-cell is-readonly">
              <div class="spin-cell-head"><span>停机斜坡</span></div>
              <strong>${STOP_RAMP_RATE_AS.toFixed(1)} A/s</strong>
            </div>
            <div class="spin-cell is-readonly">
              <div class="spin-cell-head"><span>看门狗</span></div>
              <strong>${WATCHDOG_TIMEOUT_MS} ms</strong>
            </div>
          </div>
          <div class="spin-dialog-foot">
            <span class="spin-sync-tag ${dirty ? 'is-dirty' : ''}" data-spin-live="ramStatus" role="status"><i></i><span>${dirty ? '待写入 RAM' : writtenBench ? '已写入 RAM' : 'RAM 已读回'}</span></span>
            <div class="spin-zone-actions">
              <button type="button" class="quiet" data-spin-action="reset-ram" ${busy ? 'disabled' : ''}>恢复默认</button>
              <button type="button" class="primary" data-spin-action="apply-ram" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
            </div>
          </div>
        </div>
      </dialog>
    `;
  }

  function renderSimDialog() {
    const f = uiState.simFlags;
    const isNormal = !f.remoteActive && !f.encoderInvalid && !f.cmdTimeout && !f.driveFault && !f.linkLost;
    return `
      <dialog id="spin-sim-dialog" aria-labelledby="spin-sim-title">
        <div class="gh-dialog-head">
          <h3 id="spin-sim-title">模拟工况</h3>
          <button type="button" class="quiet" data-spin-action="close-sim">关闭</button>
        </div>
        <div class="spin-dialog-body">
          <p class="spin-dialog-note">切换模拟设备状态，查看对应界面反馈。</p>
          <div class="spin-sim-grid">
            <button type="button" class="quiet ${isNormal ? 'is-active' : ''}" data-spin-sim="normal">正常待机</button>
            <button type="button" class="quiet ${f.remoteActive ? 'is-active' : ''}" data-spin-sim="remote">远程端占用</button>
            <button type="button" class="quiet ${f.encoderInvalid ? 'is-active' : ''}" data-spin-sim="no-encoder">无编码器信号</button>
            <button type="button" class="quiet ${f.cmdTimeout ? 'is-active' : ''}" data-spin-sim="timeout">控制指令超时</button>
            <button type="button" class="quiet ${f.driveFault ? 'is-active' : ''}" data-spin-sim="fault">过流跳闸</button>
            <button type="button" class="quiet ${f.linkLost ? 'is-active' : ''}" data-spin-sim="link-lost">通信断开</button>
          </div>
        </div>
      </dialog>
    `;
  }

  // ── 交互事件委派 ──────────────────────────────────────────────────────────

  function applySimPreset(preset) {
    clearTimers();
    clearScopeInspect(true);
    uiState.simFlags = {
      remoteActive: preset === 'remote',
      encoderInvalid: preset === 'no-encoder',
      cmdTimeout: preset === 'timeout',
      linkLost: preset === 'link-lost',
      driveFault: preset === 'fault',
    };
    uiState.phase = 'idle';
    uiState.activeMode = null;
    uiState.hasRunTrace = false;
    uiState.elapsedSec = 0;
    uiState.history = [];
    uiState.simPosTurns = 0;
    uiState.simRefPosTurns = 0;
    uiState.simPosGoalTurns = 0;
    uiState.simRefVelRps = 0;
    uiState.confirmed = false;
    uiState.faultReason = '';
    uiState.uncertainReason = '';

    if (preset === 'fault') {
      uiState.phase = 'fault';
      uiState.faultReason = '过流跳闸';
    } else if (preset === 'timeout') {
      uiState.phase = 'uncertain';
      uiState.uncertainReason = '上条指令未收到应答，当前状态待核对';
    } else if (preset === 'remote') {
      ensureTickerRunning();
    }
    syncIdleRefPreview();

    const dlg = document.getElementById('spin-sim-dialog');
    if (dlg && dlg.open) dlg.close();
    if (typeof window.render === 'function') window.render();
  }

  function resetTracePreview() {
    clearScopeInspect(true);
    uiState.simPosTurns = 0;
    uiState.simRefPosTurns = 0;
    uiState.simPosGoalTurns = 0;
    uiState.simRefVelRps = 0;
    uiState.runSamples = [];
    uiState.lastMetrics = null;
    uiState.hasRunTrace = false;
    uiState.history = [];
    uiState.confirmed = false;
    syncIdleRefPreview();
  }

  function applyRefDemo(kind) {
    if (!window.RefCurveGuide || !['pos-sine', 'vel-sine', 'tri', 'chirp', 'overlimit'].includes(kind)) {
      return false;
    }
    clearTimers();
    clearScopeInspect(true);
    uiState.mode = 'outer';
    uiState.outerView = 'cascade';
    uiState.outerLoopMode = 1;
    Object.assign(uiState.outerDraft, CASCADE_EXAMPLE_GAINS);
    Object.assign(uiState.outerApplied, CASCADE_EXAMPLE_GAINS);
    uiState.simFlags = {
      remoteActive: false,
      encoderInvalid: false,
      cmdTimeout: false,
      linkLost: false,
      driveFault: false,
    };
    uiState.faultReason = '';
    uiState.uncertainReason = '';
    uiState.simPosTurns = 0;
    uiState.simRefPosTurns = 0;
    uiState.simPosGoalTurns = 0;
    uiState.simRefVelRps = 0;
    uiState.currentIq = 0;
    uiState.currentIqRef = 0;
    uiState.currentSpeedRps = 0;
    uiState.simIntegralNm = 0;
    uiState.elapsedSec = 0;
    uiState.runSamples = [];
    uiState.lastMetrics = null;
    uiState.durationMode = 'timed';
    uiState.scopeWindowSec = 10;
    uiState.showErrorTrack = true;
    uiState.refDemoKind = kind;

    const cs = window.RefCurveGuide.state;
    cs.feedforward = true;
    cs.rampSec = 0.4;
    if (kind === 'pos-sine') {
      uiState.outerCmd = 'pos';
      uiState.excitation = 'sine';
      cs.posAmpTurns = 0.5;
      cs.freqHz = 0.5;
      cs.presetId = 'std';
      uiState.durationSec = 8;
    } else if (kind === 'vel-sine') {
      uiState.outerCmd = 'vel';
      uiState.excitation = 'sine';
      cs.velAmpRps = 3.0;
      cs.velBiasRps = 0.0;
      cs.freqHz = 0.5;
      cs.presetId = 'zero';
      uiState.durationSec = 8;
    } else if (kind === 'tri') {
      uiState.outerCmd = 'pos';
      uiState.excitation = 'triangle';
      cs.posAmpTurns = 1.0;
      cs.freqHz = 0.4;
      cs.presetId = '';
      uiState.durationSec = 8;
    } else if (kind === 'chirp') {
      uiState.outerCmd = 'pos';
      uiState.excitation = 'chirp';
      cs.posAmpTurns = 0.12;
      cs.chirpStartHz = 0.2;
      cs.chirpEndHz = 3.0;
      cs.presetId = 'std';
      uiState.durationSec = 10;
    } else {
      uiState.outerCmd = 'pos';
      uiState.excitation = 'sine';
      cs.posAmpTurns = 1.5;
      cs.freqHz = 3.0;
      cs.presetId = '';
      uiState.durationSec = 8;
    }

    if (kind === 'overlimit') {
      uiState.phase = 'idle';
      uiState.activeMode = null;
      uiState.hasRunTrace = false;
      uiState.confirmed = false;
      syncIdleRefPreview();
      return true;
    }

    uiState.phase = 'running';
    uiState.activeMode = 'outer';
    uiState.hasRunTrace = true;
    uiState.confirmed = true;
    uiState.history = [];
    const seedCount = 200;
    for (let s = 0; s < seedCount; s += 1) {
      stepOuterCurveSample(CURVE_SAMPLE_DT_SEC, { encoderValid: true });
    }
    uiState.heartbeatCount = Math.max(1, Math.floor(uiState.elapsedSec / (HEARTBEAT_INTERVAL_MS / 1000)));
    uiState.lastHeartbeatAgoMs = 12;
    uiState.runStartMs = Date.now() - Math.round(uiState.elapsedSec * 1000);
    ensureTickerRunning();
    return true;
  }

  function triggerRelativeMove(turns) {
    uiState.simPosGoalTurns = uiState.simPosTurns + turns;
    logEvent('发送相对位移', `${formatSigned(turns, 2)} rev（目标 ${formatSigned(uiState.simPosGoalTurns, 2)} rev）`, 'ok');
    patchLiveDom();
  }

  document.addEventListener('click', (e) => {
    if (e.target && (e.target.id === 'spin-sim-dialog' || e.target.id === 'spin-bench-dialog') && e.target.open) {
      e.target.close();
      return;
    }

    const modeBtn = e.target.closest('[data-spin-mode]');
    if (modeBtn) {
      if (isBusyPhase()) return;
      const next = modeBtn.getAttribute('data-spin-mode');
      if (next && next !== uiState.mode) {
        uiState.mode = next;
        if (next !== 'outer' && isCurveExcitation(uiState.excitation)) {
          uiState.excitation = 'const';
          uiState.scopeWindowSec = 30;
        }
        resetTracePreview();
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const outerViewBtn = e.target.closest('[data-spin-outer-view]');
    if (outerViewBtn) {
      if (isBusyPhase()) return;
      const next = outerViewBtn.getAttribute('data-spin-outer-view');
      if ((next === 'cascade' || next === 'single' || next === 'impedance') && next !== uiState.outerView) {
        uiState.outerView = next;
        if (next === 'impedance' && isCurveExcitation(uiState.excitation)) {
          uiState.excitation = 'const';
          uiState.scopeWindowSec = 30;
        }
        resetTracePreview();
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const outerCmdBtn = e.target.closest('[data-spin-outer-cmd]');
    if (outerCmdBtn) {
      const next = outerCmdBtn.getAttribute('data-spin-outer-cmd');
      if (next && next !== uiState.outerCmd) {
        if (uiState.phase === 'running' && uiState.outerLoopMode === 1 &&
            getOuterParameterBlocker(next)) return;
        uiState.outerCmd = next;
        if (uiState.phase === 'running') {
          uiState.simIntegralNm = 0;
          uiState.simRefPosTurns = uiState.simPosTurns;
          uiState.simPosGoalTurns = uiState.simPosTurns;
          uiState.simRefVelRps = uiState.currentSpeedRps;
          uiState.runSamples = [];
          uiState.lastMetrics = null;
        }
        syncIdleRefPreview();
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const exciteBtn = e.target.closest('[data-spin-excite]');
    if (exciteBtn) {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
      const next = exciteBtn.getAttribute('data-spin-excite');
      if (next && next !== uiState.excitation) {
        const wasCurve = isCurveExcitation(uiState.excitation);
        const willCurve = isCurveExcitation(next);
        uiState.excitation = next;
        if (!wasCurve && willCurve) {
          uiState.scopeWindowSec = 10;
          if (uiState.durationSec < 8) uiState.durationSec = next === 'chirp' ? 10 : 8;
        } else if (wasCurve && !willCurve) {
          uiState.scopeWindowSec = 30;
        } else if (next === 'chirp' && uiState.durationSec < 8) {
          uiState.durationSec = 10;
        }
        resetTracePreview();
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const refPresetBtn = e.target.closest('[data-ref-preset]');
    if (refPresetBtn && window.RefCurveGuide) {
      const ctx = getHostContext();
      if (isBusyPhase() || uiState.simFlags.remoteActive || ctx.offline) return;
      window.RefCurveGuide.selectPreset(
        refPresetBtn.getAttribute('data-ref-preset'),
        uiState.excitation,
        uiState.outerCmd,
      );
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
      return;
    }

    const scopeWinBtn = e.target.closest('[data-scope-window]');
    if (scopeWinBtn) {
      const sec = Number(scopeWinBtn.getAttribute('data-scope-window'));
      if (SCOPE_WINDOWS.includes(sec)) {
        if (isCurveModeNow()) {
          if (sec !== uiState.scopeWindowSec) {
            uiState.scopeWindowSec = sec;
            if (!uiState.hasRunTrace && !scopeUi.frozen) syncIdleRefPreview();
            if (typeof window.render === 'function') window.render();
          }
        } else if (sec !== scopeUi.nonCurveWindowSec) {
          scopeUi.nonCurveWindowSec = sec;
          if (typeof window.render === 'function') window.render();
        }
      }
      return;
    }

    const muteBtn = e.target.closest('[data-scope-mute]');
    if (muteBtn) {
      const key = muteBtn.getAttribute('data-scope-mute');
      if (key && Object.hasOwn(scopeUi.mutedTracks, key)) {
        scopeUi.mutedTracks[key] = !scopeUi.mutedTracks[key];
        patchLiveDom();
      }
      return;
    }

    const scopeActBtn = e.target.closest('[data-scope-action]');
    if (scopeActBtn) {
      const act = scopeActBtn.getAttribute('data-scope-action');
      if (act === 'toggle-ref') {
        scopeUi.showRef = !scopeUi.showRef;
        patchLiveDom();
      } else if (act === 'toggle-freeze') {
        const liveActive = isBusyPhase() || uiState.simFlags.remoteActive;
        if (scopeUi.frozen) {
          scopeUi.frozen = false;
          scopeUi.frozenHistory = null;
          patchLiveDom();
        } else if (liveActive) {
          scopeUi.frozen = true;
          scopeUi.frozenHistory = uiState.history.map((pt) => ({ ...pt }));
          patchLiveDom();
        }
      } else if (act === 'clear-trace') {
        const liveActive = isBusyPhase() || uiState.simFlags.remoteActive;
        if (liveActive) {
          uiState.history = [];
          uiState.runSamples = [];
          uiState.lastMetrics = null;
          clearScopeInspect(true);
          patchLiveDom();
        } else {
          uiState.simPosTurns = 0;
          uiState.simRefPosTurns = 0;
          uiState.simPosGoalTurns = 0;
          uiState.simRefVelRps = 0;
          uiState.runSamples = [];
          uiState.lastMetrics = null;
          uiState.hasRunTrace = false;
          uiState.history = [];
          clearScopeInspect(true);
          syncIdleRefPreview();
          if (typeof window.render === 'function') window.render();
        }
      } else if (act === 'unlock-cursor') {
        scopeUi.lockedRatio = null;
        patchLiveDom();
      }
      return;
    }

    const scopeCanvas = e.target.closest('[data-scope-canvas]');
    if (scopeCanvas) {
      const geomNow = computeChartGeometry();
      if (geomNow.scopeMode === 'offline') return;
      const rect = scopeCanvas.getBoundingClientRect();
      if (rect.width <= 0) return;
      const ratio = clamp((e.clientX - rect.left) / rect.width, 0, 1);
      if (scopeUi.lockedRatio !== null && Math.abs(ratio - scopeUi.lockedRatio) * rect.width <= 10) {
        scopeUi.lockedRatio = null;
      } else {
        scopeUi.lockedRatio = ratio;
      }
      patchLiveDom();
      return;
    }

    const refWinBtn = e.target.closest('[data-ref-window]');
    if (refWinBtn) {
      const sec = Number(refWinBtn.getAttribute('data-ref-window'));
      if (SCOPE_WINDOWS.includes(sec) && sec !== uiState.scopeWindowSec) {
        uiState.scopeWindowSec = sec;
        if (!uiState.hasRunTrace && !scopeUi.frozen) {
          syncIdleRefPreview();
        }
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const refActBtn = e.target.closest('[data-ref-action]');
    if (refActBtn && window.RefCurveGuide) {
      const act = refActBtn.getAttribute('data-ref-action');
      if (act === 'toggle-ff') {
        const ctx = getHostContext();
        if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.offline) return;
        window.RefCurveGuide.state.feedforward = !window.RefCurveGuide.state.feedforward;
        if (uiState.phase === 'running') {
          uiState.runSamples = [];
          uiState.lastMetrics = null;
          logEvent('切换前馈', window.RefCurveGuide.state.feedforward ? '已开启解析 v/a + 摩擦前馈' : '已关闭前馈（纯反馈对比）', 'ok');
        } else {
          syncIdleRefPreview();
        }
        if (typeof window.render === 'function') window.render();
      } else if (act === 'toggle-error-track') {
        uiState.showErrorTrack = !uiState.showErrorTrack;
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const ffBtn = e.target.closest('[data-spin-ff]');
    if (ffBtn) {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
      const key = ffBtn.getAttribute('data-spin-ff');
      if (key && Object.hasOwn(uiState.innerDraft, key)) {
        uiState.innerDraft[key] = uiState.innerDraft[key] ? 0 : 1;
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const durModeBtn = e.target.closest('[data-spin-dur-mode]');
    if (durModeBtn) {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
      const next = durModeBtn.getAttribute('data-spin-dur-mode');
      if (next && next !== uiState.durationMode) {
        uiState.durationMode = next;
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const unitBtn = e.target.closest('[data-spin-unit]');
    if (unitBtn) {
      const [scope, nextUnit] = (unitBtn.getAttribute('data-spin-unit') || '').split(':');
      if (scope === 'ol' && nextUnit && nextUnit !== uiState.olUnit) {
        uiState.olUnit = nextUnit;
        if (typeof window.render === 'function') window.render();
      } else if (scope === 'vel' && nextUnit && nextUnit !== uiState.velUnit) {
        uiState.velUnit = nextUnit;
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const presetBtn = e.target.closest('[data-spin-preset]');
    if (presetBtn) {
      const ctx = getHostContext();
      if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.offline) return;
      const kind = presetBtn.getAttribute('data-spin-preset');
      const val = Number(presetBtn.getAttribute('data-spin-val'));
      if (kind === 'iq') {
        const limit = uiState.benchApplied.current_limit_a;
        uiState.iqTarget = clamp(val, -limit, limit);
      } else if (kind === 'olVoltage') {
        uiState.olVoltageV = val;
      }
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
      return;
    }

    const impPreset = e.target.closest('[data-imp-preset]');
    if (impPreset && window.ImpedanceGuide) {
      const ctx = getHostContext();
      if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.offline) return;
      const p = window.ImpedanceGuide.selectPreset(impPreset.getAttribute('data-imp-preset'));
      if (p && !isBusyPhase()) uiState.excitation = p.excitation;
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
      return;
    }

    const impHzBtn = e.target.closest('[data-imp-hz]');
    if (impHzBtn && window.ImpedanceGuide) {
      const hz = Number(impHzBtn.getAttribute('data-imp-hz'));
      if ([20, 50, 100].includes(hz)) {
        window.ImpedanceGuide.state.txHz = hz;
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const impAct = e.target.closest('[data-imp-action]');
    if (impAct && window.ImpedanceGuide) {
      const act = impAct.getAttribute('data-imp-action');
      if (act === 'align-q') {
        window.ImpedanceGuide.alignPosition(uiState.simPosTurns);
        syncIdleRefPreview();
        if (typeof window.render === 'function') window.render();
      } else if (act === 'poke' && uiState.phase === 'running') {
        window.ImpedanceGuide.triggerDisturbance(0.09);
        logEvent('拨动转轴', '施加短时外部扰动力矩 +0.09 N·m', 'ok');
        patchLiveDom();
      }
      return;
    }

    const simBtn = e.target.closest('[data-spin-sim]');
    if (simBtn) {
      applySimPreset(simBtn.getAttribute('data-spin-sim'));
      return;
    }

    const actBtn = e.target.closest('[data-spin-action]');
    if (!actBtn) return;
    const action = actBtn.getAttribute('data-spin-action');

    if (action === 'cycle-step-period') {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
      const idx = STEP_PERIODS.indexOf(uiState.stepPeriodSec);
      uiState.stepPeriodSec = STEP_PERIODS[(idx + 1) % STEP_PERIODS.length];
      if (typeof window.render === 'function') window.render();
    } else if (action === 'toggle-ol-dir') {
      if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive) return;
      uiState.olDir = uiState.olDir > 0 ? -1 : 1;
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
    } else if (action === 'toggle-vel-dir') {
      if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive) return;
      uiState.velDir = uiState.velDir > 0 ? -1 : 1;
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
    } else if (action === 'send-move') {
      if (uiState.phase === 'running' && uiState.activeMode === 'outer' && uiState.outerCmd === 'pos') {
        triggerRelativeMove(uiState.posMoveTurns);
      }
    } else if (action === 'reset-params') {
      const ctx = getHostContext();
      if (ctx.offline || uiState.simFlags.remoteActive || uiState.phase === 'stopping') return;
      if (uiState.mode === 'open') {
        if (isBusyPhase()) return;
        uiState.benchDraft = { ...DEFAULT_BENCH };
      } else if (uiState.mode === 'current') {
        if (isBusyPhase()) return;
        uiState.innerDraft = { ...DEFAULT_INNER };
        uiState.benchDraft.current_limit_a = DEFAULT_BENCH.current_limit_a;
      } else {
        if (!canEditRam()) return;
        const keys = ownOuterKeys();
        for (let i = 0; i < keys.length; i += 1) {
          const k = keys[i];
          uiState.outerDraft[k] = DEFAULT_OUTER[k];
        }
      }
      if (typeof window.render === 'function') window.render();
    } else if (action === 'seed-cascade-gains') {
      if (!canEditRam()) return;
      Object.assign(uiState.outerDraft, CASCADE_EXAMPLE_GAINS);
      Object.assign(uiState.outerApplied, CASCADE_EXAMPLE_GAINS);
      writtenInlineMode = 'cascade';
      logEvent(
        '填入示例增益',
        `速度 Kp=${CASCADE_EXAMPLE_GAINS.velocity_kp} · Ki=${CASCADE_EXAMPLE_GAINS.velocity_ki} · 位置 Kp=${CASCADE_EXAMPLE_GAINS.cascade_position_kp} · 限速 ${CASCADE_EXAMPLE_GAINS.trajectory_velocity_turns_s} rev/s`,
        'ok',
      );
      if (typeof window.render === 'function') window.render();
    } else if (action === 'switch-controller') {
      if (!canEditRam()) return;
      const nextCtrl = uiState.outerView === 'cascade' ? 1 : 0;
      if (uiState.outerLoopMode !== nextCtrl) {
        uiState.outerLoopMode = nextCtrl;
        uiState.confirmed = false;
        logEvent(
          '切换外环控制器',
          nextCtrl === 1
            ? '已切换到串联（位置 P → 速度 PI），原有机械参考失效'
            : '已切换到单环（位置 PID），原有机械参考失效',
          'ok',
        );
        if (typeof window.render === 'function') window.render();
      }
    } else if (action === 'apply-params') {
      if (uiState.mode === 'open') applyBenchRam();
      else if (uiState.mode === 'current') applyInnerRam();
      else applyOuterRam();
    } else if (action === 'save-flash') {
      if (!canEditRam() || isCurrentModeDirty() || isBenchDirty()) return;
      if (window.guideUI && typeof window.guideUI.dialog === 'function') {
        window.guideUI.dialog(
          '保存到 Flash',
          '<p>将当前设备 RAM 的全部配置参数与补偿表写入模拟 Flash，掉电重启后继续生效。</p><div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-spin-action="confirm-save-flash">确认保存</button></div>',
        );
      }
    } else if (action === 'confirm-save-flash') {
      if (window.guideUI && typeof window.guideUI.closeDialog === 'function') {
        window.guideUI.closeDialog();
      }
      if (!canEditRam() || isCurrentModeDirty() || isBenchDirty()) return;
      if (window.GuideTask && typeof window.GuideTask.saveConfiguration === 'function') {
        window.GuideTask.saveConfiguration();
      }
      logEvent('保存到 Flash', '已将当前演练 RAM 配置保存到模拟 Flash', 'ok');
      if (typeof window.render === 'function') window.render();
    } else if (action === 'reset-ram') {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
      writtenBench = false;
      uiState.benchDraft = { ...DEFAULT_BENCH };
      if (typeof window.render === 'function') window.render();
      const dlg = document.getElementById('spin-bench-dialog');
      if (dlg && typeof dlg.showModal === 'function' && !dlg.open) dlg.showModal();
    } else if (action === 'apply-ram') {
      applyBenchRam(true);
    } else if (action === 'start') {
      beginStartSpin();
    } else if (action === 'stop') {
      beginRampStop('手动停止');
    } else if (action === 'estop') {
      triggerEmergencyStop();
    } else if (action === 'clear-fault') {
      uiState.simFlags.driveFault = false;
      uiState.phase = 'idle';
      uiState.faultReason = '';
      uiState.confirmed = false;
      logEvent('清除故障', '已清除故障，恢复待机', 'ok');
      if (typeof window.render === 'function') window.render();
    } else if (action === 'reprobe-state') {
      uiState.simFlags.cmdTimeout = false;
      uiState.phase = 'idle';
      uiState.activeMode = null;
      uiState.uncertainReason = '';
      uiState.currentIq = 0;
      uiState.currentVq = 0;
      uiState.currentTorqueNm = 0;
      uiState.currentSpeedRps = 0;
      uiState.simRefVelRps = 0;
      uiState.simRefPosTurns = uiState.simPosTurns;
      uiState.confirmed = false;
      syncIdleRefPreview();
      logEvent('读取设备状态', '设备处于待机，PWM 已关断', 'ok');
      if (typeof window.render === 'function') window.render();
    } else if (action === 'switch-can') {
      if (!isBusyPhase() && window.guideUI?.setLinkMode) {
        window.guideUI.setLinkMode('can', true);
      }
    } else if (action === 'imp-set-ref') {
      if (!isBusyPhase() && window.ImpedanceGuide) {
        window.ImpedanceGuide.state.referenceValid = true;
        uiState.simPosTurns = 0;
        logEvent('建立机械参考', '已把当前电机位置设为 0 rad（reference 0）', 'ok');
        if (typeof window.render === 'function') window.render();
      }
    } else if (action === 'switch-open') {
      if (!isBusyPhase()) {
        uiState.mode = 'open';
        uiState.simPosTurns = 0;
        uiState.simRefPosTurns = 0;
        uiState.simPosGoalTurns = 0;
        uiState.simRefVelRps = 0;
        uiState.hasRunTrace = false;
        uiState.confirmed = false;
        syncIdleRefPreview();
        if (typeof window.render === 'function') window.render();
      }
    } else if (action === 'recover-host') {
      uiState.simFlags.linkLost = false;
      if (window.guideUI && typeof window.guideUI.recover === 'function') {
        window.guideUI.recover();
      } else if (typeof window.render === 'function') {
        window.render();
      }
    } else if (action === 'open-bench') {
      const dlg = document.getElementById('spin-bench-dialog');
      if (dlg && typeof dlg.showModal === 'function') dlg.showModal();
    } else if (action === 'close-bench') {
      const dlg = document.getElementById('spin-bench-dialog');
      if (dlg && dlg.open) dlg.close();
    } else if (action === 'open-sim') {
      const dlg = document.getElementById('spin-sim-dialog');
      if (dlg && typeof dlg.showModal === 'function') dlg.showModal();
    } else if (action === 'close-sim') {
      const dlg = document.getElementById('spin-sim-dialog');
      if (dlg && dlg.open) dlg.close();
    }
  });

  document.addEventListener('pointermove', (e) => {
    const canvas = e.target && e.target.closest ? e.target.closest('[data-scope-canvas]') : null;
    if (!canvas) return;
    const rect = canvas.getBoundingClientRect();
    if (rect.width <= 0) return;
    const nextRatio = clamp((e.clientX - rect.left) / rect.width, 0, 1);
    if (scopeUi.hoverRatio === null || Math.abs(nextRatio - scopeUi.hoverRatio) > 0.0005) {
      scopeUi.hoverRatio = nextRatio;
      if (scopeUi.lockedRatio === null) {
        updateScopeCursorDom();
      }
    }
  });

  document.addEventListener('pointerout', (e) => {
    const tracks = e.target && e.target.closest ? e.target.closest('.spin-tracks') : null;
    if (!tracks) return;
    if (!e.relatedTarget || !e.relatedTarget.closest || !e.relatedTarget.closest('.spin-tracks')) {
      if (scopeUi.hoverRatio !== null) {
        scopeUi.hoverRatio = null;
        if (scopeUi.lockedRatio === null) {
          updateScopeCursorDom();
        }
      }
    }
  });

  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && scopeUi.lockedRatio !== null && !e.target?.closest?.('dialog[open]')) {
      scopeUi.lockedRatio = null;
      patchLiveDom();
      return;
    }
    if (e.key !== 'Enter' || !e.target || !e.target.closest) return;
    if (e.target.closest('[data-spin-outer]') && canEditRam()) {
      e.preventDefault();
      applyOuterRam();
    } else if (e.target.closest('[data-spin-inner]') && canEditRam()) {
      e.preventDefault();
      applyInnerRam();
    }
  });

  document.addEventListener('change', (e) => {
    const rateIn = e.target.closest('[data-scope-stream-rate]');
    if (rateIn) {
      const clamped = Math.max(1, Math.min(500, Math.round(Number(rateIn.value) || 200)));
      scopeUi.streamRateHz = clamped;
      rateIn.value = String(clamped);
      patchLiveDom();
      return;
    }
    const chk = e.target.closest('[data-spin-action="toggle-confirm"]');
    if (chk) {
      uiState.confirmed = Boolean(chk.checked);
      patchLiveDom();
      return;
    }

    const numIn = e.target.closest('[data-spin-input]');
    if (numIn) {
      const key = numIn.getAttribute('data-spin-input');
      const raw = numIn.value.trim();
      const v = Number(raw);
      const valid = raw !== '' && Number.isFinite(v);
      if (key === 'iqTarget') {
        const lim = uiState.benchApplied.current_limit_a;
        if (valid) uiState.iqTarget = clamp(v, -lim, lim);
        numIn.value = formatNumber(uiState.iqTarget);
      } else if (key === 'olVoltage') {
        const vMax = voltageLimit();
        if (valid) uiState.olVoltageV = clamp(v, 0.2, vMax);
        numIn.value = formatNumber(uiState.olVoltageV);
      } else if (key === 'olSpeed') {
        if (valid) {
          const uMeta = getSpeedBounds(uiState.olUnit, true);
          const clampedDisp = clamp(v, uMeta.min, uMeta.max);
          uiState.olSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.olUnit), 0.5, 50.0);
        }
        numIn.value = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
      } else if (key === 'velSpeed') {
        if (valid) updateVelocityTarget(v);
        numIn.value = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);
      } else if (key === 'posMove') {
        if (valid) uiState.posMoveTurns = clamp(v, -5.0, 5.0);
        numIn.value = formatNumber(uiState.posMoveTurns);
      } else if (key === 'durationSec') {
        if (valid) uiState.durationSec = clamp(v, 0.5, 60.0);
        numIn.value = formatNumber(uiState.durationSec);
      }
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const refBox = e.target.closest('[data-ref-input]');
    if (refBox && window.RefCurveGuide) {
      const key = refBox.getAttribute('data-ref-input');
      const meta = window.RefCurveGuide.FIELD_META[key];
      const raw = refBox.value.trim();
      const v = Number(raw);
      if (meta) {
        if (raw !== '' && Number.isFinite(v)) {
          window.RefCurveGuide.setFieldValue(key, clamp(v, meta.min, meta.max));
        }
        refBox.value = String(window.RefCurveGuide.state[key]);
        const sl = document.querySelector(`[data-ref-slider="${key}"]`);
        if (sl) sl.value = String(clamp(window.RefCurveGuide.state[key], Number(sl.min), Number(sl.max)));
        syncIdleRefPreview();
        patchLiveDom();
      }
      return;
    }

    const innerIn = e.target.closest('[data-spin-inner]');
    if (innerIn) {
      const key = innerIn.getAttribute('data-spin-inner');
      const meta = INNER_NUM_META[key];
      const raw = innerIn.value.trim();
      const v = Number(raw);
      if (meta) {
        if (raw !== '' && Number.isFinite(v)) {
          const clamped = clamp(v, meta.min, meta.max);
          uiState.innerDraft[key] = meta.integer ? Math.round(clamped) : clamped;
        }
        innerIn.value = formatNumber(uiState.innerDraft[key], meta);
        patchLiveDom();
      }
      return;
    }

    const outerIn = e.target.closest('[data-spin-outer]');
    if (outerIn && canEditRam()) {
      const key = outerIn.getAttribute('data-spin-outer');
      const meta = OUTER_META[key];
      const raw = outerIn.value.trim();
      const v = Number(raw);
      if (meta) {
        if (raw !== '' && Number.isFinite(v)) {
          const clamped = clamp(v, meta.min, meta.max);
          uiState.outerDraft[key] = meta.integer ? Math.round(clamped) : clamped;
        }
        outerIn.value = formatNumber(uiState.outerDraft[key], meta);
        patchLiveDom();
      }
      return;
    }

    const ramIn = e.target.closest('[data-spin-ram]');
    if (ramIn) {
      const key = ramIn.getAttribute('data-spin-ram');
      const bounds = BENCH_META[key];
      const raw = ramIn.value.trim();
      const v = Number(raw);
      if (bounds) {
        if (raw !== '' && Number.isFinite(v)) {
          const clamped = clamp(v, bounds.min, bounds.max);
          uiState.benchDraft[key] = bounds.integer ? Math.round(clamped) : clamped;
        }
        ramIn.value = formatNumber(uiState.benchDraft[key], bounds);
        patchLiveDom();
      }
    }
  });

  document.addEventListener('input', (e) => {
    const impSlider = e.target.closest('[data-imp-slider]');
    if (impSlider && window.ImpedanceGuide) {
      const key = impSlider.getAttribute('data-imp-slider');
      const v = Number(impSlider.value);
      window.ImpedanceGuide.setFieldValue(key, v);
      const box = document.querySelector(`[data-imp-input="${key}"]`);
      if (box) box.value = String(v);
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const impBox = e.target.closest('[data-imp-input]');
    if (impBox && window.ImpedanceGuide) {
      const key = impBox.getAttribute('data-imp-input');
      const raw = impBox.value.trim();
      const v = raw === '' ? NaN : Number(raw);
      window.ImpedanceGuide.setFieldValue(key, v);
      const sl = document.querySelector(`[data-imp-slider="${key}"]`);
      const m = window.ImpedanceGuide.getFieldBounds?.(key, getHostContext().linkMode, uiState.outerApplied) || window.ImpedanceGuide.FIELD_META[key];
      if (sl && m && Number.isFinite(v)) sl.value = String(clamp(v, m.sliderMin, m.sliderMax));
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const refSlider = e.target.closest('[data-ref-slider]');
    if (refSlider && window.RefCurveGuide) {
      const key = refSlider.getAttribute('data-ref-slider');
      const v = Number(refSlider.value);
      window.RefCurveGuide.setFieldValue(key, v);
      const box = document.querySelector(`[data-ref-input="${key}"]`);
      if (box) box.value = String(Number(v.toFixed(3)));
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const refIn = e.target.closest('[data-ref-input]');
    if (refIn && window.RefCurveGuide) {
      const key = refIn.getAttribute('data-ref-input');
      const meta = window.RefCurveGuide.FIELD_META[key];
      const raw = refIn.value.trim();
      const v = Number(raw);
      if (meta && raw !== '' && Number.isFinite(v)) {
        const clamped = clamp(v, meta.min, meta.max);
        window.RefCurveGuide.setFieldValue(key, clamped);
        const sl = document.querySelector(`[data-ref-slider="${key}"]`);
        if (sl) sl.value = String(clamp(clamped, Number(sl.min), Number(sl.max)));
        syncIdleRefPreview();
        patchLiveDom();
      }
      return;
    }

    const slider = e.target.closest('[data-spin-slider]');
    if (slider) {
      const key = slider.getAttribute('data-spin-slider');
      const v = Number(slider.value);
      const box = document.querySelector(`[data-spin-input="${key}"]`);
      if (key === 'iqTarget') {
        uiState.iqTarget = v;
        if (box) box.value = formatNumber(v);
      } else if (key === 'olVoltage') {
        uiState.olVoltageV = v;
        if (box) box.value = formatNumber(v);
      } else if (key === 'olSpeed') {
        uiState.olSpeedRps = clamp(displayUnitToRps(v, uiState.olUnit), 0.5, 50.0);
        if (box) box.value = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
      } else if (key === 'velSpeed') {
        updateVelocityTarget(v);
        slider.value = String(rpsToDisplayUnit(uiState.velSpeedRps, uiState.velUnit));
        if (box) box.value = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);
      } else if (key === 'posMove') {
        uiState.posMoveTurns = v;
        if (box) box.value = formatNumber(v);
      }
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const numIn = e.target.closest('[data-spin-input]');
    if (numIn) {
      const key = numIn.getAttribute('data-spin-input');
      const raw = numIn.value.trim();
      const v = Number(raw);
      if (raw === '' || !Number.isFinite(v)) return;
      const sliderEl = document.querySelector(`[data-spin-slider="${key}"]`);
      if (key === 'iqTarget') {
        const lim = uiState.benchApplied.current_limit_a;
        uiState.iqTarget = clamp(v, -lim, lim);
        if (sliderEl) sliderEl.value = String(uiState.iqTarget);
      } else if (key === 'olVoltage') {
        const vMax = voltageLimit();
        uiState.olVoltageV = clamp(v, 0.2, vMax);
        if (sliderEl) sliderEl.value = String(uiState.olVoltageV);
      } else if (key === 'olSpeed') {
        const uMeta = getSpeedBounds(uiState.olUnit, true);
        const clampedDisp = clamp(v, uMeta.min, uMeta.max);
        uiState.olSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.olUnit), 0.5, 50.0);
        if (sliderEl) sliderEl.value = String(clampedDisp);
      } else if (key === 'velSpeed') {
        updateVelocityTarget(v);
        if (sliderEl) sliderEl.value = String(rpsToDisplayUnit(uiState.velSpeedRps, uiState.velUnit));
      } else if (key === 'posMove') {
        uiState.posMoveTurns = clamp(v, -5.0, 5.0);
        if (sliderEl) sliderEl.value = String(uiState.posMoveTurns);
      } else if (key === 'durationSec') {
        uiState.durationSec = clamp(v, 0.5, 60.0);
      }
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const refBox = e.target.closest('[data-ref-input]');
    if (refBox && window.RefCurveGuide) {
      const key = refBox.getAttribute('data-ref-input');
      const meta = window.RefCurveGuide.FIELD_META[key];
      const raw = refBox.value.trim();
      const v = Number(raw);
      if (meta) {
        if (raw !== '' && Number.isFinite(v)) {
          window.RefCurveGuide.setFieldValue(key, clamp(v, meta.min, meta.max));
        }
        refBox.value = String(window.RefCurveGuide.state[key]);
        const sl = document.querySelector(`[data-ref-slider="${key}"]`);
        if (sl) sl.value = String(clamp(window.RefCurveGuide.state[key], Number(sl.min), Number(sl.max)));
        syncIdleRefPreview();
        patchLiveDom();
      }
      return;
    }

    const innerIn = e.target.closest('[data-spin-inner]');
    if (innerIn) {
      const key = innerIn.getAttribute('data-spin-inner');
      const meta = INNER_NUM_META[key];
      const raw = innerIn.value.trim();
      const v = Number(raw);
      if (meta && raw !== '' && Number.isFinite(v)) {
        const clamped = clamp(v, meta.min, meta.max);
        uiState.innerDraft[key] = meta.integer ? Math.round(clamped) : clamped;
        patchLiveDom();
      }
      return;
    }

    const outerIn = e.target.closest('[data-spin-outer]');
    if (outerIn && canEditRam()) {
      const key = outerIn.getAttribute('data-spin-outer');
      const meta = OUTER_META[key];
      const raw = outerIn.value.trim();
      const v = Number(raw);
      if (meta && raw !== '' && Number.isFinite(v)) {
        const clamped = clamp(v, meta.min, meta.max);
        uiState.outerDraft[key] = meta.integer ? Math.round(clamped) : clamped;
        patchLiveDom();
      }
      return;
    }

    const impIn = e.target.closest('[data-imp-input]');
    if (impIn && window.ImpedanceGuide) {
      const key = impIn.getAttribute('data-imp-input');
      const raw = impIn.value.trim();
      const v = raw === '' ? NaN : Number(raw);
      window.ImpedanceGuide.setFieldValue(key, v);
      const sl = document.querySelector(`[data-imp-slider="${key}"]`);
      const m = window.ImpedanceGuide.getFieldBounds?.(key, getHostContext().linkMode, uiState.outerApplied) || window.ImpedanceGuide.FIELD_META[key];
      if (sl && m && Number.isFinite(v)) sl.value = String(clamp(v, m.sliderMin, m.sliderMax));
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
      return;
    }

    const ramIn = e.target.closest('[data-spin-ram]');
    if (ramIn) {
      const key = ramIn.getAttribute('data-spin-ram');
      const bounds = BENCH_META[key];
      const raw = ramIn.value.trim();
      const v = Number(raw);
      if (bounds && raw !== '' && Number.isFinite(v)) {
        const clamped = clamp(v, bounds.min, bounds.max);
        uiState.benchDraft[key] = bounds.integer ? Math.round(clamped) : clamped;
        patchLiveDom();
      }
    }
  });

  // ── 暴露给 guide-shell.js / guide-device-status.js 的契约接口 ───────────

  window.SpinGuide = {
    render() {
      return `
        <section class="spin-workspace" aria-label="电机试转">
          <div class="spin-shell">
            <div class="spin-pane-ctrl">
              ${renderModeBar()}
              <div data-spin-alert style="display: contents">${renderAlert().trim()}</div>
              ${renderHeroBand()}
              ${renderMetersBand()}
              ${renderParamsZone()}
              ${renderDock()}
            </div>
            ${renderScopePane()}
          </div>
          ${renderBenchDialog()}
          ${renderSimDialog()}
        </section>
      `;
    },

    selectMode(mode) {
      if (isBusyPhase()) return;
      if (mode === 'impedance') {
        if (uiState.mode !== 'outer' || uiState.outerView !== 'impedance') {
          uiState.mode = 'outer';
          uiState.outerView = 'impedance';
          if (isCurveExcitation(uiState.excitation)) {
            uiState.excitation = 'const';
            uiState.scopeWindowSec = 30;
          }
          resetTracePreview();
        }
        return;
      }
      if (['open', 'current', 'outer'].includes(mode) && mode !== uiState.mode) {
        uiState.mode = mode;
        if (mode !== 'outer' && isCurveExcitation(uiState.excitation)) {
          uiState.excitation = 'const';
          uiState.scopeWindowSec = 30;
        }
        resetTracePreview();
      }
    },

    applyRefDemo(kind) {
      return applyRefDemo(kind);
    },

    activeRefDemo() {
      return isOuterCurveSelected() ? uiState.refDemoKind : '';
    },

    openBenchDialog() {
      const dlg = document.getElementById('spin-bench-dialog');
      if (dlg && typeof dlg.showModal === 'function' && !dlg.open) dlg.showModal();
    },

    scenario(id) {
      writtenInlineMode = '';
      writtenBench = false;
      clearTimers();
      clearScopeInspect(true);
      uiState.scenarioId = id || 'verified';
      uiState.phase = 'idle';
      uiState.activeMode = null;
      uiState.confirmed = false;
      uiState.faultReason = '';
      uiState.uncertainReason = '';
      uiState.elapsedSec = 0;
      uiState.currentIq = 0;
      uiState.currentId = 0;
      uiState.currentVq = 0;
      uiState.currentTorqueNm = 0;
      uiState.currentSpeedRps = 0;
      uiState.simRefVelRps = 0;
      uiState.simPosTurns = 0;
      uiState.simRefPosTurns = 0;
      uiState.simPosGoalTurns = 0;
      uiState.limitActive = false;
      uiState.simFlags = {
        remoteActive: false,
        encoderInvalid: false,
        cmdTimeout: false,
        linkLost: false,
        driveFault: false,
      };
      uiState.hasRunTrace = false;
      uiState.history = [];
      if (!uiState.refDemoSeeded && refDemoParam && window.RefCurveGuide) {
        uiState.refDemoSeeded = true;
        const needSwitch = urlSearch.get('section') !== 'spin' || urlSearch.get('link') !== 'demo';
        if (needSwitch) {
          if (['pos-sine', 'vel-sine', 'tri', 'chirp', 'overlimit'].includes(refDemoParam)) {
            setTimeout(() => {
              if (window.guideUI && !window.guideUI.legacy) {
                window.guideUI.setLinkMode('demo', true);
                window.guideUI.openSection('spin');
              }
              applyRefDemo(refDemoParam);
              if (typeof window.render === 'function') window.render();
            }, 0);
            return;
          }
        } else if (applyRefDemo(refDemoParam)) {
          return;
        }
      }
      if (!uiState.impDemoSeeded && urlSearch.has('impDemo') && window.ImpedanceGuide) {
        uiState.impDemoSeeded = true;
        const ctx = getHostContext();
        const seedRun = window.ImpedanceGuide.applyDemoFlag(uiState, ctx.linkMode);
        if (seedRun) {
          scopeUi.nonCurveWindowSec = 30;
          uiState.simPosTurns = 0;
          uiState.currentSpeedRps = 0;
          uiState.currentIq = 0;
          uiState.history = [];
          for (let s = 0; s < MAX_HISTORY_SAMPLES; s += 1) {
            uiState.elapsedSec = s * (SAMPLE_PERIOD_MS / 1000);
            if (s === 95) window.ImpedanceGuide.triggerDisturbance(0.09);
            const sign = uiState.excitation === 'step' && Math.floor(uiState.elapsedSec / uiState.stepPeriodSec) % 2 === 1 ? -1 : 1;
            const pt = window.ImpedanceGuide.stepPhysics(uiState, SAMPLE_PERIOD_MS / 1000, uiState.benchApplied, uiState.outerApplied, sign, ctx);
            pushSample(pt.iq, pt.ref, pt.speedRps, pt.speedRef, pt.posTurns, pt.posRef);
          }
          uiState.runStartMs = Date.now() - Math.round(uiState.elapsedSec * 1000);
          ensureTickerRunning();
          return;
        }
      }
      syncIdleRefPreview();
      ['spin-sim-dialog', 'spin-bench-dialog'].forEach((dlgId) => {
        const dlg = document.getElementById(dlgId);
        if (dlg && dlg.open) dlg.close();
      });
    },

    running() {
      return (uiState.phase === 'running' || uiState.phase === 'stopping') && !isLocked();
    },

    active() {
      return (
        (uiState.phase === 'running' || uiState.phase === 'stopping' || uiState.phase === 'uncertain') &&
        !isLocked()
      );
    },

    statusSummary() {
      if (isLocked() || uiState.phase === 'idle') return null;
      const ctx = getHostContext();
      const linkMap = { can: 'CAN 在线', serial: '串口在线', demo: '模拟' };
      const linkText = linkMap[ctx.linkMode] || '设备在线';

      if (uiState.phase === 'fault') {
        return [linkText, '故障锁存', uiState.faultReason || '故障锁存', 'danger'];
      }
      if (uiState.phase === 'uncertain') {
        return [linkText, '输出状态未知', '指令超时，请核对或急停', 'danger'];
      }
      if (uiState.phase === 'stopping') {
        return [linkText, '正在停机', '降流关桥中', 'busy'];
      }
      const outerName = uiState.outerLoopMode === 1 ? '串联' : '单环';
      const modeNames = {
        open: '开环运行中',
        current: '电流试转中',
        impedance: ctx.linkMode === 'can' ? 'CAN 阻抗控制中' : '阻抗控制中',
        outer: uiState.outerCmd === 'vel' ? `${outerName}定速中` : `${outerName}位移中`,
      };
      const modeName = modeNames[uiState.activeMode] || '试转中';
      const detail =
        uiState.activeMode === 'impedance' && window.ImpedanceGuide
          ? (ctx.linkMode === 'can'
              ? `${window.ImpedanceGuide.state.txHz} Hz 续期 · 余 ${window.ImpedanceGuide.state.watchdogRemainMs} ms`
              : `${window.ImpedanceGuide.state.txHz} Hz 续期 · 200 Hz 推流`)
          : uiState.durationMode === 'timed'
            ? `${uiState.elapsedSec.toFixed(1)} / ${formatNumber(uiState.durationSec)} s`
            : `连续 · ${HEARTBEAT_INTERVAL_MS} ms 心跳`;
      return [linkText, modeName, detail, 'busy'];
    },
  };
})();
