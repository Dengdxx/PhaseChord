/**
 * @file 外环参考曲线原型模块（串联/单环共用 1 kHz 解析轨迹、边界预检与跟随误差统计）。
 *
 * 对应规划的固件 1 kHz 外环参考发生器：
 * - 支持正弦（sine）、三角/梯形速度三角（triangle）、线性扫频（chirp）
 * - 统一采用 C² 汉宁软起振包络，保证 t=0 处位置/速度/加速度零冲击起步
 * - 计算稳态跟随误差 Peak / RMS，并对正弦稳态段执行最小二乘谐波解调得到幅值比与相位滞后
 */
((root) => {
  'use strict';

  const TWO_PI = Math.PI * 2;
  const CURVE_TYPES = Object.freeze(['sine', 'triangle', 'chirp']);
  const TRI_EDGE_RATIO = 0.2;

  const PRESETS = Object.freeze({
    pos: [
      { id: 'slow', label: '慢速 0.2Hz', title: '低频正弦/三角：±0.5 rev · 0.2 Hz，观察低速换向摩擦与齿槽', values: { posAmpTurns: 0.5, freqHz: 0.2 } },
      { id: 'std', label: '标准 0.5Hz', title: '中频跟随：±0.5 rev · 0.5 Hz，对比有/无前馈的相位滞后', values: { posAmpTurns: 0.5, freqHz: 0.5 } },
      { id: 'fast', label: '高频 2Hz', title: '较高带宽：±0.25 rev · 2.0 Hz，测试位置环带宽与加速度前馈', values: { posAmpTurns: 0.25, freqHz: 2.0 } },
    ],
    vel: [
      { id: 'zero', label: '过零 ±3', title: '零偏置正反往复：0 ± 3 rev/s · 0.5 Hz，暴露过零静摩擦死区', values: { velAmpRps: 3.0, velBiasRps: 0.0, freqHz: 0.5 } },
      { id: 'bias', label: '偏置 4±2', title: '直流偏置避开零速：4 ± 2 rev/s · 0.8 Hz，观察纯线性速度环跟随', values: { velAmpRps: 2.0, velBiasRps: 4.0, freqHz: 0.8 } },
      { id: 'fast', label: '高频 2Hz', title: '2 Hz 速度跟随：3 ± 2 rev/s · 2.0 Hz，测试速度环响应与惯量前馈', values: { velAmpRps: 2.0, velBiasRps: 3.0, freqHz: 2.0 } },
    ],
    chirp: [
      { id: 'std', label: '0.2→3Hz', title: '线性扫频 0.2 → 3.0 Hz，观察闭环幅值衰减与谐振', values: { posAmpTurns: 0.12, velAmpRps: 2.5, velBiasRps: 0.0, chirpStartHz: 0.2, chirpEndHz: 3.0 } },
      { id: 'wide', label: '0.2→6Hz', title: '宽频扫频 0.2 → 6.0 Hz，测试外环带宽与限流边界', values: { posAmpTurns: 0.12, velAmpRps: 2.5, velBiasRps: 3.0, chirpStartHz: 0.2, chirpEndHz: 6.0 } },
    ],
  });

  const FIELD_META = Object.freeze({
    posAmpTurns: { label: '幅值 ±A', unit: 'rev', min: 0.05, max: 5.0, step: 0.05, sliderMin: 0.05, sliderMax: 3.0, digits: 2 },
    velAmpRps: { label: '幅值 ±A', unit: 'rev/s', min: 0.2, max: 30.0, step: 0.2, sliderMin: 0.2, sliderMax: 15.0, digits: 2 },
    velBiasRps: { label: '偏置', unit: 'rev/s', min: -30.0, max: 30.0, step: 0.2, sliderMin: -12.0, sliderMax: 12.0, digits: 2 },
    freqHz: { label: '频率 f', unit: 'Hz', min: 0.05, max: 10.0, step: 0.05, sliderMin: 0.05, sliderMax: 5.0, digits: 2 },
    chirpStartHz: { label: '起频', unit: 'Hz', min: 0.05, max: 5.0, step: 0.05, sliderMin: 0.05, sliderMax: 3.0, digits: 2 },
    chirpEndHz: { label: '止频', unit: 'Hz', min: 0.1, max: 15.0, step: 0.1, sliderMin: 0.2, sliderMax: 10.0, digits: 2 },
  });

  const state = {
    posAmpTurns: 0.5,
    velAmpRps: 3.0,
    velBiasRps: 0.0,
    freqHz: 0.5,
    chirpStartHz: 0.2,
    chirpEndHz: 3.0,
    feedforward: true,
    rampSec: 0.4,
    presetId: 'std',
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

  function formatCompact(val, digits = 3) {
    const n = Number(val);
    if (!Number.isFinite(n)) return '0';
    if (Math.abs(n) < 1e-9) return '0';
    return Number(n.toFixed(digits)).toString();
  }

  function isCurveExcitation(excitation) {
    return CURVE_TYPES.includes(excitation);
  }

  function hannEnvelope(tSec, rampSec) {
    const ramp = Math.max(0, Number(rampSec) || 0);
    if (ramp <= 0 || tSec >= ramp) {
      return { w: 1, wd: 0, wdd: 0, inSteady: true };
    }
    if (tSec <= 0) {
      const k = Math.PI / ramp;
      return { w: 0, wd: 0, wdd: 0.5 * k * k, inSteady: false };
    }
    const k = Math.PI / ramp;
    const angle = k * tSec;
    return {
      w: 0.5 * (1 - Math.cos(angle)),
      wd: 0.5 * k * Math.sin(angle),
      wdd: 0.5 * k * k * Math.cos(angle),
      inSteady: false,
    };
  }

  // 解析梯形速度周期三角波：C¹ 位置连续、有限拐角加速度 ±Vc / τe，g(0)=0，峰值 ±A。
  function evalTrapezoidPositionWave(tSec, amp, freq) {
    const period = 1 / Math.max(1e-4, freq);
    const tau = ((tSec % period) + period) % period;
    const te = (TRI_EDGE_RATIO * period) / 4;
    const vc = (4 * freq * amp) / (1 - 0.5 * TRI_EDGE_RATIO);
    const ac = vc / Math.max(1e-9, te);
    const q1 = period / 4 - te;
    const q2 = period / 4 + te;
    const q3 = (3 * period) / 4 - te;
    const q4 = (3 * period) / 4 + te;

    if (tau < q1) {
      return { g: vc * tau, gd: vc, gdd: 0 };
    }
    if (tau < q2) {
      const d = tau - q1;
      return { g: vc * q1 + vc * d - 0.5 * ac * d * d, gd: vc - ac * d, gdd: -ac };
    }
    if (tau < q3) {
      const d = tau - q2;
      return { g: vc * q1 - vc * d, gd: -vc, gdd: 0 };
    }
    if (tau < q4) {
      const d = tau - q3;
      return { g: -vc * q1 - vc * d + 0.5 * ac * d * d, gd: -vc + ac * d, gdd: ac };
    }
    const d = tau - q4;
    return { g: -vc * q1 + vc * d, gd: vc, gdd: 0 };
  }

  function evalNormalizedTriangleWave(tSec, freq) {
    const u = ((tSec * freq) % 1 + 1) % 1;
    if (u < 0.25) return { y: 4 * u, yd: 4 * freq };
    if (u < 0.75) return { y: 2 - 4 * u, yd: -4 * freq };
    return { y: 4 * u - 4, yd: 4 * freq };
  }

  /** 计算指定时刻的解析参考曲线状态（位置/速度/加速度及瞬时频率）。 */
  function evaluate(excitation, outerCmd, tSec, durationSec = 10.0, curveState = state) {
    const cs = curveState || state;
    const isVel = outerCmd === 'vel';
    const rampSec = Math.max(0, Number(cs.rampSec) || 0);
    const t = Math.max(0, Number(tSec) || 0);
    const amp = Math.max(0, Number(isVel ? cs.velAmpRps : cs.posAmpTurns) || 0);
    const bias = isVel ? (Number(cs.velBiasRps) || 0) : 0;

    if (excitation === 'chirp') {
      const tsSpan = Math.max(1.0, Number(durationSec) || 10.0);
      const ts = t <= 0 ? 0 : t <= tsSpan ? t : t % tsSpan;
      const f0 = Math.max(0.05, Number(cs.chirpStartHz) || 0.2);
      const f1 = Math.max(f0 + 0.01, Number(cs.chirpEndHz) || 3.0);
      const k = (f1 - f0) / tsSpan;
      const instHz = f0 + k * ts;
      const phi = TWO_PI * (f0 * ts + 0.5 * k * ts * ts);
      const phid = TWO_PI * instHz;
      const phidd = TWO_PI * k;
      const env = hannEnvelope(ts, rampSec);

      if (isVel) {
        const vb = bias + amp * Math.sin(phi);
        const vbd = amp * phid * Math.cos(phi);
        return {
          pos: null,
          vel: env.w * vb,
          acc: env.wd * vb + env.w * vbd,
          instHz,
          inSteady: env.inSteady,
        };
      }
      const sinP = Math.sin(phi);
      const cosP = Math.cos(phi);
      const g = amp * sinP;
      const gd = amp * phid * cosP;
      const gdd = amp * (phidd * cosP - phid * phid * sinP);
      return {
        pos: env.w * g,
        vel: env.wd * g + env.w * gd,
        acc: env.wdd * g + 2 * env.wd * gd + env.w * gdd,
        instHz,
        inSteady: env.inSteady,
      };
    }

    const freq = Math.max(0.05, Number(cs.freqHz) || 0.5);
    const env = hannEnvelope(t, rampSec);

    if (excitation === 'triangle') {
      if (isVel) {
        const tri = evalNormalizedTriangleWave(t, freq);
        const vb = bias + amp * tri.y;
        const vbd = amp * tri.yd;
        return {
          pos: null,
          vel: env.w * vb,
          acc: env.wd * vb + env.w * vbd,
          instHz: freq,
          inSteady: env.inSteady,
        };
      }
      const triPos = evalTrapezoidPositionWave(t, amp, freq);
      return {
        pos: env.w * triPos.g,
        vel: env.wd * triPos.g + env.w * triPos.gd,
        acc: env.wdd * triPos.g + 2 * env.wd * triPos.gd + env.w * triPos.gdd,
        instHz: freq,
        inSteady: env.inSteady,
      };
    }

    // 默认正弦（sine）
    const omega = TWO_PI * freq;
    const sinW = Math.sin(omega * t);
    const cosW = Math.cos(omega * t);
    if (isVel) {
      const vb = bias + amp * sinW;
      const vbd = amp * omega * cosW;
      return {
        pos: null,
        vel: env.w * vb,
        acc: env.wd * vb + env.w * vbd,
        instHz: freq,
        inSteady: env.inSteady,
      };
    }
    const g = amp * sinW;
    const gd = amp * omega * cosW;
    const gdd = -amp * omega * omega * sinW;
    return {
      pos: env.w * g,
      vel: env.wd * g + env.w * gd,
      acc: env.wdd * g + 2 * env.wd * gd + env.w * gdd,
      instHz: freq,
      inSteady: env.inSteady,
    };
  }

  function buildWireCommand(excitation, outerCmd, durationSec, cs) {
    const modeTag = outerCmd === 'vel' ? 'vel' : 'pos';
    const ffTag = cs.feedforward ? 'ff=1' : 'ff=0';
    if (excitation === 'chirp') {
      const amp = outerCmd === 'vel' ? cs.velAmpRps : cs.posAmpTurns;
      const dur = Math.max(1.0, Number(durationSec) || 10.0);
      if (outerCmd === 'vel') {
        return `ref chirp vel ${formatCompact(amp)} ${formatCompact(cs.chirpStartHz)} ${formatCompact(cs.chirpEndHz)} ${formatCompact(dur, 1)} ${formatCompact(cs.velBiasRps)} ${ffTag}`;
      }
      return `ref chirp pos ${formatCompact(amp)} ${formatCompact(cs.chirpStartHz)} ${formatCompact(cs.chirpEndHz)} ${formatCompact(dur, 1)} ${ffTag}`;
    }
    const typeTag = excitation === 'triangle' ? 'tri' : 'sine';
    if (outerCmd === 'vel') {
      return `ref ${typeTag} vel ${formatCompact(cs.velAmpRps)} ${formatCompact(cs.freqHz)} ${formatCompact(cs.velBiasRps)} ${ffTag}`;
    }
    return `ref ${typeTag} pos ${formatCompact(cs.posAmpTurns)} ${formatCompact(cs.freqHz)} ${ffTag}`;
  }

  /** 按串联/单环限值预检参考曲线，返回峰值速度/加速度、拦截状态与 1 kHz 协议预览文本。 */
  function validate(excitation, outerCmd, outerApplied, outerLoopMode, durationSec = 10.0, curveState = state) {
    const cs = curveState || state;
    const isVel = outerCmd === 'vel';
    const cascade = Number(outerLoopMode) === 1;
    const amp = Number(isVel ? cs.velAmpRps : cs.posAmpTurns);
    const bias = isVel ? Number(cs.velBiasRps) : 0;
    const freq = Number(cs.freqHz);
    const f0 = Number(cs.chirpStartHz);
    const f1 = Number(cs.chirpEndHz);
    const tsSpan = Math.max(1.0, Number(durationSec) || 10.0);
    const cmdText = buildWireCommand(excitation, outerCmd, tsSpan, cs);

    const fail = (field, code, message, peakPos = 0, peakVel = 0, peakAcc = 0) => ({
      ok: false,
      field,
      code,
      message,
      warn: '',
      commandText: cmdText,
      peakPos,
      peakVel,
      peakAcc,
    });

    const ampField = isVel ? 'velAmpRps' : 'posAmpTurns';
    if (!Number.isFinite(amp) || amp <= 0) {
      return fail(ampField, 'ref_amp', '幅值必须大于 0');
    }
    if (isVel && !Number.isFinite(bias)) {
      return fail('velBiasRps', 'ref_bias', '偏置中心必须为有限数');
    }
    if (excitation === 'chirp') {
      if (!Number.isFinite(f0) || f0 < 0.05 || f0 > 15) {
        return fail('chirpStartHz', 'ref_freq', '起始频率须在 [0.05, 15] Hz 内');
      }
      if (!Number.isFinite(f1) || f1 < 0.05 || f1 > 15) {
        return fail('chirpEndHz', 'ref_freq', '终止频率须在 [0.05, 15] Hz 内');
      }
      if (f1 <= f0) {
        return fail('chirpEndHz', 'ref_chirp_order', '扫频终止频率须高于起始频率');
      }
    } else if (!Number.isFinite(freq) || freq < 0.05 || freq > 15) {
      return fail('freqHz', 'ref_freq', '频率须在 [0.05, 15] Hz 内');
    }

    let peakPos = isVel ? 0 : amp;
    let peakVel = 0;
    let peakAcc = 0;

    if (excitation === 'chirp') {
      const fMax = Math.max(f0, f1);
      const omegaMax = TWO_PI * fMax;
      const k = (f1 - f0) / tsSpan;
      if (isVel) {
        peakVel = Math.abs(bias) + amp;
        peakAcc = omegaMax * amp;
      } else {
        peakVel = omegaMax * amp;
        peakAcc = omegaMax * omegaMax * amp + TWO_PI * k * amp;
      }
    } else if (excitation === 'triangle') {
      if (isVel) {
        peakVel = Math.abs(bias) + amp;
        peakAcc = 4 * freq * amp;
      } else {
        const period = 1 / freq;
        const te = (TRI_EDGE_RATIO * period) / 4;
        const vc = (4 * freq * amp) / (1 - 0.5 * TRI_EDGE_RATIO);
        peakVel = vc;
        peakAcc = vc / te;
      }
    } else {
      const omega = TWO_PI * freq;
      if (isVel) {
        peakVel = Math.abs(bias) + amp;
        peakAcc = omega * amp;
      } else {
        peakVel = omega * amp;
        peakAcc = omega * omega * amp;
      }
    }

    const hardVel = Number(outerApplied?.velocity_limit_turns_s) || 0;
    const trajVel = Number(outerApplied?.trajectory_velocity_turns_s) || 0;
    const trajAcc = Number(outerApplied?.trajectory_accel_turns_s2) || 0;
    const badFreqField = excitation === 'chirp' ? 'chirpEndHz' : 'freqHz';

    if (!isVel && cascade) {
      if (trajVel > 0 && !(peakVel < trajVel)) {
        return fail(
          badFreqField,
          'trajectory_velocity_turns_s',
          `峰值速度 v_pk ${peakVel.toFixed(2)} rev/s ≥ 移动限速 ${trajVel.toFixed(2)} rev/s`,
          peakPos,
          peakVel,
          peakAcc,
        );
      }
      if (hardVel > 0 && !(peakVel < hardVel)) {
        return fail(
          badFreqField,
          'velocity_limit',
          `峰值速度 v_pk ${peakVel.toFixed(2)} rev/s ≥ 超速阈值 ${hardVel.toFixed(2)} rev/s`,
          peakPos,
          peakVel,
          peakAcc,
        );
      }
    } else if (!isVel) {
      if (hardVel > 0 && peakVel > hardVel) {
        return fail(
          badFreqField,
          'velocity_limit',
          `峰值速度 v_pk ${peakVel.toFixed(2)} rev/s > 超速阈值 ${hardVel.toFixed(2)} rev/s`,
          peakPos,
          peakVel,
          peakAcc,
        );
      }
    } else {
      const tooFast = cascade ? !(peakVel < hardVel) : peakVel > hardVel;
      if (hardVel > 0 && tooFast) {
        return fail(
          ampField,
          'velocity_limit',
          `峰值速度 v_pk ${peakVel.toFixed(2)} rev/s ${cascade ? '≥' : '>'} 超速阈值 ${hardVel.toFixed(2)} rev/s`,
          peakPos,
          peakVel,
          peakAcc,
        );
      }
    }

    let warn = '';
    if (trajAcc > 0 && peakAcc > trajAcc * 1.05) {
      warn = `峰值加速度 ${peakAcc.toFixed(1)} rev/s² 高于轨迹加速度 ${trajAcc.toFixed(1)}，可能触及限矩`;
    }

    return {
      ok: true,
      field: '',
      code: '',
      message: '',
      warn,
      commandText: cmdText,
      peakPos,
      peakVel,
      peakAcc,
    };
  }

  // 求解 3×3 线性方程组 A·x = b（高斯消元），用于 [1, sin(ωt), cos(ωt)] 基频最小二乘解调。
  function solve3x3(A, b) {
    const m = [
      [A[0][0], A[0][1], A[0][2], b[0]],
      [A[1][0], A[1][1], A[1][2], b[1]],
      [A[2][0], A[2][1], A[2][2], b[2]],
    ];
    for (let col = 0; col < 3; col += 1) {
      let piv = col;
      for (let r = col + 1; r < 3; r += 1) {
        if (Math.abs(m[r][col]) > Math.abs(m[piv][col])) piv = r;
      }
      if (Math.abs(m[piv][col]) < 1e-12) return null;
      if (piv !== col) {
        const tmp = m[col];
        m[col] = m[piv];
        m[piv] = tmp;
      }
      const div = m[col][col];
      for (let j = col; j < 4; j += 1) m[col][j] /= div;
      for (let r = 0; r < 3; r += 1) {
        if (r === col) continue;
        const factor = m[r][col];
        for (let j = col; j < 4; j += 1) m[r][j] -= factor * m[col][j];
      }
    }
    return [m[0][3], m[1][3], m[2][3]];
  }

  // samples 已由 computeMetrics 筛为参考、实测和时间均有限的稳态样点。
  function fitHarmonicPair(samples, omega) {
    let n = 0;
    let s1 = 0, s2 = 0, c1 = 0, c2 = 0, sc = 0;
    const ref = [0, 0, 0];
    const val = [0, 0, 0];
    for (let i = 0; i < samples.length; i += 1) {
      const pt = samples[i];
      const th = omega * pt.t;
      const sn = Math.sin(th);
      const cs = Math.cos(th);
      n += 1;
      s1 += sn;
      c1 += cs;
      s2 += sn * sn;
      c2 += cs * cs;
      sc += sn * cs;
      ref[0] += pt.ref;
      ref[1] += pt.ref * sn;
      ref[2] += pt.ref * cs;
      val[0] += pt.val;
      val[1] += pt.val * sn;
      val[2] += pt.val * cs;
    }
    if (n < 6) return null;
    const matrix = [
      [n, s1, c1],
      [s1, s2, sc],
      [c1, sc, c2],
    ];
    const reference = solve3x3(matrix, ref);
    const measured = solve3x3(matrix, val);
    if (!reference || !measured) return null;
    const fit = (coeffs) => ({ dc: coeffs[0], sin: coeffs[1], cos: coeffs[2] });
    return { ref: fit(reference), val: fit(measured) };
  }

  /** 统计本轮运行稳态段跟随误差（Peak / RMS / 正弦幅值比与相位滞后）。 */
  function computeMetrics(samples, excitation, outerCmd, curveState = state) {
    const cs = curveState || state;
    const valid = [];
    const rampSec = Math.max(0, Number(cs.rampSec) || 0);
    for (let i = 0; i < (samples?.length || 0); i += 1) {
      const s = samples[i];
      if (s && Number.isFinite(s.t) && Number.isFinite(s.val) && Number.isFinite(s.ref)) {
        valid.push(s);
      }
    }
    if (valid.length === 0) {
      return {
        count: 0,
        steadyCount: 0,
        peakErr: null,
        rmsErr: null,
        ampRatioPct: null,
        phaseLagDeg: null,
        phaseLagMs: null,
        saturated: false,
      };
    }

    const steady = valid.filter((s) => s.t >= rampSec);
    const active = steady.length >= 8 ? steady : valid;

    let peakErr = 0;
    let sumSq = 0;
    let saturated = false;
    for (let i = 0; i < active.length; i += 1) {
      const e = active[i].val - active[i].ref;
      const absE = Math.abs(e);
      if (absE > peakErr) peakErr = absE;
      sumSq += e * e;
      if (active[i].limited) saturated = true;
    }
    const rmsErr = Math.sqrt(sumSq / active.length);

    let ampRatioPct = null;
    let phaseLagDeg = null;
    let phaseLagMs = null;
    const freq = Math.max(0.05, Number(cs.freqHz) || 0.5);
    const steadySpan = active.length >= 2 ? active[active.length - 1].t - active[0].t : 0;

    if (excitation === 'sine' && steady.length >= 10 && steadySpan >= 0.75 / freq) {
      const omega = TWO_PI * freq;
      const fits = fitHarmonicPair(steady, omega);
      if (fits) {
        const fitRef = fits.ref;
        const fitVal = fits.val;
        const refAmp = Math.hypot(fitRef.sin, fitRef.cos);
        const valAmp = Math.hypot(fitVal.sin, fitVal.cos);
        if (refAmp > 1e-6) {
          ampRatioPct = (valAmp / refAmp) * 100;
          const phiRef = Math.atan2(-fitRef.cos, fitRef.sin);
          const phiVal = Math.atan2(-fitVal.cos, fitVal.sin);
          let lagRad = phiVal - phiRef;
          while (lagRad <= -Math.PI) lagRad += TWO_PI;
          while (lagRad > Math.PI) lagRad -= TWO_PI;
          phaseLagDeg = (lagRad * 180) / Math.PI;
          phaseLagMs = (lagRad / omega) * 1000;
        }
      }
    }

    return {
      count: valid.length,
      steadyCount: steady.length,
      peakErr,
      rmsErr,
      ampRatioPct,
      phaseLagDeg,
      phaseLagMs,
      saturated,
    };
  }

  function getPresetsFor(excitation, outerCmd) {
    if (excitation === 'chirp') return PRESETS.chirp;
    return outerCmd === 'vel' ? PRESETS.vel : PRESETS.pos;
  }

  function getFieldKeys(excitation, outerCmd) {
    if (excitation === 'chirp') {
      return outerCmd === 'vel'
        ? ['velAmpRps', 'chirpStartHz', 'chirpEndHz', 'velBiasRps']
        : ['posAmpTurns', 'chirpStartHz', 'chirpEndHz'];
    }
    return outerCmd === 'vel'
      ? ['velAmpRps', 'freqHz', 'velBiasRps']
      : ['posAmpTurns', 'freqHz'];
  }

  function renderPresetButtons(excitation, outerCmd, locked) {
    const list = getPresetsFor(excitation, outerCmd);
    return list
      .map((p) => {
        const cls = state.presetId === p.id ? 'is-active' : '';
        return `<button type="button" class="spin-chip-btn ${cls}" data-ref-preset="${escAttr(p.id)}" title="${escAttr(p.title)}" ${locked ? 'disabled' : ''}>${esc(p.label)}</button>`;
      })
      .join('');
  }

  function renderCurveHero(ctx) {
    const excitation = ctx.excitation;
    const outerCmd = ctx.outerCmd;
    const locked = Boolean(ctx.locked);
    const check = validate(excitation, outerCmd, ctx.outerApplied, ctx.outerLoopMode, ctx.durationSec, state);
    const keys = getFieldKeys(excitation, outerCmd);
    const isVel = outerCmd === 'vel';

    const cellsHtml = keys
      .map((key) => {
        const meta = FIELD_META[key];
        const val = state[key];
        const invalid = !check.ok && check.field === key ? 'is-invalid' : '';
        const sliderMax = key === 'velAmpRps' || key === 'velBiasRps'
          ? Math.max(meta.sliderMax, Math.min(meta.max, Number(ctx.outerApplied?.velocity_limit_turns_s) || meta.sliderMax))
          : meta.sliderMax;
        const sliderMin = key === 'velBiasRps' ? -sliderMax : meta.sliderMin;
        const sliderVal = clamp(Number(val) || 0, sliderMin, sliderMax);
        return `
          <div class="imp-field ref-field ${invalid}" data-ref-cell="${key}">
            <div class="imp-field-head">
              <label for="ref-in-${key}">${esc(meta.label)}</label>
              <small>${esc(meta.unit)}</small>
            </div>
            <div class="imp-field-ctrl">
              <input id="ref-in-${key}" type="number" data-ref-input="${key}" min="${meta.min}" max="${meta.max}" step="any" value="${escAttr(formatCompact(val, 4))}" ${locked ? 'disabled' : ''} />
              <span class="imp-quant" data-ref-live="quant-${key}">${invalid ? '→超限' : ''}</span>
            </div>
            <input type="range" class="spin-slider imp-slider" data-ref-slider="${key}" min="${sliderMin}" max="${sliderMax}" step="${meta.step}" value="${sliderVal}" aria-label="${escAttr(meta.label)}" ${locked ? 'disabled' : ''} />
          </div>
        `;
      })
      .join('');

    const showSummaryCard = keys.length < 3;
    const peakMain = `v_pk ${check.peakVel.toFixed(2)} rev/s`;
    const peakSub = `a_pk ${check.peakAcc.toFixed(1)} rev/s²`;
    const summaryHtml = showSummaryCard
      ? `
        <div class="imp-field is-summary ref-summary">
          <div class="imp-field-head">
            <span>曲线包络</span>
            <small>峰值速度 / 加速度</small>
          </div>
          <div class="imp-summary-val" data-ref-live="peakVel">${esc(peakMain)}</div>
          <div class="imp-summary-sub" data-ref-live="peakAcc">${esc(peakSub)}</div>
        </div>
      `
      : '';

    const wireTone = !check.ok ? 'is-bad' : check.warn ? 'is-warn' : 'is-ok';
    const wireBadge = !check.ok ? '拦截 · 超限' : check.warn ? '留意加速度' : '合法可发';
    const gridCls = keys.length === 4 ? 'ref-grid has-four' : 'ref-grid';

    return `
      <div class="ref-hero">
        <div class="${gridCls}">
          ${cellsHtml}
          ${summaryHtml}
        </div>
        <div class="imp-wire-bar ref-wire-bar" title="板载 1 kHz 参考发生器指令与边界预检">
          <span class="imp-wire-id">1kHz 板载</span>
          <code class="imp-wire-hex" data-ref-live="wireCmd">${esc(check.commandText)}</code>
          ${!showSummaryCard ? `<span class="ref-wire-peaks" data-ref-live="wirePeaks">v_pk ${check.peakVel.toFixed(1)} · a_pk ${check.peakAcc.toFixed(0)}</span>` : ''}
          <span class="imp-wire-pill ${wireTone}" data-ref-live="wireStatus">${esc(wireBadge)}</span>
        </div>
      </div>
    `;
  }

  function renderMetricsBarHtml(ctx) {
    const m = ctx.metrics || {};
    const isVel = ctx.outerCmd === 'vel';
    const unit = isVel ? 'rev/s' : 'rev';
    const digits = isVel ? 2 : 3;
    const typeName = ctx.excitation === 'triangle' ? '三角' : ctx.excitation === 'chirp' ? '扫频' : '正弦';
    const ffTag = state.feedforward ? '前馈开' : '纯反馈';
    const peakText = Number.isFinite(m.peakErr) ? `±${m.peakErr.toFixed(digits)} ${unit}` : '--';
    const rmsText = Number.isFinite(m.rmsErr) ? `${m.rmsErr.toFixed(digits)} ${unit}` : '--';
    const lagText = Number.isFinite(m.phaseLagDeg) && Number.isFinite(m.phaseLagMs)
      ? `${m.phaseLagDeg >= 0 ? '+' : ''}${m.phaseLagDeg.toFixed(1)}° (${m.phaseLagMs.toFixed(0)} ms)`
      : '--';
    const ampText = Number.isFinite(m.ampRatioPct) ? `${m.ampRatioPct.toFixed(1)}%` : '--';

    const winBtns = [5, 10, 30]
      .map(
        (sec) =>
          `<button type="button" class="${ctx.scopeWindowSec === sec ? 'active' : ''}" data-ref-window="${sec}">${sec}s</button>`,
      )
      .join('');
    const errActive = ctx.showErrorTrack ? 'is-on' : '';

    return `
      <div class="ref-metrics-top">
        <div class="ref-metrics-head">
          <span class="ref-tag">${esc(typeName)} · ${esc(ffTag)}</span>
          ${m.saturated ? '<span class="imp-fb-pill is-warn">触及限幅</span>' : ''}
        </div>
        <div class="ref-scope-tools">
          <div class="segmented spin-compact-seg" role="group" aria-label="时间窗长度">${winBtns}</div>
          <button type="button" class="spin-ff-btn ${errActive}" data-ref-action="toggle-error-track" title="在底部叠加第 4 轨实时跟随误差放大图">误差轨</button>
        </div>
      </div>
      <div class="ref-metric-pills">
        <span class="ref-metric-pill" title="稳态段绝对跟随误差峰值">Peak <strong>${esc(peakText)}</strong></span>
        <span class="ref-metric-pill" title="稳态段跟随误差均方根">RMS <strong>${esc(rmsText)}</strong></span>
        ${
          ctx.excitation === 'sine'
            ? `<span class="ref-metric-pill" title="实测相对参考的基频相位滞后">滞后 <strong>${esc(lagText)}</strong></span>
               <span class="ref-metric-pill" title="实测相对参考的基频幅值比">幅比 <strong>${esc(ampText)}</strong></span>`
            : ''
        }
      </div>
    `;
  }

  function renderMetricsBar(ctx) {
    return `<div class="imp-fb-bar ref-metrics-bar" data-ref-live="metricsBar" aria-label="参考曲线跟随误差指标">${renderMetricsBarHtml(ctx)}</div>`;
  }

  function patchLiveDom(ctx) {
    const check = validate(ctx.excitation, ctx.outerCmd, ctx.outerApplied, ctx.outerLoopMode, ctx.durationSec, state);
    const wireCmd = document.querySelector('[data-ref-live="wireCmd"]');
    if (wireCmd && wireCmd.textContent !== check.commandText) wireCmd.textContent = check.commandText;

    const peaksText = `v_pk ${check.peakVel.toFixed(1)} · a_pk ${check.peakAcc.toFixed(0)}`;
    const wirePeaks = document.querySelector('[data-ref-live="wirePeaks"]');
    if (wirePeaks && wirePeaks.textContent !== peaksText) wirePeaks.textContent = peaksText;

    const peakVelEl = document.querySelector('[data-ref-live="peakVel"]');
    const peakVelStr = `v_pk ${check.peakVel.toFixed(2)} rev/s`;
    if (peakVelEl && peakVelEl.textContent !== peakVelStr) peakVelEl.textContent = peakVelStr;

    const peakAccEl = document.querySelector('[data-ref-live="peakAcc"]');
    const peakAccStr = `a_pk ${check.peakAcc.toFixed(1)} rev/s²`;
    if (peakAccEl && peakAccEl.textContent !== peakAccStr) peakAccEl.textContent = peakAccStr;

    const wireTone = !check.ok ? 'is-bad' : check.warn ? 'is-warn' : 'is-ok';
    const wireBadge = !check.ok ? '拦截 · 超限' : check.warn ? '留意加速度' : '合法可发';
    const wireStatus = document.querySelector('[data-ref-live="wireStatus"]');
    if (wireStatus) {
      wireStatus.textContent = wireBadge;
      wireStatus.className = `imp-wire-pill ${wireTone}`;
    }

    const keys = getFieldKeys(ctx.excitation, ctx.outerCmd);
    for (let i = 0; i < keys.length; i += 1) {
      const k = keys[i];
      const bad = !check.ok && check.field === k;
      const cell = document.querySelector(`[data-ref-cell="${k}"]`);
      if (cell) cell.classList.toggle('is-invalid', bad);
      const qNode = document.querySelector(`[data-ref-live="quant-${k}"]`);
      if (qNode) qNode.textContent = bad ? '→超限' : '';
    }

    const metricsBar = document.querySelector('[data-ref-live="metricsBar"]');
    if (metricsBar) {
      metricsBar.innerHTML = renderMetricsBarHtml(ctx);
    }
  }

  function selectPreset(id, excitation, outerCmd) {
    const list = getPresetsFor(excitation, outerCmd);
    const p = list.find((it) => it.id === id);
    if (!p) return null;
    state.presetId = p.id;
    Object.assign(state, p.values);
    return p;
  }

  function setFieldValue(key, rawNum) {
    if (!Object.hasOwn(FIELD_META, key)) return;
    state.presetId = '';
    state[key] = rawNum;
  }

  const api = {
    TWO_PI,
    CURVE_TYPES,
    PRESETS,
    FIELD_META,
    state,
    isCurveExcitation,
    evaluate,
    validate,
    computeMetrics,
    getPresetsFor,
    getFieldKeys,
    renderPresetButtons,
    renderCurveHero,
    renderMetricsBar,
    patchLiveDom,
    selectPreset,
    setFieldValue,
  };

  if (typeof root !== 'undefined') root.RefCurveGuide = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof window !== 'undefined' ? window : globalThis);
