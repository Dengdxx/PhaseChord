/**
 * @file 电机试转交互原型脚本。
 *
 * 三档联动结构（开环 / 电流 / 外环）：左栏包含目标设定、往复阶跃激励器、
 * 电流/调制裕量条与带微调步进器的发丝格账本；右栏三轨同步示波器同时展示电流、转速与位置。
 */
(() => {
  'use strict';

  const DEFAULT_BENCH = Object.freeze({
    bus_voltage_v: 12.4,
    current_limit_a: 2.0,
    trip_current_a: 3.0,
    pole_pairs: 7,
  });

  const BENCH_META = Object.freeze({
    bus_voltage_v: { min: 6.0, max: 60.0, step: 0.1, label: '母线电压', unit: 'V', digits: 1 },
    current_limit_a: { min: 0.2, max: 10.0, step: 0.1, label: '运行限流', unit: 'A', digits: 1 },
    trip_current_a: { min: 0.5, max: 15.0, step: 0.1, label: '过流跳闸', unit: 'A', digits: 1 },
    pole_pairs: { min: 1, max: 30, step: 1, label: '极对数', unit: '对', digits: 0 },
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
    current_bandwidth_hz: { label: '电流带宽', unit: 'Hz', min: 20, max: 2000, step: 10, digits: 0 },
    iq_slew_a_s: { label: 'Iq 变化率', unit: 'A/s', min: 0, max: 500, step: 5, digits: 0 },
    deadtime_comp_v: { label: '死区补偿', unit: 'V', min: 0, max: 2.0, step: 0.02, digits: 2 },
    deadtime_blend_a: { label: '补偿过渡', unit: 'A', min: 0.01, max: 2.0, step: 0.01, digits: 2 },
  });

  const DEFAULT_OUTER = Object.freeze({
    position_kp: 0.8,
    position_ki: 0.0,
    position_kd: 0.05,
    trajectory_velocity_turns_s: 20.0,
    trajectory_accel_turns_s2: 40.0,
    position_integral_limit_nm: 0.2,
    torque_limit_nm: 0.6,
    velocity_limit_turns_s: 20.0,
    torque_constant_nm_per_a: 0.12,
  });

  const OUTER_META = Object.freeze({
    position_kp: { label: '位置 Kp', unit: 'N·m/t', min: 0, max: 50, step: 0.05, digits: 2, group: 'pid' },
    position_ki: { label: '位置 Ki', unit: 'N·m/t·s', min: 0, max: 50, step: 0.05, digits: 2, group: 'pid' },
    position_kd: { label: '位置 Kd', unit: 'N·m/t/s', min: 0, max: 10, step: 0.005, digits: 3, group: 'pid' },
    trajectory_velocity_turns_s: { label: '轨迹速度', unit: 't/s', min: 0, max: 100, step: 0.5, digits: 1, group: 'traj' },
    trajectory_accel_turns_s2: { label: '轨迹加速度', unit: 't/s²', min: 0, max: 500, step: 1, digits: 1, group: 'traj' },
    position_integral_limit_nm: { label: '积分上限', unit: 'N·m', min: 0, max: 10, step: 0.05, digits: 2, group: 'traj' },
    torque_limit_nm: { label: '力矩上限', unit: 'N·m', min: 0.05, max: 10, step: 0.05, digits: 2, group: 'lim' },
    velocity_limit_turns_s: { label: '速度上限', unit: 't/s', min: 1, max: 100, step: 0.5, digits: 1, group: 'lim' },
    torque_constant_nm_per_a: { label: '力矩常数 Kt', unit: 'N·m/A', min: 0.01, max: 5.0, step: 0.01, digits: 2, group: 'lim' },
  });

  const SAMPLE_PERIOD_MS = 200;
  const MAX_HISTORY_SAMPLES = 150;
  const HEARTBEAT_INTERVAL_MS = 75;
  const WATCHDOG_TIMEOUT_MS = 500;
  const STOP_RAMP_RATE_AS = 1.0;
  const STEP_PERIODS = [1.0, 2.0, 4.0];

  function getActiveKt() {
    return Math.max(0.01, uiState.outerApplied.torque_constant_nm_per_a || 0.12);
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

  const formatSigned = (val, digits = 2) => {
    const n = Number(val) || 0;
    const absText = Math.abs(n).toFixed(digits);
    return n > 0.0005 ? `+${absText}` : n < -0.0005 ? `-${absText}` : '0.' + '0'.repeat(digits);
  };

  function cellFillPercent(val, min, max) {
    if (max <= min) return 0;
    return clamp(((val - min) / (max - min)) * 100, 0, 100);
  }

  function createEmptyHistory(iqRef = 0.5, speedRef = null, posRef = null, encoderValid = true) {
    const arr = [];
    for (let i = 0; i < MAX_HISTORY_SAMPLES; i += 1) {
      arr.push({
        iq: 0,
        ref: iqRef,
        speedRps: encoderValid ? 0 : null,
        speedRef: encoderValid ? speedRef : null,
        posTurns: encoderValid ? 0 : null,
        posRef: encoderValid ? posRef : null,
      });
    }
    return arr;
  }

  const uiState = {
    scenarioId: 'verified',
    mode: 'current', // 'open' | 'current' | 'outer'
    outerCmd: 'pos', // 'pos' | 'vel'
    excitation: 'const', // 'const' | 'step'
    stepPeriodSec: 2.0,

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
    stopTimer: null,
  };

  // ── 外部上下文与阻断判定 ───────────────────────────────────────────────────

  function getHostContext() {
    const deviceState =
      window.DailyGuide && typeof window.DailyGuide.deviceState === 'function'
        ? window.DailyGuide.deviceState()
        : { initialChecks: 'passed', linkFailed: false, unknown: false };
    const linkMode =
      window.guideUI && typeof window.guideUI.linkMode === 'function'
        ? window.guideUI.linkMode()
        : 'demo';
    const dailyBusy =
      window.DailyGuide && typeof window.DailyGuide.running === 'function'
        ? window.DailyGuide.running()
        : false;
    const isUnknown =
      (window.guideUI && typeof window.guideUI.isUnknown === 'function' && window.guideUI.isUnknown()) ||
      Boolean(deviceState.unknown);
    const swapBlockers =
      window.GuideTask && typeof window.GuideTask.configurationBlockers === 'function'
        ? window.GuideTask.configurationBlockers('current')
        : [];
    const hasSwapBlocker = Array.isArray(swapBlockers) && swapBlockers.length > 0;
    const needsCalibration = deviceState.initialChecks !== 'passed' || hasSwapBlocker;

    return {
      linkMode,
      linkDown: Boolean(deviceState.linkFailed) || uiState.simFlags.linkLost,
      unknown: isUnknown,
      dailyBusy,
      needsCalibration,
      hasSwapBlocker,
      encoderValid: !uiState.simFlags.encoderInvalid,
    };
  }

  function isLocked() {
    return getHostContext().linkDown;
  }

  function isBusyPhase() {
    return uiState.phase === 'running' || uiState.phase === 'stopping';
  }

  function isBenchDirty() {
    return Object.keys(BENCH_META).some(
      (k) => Math.abs(uiState.benchDraft[k] - uiState.benchApplied[k]) > 1e-4,
    );
  }

  function isInnerDirty() {
    const innerChanged = Object.keys(DEFAULT_INNER).some(
      (k) => Math.abs(uiState.innerDraft[k] - uiState.innerApplied[k]) > 1e-4,
    );
    const curLimChanged =
      Math.abs(uiState.benchDraft.current_limit_a - uiState.benchApplied.current_limit_a) > 1e-4;
    return innerChanged || curLimChanged;
  }

  function isOuterDirty() {
    return Object.keys(OUTER_META).some(
      (k) => Math.abs(uiState.outerDraft[k] - uiState.outerApplied[k]) > 1e-4,
    );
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
    if (uiState.phase === 'fault') {
      return {
        tone: 'danger',
        title: '故障锁存',
        detail: uiState.faultReason || '排查异常后清除故障',
        action: { id: 'clear-fault', label: '清除故障' },
      };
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
    if (ctx.linkDown || ctx.unknown || ctx.dailyBusy || uiState.simFlags.remoteActive) return false;
    if (!uiState.confirmed) return false;
    if (uiState.mode !== 'open' && (ctx.needsCalibration || !ctx.encoderValid)) return false;
    return true;
  }

  // ── 单位换算 ───────────────────────────────────────────────────────────────

  function getActivePolePairs() {
    return clamp(Math.round(uiState.benchDraft.pole_pairs || DEFAULT_BENCH.pole_pairs), 1, 30);
  }

  function getSpeedBounds(unit, allowHz) {
    const pp = getActivePolePairs();
    if (unit === 'rpm') return { min: 30, max: 3000, step: 30, label: 'RPM' };
    if (allowHz && unit === 'hz') return { min: 1, max: 50 * pp, step: 1, label: 'Hz' };
    return { min: 0.5, max: 50.0, step: 0.5, label: 'r/s' };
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

  function formatSpeedValue(rps, unit) {
    const v = rpsToDisplayUnit(rps, unit);
    if (unit === 'rpm') return Math.round(v).toString();
    if (unit === 'hz') return v.toFixed(1).replace(/\.0$/, '');
    return v.toFixed(1);
  }

  function buildOlEquivText() {
    const signedRps = uiState.olDir * uiState.olSpeedRps;
    const pp = getActivePolePairs();
    const rpm = Math.round(signedRps * 60);
    const hz = (signedRps * pp).toFixed(1);
    return `= ${formatSigned(signedRps, 1)} r/s · ${rpm > 0 ? `+${rpm}` : rpm} RPM · ${formatSigned(Number(hz), 1)} Hz (${pp} 对极)`;
  }

  function getIdleTargets() {
    if (uiState.mode === 'open') {
      return {
        iqRef: uiState.olDir * uiState.olVoltageV,
        speedRef: uiState.olDir * uiState.olSpeedRps,
        posRef: null,
      };
    }
    if (uiState.mode === 'outer') {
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

  function pushSample(iq, ref, speedRps, speedRef, posTurns = null, posRef = null) {
    uiState.history.push({ iq, ref, speedRps, speedRef, posTurns, posRef });
    if (uiState.history.length > MAX_HISTORY_SAMPLES) {
      uiState.history.shift();
    }
  }

  function syncIdleRefPreview() {
    if (uiState.phase !== 'idle' || uiState.simFlags.remoteActive) return;
    const ctx = getHostContext();
    const targets = getIdleTargets();
    uiState.currentIqRef = targets.iqRef;
    if (!uiState.hasRunTrace) {
      uiState.history = createEmptyHistory(targets.iqRef, targets.speedRef, targets.posRef, ctx.encoderValid);
      return;
    }
    if (uiState.history.length > 0) {
      const last = uiState.history[uiState.history.length - 1];
      last.ref = targets.iqRef;
      last.speedRef = ctx.encoderValid ? targets.speedRef : null;
      last.posRef = ctx.encoderValid ? targets.posRef : null;
    }
  }

  function recordTelemetrySample() {
    const ctx = getHostContext();
    const runningMode = uiState.activeMode || uiState.mode;
    const targets = getIdleTargets();

    if (uiState.phase === 'idle' || uiState.phase === 'fault') {
      if (uiState.simFlags.remoteActive && uiState.phase !== 'fault') {
        const ripple = Math.sin(Date.now() / 320) * 0.03;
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

    const dtSec = SAMPLE_PERIOD_MS / 1000;
    const curLimit = uiState.benchApplied.current_limit_a;

    if (uiState.phase === 'running') {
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
      } else {
        const o = uiState.outerApplied;
        const kt = getActiveKt();
        const subSteps = 4;
        const subDt = dtSec / subSteps;
        const maxSpd = Math.max(1, o.velocity_limit_turns_s);
        const iMax = Math.max(0, o.position_integral_limit_nm);
        const isVelCmd = uiState.outerCmd === 'vel';
        const trajOn = o.trajectory_velocity_turns_s > 0 && o.trajectory_accel_turns_s2 > 0;

        if (!isVelCmd && uiState.excitation === 'step') {
          uiState.simPosGoalTurns = stepSign > 0 ? uiState.posMoveTurns : 0;
        }

        const reqVel = isVelCmd ? clamp(stepSign * uiState.velDir * uiState.velSpeedRps, -maxSpd, maxSpd) : 0;
        let clampedIqRef = 0;
        let lastTorque = 0;
        let saturated = isVelCmd && Math.abs(uiState.velSpeedRps) > maxSpd + 1e-4;

        for (let step = 0; step < subSteps; step += 1) {
          if (isVelCmd) {
            if (trajOn) {
              const prevV = uiState.simRefVelRps;
              const vLim = o.trajectory_velocity_turns_s;
              const clampedReq = clamp(reqVel, -vLim, vLim);
              const maxDv = o.trajectory_accel_turns_s2 * subDt;
              const dv = clampedReq - prevV;
              const nextV = Math.abs(dv) <= maxDv ? clampedReq : prevV + Math.sign(dv) * maxDv;
              uiState.simRefVelRps = nextV;
              uiState.simRefPosTurns += 0.5 * (prevV + nextV) * subDt;
            } else {
              uiState.simRefVelRps = reqVel;
              uiState.simRefPosTurns += reqVel * subDt;
            }
            uiState.simPosGoalTurns = uiState.simRefPosTurns;
          } else {
            const remaining = uiState.simPosGoalTurns - uiState.simRefPosTurns;
            if (trajOn) {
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
          const velErr = uiState.currentSpeedRps - uiState.simRefVelRps;
          const pdNm = o.position_kp * posErr + o.position_kd * velErr;
          const nextInt = clamp(uiState.simIntegralNm + posErr * o.position_ki * subDt, -iMax, iMax);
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
          ctx.encoderValid ? uiState.simRefVelRps : null,
          ctx.encoderValid ? uiState.simPosTurns : null,
          ctx.encoderValid ? uiState.simRefPosTurns : null,
        );
      }

      if (uiState.durationMode === 'timed' && uiState.elapsedSec >= uiState.durationSec) {
        beginRampStop('定时时间到');
      }
      return;
    }

    if (uiState.phase === 'stopping') {
      const stepDown = STOP_RAMP_RATE_AS * dtSec;
      uiState.currentIqRef = 0;
      if (Math.abs(uiState.currentIq) <= stepDown) {
        uiState.currentIq = 0;
      } else {
        uiState.currentIq -= Math.sign(uiState.currentIq) * stepDown;
      }
      uiState.currentVq *= 0.65;
      uiState.currentTorqueNm = Math.abs(uiState.currentIq) * getActiveKt();
      uiState.currentSpeedRps *= 0.78;
      if (Math.abs(uiState.currentSpeedRps) < 0.05) uiState.currentSpeedRps = 0;
      uiState.simPosTurns += uiState.currentSpeedRps * dtSec;
      pushSample(
        uiState.currentIq,
        0,
        ctx.encoderValid ? uiState.currentSpeedRps : null,
        ctx.encoderValid ? 0 : null,
        ctx.encoderValid ? uiState.simPosTurns : null,
        ctx.encoderValid && runningMode === 'outer' ? uiState.simRefPosTurns : null,
      );
    }
  }

  function ensureTickerRunning() {
    if (uiState.tickTimer) return;
    uiState.tickTimer = setInterval(() => {
      recordTelemetrySample();
      if (document.querySelector('.spin-workspace')) {
        patchLiveDom();
      }
    }, SAMPLE_PERIOD_MS);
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
    uiState.hasRunTrace = true;
    uiState.activeMode = uiState.mode;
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
      uiState.mode === 'outer' && uiState.outerCmd === 'pos' ? uiState.posMoveTurns : 0;

    let targetDesc = '';
    if (uiState.mode === 'current') {
      targetDesc = `电流 Iq ${formatSigned(uiState.iqTarget, 2)} A`;
      uiState.currentIqRef = 0;
    } else if (uiState.mode === 'open') {
      targetDesc = `开环 ${(uiState.olDir * uiState.olVoltageV).toFixed(1)} V @ ${formatSpeedValue(uiState.olSpeedRps, uiState.olUnit)} ${getSpeedBounds(uiState.olUnit, true).label}`;
    } else if (uiState.outerCmd === 'vel') {
      targetDesc = `外环定速 ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} r/s`;
    } else {
      targetDesc = `外环位移 ${formatSigned(uiState.posMoveTurns, 2)} 圈`;
    }

    const exciteLabel = uiState.excitation === 'step' ? `，往复 ${uiState.stepPeriodSec} s` : '';
    logEvent(
      '开始试转',
      `${targetDesc}${exciteLabel}，${uiState.durationMode === 'timed' ? `${uiState.durationSec.toFixed(1)} s 定时` : '连续运行（75 ms 心跳）'}`,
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
    if (ctx.linkDown) return;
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

  function applyBenchRam(closeDialog) {
    if (isBusyPhase() || uiState.simFlags.remoteActive || !isBenchDirty()) return;
    if (uiState.benchDraft.trip_current_a < uiState.benchDraft.current_limit_a) {
      uiState.benchDraft.trip_current_a = uiState.benchDraft.current_limit_a;
    }
    uiState.benchApplied = { ...uiState.benchDraft };
    uiState.iqTarget = clamp(uiState.iqTarget, -uiState.benchApplied.current_limit_a, uiState.benchApplied.current_limit_a);
    uiState.busVoltageRead = uiState.benchApplied.bus_voltage_v;
    logEvent(
      '写入台架参数',
      `母线 ${uiState.benchApplied.bus_voltage_v.toFixed(1)} V · 限流 ${uiState.benchApplied.current_limit_a.toFixed(1)} A · 跳闸 ${uiState.benchApplied.trip_current_a.toFixed(1)} A · ${uiState.benchApplied.pole_pairs} 对极`,
      'ok',
    );
    if (closeDialog) {
      const dlg = document.getElementById('spin-bench-dialog');
      if (dlg && dlg.open) dlg.close();
    }
    if (typeof window.render === 'function') window.render();
  }

  function applyInnerRam() {
    if (isBusyPhase() || uiState.simFlags.remoteActive || !isInnerDirty()) return;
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
      `带宽 ${uiState.innerApplied.current_bandwidth_hz} Hz · 斜率 ${uiState.innerApplied.iq_slew_a_s} A/s · 限流 ${uiState.benchApplied.current_limit_a.toFixed(1)} A${ffTags.length ? ` · 前馈(${ffTags.join('/')})` : ''}`,
      'ok',
    );
    if (typeof window.render === 'function') window.render();
  }

  function applyOuterRam() {
    const ctx = getHostContext();
    if (isBusyPhase() || ctx.linkDown || uiState.simFlags.remoteActive || !isOuterDirty()) return;
    uiState.outerApplied = { ...uiState.outerDraft };
    const o = uiState.outerApplied;
    const summary = `Kp=${o.position_kp.toFixed(2)}, Ki=${o.position_ki.toFixed(2)}, Kd=${o.position_kd.toFixed(3)}, trajV=${o.trajectory_velocity_turns_s.toFixed(1)}, trajA=${o.trajectory_accel_turns_s2.toFixed(1)}, Kt=${o.torque_constant_nm_per_a.toFixed(2)}`;
    logEvent('写入外环参数', summary, 'ok');
    if (typeof window.render === 'function') window.render();
  }

  // ── SVG 三轨同步示波器计算（电流 + 转速 + 位置同时绘制） ──────────────────

  function buildAreaPolygon(pts, baselineY) {
    if (pts.length < 2) return '';
    const firstX = pts[0].split(',')[0];
    const lastX = pts[pts.length - 1].split(',')[0];
    return `${firstX},${baselineY.toFixed(1)} ${pts.join(' ')} ${lastX},${baselineY.toFixed(1)}`;
  }

  function computeChartGeometry() {
    const activeMode = uiState.activeMode || uiState.mode;
    const isOpenView = activeMode === 'open';
    const limit = Math.max(0.5, uiState.benchApplied.current_limit_a, Math.abs(uiState.iqTarget) * 1.15);
    let iqMax = isOpenView ? Math.max(limit, uiState.olVoltageV * 1.15, 2.0) : Math.max(limit, 1.5);
    let spdMax =
      activeMode === 'open'
        ? Math.max(uiState.olSpeedRps * 1.25, 10)
        : activeMode === 'outer' && uiState.outerCmd === 'vel'
          ? Math.max(uiState.velSpeedRps * 1.25, 10)
          : 15;

    let minPos = 0;
    let maxPos = 0;
    if (activeMode === 'outer' && uiState.outerCmd === 'pos') {
      minPos = Math.min(0, uiState.posMoveTurns, uiState.simPosGoalTurns);
      maxPos = Math.max(0, uiState.posMoveTurns, uiState.simPosGoalTurns);
    }

    for (let i = 0; i < uiState.history.length; i += 1) {
      const it = uiState.history[i];
      if (Math.abs(it.iq) * 1.15 > iqMax) iqMax = Math.abs(it.iq) * 1.15;
      if (Math.abs(it.ref) * 1.1 > iqMax) iqMax = Math.abs(it.ref) * 1.1;
      if (it.speedRps !== null && Math.abs(it.speedRps) * 1.15 > spdMax) {
        spdMax = Math.abs(it.speedRps) * 1.15;
      }
      if (it.speedRef !== null && Math.abs(it.speedRef) * 1.15 > spdMax) {
        spdMax = Math.abs(it.speedRef) * 1.15;
      }
      if (it.posTurns !== null) {
        if (it.posTurns < minPos) minPos = it.posTurns;
        if (it.posTurns > maxPos) maxPos = it.posTurns;
      }
      if (it.posRef !== null) {
        if (it.posRef < minPos) minPos = it.posRef;
        if (it.posRef > maxPos) maxPos = it.posRef;
      }
    }

    const iqRounded = Math.ceil(iqMax * 2) / 2;
    const spdRounded = Math.ceil(spdMax / 5) * 5;

    let posLo = -1.0;
    let posHi = 1.0;
    if (Math.abs(minPos) > 0.05 || Math.abs(maxPos) > 0.05) {
      const span = Math.max(0.5, maxPos - minPos);
      const rawLo = minPos - 0.15 * span;
      const rawHi = maxPos + 0.15 * span;
      const rawSpan = Math.max(0.5, rawHi - rawLo);
      const step = rawSpan <= 2.5 ? 0.5 : rawSpan <= 10 ? 1 : rawSpan <= 30 ? 5 : 10;
      posLo = Math.floor(rawLo / step) * step;
      posHi = Math.ceil(rawHi / step) * step;
      if (posHi - posLo < step) posHi = posLo + step;
    }
    const posMid = (posLo + posHi) / 2;

    const w = 600;
    const h = 84;
    const padY = 6;
    const midY = h / 2;
    const spanY = midY - padY;

    const toYIq = (v) => clamp(midY - (v / iqRounded) * spanY, padY, h - padY);
    const toYSpd = (v) => clamp(midY - (v / spdRounded) * spanY, padY, h - padY);
    const toYPos = (v) => clamp(h - padY - ((v - posLo) / Math.max(0.1, posHi - posLo)) * (h - 2 * padY), padY, h - padY);

    const iqPts = [];
    const refPts = [];
    const spdPts = [];
    const spdRefPts = [];
    const posPts = [];
    const posRefPts = [];
    const n = uiState.history.length;

    for (let i = 0; i < n; i += 1) {
      const x = ((i / Math.max(1, n - 1)) * w).toFixed(1);
      const item = uiState.history[i];
      iqPts.push(`${x},${toYIq(item.iq).toFixed(1)}`);
      refPts.push(`${x},${toYIq(item.ref).toFixed(1)}`);
      if (item.speedRps !== null) spdPts.push(`${x},${toYSpd(item.speedRps).toFixed(1)}`);
      if (item.speedRef !== null) spdRefPts.push(`${x},${toYSpd(item.speedRef).toFixed(1)}`);
      if (item.posTurns !== null) posPts.push(`${x},${toYPos(item.posTurns).toFixed(1)}`);
      if (item.posRef !== null) posRefPts.push(`${x},${toYPos(item.posRef).toFixed(1)}`);
    }

    const posZeroY = clamp(toYPos(0), padY, h - padY);

    return {
      isOpenView,
      iqMax: iqRounded,
      spdMax: spdRounded,
      posLo,
      posMid,
      posHi,
      posZeroY,
      iqPoints: iqPts.join(' '),
      iqArea: buildAreaPolygon(iqPts, midY),
      refPoints: refPts.join(' '),
      spdPoints: spdPts.join(' '),
      spdArea: buildAreaPolygon(spdPts, midY),
      spdRefPoints: spdRefPts.join(' '),
      posPoints: posPts.join(' '),
      posArea: buildAreaPolygon(posPts, posZeroY),
      posRefPoints: posRefPts.join(' '),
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
    const runningMode = uiState.activeMode || uiState.mode;
    const kpiIq = ctx.linkDown ? '--' : `${formatSigned(uiState.currentIq, 2)} A`;
    let kpiIqSub = '';
    if (runningMode === 'open') {
      kpiIqSub = `目标 ${formatSigned(uiState.olDir * uiState.olVoltageV, 1)} V · Vq ${formatSigned(uiState.currentVq, 2)} V`;
    } else if (runningMode === 'current') {
      kpiIqSub = `目标 ${formatSigned(uiState.iqTarget, 2)} A · 限流 ±${uiState.benchApplied.current_limit_a.toFixed(1)} A`;
    } else {
      kpiIqSub = `外环输出 ${formatSigned(uiState.currentIqRef, 2)} A · Tlim ${uiState.outerApplied.torque_limit_nm.toFixed(2)} N·m`;
    }

    let kpiSpeed = '--';
    let kpiSpeedSub = '待机';
    let kpiPos = '--';
    let kpiPosSub = '待机';
    if (!ctx.linkDown) {
      if (!ctx.encoderValid) {
        kpiSpeed = '无编码器';
        kpiSpeedSub = uiState.phase === 'running' ? '开环无转速反馈' : '无反馈';
        kpiPos = '无编码器';
        kpiPosSub = '无反馈';
      } else {
        kpiSpeed = `${formatSigned(uiState.currentSpeedRps, 1)} r/s`;
        kpiSpeedSub = `${Math.round(uiState.currentSpeedRps * 60)} RPM`;
        kpiPos = `${formatSigned(uiState.simPosTurns, 2)} 圈`;
        if (runningMode === 'outer' && uiState.outerCmd === 'pos') {
          const goalShown = uiState.phase === 'running' ? uiState.simPosGoalTurns : uiState.posMoveTurns;
          kpiPosSub = `目标 ${formatSigned(goalShown, 2)} 圈`;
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

    let kpiBridgeSub = `${uiState.durationSec.toFixed(1)} s ${uiState.durationMode === 'timed' ? '定时' : '连续'}`;
    if (uiState.phase === 'running') {
      kpiBridgeSub =
        uiState.durationMode === 'timed'
          ? `${uiState.elapsedSec.toFixed(1)} / ${uiState.durationSec.toFixed(1)} s`
          : `${uiState.elapsedSec.toFixed(1)} s · 心跳 ${uiState.heartbeatCount}`;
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
    const iqMeterVal = `${absIq.toFixed(2)} / ${lim.toFixed(1)} A`;

    let auxLabel = '调制深度';
    let auxPct = 0;
    let auxVal = '0% · 0.0 V';
    let auxCls = 'is-aux';
    if (runningMode === 'outer') {
      auxLabel = '力矩占比';
      const tMax = Math.max(0.05, uiState.outerApplied.torque_limit_nm);
      auxPct = clamp((uiState.currentTorqueNm / tMax) * 100, 0, 100);
      auxVal = `${uiState.currentTorqueNm.toFixed(2)} / ${tMax.toFixed(2)} N·m`;
      if (auxPct >= 90) auxCls = 'is-warn';
    } else {
      const bus = Math.max(6, uiState.busVoltageRead);
      const absVq = Math.abs(uiState.currentVq);
      auxPct = clamp((absVq / bus) * 100, 0, 100);
      auxVal = `${Math.round(auxPct)}% · ${absVq.toFixed(1)} V`;
      if (auxPct >= 85) auxCls = 'is-warn';
    }

    const progressPct =
      uiState.phase === 'running' && uiState.durationMode === 'timed'
        ? clamp((uiState.elapsedSec / Math.max(0.5, uiState.durationSec)) * 100, 0, 100)
        : 0;

    const progressLeft =
      uiState.phase === 'running'
        ? uiState.durationMode === 'timed'
          ? `运行中 · ${Math.round(progressPct)}%`
          : `运行中 · 心跳间隔 ${uiState.lastHeartbeatAgoMs} ms`
        : uiState.phase === 'stopping'
          ? '降流停机中'
          : uiState.durationMode === 'timed'
            ? `待机 · 定时 ${uiState.durationSec.toFixed(1)} s`
            : '待机 · 连续模式';

    const progressRight =
      uiState.phase === 'running' && uiState.durationMode === 'timed'
        ? `剩余 ${Math.max(0, uiState.durationSec - uiState.elapsedSec).toFixed(1)} s`
        : `${uiState.benchApplied.current_limit_a.toFixed(1)} A 限流 / ${uiState.benchApplied.trip_current_a.toFixed(1)} A 跳闸`;

    const modeTag =
      runningMode === 'open'
        ? 'OPEN_LOOP'
        : runningMode === 'current'
          ? 'SPIN_IQ'
          : uiState.outerCmd === 'vel'
            ? 'OUTER_VEL'
            : 'OUTER_POS';

    const axisText =
      ctx.linkDown
        ? 'OFFLINE'
        : uiState.phase === 'fault'
          ? 'FAULT'
          : uiState.phase === 'uncertain'
            ? 'UNKNOWN'
            : uiState.phase === 'stopping'
              ? 'STOPPING'
              : uiState.phase === 'running'
                ? `${modeTag} · armed`
                : uiState.simFlags.remoteActive
                  ? 'REMOTE'
                  : 'IDLE';

    const busIdText = ctx.linkDown
      ? '--'
      : `${uiState.busVoltageRead.toFixed(1)} V · Id ${formatSigned(uiState.currentId, 2)} A`;

    const faultLimitText =
      uiState.phase === 'fault' ? '故障锁存' : uiState.limitActive ? '限流中' : '正常';

    const linkTextMap = { can: 'CAN', serial: '串口', demo: '演示' };
    const linkEncText = `${linkTextMap[ctx.linkMode] || 'CAN'} · ${ctx.encoderValid ? '编码有效' : '无编码'}`;

    const benchSuffix = isBenchDirty() ? '（待写入）' : '';
    const benchSummary =
      uiState.mode === 'current'
        ? `台架 ${uiState.benchApplied.bus_voltage_v.toFixed(1)} V · 跳闸 ${uiState.benchApplied.trip_current_a.toFixed(1)} A · ${uiState.benchApplied.pole_pairs} 对极${benchSuffix}`
        : `台架 ${uiState.benchApplied.bus_voltage_v.toFixed(1)} V · 限流 ${uiState.benchApplied.current_limit_a.toFixed(1)} A · 跳闸 ${uiState.benchApplied.trip_current_a.toFixed(1)} A · ${uiState.benchApplied.pole_pairs} 对极${benchSuffix}`;

    const trackIqVal = ctx.linkDown
      ? '--'
      : runningMode === 'open'
        ? `${formatSigned(uiState.currentIq, 2)} A · Vq ${formatSigned(uiState.currentVq, 1)} V`
        : `${formatSigned(uiState.currentIq, 2)} A`;
    const trackSpdVal = ctx.linkDown ? '--' : ctx.encoderValid ? `${formatSigned(uiState.currentSpeedRps, 1)} r/s` : '无反馈';
    const trackPosVal = ctx.linkDown ? '--' : ctx.encoderValid ? `${formatSigned(uiState.simPosTurns, 2)} 圈` : '无反馈';

    return {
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
      trackIqVal,
      trackSpdVal,
      trackPosVal,
    };
  }

  function getParamsBadgeInfo() {
    if (uiState.mode === 'open') {
      const dirty = isBenchDirty();
      return { text: dirty ? '待写入' : '已同步', cls: dirty ? 'is-dirty' : '' };
    }
    if (uiState.mode === 'current') {
      const dirty = isInnerDirty();
      return { text: dirty ? '待写入' : '已同步', cls: dirty ? 'is-dirty' : '' };
    }
    const dirty = isOuterDirty();
    return { text: dirty ? '待写入' : '已同步', cls: dirty ? 'is-dirty' : '' };
  }

  function patchCellProportionBars() {
    const bars = document.querySelectorAll('[data-spin-bar]');
    for (let i = 0; i < bars.length; i += 1) {
      const [scope, key] = (bars[i].getAttribute('data-spin-bar') || '').split(':');
      if (scope === 'outer' && OUTER_META[key]) {
        bars[i].style.width = `${cellFillPercent(uiState.outerDraft[key], OUTER_META[key].min, OUTER_META[key].max).toFixed(1)}%`;
      } else if (scope === 'inner' && INNER_NUM_META[key]) {
        bars[i].style.width = `${cellFillPercent(uiState.innerDraft[key], INNER_NUM_META[key].min, INNER_NUM_META[key].max).toFixed(1)}%`;
      } else if (scope === 'ram' && BENCH_META[key]) {
        bars[i].style.width = `${cellFillPercent(uiState.benchDraft[key], BENCH_META[key].min, BENCH_META[key].max).toFixed(1)}%`;
      }
    }
  }

  function patchLiveDom() {
    const ctx = getHostContext();
    const snap = buildStatusSnapshot();
    const geom = computeChartGeometry();

    setLiveText('kpiIq', snap.kpiIq);
    setLiveText('kpiIqSub', snap.kpiIqSub);
    setLiveText('kpiSpeed', snap.kpiSpeed);
    setLiveText('kpiSpeedSub', snap.kpiSpeedSub);
    setLiveText('kpiPos', snap.kpiPos);
    setLiveText('kpiPosSub', snap.kpiPosSub);
    setLiveText('kpiBridge', snap.kpiBridge);
    setLiveText('kpiBridgeSub', snap.kpiBridgeSub);
    setLiveText('trackIqVal', snap.trackIqVal);
    setLiveText('trackSpdVal', snap.trackSpdVal);
    setLiveText('trackPosVal', snap.trackPosVal);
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
      `= ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} r/s · ${uiState.velDir * Math.round(uiState.velSpeedRps * 60)} RPM`,
    );

    const bridgeNode = document.querySelector('[data-spin-live="kpiBridge"]');
    if (bridgeNode) {
      bridgeNode.className = `spin-metric-val ${snap.kpiBridgeTone}`.trim();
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
    if (applyParamsBtn) {
      if (uiState.mode === 'outer') {
        applyParamsBtn.disabled =
          isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown || !isOuterDirty();
      } else if (uiState.mode === 'current') {
        applyParamsBtn.disabled = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown || !isInnerDirty();
      } else {
        applyParamsBtn.disabled = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown || !isBenchDirty();
      }
    }

    const benchDirty = isBenchDirty();
    const dlgBadge = document.querySelector('[data-spin-live="ramStatus"]');
    if (dlgBadge) {
      dlgBadge.className = `spin-sync-tag ${benchDirty ? 'is-dirty' : ''}`.trim();
      dlgBadge.innerHTML = `<i></i><span>${benchDirty ? '待写入' : '已同步'}</span>`;
    }
    const applyRamBtn = document.querySelector('[data-spin-action="apply-ram"]');
    if (applyRamBtn) {
      applyRamBtn.disabled = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown || !benchDirty;
    }

    patchCellProportionBars();

    const bar = document.querySelector('[data-spin-live="progressBar"]');
    if (bar) {
      if (uiState.phase === 'running' && uiState.durationMode === 'continuous') {
        bar.className = 'spin-progress-fill is-continuous';
        bar.style.width = '100%';
      } else {
        bar.className = 'spin-progress-fill';
        bar.style.width = `${snap.progressPct.toFixed(1)}%`;
      }
    }

    const iqUnit = geom.isOpenView ? 'A/V' : 'A';
    setLiveText('axisIqTop', `+${geom.iqMax.toFixed(1)} ${iqUnit}`);
    setLiveText('axisIqMid', '0');
    setLiveText('axisIqBot', `-${geom.iqMax.toFixed(1)}`);
    setLiveText('axisSpdTop', `+${geom.spdMax} r/s`);
    setLiveText('axisSpdMid', '0');
    setLiveText('axisSpdBot', `-${geom.spdMax}`);
    setLiveText('axisPosTop', `${geom.posHi.toFixed(1)} 圈`);
    setLiveText('axisPosMid', `${geom.posMid.toFixed(1)}`);
    setLiveText('axisPosBot', `${geom.posLo.toFixed(1)}`);

    const iqLine = document.querySelector('[data-spin-svg="iq"]');
    const iqArea = document.querySelector('[data-spin-svg="iqArea"]');
    const refLine = document.querySelector('[data-spin-svg="ref"]');
    const spdLine = document.querySelector('[data-spin-svg="speed"]');
    const spdArea = document.querySelector('[data-spin-svg="speedArea"]');
    const spdRefLine = document.querySelector('[data-spin-svg="speedRef"]');
    const posLine = document.querySelector('[data-spin-svg="pos"]');
    const posArea = document.querySelector('[data-spin-svg="posArea"]');
    const posRefLine = document.querySelector('[data-spin-svg="posRef"]');
    const posZero = document.querySelector('[data-spin-svg="posZero"]');

    if (iqLine) iqLine.setAttribute('points', geom.iqPoints);
    if (iqArea) iqArea.setAttribute('points', geom.iqArea);
    if (refLine) {
      refLine.setAttribute('points', geom.refPoints);
      refLine.setAttribute('class', `spin-line-ref ${geom.isOpenView ? 'is-open' : ''}`.trim());
    }
    if (spdLine) spdLine.setAttribute('points', geom.spdPoints);
    if (spdArea) spdArea.setAttribute('points', geom.spdArea);
    if (spdRefLine) spdRefLine.setAttribute('points', geom.spdRefPoints);
    if (posLine) posLine.setAttribute('points', geom.posPoints);
    if (posArea) posArea.setAttribute('points', geom.posArea);
    if (posRefLine) posRefLine.setAttribute('points', geom.posRefPoints);
    if (posZero) {
      posZero.setAttribute('y1', geom.posZeroY.toFixed(1));
      posZero.setAttribute('y2', geom.posZeroY.toFixed(1));
    }

    const startBtn = document.querySelector('[data-spin-action="start"]');
    if (startBtn) {
      startBtn.disabled = !canStartSpin();
    }
  }

  // ── HTML 渲染片段 ──────────────────────────────────────────────────────────

  function renderModeBar() {
    const busy = isBusyPhase();
    const tagMap = {
      open: { cls: 'is-open', text: '电压矢量' },
      current: { cls: '', text: '电流内环' },
      outer: { cls: 'is-outer', text: '位置外环' },
    };
    const tag = tagMap[uiState.mode] || tagMap.current;
    return `
      <div class="spin-mode-bar">
        <div class="segmented" role="tablist" aria-label="试转层级">
          <button type="button" class="${uiState.mode === 'open' ? 'active' : ''}" data-spin-mode="open" ${busy ? 'disabled' : ''}>开环</button>
          <button type="button" class="${uiState.mode === 'current' ? 'active' : ''}" data-spin-mode="current" ${busy ? 'disabled' : ''}>电流</button>
          <button type="button" class="${uiState.mode === 'outer' ? 'active' : ''}" data-spin-mode="outer" ${busy ? 'disabled' : ''}>外环</button>
        </div>
        <span class="spin-mode-tag ${tag.cls}"><i></i><span>${esc(tag.text)}</span></span>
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

  function renderDurationBar() {
    const busy = isBusyPhase() || uiState.simFlags.remoteActive;
    const stepOn = uiState.excitation === 'step';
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
              ? `<input type="number" class="spin-mini-input" data-spin-input="durationSec" min="0.5" max="60" step="0.5" value="${uiState.durationSec.toFixed(1)}" aria-label="试转时长" ${busy ? 'disabled' : ''} /><span class="spin-unit">s</span>`
              : `<span class="spin-duration-chip">心跳 ${HEARTBEAT_INTERVAL_MS}ms</span>`
          }
        </div>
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
      </div>
    `;
  }

  function renderHeroBand() {
    const ctx = getHostContext();
    const targetLocked = uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.linkDown;
    let controlsHtml = '';

    if (uiState.mode === 'open') {
      const vMax = clamp(Number((uiState.benchApplied.bus_voltage_v * 0.55).toFixed(1)), 3.0, 12.0);
      const vPresets = [0.8, 1.5, 2.5, 4.0].filter((v) => v <= vMax + 1e-4);
      const vPresetHtml = vPresets
        .map((v) => {
          const active = Math.abs(uiState.olVoltageV - v) < 0.08 ? 'is-active' : '';
          return `<button type="button" class="spin-chip-btn ${active}" data-spin-preset="olVoltage" data-spin-val="${v}" ${targetLocked ? 'disabled' : ''}>${v.toFixed(1)}V</button>`;
        })
        .join('');
      const uMeta = getSpeedBounds(uiState.olUnit, true);
      const dispSpd = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
      const dirLabel = uiState.olDir > 0 ? '正转' : '反转';

      controlsHtml = `
        <div class="spin-row-between">
          <span class="spin-zone-title">电压</span>
          <div class="spin-presets">${vPresetHtml}</div>
          <div class="spin-inline">
            <input type="number" class="spin-hero-input" data-spin-input="olVoltage" min="0.2" max="${vMax.toFixed(1)}" step="0.1" value="${uiState.olVoltageV.toFixed(1)}" aria-label="开环电压幅值" ${targetLocked ? 'disabled' : ''} />
            <span class="spin-unit">V</span>
          </div>
        </div>
        <input type="range" class="spin-slider" data-spin-slider="olVoltage" min="0.2" max="${vMax.toFixed(1)}" step="0.1" value="${clamp(uiState.olVoltageV, 0.2, vMax).toFixed(1)}" aria-label="开环电压滑条" ${targetLocked ? 'disabled' : ''} />
        <div class="spin-row-between">
          <div class="spin-inline">
            <span class="spin-zone-title">速度</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="开环转速单位">
              <button type="button" class="${uiState.olUnit === 'rps' ? 'active' : ''}" data-spin-unit="ol:rps">r/s</button>
              <button type="button" class="${uiState.olUnit === 'rpm' ? 'active' : ''}" data-spin-unit="ol:rpm">RPM</button>
              <button type="button" class="${uiState.olUnit === 'hz' ? 'active' : ''}" data-spin-unit="ol:hz">Hz</button>
            </div>
          </div>
          <div class="spin-inline">
            <button type="button" class="spin-dir-btn" data-spin-action="toggle-ol-dir" ${targetLocked ? 'disabled' : ''}>${esc(dirLabel)}</button>
            <input type="number" class="spin-hero-input" data-spin-input="olSpeed" min="${uMeta.min}" max="${uMeta.max}" step="${uMeta.step}" value="${escAttr(dispSpd)}" aria-label="开环转速" ${targetLocked ? 'disabled' : ''} />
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
      const cmdHeader = `
        <div class="spin-row-between">
          <div class="spin-inline">
            <span class="spin-zone-title">给定</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="外环给定方式">
              <button type="button" class="${uiState.outerCmd === 'pos' ? 'active' : ''}" data-spin-outer-cmd="pos" ${targetLocked ? 'disabled' : ''}>位移</button>
              <button type="button" class="${uiState.outerCmd === 'vel' ? 'active' : ''}" data-spin-outer-cmd="vel" ${targetLocked ? 'disabled' : ''}>定速</button>
            </div>
            ${
              uiState.outerCmd === 'vel'
                ? `<div class="segmented spin-compact-seg" role="group" aria-label="速度单位">
                     <button type="button" class="${uiState.velUnit === 'rps' ? 'active' : ''}" data-spin-unit="vel:rps">r/s</button>
                     <button type="button" class="${uiState.velUnit === 'rpm' ? 'active' : ''}" data-spin-unit="vel:rpm">RPM</button>
                   </div>`
                : ''
            }
          </div>
          ${
            uiState.outerCmd === 'vel'
              ? `<div class="spin-inline">
                   <button type="button" class="spin-dir-btn" data-spin-action="toggle-vel-dir" ${targetLocked ? 'disabled' : ''}>${uiState.velDir > 0 ? '正转' : '反转'}</button>
                   <input type="number" class="spin-hero-input" data-spin-input="velSpeed" min="${getSpeedBounds(uiState.velUnit, false).min}" max="${getSpeedBounds(uiState.velUnit, false).max}" step="${getSpeedBounds(uiState.velUnit, false).step}" value="${escAttr(formatSpeedValue(uiState.velSpeedRps, uiState.velUnit))}" aria-label="目标速度" ${targetLocked ? 'disabled' : ''} />
                   <span class="spin-unit">${esc(getSpeedBounds(uiState.velUnit, false).label)}</span>
                 </div>`
              : `<div class="spin-inline">
                   <input type="number" class="spin-hero-input" data-spin-input="posMove" min="-5.0" max="5.0" step="0.1" value="${uiState.posMoveTurns.toFixed(2)}" aria-label="相对位移圈数" ${targetLocked ? 'disabled' : ''} />
                   <span class="spin-unit">圈</span>
                   ${uiState.phase === 'running' ? '<button type="button" class="spin-step-btn" data-spin-action="send-move">发送</button>' : ''}
                 </div>`
          }
        </div>
      `;

      if (uiState.outerCmd === 'vel') {
        const uMeta = getSpeedBounds(uiState.velUnit, false);
        const dispSpd = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);
        const presets = [2, 5, 10, 20].filter((v) => v <= uiState.outerApplied.velocity_limit_turns_s + 1e-4);
        const presetHtml = presets
          .map((v) => {
            const active = Math.abs(uiState.velSpeedRps - v) < 0.25 ? 'is-active' : '';
            return `<button type="button" class="spin-chip-btn ${active}" data-spin-preset="velSpeed" data-spin-val="${v}" ${targetLocked ? 'disabled' : ''}>${v} r/s</button>`;
          })
          .join('');

        controlsHtml = `
          ${cmdHeader}
          <div class="spin-presets">${presetHtml}</div>
          <div>
            <input type="range" class="spin-slider" data-spin-slider="velSpeed" min="${uMeta.min}" max="${uMeta.max}" step="${uMeta.step}" value="${escAttr(dispSpd)}" aria-label="速度滑条" ${targetLocked ? 'disabled' : ''} />
            <div class="spin-sub-note">
              <span data-spin-live="velEquiv">= ${formatSigned(uiState.velDir * uiState.velSpeedRps, 1)} r/s · ${uiState.velDir * Math.round(uiState.velSpeedRps * 60)} RPM</span>
              <span>上限 ${uiState.outerApplied.velocity_limit_turns_s.toFixed(1)} t/s</span>
            </div>
          </div>
          ${renderDurationBar()}
        `;
      } else {
        const presets = [-2.0, -1.0, -0.5, 0.5, 1.0, 2.0];
        const presetHtml = presets
          .map((v) => {
            const active = Math.abs(uiState.posMoveTurns - v) < 0.04 ? 'is-active' : '';
            return `<button type="button" class="spin-chip-btn ${active}" data-spin-preset="posMove" data-spin-val="${v}" ${targetLocked ? 'disabled' : ''}>${v > 0 ? `+${v}` : v} 圈</button>`;
          })
          .join('');

        controlsHtml = `
          ${cmdHeader}
          <div class="spin-presets">${presetHtml}</div>
          <div>
            <input type="range" class="spin-slider" data-spin-slider="posMove" min="-5.0" max="5.0" step="0.1" value="${clamp(uiState.posMoveTurns, -5.0, 5.0).toFixed(2)}" aria-label="相对位移滑条" ${targetLocked ? 'disabled' : ''} />
            <div class="spin-slider-scale">
              <span>-5.0 圈</span>
              <span>起点 0</span>
              <span>+5.0 圈</span>
            </div>
          </div>
          ${renderDurationBar()}
        `;
      }
    } else {
      const limit = Math.max(0.2, uiState.benchApplied.current_limit_a);
      const presets = [-1.0, -0.5, 0.3, 0.5, 1.0, 1.5].filter((v) => Math.abs(v) <= limit + 1e-4);
      const presetHtml = presets
        .map((v) => {
          const active = Math.abs(uiState.iqTarget - v) < 0.025 ? 'is-active' : '';
          return `<button type="button" class="spin-chip-btn ${active}" data-spin-preset="iq" data-spin-val="${v}" ${targetLocked ? 'disabled' : ''}>${v > 0 ? `+${v.toFixed(1)}` : v.toFixed(1)} A</button>`;
        })
        .join('');

      controlsHtml = `
        <div class="spin-row-between">
          <span class="spin-zone-title">目标电流 Iq</span>
          <div class="spin-inline">
            <input type="number" class="spin-hero-input" data-spin-input="iqTarget" min="${(-limit).toFixed(2)}" max="${limit.toFixed(2)}" step="0.05" value="${uiState.iqTarget.toFixed(2)}" aria-label="目标电流 Iq" ${targetLocked ? 'disabled' : ''} />
            <span class="spin-unit">A</span>
          </div>
        </div>
        <div class="spin-presets">${presetHtml}</div>
        <div>
          <input type="range" class="spin-slider" data-spin-slider="iqTarget" min="${(-limit).toFixed(2)}" max="${limit.toFixed(2)}" step="0.05" value="${clamp(uiState.iqTarget, -limit, limit).toFixed(2)}" aria-label="目标电流滑条" ${targetLocked ? 'disabled' : ''} />
          <div class="spin-slider-scale">
            <span>-${limit.toFixed(1)} A</span>
            <span>0 A</span>
            <span>+${limit.toFixed(1)} A</span>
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

  function renderLedgerCell(scope, key, cfg, valueNum, disabled, rowGroup = '') {
    const val = valueNum.toFixed(cfg.digits);
    const pct = cellFillPercent(valueNum, cfg.min, cfg.max);
    const inputAttr =
      scope === 'ram' ? `data-spin-ram="${key}"` : scope === 'inner' ? `data-spin-inner="${key}"` : `data-spin-outer="${key}"`;
    const rowAttr = rowGroup ? `data-row-group="${rowGroup}"` : '';

    return `
      <div class="spin-cell" ${rowAttr}>
        <div class="spin-cell-head">
          <label for="spin-${scope}-${key}">${esc(cfg.label)}</label>
          <div class="spin-nudge-group">
            <button type="button" class="spin-nudge-btn" data-spin-nudge="${scope}:${key}:-1" aria-label="减小${escAttr(cfg.label)}" ${disabled ? 'disabled' : ''}>−</button>
            <button type="button" class="spin-nudge-btn" data-spin-nudge="${scope}:${key}:1" aria-label="增大${escAttr(cfg.label)}" ${disabled ? 'disabled' : ''}>+</button>
          </div>
        </div>
        <div class="spin-cell-ctrl">
          <input id="spin-${scope}-${key}" type="number" ${inputAttr} min="${cfg.min}" max="${cfg.max}" step="${cfg.step}" value="${val}" ${disabled ? 'disabled' : ''} />
          <small>${esc(cfg.unit)}</small>
        </div>
        <div class="spin-cell-bar"><i data-spin-bar="${scope}:${key}" style="width: ${pct.toFixed(1)}%"></i></div>
      </div>
    `;
  }

  function renderParamsZone() {
    const ctx = getHostContext();
    const pInfo = getParamsBadgeInfo();

    if (uiState.mode === 'open') {
      const busy = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown;
      const dirty = isBenchDirty();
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
      const busy = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown;
      const dirty = isInnerDirty();
      const innerCells = Object.entries(INNER_NUM_META)
        .map(([key, cfg]) => renderLedgerCell('inner', key, cfg, uiState.innerDraft[key], busy))
        .join('');
      const limCell = renderLedgerCell('ram', 'current_limit_a', BENCH_META.current_limit_a, uiState.benchDraft.current_limit_a, busy);
      const benchSummary = `台架 ${uiState.benchApplied.bus_voltage_v.toFixed(1)} V · 跳闸 ${uiState.benchApplied.trip_current_a.toFixed(1)} A · ${uiState.benchApplied.pole_pairs} 对极${isBenchDirty() ? '（待写入）' : ''}`;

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

    const busy = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown;
    const dirty = isOuterDirty();
    const outerCells = Object.entries(OUTER_META)
      .map(([key, meta]) => renderLedgerCell('outer', key, meta, uiState.outerDraft[key], busy, meta.group))
      .join('');
    const benchSummary = `台架 ${uiState.benchApplied.bus_voltage_v.toFixed(1)} V · 限流 ${uiState.benchApplied.current_limit_a.toFixed(1)} A · 跳闸 ${uiState.benchApplied.trip_current_a.toFixed(1)} A · ${uiState.benchApplied.pole_pairs} 对极${isBenchDirty() ? '（待写入）' : ''}`;

    return `
      <div class="spin-params-zone">
        <div class="spin-zone-head">
          <div class="spin-inline">
            <span class="spin-zone-title">位置外环参数</span>
            <span class="spin-sync-tag ${pInfo.cls}" data-spin-live="paramsStatus"><i></i><span>${esc(pInfo.text)}</span></span>
          </div>
          <div class="spin-zone-actions">
            <button type="button" class="quiet" data-spin-action="reset-params" ${busy ? 'disabled' : ''}>重置</button>
            <button type="button" data-spin-action="apply-params" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
          </div>
        </div>
        <div class="spin-ledger">${outerCells}</div>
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
    const estopDisabled = ctx.linkDown;
    const chkDisabled = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown;
    return `
      <div class="spin-dock">
        <label class="spin-confirm" for="spin-confirm-chk">
          <input id="spin-confirm-chk" type="checkbox" data-spin-action="toggle-confirm" ${uiState.confirmed ? 'checked' : ''} ${chkDisabled ? 'disabled' : ''} />
          <span>转轴无卡阻，可随时断电</span>
        </label>
        <div class="spin-actions">
          <div class="spin-actions-main">
            <button type="button" class="primary" data-spin-action="start" ${canStartSpin() ? '' : 'disabled'}>开始试转</button>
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
    const iqUnit = geom.isOpenView ? 'A/V' : 'A';
    const isRunning = uiState.phase === 'running' || uiState.simFlags.remoteActive;
    const isContRun = uiState.phase === 'running' && uiState.durationMode === 'continuous';

    return `
      <div class="spin-pane-scope">
        <div class="spin-readout-bar">
          <div class="spin-metric">
            <div class="spin-metric-label"><i class="spin-metric-dot is-iq"></i><span>电流 Iq</span></div>
            <div class="spin-metric-val" data-spin-live="kpiIq">${esc(snap.kpiIq)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiIqSub">${esc(snap.kpiIqSub)}</div>
          </div>
          <div class="spin-metric">
            <div class="spin-metric-label"><i class="spin-metric-dot is-speed"></i><span>转速</span></div>
            <div class="spin-metric-val is-green" data-spin-live="kpiSpeed">${esc(snap.kpiSpeed)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiSpeedSub">${esc(snap.kpiSpeedSub)}</div>
          </div>
          <div class="spin-metric">
            <div class="spin-metric-label"><i class="spin-metric-dot is-pos"></i><span>位置</span></div>
            <div class="spin-metric-val" style="color:#3B6284" data-spin-live="kpiPos">${esc(snap.kpiPos)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiPosSub">${esc(snap.kpiPosSub)}</div>
          </div>
          <div class="spin-metric">
            <div class="spin-metric-label"><i class="spin-metric-dot"></i><span>输出与计时</span></div>
            <div class="spin-metric-val ${escAttr(snap.kpiBridgeTone)}" data-spin-live="kpiBridge">${esc(snap.kpiBridge)}</div>
            <div class="spin-metric-sub" data-spin-live="kpiBridgeSub">${esc(snap.kpiBridgeSub)}</div>
          </div>
        </div>

        <div class="spin-scope">
          <div class="spin-scope-head">
            <div class="spin-scope-title">
              <i class="spin-live-dot ${isRunning ? 'is-running' : ''}"></i>
              <span>实时波形</span>
              <span class="spin-scope-sample">30 s · 200 ms</span>
            </div>
            <div class="spin-legend">
              <span class="spin-legend-item"><i class="spin-swatch is-iq"></i>电流</span>
              <span class="spin-legend-item"><i class="spin-swatch is-speed"></i>转速</span>
              <span class="spin-legend-item"><i class="spin-swatch is-pos"></i>位置</span>
              <span class="spin-legend-item"><i class="spin-swatch is-target"></i>目标参考</span>
            </div>
          </div>

          <div class="spin-tracks">
            <div class="spin-track">
              <div class="spin-track-axis">
                <span data-spin-live="axisIqTop">+${geom.iqMax.toFixed(1)} ${iqUnit}</span>
                <span data-spin-live="axisIqMid">0</span>
                <span data-spin-live="axisIqBot">-${geom.iqMax.toFixed(1)}</span>
              </div>
              <div class="spin-track-canvas">
                <span class="spin-track-tag">${geom.isOpenView ? '电流 Iq (A) / 电压 (V)' : '电流 Iq / 参考 (A)'}</span>
                <span class="spin-track-readout is-iq" data-spin-live="trackIqVal">${esc(snap.trackIqVal)}</span>
                <svg class="spin-svg" viewBox="0 0 600 84" preserveAspectRatio="none" aria-label="电流波形">
                  <line class="spin-grid-line" x1="0" y1="6" x2="600" y2="6" />
                  <line class="spin-zero-line" x1="0" y1="42" x2="600" y2="42" />
                  <line class="spin-grid-line" x1="0" y1="78" x2="600" y2="78" />
                  <line class="spin-grid-line" x1="200" y1="0" x2="200" y2="84" />
                  <line class="spin-grid-line" x1="400" y1="0" x2="400" y2="84" />
                  <polygon data-spin-svg="iqArea" class="spin-area-iq" points="${escAttr(geom.iqArea)}" />
                  <polyline data-spin-svg="ref" class="spin-line-ref ${geom.isOpenView ? 'is-open' : ''}" points="${escAttr(geom.refPoints)}" />
                  <polyline data-spin-svg="iq" class="spin-line-iq" points="${escAttr(geom.iqPoints)}" />
                </svg>
              </div>
            </div>

            <div class="spin-track">
              <div class="spin-track-axis is-speed">
                <span data-spin-live="axisSpdTop">+${geom.spdMax} r/s</span>
                <span data-spin-live="axisSpdMid">0</span>
                <span data-spin-live="axisSpdBot">-${geom.spdMax}</span>
              </div>
              <div class="spin-track-canvas">
                <span class="spin-track-tag">转速 (r/s)</span>
                <span class="spin-track-readout is-speed" data-spin-live="trackSpdVal">${esc(snap.trackSpdVal)}</span>
                <svg class="spin-svg" viewBox="0 0 600 84" preserveAspectRatio="none" aria-label="转速波形">
                  <line class="spin-grid-line" x1="0" y1="6" x2="600" y2="6" />
                  <line class="spin-zero-line" x1="0" y1="42" x2="600" y2="42" />
                  <line class="spin-grid-line" x1="0" y1="78" x2="600" y2="78" />
                  <line class="spin-grid-line" x1="200" y1="0" x2="200" y2="84" />
                  <line class="spin-grid-line" x1="400" y1="0" x2="400" y2="84" />
                  <polygon data-spin-svg="speedArea" class="spin-area-speed" points="${escAttr(geom.spdArea)}" />
                  <polyline data-spin-svg="speedRef" class="spin-line-speed-ref" points="${escAttr(geom.spdRefPoints)}" />
                  <polyline data-spin-svg="speed" class="spin-line-speed" points="${escAttr(geom.spdPoints)}" />
                </svg>
              </div>
            </div>

            <div class="spin-track">
              <div class="spin-track-axis is-pos">
                <span data-spin-live="axisPosTop">${geom.posHi.toFixed(1)} 圈</span>
                <span data-spin-live="axisPosMid">${geom.posMid.toFixed(1)}</span>
                <span data-spin-live="axisPosBot">${geom.posLo.toFixed(1)}</span>
              </div>
              <div class="spin-track-canvas">
                <span class="spin-track-tag">位置 (圈)</span>
                <span class="spin-track-readout is-pos" data-spin-live="trackPosVal">${esc(snap.trackPosVal)}</span>
                <svg class="spin-svg" viewBox="0 0 600 84" preserveAspectRatio="none" aria-label="位置波形">
                  <line class="spin-grid-line" x1="0" y1="6" x2="600" y2="6" />
                  <line class="spin-grid-line" x1="0" y1="42" x2="600" y2="42" />
                  <line data-spin-svg="posZero" class="spin-zero-line" x1="0" y1="${geom.posZeroY.toFixed(1)}" x2="600" y2="${geom.posZeroY.toFixed(1)}" />
                  <line class="spin-grid-line" x1="0" y1="78" x2="600" y2="78" />
                  <line class="spin-grid-line" x1="200" y1="0" x2="200" y2="84" />
                  <line class="spin-grid-line" x1="400" y1="0" x2="400" y2="84" />
                  <polygon data-spin-svg="posArea" class="spin-area-pos" points="${escAttr(geom.posArea)}" />
                  <polyline data-spin-svg="posRef" class="spin-line-pos-ref" points="${escAttr(geom.posRefPoints)}" />
                  <polyline data-spin-svg="pos" class="spin-line-pos" points="${escAttr(geom.posPoints)}" />
                </svg>
              </div>
            </div>
          </div>

          <div class="spin-scope-foot">
            <div class="spin-x-axis">
              <span>-30s</span>
              <span>-20s</span>
              <span>-10s</span>
              <span>现在</span>
            </div>
            <div class="spin-progress-track">
              <div data-spin-live="progressBar" class="spin-progress-fill ${isContRun ? 'is-continuous' : ''}" style="width: ${isContRun ? 100 : snap.progressPct.toFixed(1)}%"></div>
            </div>
            <div class="spin-progress-meta">
              <span data-spin-live="progressLeft">${esc(snap.progressLeft)}</span>
              <span data-spin-live="progressRight">${esc(snap.progressRight)}</span>
            </div>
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
  }

  function renderBenchDialog() {
    const ctx = getHostContext();
    const busy = isBusyPhase() || uiState.simFlags.remoteActive || ctx.linkDown;
    const dirty = isBenchDirty();
    const cells = Object.entries(BENCH_META)
      .map(([key, cfg]) => {
        const val = uiState.benchDraft[key].toFixed(cfg.digits);
        return `
          <div class="spin-cell">
            <div class="spin-cell-head"><label for="spin-ram-${key}">${esc(cfg.label)}</label></div>
            <div class="spin-cell-ctrl">
              <input id="spin-ram-${key}" type="number" data-spin-ram="${key}" min="${cfg.min}" max="${cfg.max}" step="${cfg.step}" value="${val}" ${busy ? 'disabled' : ''} />
              <small>${esc(cfg.unit)}</small>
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
          <p class="spin-dialog-note">停机状态下可修改并写入 RAM；停机斜坡与看门狗为固件只读项。</p>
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
            <span class="spin-sync-tag ${dirty ? 'is-dirty' : ''}" data-spin-live="ramStatus"><i></i><span>${dirty ? '待写入' : '已同步'}</span></span>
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

  function triggerRelativeMove(turns) {
    uiState.simPosGoalTurns = uiState.simPosTurns + turns;
    logEvent('发送相对位移', `${formatSigned(turns, 2)} 圈（目标 ${formatSigned(uiState.simPosGoalTurns, 2)} 圈）`, 'ok');
    patchLiveDom();
  }

  function applyNudge(spec) {
    const parts = (spec || '').split(':');
    const scope = parts[0];
    const key = parts[1];
    const dir = Number(parts[2]);
    if (!key || !dir) return;
    const ctx = getHostContext();
    if (ctx.linkDown || uiState.simFlags.remoteActive || uiState.phase === 'stopping') return;

    if (scope === 'outer' && OUTER_META[key] && !isBusyPhase()) {
      const m = OUTER_META[key];
      const next = clamp(uiState.outerDraft[key] + dir * m.step, m.min, m.max);
      uiState.outerDraft[key] = Number(next.toFixed(m.digits));
      const el = document.querySelector(`[data-spin-outer="${key}"]`);
      if (el) el.value = uiState.outerDraft[key].toFixed(m.digits);
      patchLiveDom();
    } else if (scope === 'inner' && INNER_NUM_META[key] && !isBusyPhase()) {
      const m = INNER_NUM_META[key];
      const next = clamp(uiState.innerDraft[key] + dir * m.step, m.min, m.max);
      uiState.innerDraft[key] = m.digits === 0 ? Math.round(next) : Number(next.toFixed(m.digits));
      const el = document.querySelector(`[data-spin-inner="${key}"]`);
      if (el) el.value = uiState.innerDraft[key].toFixed(m.digits);
      patchLiveDom();
    } else if (scope === 'ram' && BENCH_META[key] && !isBusyPhase()) {
      const m = BENCH_META[key];
      const next = clamp(uiState.benchDraft[key] + dir * m.step, m.min, m.max);
      uiState.benchDraft[key] = m.digits === 0 ? Math.round(next) : Number(next.toFixed(m.digits));
      const els = document.querySelectorAll(`[data-spin-ram="${key}"]`);
      for (let i = 0; i < els.length; i += 1) {
        els[i].value = uiState.benchDraft[key].toFixed(m.digits);
      }
      patchLiveDom();
    }
  }

  document.addEventListener('click', (e) => {
    if (e.target && (e.target.id === 'spin-sim-dialog' || e.target.id === 'spin-bench-dialog') && e.target.open) {
      e.target.close();
      return;
    }

    const nudgeBtn = e.target.closest('[data-spin-nudge]');
    if (nudgeBtn) {
      applyNudge(nudgeBtn.getAttribute('data-spin-nudge'));
      return;
    }

    const modeBtn = e.target.closest('[data-spin-mode]');
    if (modeBtn) {
      if (isBusyPhase()) return;
      const next = modeBtn.getAttribute('data-spin-mode');
      if (next && next !== uiState.mode) {
        uiState.mode = next;
        uiState.simPosTurns = 0;
        uiState.simRefPosTurns = 0;
        uiState.simPosGoalTurns = 0;
        uiState.simRefVelRps = 0;
        uiState.hasRunTrace = false;
        uiState.confirmed = false;
        syncIdleRefPreview();
        if (typeof window.render === 'function') window.render();
      }
      return;
    }

    const outerCmdBtn = e.target.closest('[data-spin-outer-cmd]');
    if (outerCmdBtn) {
      const next = outerCmdBtn.getAttribute('data-spin-outer-cmd');
      if (next && next !== uiState.outerCmd) {
        uiState.outerCmd = next;
        if (uiState.phase === 'running') {
          uiState.simIntegralNm = 0;
          uiState.simRefPosTurns = uiState.simPosTurns;
          uiState.simPosGoalTurns = uiState.simPosTurns;
          uiState.simRefVelRps = uiState.currentSpeedRps;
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
        uiState.excitation = next;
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
      if (uiState.phase === 'stopping' || uiState.simFlags.remoteActive || ctx.linkDown) return;
      const kind = presetBtn.getAttribute('data-spin-preset');
      const val = Number(presetBtn.getAttribute('data-spin-val'));
      if (kind === 'iq') {
        const limit = uiState.benchApplied.current_limit_a;
        uiState.iqTarget = clamp(val, -limit, limit);
      } else if (kind === 'olVoltage') {
        uiState.olVoltageV = val;
      } else if (kind === 'velSpeed') {
        uiState.velSpeedRps = clamp(val, 0.5, 50.0);
      } else if (kind === 'posMove') {
        uiState.posMoveTurns = clamp(val, -5.0, 5.0);
        if (uiState.phase === 'running' && uiState.activeMode === 'outer' && uiState.outerCmd === 'pos') {
          triggerRelativeMove(uiState.posMoveTurns);
        }
      }
      syncIdleRefPreview();
      if (typeof window.render === 'function') window.render();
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
      if (ctx.linkDown || uiState.simFlags.remoteActive || uiState.phase === 'stopping') return;
      if (uiState.mode === 'open') {
        if (isBusyPhase()) return;
        uiState.benchDraft = { ...DEFAULT_BENCH };
      } else if (uiState.mode === 'current') {
        if (isBusyPhase()) return;
        uiState.innerDraft = { ...DEFAULT_INNER };
        uiState.benchDraft.current_limit_a = DEFAULT_BENCH.current_limit_a;
      } else {
        if (isBusyPhase()) return;
        uiState.outerDraft = { ...DEFAULT_OUTER };
      }
      if (typeof window.render === 'function') window.render();
    } else if (action === 'apply-params') {
      if (uiState.mode === 'open') applyBenchRam(false);
      else if (uiState.mode === 'current') applyInnerRam();
      else applyOuterRam();
    } else if (action === 'reset-ram') {
      if (isBusyPhase() || uiState.simFlags.remoteActive) return;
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

  document.addEventListener('keydown', (e) => {
    if (e.key !== 'Enter' || !e.target || !e.target.closest) return;
    if (e.target.closest('[data-spin-outer]') && !isBusyPhase()) {
      e.preventDefault();
      applyOuterRam();
    } else if (e.target.closest('[data-spin-inner]') && !isBusyPhase()) {
      e.preventDefault();
      applyInnerRam();
    }
  });

  document.addEventListener('change', (e) => {
    const chk = e.target.closest('[data-spin-action="toggle-confirm"]');
    if (chk) {
      uiState.confirmed = Boolean(chk.checked);
      patchLiveDom();
      return;
    }

    const numIn = e.target.closest('[data-spin-input]');
    if (numIn) {
      const key = numIn.getAttribute('data-spin-input');
      const v = Number(numIn.value);
      if (Number.isFinite(v)) {
        if (key === 'iqTarget') {
          const lim = uiState.benchApplied.current_limit_a;
          uiState.iqTarget = clamp(v, -lim, lim);
          numIn.value = uiState.iqTarget.toFixed(2);
        } else if (key === 'olVoltage') {
          const vMax = clamp(uiState.benchApplied.bus_voltage_v * 0.55, 3.0, 12.0);
          uiState.olVoltageV = clamp(v, 0.2, vMax);
          numIn.value = uiState.olVoltageV.toFixed(1);
        } else if (key === 'olSpeed') {
          const uMeta = getSpeedBounds(uiState.olUnit, true);
          const clampedDisp = clamp(v, uMeta.min, uMeta.max);
          uiState.olSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.olUnit), 0.5, 50.0);
          numIn.value = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
        } else if (key === 'velSpeed') {
          const uMeta = getSpeedBounds(uiState.velUnit, false);
          const clampedDisp = clamp(v, uMeta.min, uMeta.max);
          uiState.velSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.velUnit), 0.5, 50.0);
          numIn.value = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);
        } else if (key === 'posMove') {
          uiState.posMoveTurns = clamp(v, -5.0, 5.0);
          numIn.value = uiState.posMoveTurns.toFixed(2);
        } else if (key === 'durationSec') {
          uiState.durationSec = clamp(v, 0.5, 60.0);
          numIn.value = uiState.durationSec.toFixed(1);
        }
        syncIdleRefPreview();
        patchLiveDom();
      }
      return;
    }

    const innerIn = e.target.closest('[data-spin-inner]');
    if (innerIn) {
      const key = innerIn.getAttribute('data-spin-inner');
      const meta = INNER_NUM_META[key];
      const v = Number(innerIn.value);
      if (meta && Number.isFinite(v)) {
        const clamped = meta.digits === 0 ? Math.round(clamp(v, meta.min, meta.max)) : clamp(v, meta.min, meta.max);
        uiState.innerDraft[key] = clamped;
        innerIn.value = clamped.toFixed(meta.digits);
        patchLiveDom();
      }
      return;
    }

    const outerIn = e.target.closest('[data-spin-outer]');
    if (outerIn && !isBusyPhase()) {
      const key = outerIn.getAttribute('data-spin-outer');
      const meta = OUTER_META[key];
      const v = Number(outerIn.value);
      if (meta && Number.isFinite(v)) {
        uiState.outerDraft[key] = clamp(v, meta.min, meta.max);
        outerIn.value = uiState.outerDraft[key].toFixed(meta.digits);
        patchLiveDom();
      }
      return;
    }

    const ramIn = e.target.closest('[data-spin-ram]');
    if (ramIn) {
      const key = ramIn.getAttribute('data-spin-ram');
      const bounds = BENCH_META[key];
      const v = Number(ramIn.value);
      if (bounds && Number.isFinite(v)) {
        const clamped = key === 'pole_pairs' ? Math.round(clamp(v, bounds.min, bounds.max)) : clamp(v, bounds.min, bounds.max);
        uiState.benchDraft[key] = clamped;
        ramIn.value = clamped.toFixed(bounds.digits);
        patchLiveDom();
      }
    }
  });

  document.addEventListener('input', (e) => {
    const slider = e.target.closest('[data-spin-slider]');
    if (slider) {
      const key = slider.getAttribute('data-spin-slider');
      const v = Number(slider.value);
      const box = document.querySelector(`[data-spin-input="${key}"]`);
      if (key === 'iqTarget') {
        uiState.iqTarget = v;
        if (box) box.value = v.toFixed(2);
      } else if (key === 'olVoltage') {
        uiState.olVoltageV = v;
        if (box) box.value = v.toFixed(1);
      } else if (key === 'olSpeed') {
        uiState.olSpeedRps = clamp(displayUnitToRps(v, uiState.olUnit), 0.5, 50.0);
        if (box) box.value = formatSpeedValue(uiState.olSpeedRps, uiState.olUnit);
      } else if (key === 'velSpeed') {
        uiState.velSpeedRps = clamp(displayUnitToRps(v, uiState.velUnit), 0.5, 50.0);
        if (box) box.value = formatSpeedValue(uiState.velSpeedRps, uiState.velUnit);
      } else if (key === 'posMove') {
        uiState.posMoveTurns = v;
        if (box) box.value = v.toFixed(2);
      }
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const numIn = e.target.closest('[data-spin-input]');
    if (numIn) {
      const key = numIn.getAttribute('data-spin-input');
      const v = Number(numIn.value);
      if (!Number.isFinite(v)) return;
      const sliderEl = document.querySelector(`[data-spin-slider="${key}"]`);
      if (key === 'iqTarget') {
        const lim = uiState.benchApplied.current_limit_a;
        uiState.iqTarget = clamp(v, -lim, lim);
        if (sliderEl) sliderEl.value = uiState.iqTarget.toFixed(2);
      } else if (key === 'olVoltage') {
        const vMax = clamp(uiState.benchApplied.bus_voltage_v * 0.55, 3.0, 12.0);
        uiState.olVoltageV = clamp(v, 0.2, vMax);
        if (sliderEl) sliderEl.value = uiState.olVoltageV.toFixed(1);
      } else if (key === 'olSpeed') {
        const uMeta = getSpeedBounds(uiState.olUnit, true);
        const clampedDisp = clamp(v, uMeta.min, uMeta.max);
        uiState.olSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.olUnit), 0.5, 50.0);
        if (sliderEl) sliderEl.value = String(clampedDisp);
      } else if (key === 'velSpeed') {
        const uMeta = getSpeedBounds(uiState.velUnit, false);
        const clampedDisp = clamp(v, uMeta.min, uMeta.max);
        uiState.velSpeedRps = clamp(displayUnitToRps(clampedDisp, uiState.velUnit), 0.5, 50.0);
        if (sliderEl) sliderEl.value = String(clampedDisp);
      } else if (key === 'posMove') {
        uiState.posMoveTurns = clamp(v, -5.0, 5.0);
        if (sliderEl) sliderEl.value = uiState.posMoveTurns.toFixed(2);
      } else if (key === 'durationSec') {
        uiState.durationSec = clamp(v, 0.5, 60.0);
      }
      syncIdleRefPreview();
      patchLiveDom();
      return;
    }

    const innerIn = e.target.closest('[data-spin-inner]');
    if (innerIn) {
      const key = innerIn.getAttribute('data-spin-inner');
      const meta = INNER_NUM_META[key];
      const v = Number(innerIn.value);
      if (meta && Number.isFinite(v)) {
        uiState.innerDraft[key] =
          meta.digits === 0 ? Math.round(clamp(v, meta.min, meta.max)) : clamp(v, meta.min, meta.max);
        patchLiveDom();
      }
      return;
    }

    const outerIn = e.target.closest('[data-spin-outer]');
    if (outerIn && !isBusyPhase()) {
      const key = outerIn.getAttribute('data-spin-outer');
      const meta = OUTER_META[key];
      const v = Number(outerIn.value);
      if (meta && Number.isFinite(v)) {
        uiState.outerDraft[key] = clamp(v, meta.min, meta.max);
        patchLiveDom();
      }
      return;
    }

    const ramIn = e.target.closest('[data-spin-ram]');
    if (ramIn) {
      const key = ramIn.getAttribute('data-spin-ram');
      const bounds = BENCH_META[key];
      const v = Number(ramIn.value);
      if (bounds && Number.isFinite(v)) {
        uiState.benchDraft[key] =
          key === 'pole_pairs'
            ? Math.round(clamp(v, bounds.min, bounds.max))
            : clamp(v, bounds.min, bounds.max);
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
              ${renderAlert()}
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

    scenario(id) {
      clearTimers();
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
      const linkMap = { can: 'CAN 在线', serial: '串口在线', demo: '演示链路' };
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
      const modeNames = {
        open: '开环运行中',
        current: '电流试转中',
        outer: uiState.outerCmd === 'vel' ? '外环定速中' : '外环位置中',
      };
      const modeName = modeNames[uiState.activeMode] || '试转中';
      const detail =
        uiState.durationMode === 'timed'
          ? `${uiState.elapsedSec.toFixed(1)} / ${uiState.durationSec.toFixed(1)} s`
          : `连续 · ${HEARTBEAT_INTERVAL_MS} ms 心跳`;
      return [linkText, modeName, detail, 'busy'];
    },
  };
})();
