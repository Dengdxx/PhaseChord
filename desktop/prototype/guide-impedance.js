/**
 * @file 单轴阻抗控制原型模块（独立于位置 PID 与串联外环，支持 921600 串口与 CAN FD）。
 *
 * 对齐 phasechord/src/communication/can_impedance.h、command.c 与 docs/impedance-control.md：
 * - 串口：impedance q_ref omega_ref Kp Kd tau_ff（SI 浮点，按板端限值校验），配 stream on 最高 500 Hz 推流
 * - CAN FD（0x100 + node / 0x180 + node）：五字段原生 float32（20B 命令 / 16B 反馈）
 * - 纯阻抗律：τ = -Kp(q - q_ref) + Kd(ω_ref - ω) + τ_ff（限幅 ±torque_limit_nm 后除以 Kt；关闭齿槽与积分）
 */
((root) => {
  'use strict';

  const TWO_PI = Math.PI * 2;
  const WATCHDOG_MS = 500;

  const FIELD_META = Object.freeze({
    q_ref: {
      label: 'q_ref',
      name: '位置参考',
      unit: 'rad',
      min: -4.0,
      max: 32767 / 8192,
      scale: 8192,
      bits: 16,
      signed: true,
      step: 0.05,
      digits: 4,
      sliderMin: -3.5,
      sliderMax: 3.5,
    },
    omega_ref: {
      label: 'ω_ref',
      name: '速度参考',
      unit: 'rad/s',
      min: -32.0,
      max: 2047 / 64,
      scale: 64,
      bits: 12,
      signed: true,
      step: 0.25,
      digits: 3,
      sliderMin: -12,
      sliderMax: 12,
    },
    kp: {
      label: 'Kp',
      name: '刚度',
      unit: 'N·m/rad',
      min: 0.0,
      max: 4095 / 4096,
      scale: 4096,
      bits: 12,
      signed: false,
      step: 0.02,
      digits: 4,
      sliderMin: 0,
      sliderMax: 0.999,
    },
    kd: {
      label: 'Kd',
      name: '阻尼',
      unit: 'N·m·s/rad',
      min: 0.0,
      max: 4095 / 131072,
      scale: 131072,
      bits: 12,
      signed: false,
      step: 0.0005,
      digits: 5,
      sliderMin: 0,
      sliderMax: 0.0312,
    },
    tau_ff: {
      label: 'τ_ff',
      name: '前馈力矩',
      unit: 'N·m',
      min: -0.0625,
      max: 2047 / 32768,
      scale: 32768,
      bits: 12,
      signed: true,
      step: 0.002,
      digits: 5,
      sliderMin: -0.0625,
      sliderMax: 0.0624,
    },
  });

  const FIELD_ORDER = Object.freeze(['q_ref', 'omega_ref', 'kp', 'kd', 'tau_ff']);

  const PRESETS = Object.freeze([
    {
      id: 'zero',
      label: '零力矩',
      title: '全零设定：电机呈自由空载手感，可用于核对编码器与反馈有效位',
      values: { q_ref: 0, omega_ref: 0, kp: 0, kd: 0, tau_ff: 0 },
      excitation: 'const',
    },
    {
      id: 'spring',
      label: '纯弹簧',
      title: '仅启用刚度 Kp：偏离 q_ref 时产生线性回中力矩',
      values: { q_ref: 0.5, omega_ref: 0, kp: 0.25, kd: 0, tau_ff: 0 },
      excitation: 'const',
    },
    {
      id: 'damping',
      label: '纯阻尼',
      title: '仅启用阻尼 Kd：q_ref=0、ω_ref=0，拨动转轴产生粘滞阻力',
      values: { q_ref: 0, omega_ref: 0, kp: 0, kd: 0.008, tau_ff: 0 },
      excitation: 'const',
    },
    {
      id: 'ff',
      label: '小力矩前馈',
      title: '仅施加微牛米级前馈力矩 τ_ff（Kp=0, Kd=0）',
      values: { q_ref: 0, omega_ref: 0, kp: 0, kd: 0, tau_ff: 0.025 },
      excitation: 'const',
    },
    {
      id: 'step',
      label: 'q 阶跃',
      title: '启用弹簧 + 阻尼与 ±q_ref 往复阶跃，用于观察欠阻尼收敛',
      values: { q_ref: 0.6, omega_ref: 0, kp: 0.35, kd: 0.008, tau_ff: 0 },
      excitation: 'step',
    },
  ]);

  const DEFAULT_TARGET = Object.freeze({ q_ref: 0.5, omega_ref: 0, kp: 0.25, kd: 0.006, tau_ff: 0 });

  const urlQuery = typeof location !== 'undefined' ? new URLSearchParams(location.search) : null;
  const demoFlag = urlQuery ? urlQuery.get('impDemo') || '' : '';

  const state = {
    draft: { ...DEFAULT_TARGET },
    applied: { ...DEFAULT_TARGET },
    presetId: 'spring',
    txHz: 50,
    canNodeId: 1,
    referenceValid: demoFlag !== 'noref',
    lastRejectedReason: '',
    watchdogRemainMs: WATCHDOG_MS,
    disturbNm: 0,
    disturbTicks: 0,
    feedback: {
      accepted: true,
      qValid: true,
      qOvf: false,
      wValid: true,
      wOvf: false,
      iqValid: true,
      iqOvf: false,
      measuredPosRad: 0,
      measuredVelRadS: 0,
      measuredIqA: 0,
    },
  };

  function esc(text) {
    return typeof root.escapeHtml === 'function'
      ? root.escapeHtml(String(text ?? ''))
      : String(text ?? '')
          .replace(/&/g, '&amp;')
          .replace(/</g, '&lt;')
          .replace(/>/g, '&gt;');
  }

  function escAttr(text) {
    return typeof root.escapeAttr === 'function'
      ? root.escapeAttr(String(text ?? ''))
      : esc(text).replace(/"/g, '&quot;');
  }

  function clamp(v, lo, hi) {
    return Math.min(hi, Math.max(lo, v));
  }

  function roundAwayFromZero(v) {
    return v >= 0 ? Math.floor(v + 0.5) : -Math.floor(-v + 0.5);
  }

  function encodeField(value, meta) {
    if (typeof value !== 'number' || !Number.isFinite(value)) {
      return { ok: false, reason: `${meta.label} 必须为有限数` };
    }
    if (value < meta.min || value > meta.max) {
      return {
        ok: false,
        reason: `${meta.label} 超出报文量程 [${meta.min}, ${Number(meta.max.toFixed(5))}]`,
      };
    }
    const minCode = meta.signed ? -(1 << (meta.bits - 1)) : 0;
    const maxCode = meta.signed ? (1 << (meta.bits - 1)) - 1 : (1 << meta.bits) - 1;
    const raw = clamp(roundAwayFromZero(value * meta.scale), minCode, maxCode);
    const mask = (1 << meta.bits) - 1;
    return {
      ok: true,
      raw,
      unsigned: raw & mask,
      quantized: raw / meta.scale,
    };
  }

  function signExtend(raw, bits) {
    const signBit = 1 << (bits - 1);
    return (raw & signBit) ? raw - (1 << bits) : raw;
  }

  function encodeCommand(cmd) {
    if (!cmd || typeof cmd !== 'object') {
      return { ok: false, errorField: 'q_ref', reason: '缺少设定对象', bytes: [], hex: '--', quantized: null };
    }
    const rawCodes = {};
    const quantized = {};
    for (let i = 0; i < FIELD_ORDER.length; i += 1) {
      const key = FIELD_ORDER[i];
      const res = encodeField(cmd[key], FIELD_META[key]);
      if (!res.ok) {
        return { ok: false, errorField: key, reason: res.reason, bytes: [], hex: '越界拦截 · 不发送', quantized: null };
      }
      rawCodes[key] = res.unsigned;
      quantized[key] = res.quantized;
    }
    const q = rawCodes.q_ref;
    const w = rawCodes.omega_ref;
    const kp = rawCodes.kp;
    const kd = rawCodes.kd;
    const t = rawCodes.tau_ff;
    const bytes = [
      (q >> 8) & 0xff,
      q & 0xff,
      (w >> 4) & 0xff,
      ((w & 0x0f) << 4) | ((kp >> 8) & 0x0f),
      kp & 0xff,
      (kd >> 4) & 0xff,
      ((kd & 0x0f) << 4) | ((t >> 8) & 0x0f),
      t & 0xff,
    ];
    const hex = bytes.map((b) => b.toString(16).toUpperCase().padStart(2, '0')).join(' ');
    return { ok: true, errorField: '', reason: '', bytes, hex, quantized };
  }

  function decodeCommand(bytes) {
    if (!Array.isArray(bytes) || bytes.length !== 8) return null;
    const q = signExtend((bytes[0] << 8) | bytes[1], 16);
    const w = signExtend((bytes[2] << 4) | (bytes[3] >> 4), 12);
    const kp = ((bytes[3] & 0x0f) << 8) | bytes[4];
    const kd = (bytes[5] << 4) | (bytes[6] >> 4);
    const t = signExtend(((bytes[6] & 0x0f) << 8) | bytes[7], 12);
    return {
      q_ref: q / FIELD_META.q_ref.scale,
      omega_ref: w / FIELD_META.omega_ref.scale,
      kp: kp / FIELD_META.kp.scale,
      kd: kd / FIELD_META.kd.scale,
      tau_ff: t / FIELD_META.tau_ff.scale,
    };
  }

  function getFieldBounds(key, linkMode, outerApplied) {
    const meta = FIELD_META[key];
    if (linkMode === 'can') {
      return {
        inputMin: meta.min,
        inputMax: meta.max,
        sliderMin: meta.sliderMin,
        sliderMax: meta.sliderMax,
        step: meta.step,
      };
    }
    const torqueLim = Math.max(0.1, Number(outerApplied?.torque_limit_nm) || 0.6);
    if (key === 'q_ref') return { inputMin: '', inputMax: '', sliderMin: -6.28, sliderMax: 6.28, step: 0.05 };
    if (key === 'omega_ref') return { inputMin: '', inputMax: '', sliderMin: -12, sliderMax: 12, step: 0.25 };
    if (key === 'kp') return { inputMin: 0, inputMax: '', sliderMin: 0, sliderMax: 2.0, step: 0.02 };
    if (key === 'kd') return { inputMin: 0, inputMax: '', sliderMin: 0, sliderMax: 0.05, step: 0.001 };
    const ffBound = Number(Math.min(5, torqueLim).toFixed(3));
    return { inputMin: '', inputMax: '', sliderMin: -ffBound, sliderMax: ffBound, step: 0.005 };
  }

  function formatSerialCommand(cmd) {
    if (!cmd || typeof cmd !== 'object') return '--';
    return `impedance ${formatFixed(cmd.q_ref, 4)} ${formatFixed(cmd.omega_ref, 3)} ${formatFixed(cmd.kp, 4)} ${formatFixed(cmd.kd, 5)} ${formatFixed(cmd.tau_ff, 5)}`;
  }

  function validate(draft, bench, outer, posRad = 0, velRadS = 0, linkMode = 'serial') {
    const isCan = linkMode === 'can';
    let encoded = null;
    let effective = null;
    let commandText = '--';

    if (isCan) {
      encoded = encodeCommand(draft);
      if (!encoded.ok) {
        return {
          ok: false,
          transport: 'can',
          code: 'wire_range',
          field: encoded.errorField,
          message: encoded.reason,
          encoded,
          effective: null,
          commandText: encoded.hex,
          predictedTorqueNm: 0,
          predictedIqA: 0,
          torqueClamped: false,
        };
      }
      effective = encoded.quantized;
      commandText = encoded.hex;
    } else {
      if (!draft || typeof draft !== 'object') {
        return {
          ok: false,
          transport: 'serial',
          code: 'impedance_parameter',
          field: 'q_ref',
          message: '缺少设定对象',
          encoded: null,
          effective: null,
          commandText: '--',
          predictedTorqueNm: 0,
          predictedIqA: 0,
          torqueClamped: false,
        };
      }
      for (let i = 0; i < FIELD_ORDER.length; i += 1) {
        const key = FIELD_ORDER[i];
        const v = draft[key];
        if (typeof v !== 'number' || !Number.isFinite(v)) {
          return {
            ok: false,
            transport: 'serial',
            code: 'impedance_parameter',
            field: key,
            message: `${FIELD_META[key].label} 必须为有限数`,
            encoded: null,
            effective: null,
            commandText: `${FIELD_META[key].label} 必须为有限数`,
            predictedTorqueNm: 0,
            predictedIqA: 0,
            torqueClamped: false,
          };
        }
      }
      if (draft.kp < 0 || draft.kd < 0) {
        const badKey = draft.kp < 0 ? 'kp' : 'kd';
        const msg = `${FIELD_META[badKey].label} 须为非负数`;
        return {
          ok: false,
          transport: 'serial',
          code: 'impedance_parameter',
          field: badKey,
          message: msg,
          encoded: null,
          effective: null,
          commandText: msg,
          predictedTorqueNm: 0,
          predictedIqA: 0,
          torqueClamped: false,
        };
      }
      effective = {
        q_ref: draft.q_ref,
        omega_ref: draft.omega_ref,
        kp: draft.kp,
        kd: draft.kd,
        tau_ff: draft.tau_ff,
      };
      commandText = formatSerialCommand(effective);
    }

    const q = effective;
    const velLimitTurns = Number(outer?.velocity_limit_turns_s) || 0;
    const velLimitRad = velLimitTurns * TWO_PI;
    if (velLimitTurns > 0 && Math.abs(q.omega_ref) > velLimitRad) {
      return {
        ok: false,
        transport: isCan ? 'can' : 'serial',
        code: 'velocity_limit',
        field: 'omega_ref',
        message: `|ω_ref| ${Math.abs(q.omega_ref).toFixed(2)} > 速度上限 ${velLimitRad.toFixed(2)} rad/s`,
        encoded,
        effective: null,
        commandText,
        predictedTorqueNm: 0,
        predictedIqA: 0,
        torqueClamped: false,
      };
    }
    const torqueLimit = Number(outer?.torque_limit_nm) || 0;
    if (torqueLimit > 0 && Math.abs(q.tau_ff) > torqueLimit) {
      return {
        ok: false,
        transport: isCan ? 'can' : 'serial',
        code: 'torque_limit',
        field: 'tau_ff',
        message: `|τ_ff| ${Math.abs(q.tau_ff).toFixed(4)} > 力矩上限 ${torqueLimit.toFixed(3)} N·m`,
        encoded,
        effective: null,
        commandText,
        predictedTorqueNm: 0,
        predictedIqA: 0,
        torqueClamped: false,
      };
    }

    const kt = Math.max(0.01, Number(bench?.torque_constant_nm_per_a) || 0.12);
    const iLim = Math.max(0.2, Number(bench?.current_limit_a) || 2.0);
    const rawTorque = -q.kp * (posRad - q.q_ref) + q.kd * (q.omega_ref - velRadS) + q.tau_ff;
    const clampedTorque = torqueLimit > 0 ? clamp(rawTorque, -torqueLimit, torqueLimit) : rawTorque;
    const cmdIq = clamp(clampedTorque / kt, -iLim, iLim);
    return {
      ok: true,
      transport: isCan ? 'can' : 'serial',
      code: '',
      field: '',
      message: '',
      encoded,
      effective,
      commandText,
      predictedTorqueNm: clampedTorque,
      predictedIqA: cmdIq,
      torqueClamped: Math.abs(rawTorque) > Math.abs(clampedTorque) + 1e-6 || Math.abs(clampedTorque / kt) > iLim + 1e-6,
    };
  }

  function applyDemoFlag(spinUi, linkMode = 'serial') {
    state.lastRejectedReason = '';
    state.disturbNm = 0;
    state.disturbTicks = 0;
    state.watchdogRemainMs = WATCHDOG_MS;
    state.feedback = {
      accepted: true,
      qValid: true,
      qOvf: false,
      wValid: true,
      wOvf: false,
      iqValid: true,
      iqOvf: false,
      measuredPosRad: 0,
      measuredVelRadS: 0,
      measuredIqA: 0,
    };
    state.referenceValid = demoFlag !== 'noref';

    if (demoFlag === 'running') {
      Object.assign(state.draft, { q_ref: 0.6, omega_ref: 0, kp: 0.28, kd: 0.018, tau_ff: 0.015 });
      Object.assign(state.applied, state.draft);
      state.presetId = 'step';
      if (spinUi) {
        spinUi.mode = 'outer';
        spinUi.outerView = 'impedance';
        spinUi.activeMode = 'impedance';
        spinUi.phase = 'running';
        spinUi.confirmed = true;
        spinUi.excitation = 'step';
        spinUi.hasRunTrace = true;
        spinUi.elapsedSec = 4.2;
        spinUi.simPosTurns = 0.072;
        spinUi.currentSpeedRps = 0.18;
        spinUi.currentIq = 0.24;
        spinUi.currentIqRef = 0.26;
        spinUi.currentTorqueNm = 0.029;
        state.watchdogRemainMs = WATCHDOG_MS - 18;
        state.feedback.measuredPosRad = 0.072 * TWO_PI;
        state.feedback.measuredVelRadS = 0.18 * TWO_PI;
        state.feedback.measuredIqA = 0.24;
      }
      return true;
    }

    if (demoFlag === 'overlimit') {
      const isCan = linkMode === 'can';
      Object.assign(state.draft, { q_ref: 0.5, omega_ref: 0, kp: 0.25, kd: 0.006, tau_ff: isCan ? 0.08 : 0.85 });
      Object.assign(state.applied, { q_ref: 0.5, omega_ref: 0, kp: 0.25, kd: 0.006, tau_ff: 0.02 });
      state.presetId = '';
      state.lastRejectedReason = isCan
        ? 'tau_ff 超出报文量程 [-0.0625, 0.06247]'
        : '|τ_ff| 0.8500 > 力矩上限 0.600 N·m';
      state.feedback.accepted = false;
      state.feedback.qOvf = isCan;
      if (spinUi) {
        spinUi.mode = 'outer';
        spinUi.outerView = 'impedance';
        spinUi.phase = 'idle';
      }
      return false;
    }

    if (demoFlag === 'overflow') {
      Object.assign(state.draft, { q_ref: 0.5, omega_ref: 0, kp: 0.25, kd: 0.006, tau_ff: 0.01 });
      Object.assign(state.applied, state.draft);
      state.feedback.wOvf = true;
      state.feedback.iqValid = false;
      if (spinUi) {
        spinUi.mode = 'outer';
        spinUi.outerView = 'impedance';
        spinUi.activeMode = 'impedance';
        spinUi.phase = 'running';
        spinUi.confirmed = true;
        spinUi.hasRunTrace = true;
      }
      return true;
    }

    Object.assign(state.draft, DEFAULT_TARGET);
    Object.assign(state.applied, DEFAULT_TARGET);
    state.presetId = 'spring';
    return false;
  }

  function getBlocker(ctx, benchApplied, outerApplied) {
    const capDisabled = urlQuery && urlQuery.get('impCap') === '0';
    const isCan = ctx.linkMode === 'can';
    if (isCan && window.guideUI?.canMode?.() === 'classic') {
      return {
        tone: 'warn',
        title: 'CAN 2.0 模式不支持阻抗控制',
        detail: '20B/16B 原生 float32 阻抗帧仅支持 CAN FD（can_fd=1）；经典 CAN 2.0 仅支持 ISO-TP 管理通道与 8B 实时控制。',
        action: null,
      };
    }
    if (capDisabled) {
      return {
        tone: 'warn',
        title: isCan ? '固件未报告 CAN 阻抗能力' : '固件未报告串口阻抗能力',
        detail: isCan ? 'info.can_impedance ≠ 1，请升级固件' : 'info.serial_impedance ≠ 1，请升级固件',
        action: null,
      };
    }
    if (!state.referenceValid) {
      return {
        tone: 'warn',
        title: '未建立机械参考',
        detail: '阻抗启动前须在 IDLE 关桥态下设置已知机械参考（reference）',
        action: { id: 'imp-set-ref', label: '当前位置设 0 rad' },
      };
    }
    const missing = [];
    const missingKt = !(benchApplied?.torque_constant_nm_per_a > 0);
    if (missingKt) missing.push('力矩常数 Kt');
    if (!(outerApplied?.torque_limit_nm > 0)) missing.push('力矩上限');
    if (!(outerApplied?.velocity_limit_turns_s > 0)) missing.push('超速保护阈值');
    if (missing.length > 0) {
      return {
        tone: 'warn',
        title: `未就绪：缺 ${missing.length} 项`,
        detail: `阻抗需配置 ${missing.join('、')}，与位置/速度增益无关。`,
        action: missingKt ? { id: 'open-bench', label: '台架参数…' } : null,
      };
    }
    const check = validate(state.draft, benchApplied, outerApplied, 0, 0, ctx.linkMode);
    if (!check.ok) {
      return {
        tone: 'danger',
        title: '设定预检未通过',
        detail: `${check.message}（不发送本${isCan ? '帧' : '条指令'}，保持上一合法目标）`,
        action: null,
      };
    }
    return null;
  }

  function canStart(ctx, benchApplied, outerApplied) {
    return !getBlocker(ctx, benchApplied, outerApplied);
  }

  function stepPhysics(spinUi, dtSec, bench, outer, stepSign, ctx) {
    const check = validate(state.draft, bench, outer, spinUi.simPosTurns * TWO_PI, spinUi.currentSpeedRps * TWO_PI, ctx?.linkMode);
    if (check.ok) {
      state.applied = { ...check.effective };
      state.feedback.accepted = true;
      state.lastRejectedReason = '';
    } else {
      state.feedback.accepted = false;
      state.lastRejectedReason = check.message;
    }

    const active = state.applied;
    const effQRef = (spinUi.excitation === 'step' ? stepSign : 1) * active.q_ref;
    const kt = Math.max(0.01, Number(bench?.torque_constant_nm_per_a) || 0.12);
    const curLimit = Math.max(0.2, Number(bench?.current_limit_a) || 2.0);
    const tMax = Math.max(0.01, Number(outer?.torque_limit_nm) || 0.6);
    const wLimitTurns = Math.max(0.5, Number(outer?.velocity_limit_turns_s) || 20);
    const subSteps = 20;
    const subDt = dtSec / subSteps;

    if (state.disturbTicks > 0) {
      state.disturbTicks -= 1;
      if (state.disturbTicks === 0) state.disturbNm = 0;
    }

    let lastTorque = 0;
    let lastIqRef = 0;
    let saturated = false;
    for (let i = 0; i < subSteps; i += 1) {
      const qRad = spinUi.simPosTurns * TWO_PI;
      const wRad = spinUi.currentSpeedRps * TWO_PI;
      const rawTau = -active.kp * (qRad - effQRef) + active.kd * (active.omega_ref - wRad) + active.tau_ff;
      const cmdTau = clamp(rawTau, -tMax, tMax);
      const iqRef = clamp(cmdTau / kt, -curLimit, curLimit);
      if (Math.abs(rawTau) > tMax + 1e-5 || Math.abs(cmdTau / kt) > curLimit + 1e-5) {
        saturated = true;
      }
      lastTorque = cmdTau;
      lastIqRef = iqRef;
      spinUi.currentIq += (iqRef - spinUi.currentIq) * 0.25;
      const netTau = spinUi.currentIq * kt + state.disturbNm - wRad * 0.0025;
      const nextWRad = wRad + (netTau / 0.0008) * subDt;
      spinUi.currentSpeedRps = clamp(nextWRad / TWO_PI, -wLimitTurns, wLimitTurns);
      spinUi.simPosTurns += spinUi.currentSpeedRps * subDt;
    }

    spinUi.currentIqRef = lastIqRef;
    spinUi.currentTorqueNm = Math.abs(lastTorque);
    spinUi.limitActive = saturated;
    spinUi.currentId = Math.sin(spinUi.elapsedSec * 4.0) * 0.015;
    spinUi.currentVq = spinUi.currentSpeedRps * 0.095 + spinUi.currentIq * 0.42;
    spinUi.busVoltageRead = (bench?.bus_voltage_v || 12.4) - Math.abs(spinUi.currentIq) * 0.08;
    spinUi.simRefPosTurns = effQRef / TWO_PI;
    spinUi.simRefVelRps = active.omega_ref / TWO_PI;

    const measPosRad = spinUi.simPosTurns * TWO_PI;
    const measVelRad = spinUi.currentSpeedRps * TWO_PI;
    state.watchdogRemainMs = Math.max(40, WATCHDOG_MS - Math.round(1000 / Math.max(10, state.txHz)) - 4);
    state.feedback.qValid = ctx.encoderValid && state.referenceValid;
    state.feedback.qOvf = Math.abs(measPosRad) > 4.0;
    state.feedback.wValid = ctx.encoderValid;
    state.feedback.wOvf = Math.abs(measVelRad) > 128.0;
    state.feedback.iqValid = ctx.encoderValid;
    state.feedback.iqOvf = Math.abs(spinUi.currentIq) > 8.0;
    state.feedback.measuredPosRad = measPosRad;
    state.feedback.measuredVelRadS = measVelRad;
    state.feedback.measuredIqA = spinUi.currentIq;

    return {
      iq: spinUi.currentIq,
      ref: lastIqRef,
      speedRps: ctx.encoderValid ? spinUi.currentSpeedRps : null,
      speedRef: ctx.encoderValid ? active.omega_ref / TWO_PI : null,
      posTurns: ctx.encoderValid ? spinUi.simPosTurns : null,
      posRef: ctx.encoderValid ? effQRef / TWO_PI : null,
    };
  }

  function formatFixed(val, digits) {
    const n = Number(val) || 0;
    const text = n.toFixed(digits);
    return Number(text) === 0 ? '0' : text.replace(/(\.\d*?[1-9])0+$/, '$1').replace(/\.0+$/, '');
  }

  function computeWireAndPreview(spinCtx) {
    const posRad = (spinCtx.posTurns || 0) * TWO_PI;
    const velRad = (spinCtx.speedRps || 0) * TWO_PI;
    const isCan = spinCtx.linkMode === 'can';
    const res = validate(state.draft, spinCtx.benchApplied, spinCtx.outerApplied, posRad, velRad, spinCtx.linkMode);
    const wireText = res.ok || !isCan ? (res.ok ? res.commandText : res.message) : (res.encoded?.ok ? res.encoded.hex : res.message);
    const stateTag = res.ok
      ? (res.torqueClamped ? '预检通过 · 已限幅' : '合法可发')
      : (isCan ? '拦截 · 保留上帧' : '拦截 · 保留上值');
    const stateCls = res.ok ? 'is-ok' : 'is-bad';
    const predText = res.ok
      ? `τ ${res.predictedTorqueNm >= 0 ? '+' : ''}${res.predictedTorqueNm.toFixed(3)} N·m`
      : '设定超限';
    const predSub = res.ok
      ? `Iq_cmd ${res.predictedIqA >= 0 ? '+' : ''}${res.predictedIqA.toFixed(2)} A`
      : (isCan ? '不发送 · 保持上帧' : '不下发 · 保持上值');
    return { res, wireText, stateTag, stateCls, predText, predSub };
  }

  function checkFieldValid(val, meta, isCan) {
    if (typeof val !== 'number' || !Number.isFinite(val)) {
      return { ok: false, label: '无效', text: `${meta.label} 必须为有限数` };
    }
    if (isCan) {
      const f = encodeField(val, meta);
      return { ok: f.ok, label: f.ok ? `→${formatFixed(f.quantized, meta.digits)}` : '→超界' };
    }
    if (!meta.signed && val < 0) {
      return { ok: false, label: '→负值' };
    }
    return { ok: true, label: '' };
  }

  function renderHero(spinCtx) {
    const busyLock = spinCtx.phase === 'stopping' || spinCtx.remoteActive || spinCtx.offline;
    const isRunning = spinCtx.phase === 'running';
    const isCan = spinCtx.linkMode === 'can';
    const { res, wireText, stateTag, stateCls, predText, predSub } = computeWireAndPreview(spinCtx);
    const protoBadge = isCan ? `0x${(0x100 + state.canNodeId).toString(16).toUpperCase()}` : 'UART';
    const protoTip = isCan
      ? '0x100 + node 实时帧：q16 | omega12 | Kp12 | Kd12 | tau_ff12'
      : '921600 USART1 串口文本命令：impedance q_ref omega_ref Kp Kd tau_ff';

    const presetsHtml = PRESETS.map((p) => {
      const cls = state.presetId === p.id ? 'is-active' : '';
      return `<button type="button" class="spin-chip-btn ${cls}" data-imp-preset="${escAttr(p.id)}" title="${escAttr(p.title)}" ${busyLock ? 'disabled' : ''}>${esc(p.label)}</button>`;
    }).join('');

    const cellsHtml = FIELD_ORDER.map((key) => {
      const meta = FIELD_META[key];
      const val = state.draft[key];
      const fChk = checkFieldValid(val, meta, isCan);
      const invalid = !fChk.ok || (!res.ok && res.field === key) ? 'is-invalid' : '';
      const badgeLabel = fChk.label || (!res.ok && res.field === key ? '→超限' : '');
      const b = getFieldBounds(key, spinCtx.linkMode, spinCtx.outerApplied);
      const minAttr = b.inputMin !== '' ? ` min="${b.inputMin}"` : '';
      const maxAttr = b.inputMax !== '' ? ` max="${b.inputMax}"` : '';
      const sliderVal = clamp(Number(val) || 0, b.sliderMin, b.sliderMax);
      const cellTitle = isCan
        ? `${meta.name} CAN 量程 [${meta.min}, ${Number(meta.max.toFixed(5))}] ${meta.unit}，1 LSB = 1/${meta.scale}`
        : `${meta.name} SI 浮点输入（${meta.unit}），按板端限值校验`;
      return `
        <div class="imp-field ${invalid}" data-imp-cell="${key}" title="${escAttr(cellTitle)}">
          <div class="imp-field-head">
            <label for="imp-in-${key}">${esc(meta.label)}</label>
            <small>${esc(meta.unit)}</small>
          </div>
          <div class="imp-field-ctrl">
            <input id="imp-in-${key}" type="number" data-imp-input="${key}"${minAttr}${maxAttr} step="any" value="${escAttr(String(val))}" ${busyLock ? 'disabled' : ''} />
            <span class="imp-quant" data-imp-live="quant-${key}" title="${isCan ? '定点量化实际入帧值' : '参数合法性状态'}">${esc(badgeLabel)}</span>
          </div>
          <input type="range" class="spin-slider imp-slider" data-imp-slider="${key}" min="${b.sliderMin}" max="${b.sliderMax}" step="${b.step}" value="${sliderVal}" aria-label="${escAttr(meta.name)}" ${busyLock ? 'disabled' : ''} />
        </div>
      `;
    }).join('');

    const pokeDisabled = !isRunning || busyLock;
    const cadenceHtml = [20, 50, 100]
      .map(
        (hz) =>
          `<button type="button" class="${state.txHz === hz ? 'active' : ''}" data-imp-hz="${hz}" ${spinCtx.remoteActive ? 'disabled' : ''}>${hz}Hz</button>`,
      )
      .join('');
    const stepOn = spinCtx.excitation === 'step';

    return `
      <div class="imp-hero">
        <div class="imp-preset-row">
          <div class="spin-presets" role="group" aria-label="阻抗实验预设">${presetsHtml}</div>
          <div class="imp-quick-actions">
            <button type="button" class="spin-chip-btn" data-imp-action="align-q" title="把 q_ref 设为当前实测位置，避免带静态偏置跃动" ${busyLock ? 'disabled' : ''}>对齐 q</button>
            <button type="button" class="spin-chip-btn" data-imp-action="poke" title="模拟外力轻拨转轴 0.4 s，观察弹簧回中与阻尼抑振" ${pokeDisabled ? 'disabled' : ''}>拨动转轴</button>
          </div>
        </div>
        <div class="imp-grid">
          ${cellsHtml}
          <div class="imp-field is-summary">
            <div class="imp-field-head">
              <span>理论输出</span>
              <small>τ / Iq</small>
            </div>
            <div class="imp-summary-val" data-imp-live="predOut">${esc(predText)}</div>
            <div class="imp-summary-sub" data-imp-live="predSub">${esc(predSub)}</div>
          </div>
        </div>
        <div class="imp-wire-bar" data-imp-live="wireTitle" title="${escAttr(protoTip)}">
          <span class="imp-wire-id" data-imp-live="wireProto">${esc(protoBadge)}</span>
          <code class="imp-wire-hex" data-imp-live="wireHex">${esc(wireText)}</code>
          <span class="imp-wire-pill ${stateCls}" data-imp-live="wireStatus">${esc(stateTag)}</span>
        </div>
        <div class="spin-duration-bar imp-cadence-bar">
          <div class="spin-inline">
            <span class="spin-zone-title">续期</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="指令续期频率">${cadenceHtml}</div>
            <span class="spin-duration-chip" data-imp-live="watchdogRemain">${isRunning ? `余量 ${state.watchdogRemainMs}ms` : `超时 ${WATCHDOG_MS}ms`}</span>
          </div>
          <div class="spin-inline">
            <span class="spin-zone-title">激励</span>
            <div class="segmented spin-compact-seg" role="group" aria-label="位置参考激励">
              <button type="button" class="${!stepOn ? 'active' : ''}" data-spin-excite="const" ${spinCtx.isBusy || spinCtx.remoteActive ? 'disabled' : ''}>恒定</button>
              <button type="button" class="${stepOn ? 'active' : ''}" data-spin-excite="step" ${spinCtx.isBusy || spinCtx.remoteActive ? 'disabled' : ''}>往复</button>
            </div>
          </div>
        </div>
      </div>
    `;
  }

  function renderParams(spinCtx) {
    const busy = !spinCtx.canEditRam;
    const isCan = spinCtx.linkMode === 'can';
    const dirty = spinCtx.isOuterDirty;
    const benchDirty = spinCtx.isBenchDirty;
    const anyDirty = dirty || benchDirty;
    const pCls = spinCtx.pInfo ? spinCtx.pInfo.cls : dirty ? 'is-dirty' : '';
    const pText = spinCtx.pInfo ? spinCtx.pInfo.text : dirty ? '待写入 RAM' : 'RAM 已读回';
    const o = spinCtx.outerDraft;
    const b = spinCtx.benchApplied;
    const benchSummary = `台架 ${b.bus_voltage_v} V · 限流 ${b.current_limit_a} A · 跳闸 ${b.trip_current_a} A · Kt ${b.torque_constant_nm_per_a} N·m/A${benchDirty ? '（待写入）' : ''}`;
    const saveTitle = anyDirty ? '存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash' : '将当前 RAM 全部参数与补偿表保存到模拟 Flash';
    const isoNote = isCan
      ? (window.guideUI?.canMode?.() === 'classic'
          ? 'CAN 2.0 模式未开放 0x100+node 阻抗帧（须切回 CAN FD 且设置 can_fd=1）'
          : '独立于串联/单环参数 · 关闭齿槽补偿与积分 · 仅合法五字段帧续期（心跳不续期）')
      : '独立于串联/单环 · 关齿槽与积分 · 浮点按板端限值校验 · 合法指令续期';

    return `
      <div class="spin-params-zone">
        <div class="spin-zone-head">
          <div class="spin-inline">
            <span class="spin-zone-title">阻抗边界</span>
            <span class="spin-sync-tag ${pCls}" data-spin-live="paramsStatus" role="status"><i></i><span>${esc(pText)}</span></span>
          </div>
          <div class="spin-zone-actions">
            <button type="button" class="quiet" data-spin-action="reset-params" ${busy ? 'disabled' : ''}>重置</button>
            <button type="button" data-spin-action="apply-params" ${busy || !dirty ? 'disabled' : ''}>写入 RAM</button>
            <button type="button" data-spin-action="save-flash" ${busy || anyDirty ? 'disabled' : ''} title="${escAttr(saveTitle)}">保存到 Flash</button>
          </div>
        </div>
        <div class="spin-ledger has-four">
          <div class="spin-cell">
            <div class="spin-cell-head"><label for="imp-ram-torque">力矩上限</label></div>
            <div class="spin-cell-ctrl">
              <input id="imp-ram-torque" type="number" data-spin-outer="torque_limit_nm" min="0.01" max="10" step="any" value="${o.torque_limit_nm}" ${busy ? 'disabled' : ''} />
              <small>N·m</small>
            </div>
          </div>
          <div class="spin-cell">
            <div class="spin-cell-head"><label for="imp-ram-vel">超速保护阈值</label></div>
            <div class="spin-cell-ctrl">
              <input id="imp-ram-vel" type="number" data-spin-outer="velocity_limit_turns_s" min="0.5" max="100" step="any" value="${o.velocity_limit_turns_s}" ${busy ? 'disabled' : ''} />
              <small>rev/s</small>
            </div>
          </div>
        </div>
        <div class="imp-iso-note">${isoNote}</div>
        <div class="spin-bench-line">
          <span class="spin-bench-summary" data-spin-live="benchSummary">${esc(benchSummary)}</span>
          <button type="button" class="quiet" data-spin-action="open-bench">台架参数…</button>
        </div>
      </div>
    `;
  }

  function bitPill(label, valid, ovf, checkOvf) {
    if (!valid) return `<span class="imp-fb-pill is-warn">${esc(label)} 无效</span>`;
    if (checkOvf && ovf) return `<span class="imp-fb-pill is-danger">${esc(label)} 溢出</span>`;
    return `<span class="imp-fb-pill is-ok">${esc(label)} 有效</span>`;
  }

  function renderFeedbackBarHtml(spinCtx) {
    const isCan = spinCtx.linkMode === 'can';
    const fbTitle = isCan
      ? `0x${(0x180 + state.canNodeId).toString(16).toUpperCase()} 反馈`
      : '921600 · stream 200Hz';
    const fb = state.feedback;
    const accPill = fb.accepted
      ? `<span class="imp-fb-pill is-ok">${isCan ? 'accepted=1' : 'ok=true'}</span>`
      : `<span class="imp-fb-pill is-danger">${isCan ? 'accepted=0 拒收' : 'ok=false 拒收'}</span>`;
    const kt = Math.max(0.01, Number(spinCtx.benchApplied?.torque_constant_nm_per_a) || 0.12);
    const measTau = (spinCtx.iq || 0) * kt;
    const cmdTau = spinCtx.torqueNm || 0;
    return `
      <span class="imp-fb-id">${fbTitle}</span>
      <div class="imp-fb-pills">
        ${accPill}
        ${bitPill('q', fb.qValid, fb.qOvf, isCan)}
        ${bitPill('ω', fb.wValid, fb.wOvf, isCan)}
        ${bitPill('Iq', fb.iqValid, fb.iqOvf, isCan)}
      </div>
      <span class="imp-fb-torque">τ_cmd ${cmdTau.toFixed(3)} · Kt·Iq ${measTau >= 0 ? '+' : ''}${measTau.toFixed(3)} N·m</span>
    `;
  }

  function renderFeedbackBar(spinCtx) {
    return `<div class="imp-fb-bar" data-imp-live="fbBar" aria-label="阻抗指令回执与观测状态">${renderFeedbackBarHtml(spinCtx)}</div>`;
  }

  function patchLiveDom(spinCtx) {
    const isCan = spinCtx.linkMode === 'can';
    const { res, wireText, stateTag, stateCls, predText, predSub } = computeWireAndPreview(spinCtx);
    const protoNode = document.querySelector('[data-imp-live="wireProto"]');
    const nextProto = isCan ? `0x${(0x100 + state.canNodeId).toString(16).toUpperCase()}` : 'UART';
    if (protoNode && protoNode.textContent !== nextProto) protoNode.textContent = nextProto;
    const hexNode = document.querySelector('[data-imp-live="wireHex"]');
    if (hexNode && hexNode.textContent !== wireText) hexNode.textContent = wireText;
    const statusNode = document.querySelector('[data-imp-live="wireStatus"]');
    if (statusNode) {
      statusNode.textContent = stateTag;
      statusNode.className = `imp-wire-pill ${stateCls}`;
    }
    const predNode = document.querySelector('[data-imp-live="predOut"]');
    if (predNode && predNode.textContent !== predText) predNode.textContent = predText;
    const predSubNode = document.querySelector('[data-imp-live="predSub"]');
    if (predSubNode && predSubNode.textContent !== predSub) predSubNode.textContent = predSub;
    const wdNode = document.querySelector('[data-imp-live="watchdogRemain"]');
    if (wdNode) {
      const text = spinCtx.phase === 'running' ? `余量 ${state.watchdogRemainMs}ms` : `超时 ${WATCHDOG_MS}ms`;
      if (wdNode.textContent !== text) wdNode.textContent = text;
    }
    for (let i = 0; i < FIELD_ORDER.length; i += 1) {
      const key = FIELD_ORDER[i];
      const fChk = checkFieldValid(state.draft[key], FIELD_META[key], isCan);
      const fieldRejected = !res.ok && res.field === key;
      const cell = document.querySelector(`[data-imp-cell="${key}"]`);
      if (cell) {
        cell.classList.toggle('is-invalid', !fChk.ok || fieldRejected);
      }
      const qNode = document.querySelector(`[data-imp-live="quant-${key}"]`);
      if (qNode) {
        const text = fChk.label || (fieldRejected ? '→超限' : '');
        if (qNode.textContent !== text) qNode.textContent = text;
      }
    }
    const fbBar = document.querySelector('[data-imp-live="fbBar"]');
    if (fbBar) fbBar.innerHTML = renderFeedbackBarHtml(spinCtx);
  }

  function selectPreset(id) {
    const p = PRESETS.find((it) => it.id === id);
    if (!p) return null;
    state.presetId = p.id;
    Object.assign(state.draft, p.values);
    return p;
  }

  function setFieldValue(key, rawNum) {
    if (!Object.hasOwn(FIELD_META, key)) return;
    state.presetId = '';
    state.draft[key] = rawNum;
  }

  function alignPosition(posTurns) {
    const meta = FIELD_META.q_ref;
    state.presetId = '';
    state.draft.q_ref = Number(clamp((posTurns || 0) * TWO_PI, meta.min, meta.max).toFixed(4));
  }

  function triggerDisturbance(nm = 0.08) {
    state.disturbNm = nm;
    state.disturbTicks = 2;
  }

  const api = {
    TWO_PI,
    WATCHDOG_MS,
    FIELD_META,
    FIELD_ORDER,
    PRESETS,
    state,
    getFieldBounds,
    formatSerialCommand,
    encodeCommand,
    decodeCommand,
    validate,
    applyDemoFlag,
    getBlocker,
    canStart,
    stepPhysics,
    renderHero,
    renderParams,
    renderFeedbackBar,
    patchLiveDom,
    selectPreset,
    setFieldValue,
    alignPosition,
    triggerDisturbance,
  };

  if (typeof root !== 'undefined') root.ImpedanceGuide = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof window !== 'undefined' ? window : globalThis);
