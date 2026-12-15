/**
 * @file 电机音频顶层页原型脚本（对应 PR #18 固件 4 通道音频注入与提示音序列）。
 *
 * 采用紧凑等高双列布局：顶部共享设备状态与三栏安全预算；左侧统一参数直发栏、
 * 快捷音阶/和弦与 2×2 四通道监视；右侧合并为内置提示音与协议状态页脚。
 */
(() => {
  'use strict';

  const CHANNEL_COUNT = 4;
  const OVERLAP_MS = 20;
  const SQRT3_INV = 1 / Math.sqrt(3);

  const NOTES = Object.freeze([
    ['C5', 523], ['D5', 587], ['E5', 659], ['F5', 698],
    ['G5', 784], ['A5', 880], ['B5', 988], ['C6', 1047],
  ]);

  const QUICK_FREQS = Object.freeze([440, 1000, 2000, 4000]);

  const CHORDS = Object.freeze([
    { id: 'cmaj', label: 'C 大三', notes: [[0, 523], [1, 659], [2, 784]] },
    { id: 'amin', label: 'A 小三', notes: [[0, 440], [1, 523], [2, 659]] },
    { id: 'fifth', label: '五度', notes: [[0, 523], [1, 784]] },
  ]);

  // 与固件 tone_sequence.hpp 中的内置序列定义一致。
  const MELODIES = Object.freeze([
    { id: 'startup', name: '开机提示音', notes: [[1047, 90], [1319, 90], [1568, 140]] },
    { id: 'done', name: '校准完成音', notes: [[784, 100], [1047, 180]] },
    { id: 'alert', name: '状态提醒音', notes: [[880, 150], [660, 150], [880, 150], [660, 150]] },
  ]);

  const STREAM_RATES = Object.freeze([16000, 12000, 10000, 8000]);
  const STREAM_CODECS = Object.freeze([['adpcm', 'IMA-ADPCM'], ['pcm8', 'PCM-8']]);
  const STREAM_AXES = Object.freeze([['q', 'q 轴'], ['d', 'd 轴']]);

  const emptyChannels = () =>
    Array.from({ length: CHANNEL_COUNT }, () => ({
      active: false, hz: 0, volts: 0, durationMs: 0, startedAt: 0, endsAt: 0, lastHz: 1000, lastVolts: 0.3, lastMs: 500,
    }));

  const defaultStreamState = () => ({
    file: '',
    fileDurationS: 0,
    decodedMeta: null,
    decoding: false,
    decodeError: '',
    sampleHz: '16000',
    codec: 'adpcm',
    axis: 'q',
    voltsText: '0.25',
    minHzText: '180',
    playing: false,
    phase: 'idle',
    startedAt: 0,
    lastTickAt: 0,
    releaseAt: 0,
    activeSampleHz: 16000,
    activeCodec: 'adpcm',
    activeAxis: 'q',
    activeVolts: 0,
    activeMinHz: 180,
    activeRippleA: 0,
    buffered: 0,
    capacity: 512,
    underruns: 0,
    drops: 0,
    thermalPct: 100,
    elapsedS: 0,
    totalS: 0,
  });

  const ui = {
    melodyVoltsText: '0.30',
    custom: { channel: 'auto', hzText: '1000', voltsText: '0.30', msText: '500' },
    stream: defaultStreamState(),
    channels: emptyChannels(),
    melodyRun: null,
    lastCommand: 'tone 0 1000 0.30 500',
    lastNote: '空闲就绪；点击音阶、提示音或长音频流可零 Iq 自动开桥发声。',
    demoInited: false,
    activeDemo: '',
    pickToken: 0,
    tickTimer: null,
  };

  function esc(value) {
    return String(value ?? '').replace(/[&<>"']/g, ch =>
      ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[ch]);
  }

  function parseFinite(raw) {
    const s = String(raw ?? '').trim();
    if (!/^[+-]?(\d+(\.\d*)?|\.\d+)$/.test(s)) return Number.NaN;
    const n = Number(s);
    return Number.isFinite(n) ? n : Number.NaN;
  }

  function noteNameForHz(hz) {
    const hit = NOTES.find(([, f]) => Math.abs(f - hz) <= 1);
    return hit ? `${hit[0]} ` : '';
  }

  function estimateRipple(scalars, hz, volts) {
    const r = Number(scalars.phase_resistance_ohm || 0);
    const l = Number(scalars.phase_inductance_h || 0);
    const z = Math.hypot(r, 2 * Math.PI * hz * l);
    return z > 0 && volts > 0 ? volts / z : 0;
  }

  /** 读取当前连接与固件 RAM，推导音频准入上限（与 AxisController 一致）。 */
  function readSnapshot() {
    const ds = window.GuideTask?.deviceState?.() || { disconnected: true, unknown: false, readback: null };
    const readback = ds.readback;
    const scalars = readback?.configuration?.scalars || {};
    const pwmHz = Number(scalars.pwm_hz || 20000);
    const minDuty = Number(scalars.min_duty || 0.15);
    const busV = Number(scalars.bus_voltage_v || 0);
    const deadCompV = Number(scalars.deadtime_comp_v || 0);
    const limitA = Number(scalars.current_limit_a || 0);
    const tripA = Number(scalars.trip_current_a || 0);
    const bwHz = Number(scalars.current_bandwidth_hz || 200);

    const maxHz = Math.max(100, pwmHz * 0.25);
    const availableV = ((1 - 2 * minDuty) * busV - 2 * deadCompV) * SQRT3_INV;
    const maxVolts = Math.max(0, 0.25 * availableV);
    const rippleLimitA = Math.max(0, 0.5 * (tripA - limitA));
    const quantFloorV = Math.max(0, busV / 4250);
    const continuousLimitA = Math.max(0.05, 0.5 * limitA);

    const now = Date.now();
    let activeCount = 0;
    let activeVolts = 0;
    let activeRippleA = 0;
    ui.channels.forEach(ch => {
      if (ch.active && ch.endsAt > now) {
        activeCount++;
        activeVolts += ch.volts;
        activeRippleA += estimateRipple(scalars, ch.hz, ch.volts);
      }
    });
    const streamActive = Boolean(ui.stream.playing);
    const streamRippleA = streamActive
      ? estimateRipple(scalars, ui.stream.activeMinHz, ui.stream.activeVolts)
      : 0;
    if (streamActive) {
      activeVolts += ui.stream.activeVolts;
      activeRippleA += streamRippleA;
    }

    const linkMode = window.guideUI?.linkMode?.() || 'serial';
    const supported = !readback || readback.info?.tone !== 0;
    return {
      ds, readback, scalars, pwmHz, bwHz, maxHz, maxVolts, rippleLimitA, quantFloorV, continuousLimitA,
      activeCount, activeVolts, activeRippleA, streamActive, streamRippleA, linkMode,
      spinRunning: Boolean(window.SpinGuide?.running?.()),
      supported,
      audioStreamSupported: supported && linkMode !== 'can',
      readyReply: readback?.ready?.tone || null,
    };
  }

  function resolveChannel(preferred) {
    if (preferred !== 'auto') return Number(preferred);
    const now = Date.now();
    const idleIdx = ui.channels.findIndex(ch => !ch.active || ch.endsAt <= now);
    return idleIdx >= 0 ? idleIdx : 0;
  }

  function blockerLabel(code, snap, blockerObj) {
    switch (code) {
      case 'tone_channel': return '通道须为 0 至 3（tone_channel）';
      case 'tone_frequency': return `频率须在 100–${Math.round(snap.maxHz)} Hz（tone_frequency）`;
      case 'tone_duration': return '时长须为 1–10000 ms（tone_duration）';
      case 'tone_voltage': return `总幅值超过相压 25%（上限 ${snap.maxVolts.toFixed(2)} V · tone_voltage）`;
      case 'tone_current': return `估算纹波超过过流余量 50%（上限 ${(snap.rippleLimitA * 1000).toFixed(0)} mA · tone_current）`;
      case 'tone_melody': return '未知内置序列（tone_melody）';
      case 'tone_unsupported': return '当前固件未启用音频能力（info.tone = 0）';
      case 'tone_state': return '当前轴状态禁止音频注入（tone_state）';
      case 'audio_can': return '经典 CAN 带宽不支持实时音频流，请切换串口或模拟连接（audio_can）';
      case 'audio_file': return '请先选择要播放的 WAV / 音频文件（audio_file）';
      case 'audio_sample_rate': return `流采样率须在 4000–${Math.round(snap.pwmHz)} Hz（audio_sample_rate）`;
      case 'audio_frequency': return `高通与纹波估算下限须在 100–${Math.round(snap.maxHz)} Hz（audio_frequency）`;
      default: return blockerObj?.description || `设备尚未就绪（${code}）`;
    }
  }

  /** 按固件 ToneStateBlocker + ToneParameterBlocker 计算单音准入与总预算。 */
  function evaluateTone(snap, channel, hz, volts, ms) {
    if (snap.ds.unknown) return { ok: false, code: 'unknown', message: '输出状态未知，请先独立断电并只读核对。', totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    if (snap.ds.disconnected) return { ok: false, code: 'disconnected', message: '请先连接设备后再发送音频。', totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    if (!snap.supported) return { ok: false, code: 'tone_unsupported', message: blockerLabel('tone_unsupported', snap), totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    if (snap.readyReply && !snap.readyReply.ready) {
      return { ok: false, code: snap.readyReply.reason, message: blockerLabel(snap.readyReply.reason, snap, snap.readyReply), totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    }
    if (!Number.isInteger(channel) || channel < 0 || channel >= CHANNEL_COUNT) {
      return { ok: false, code: 'tone_channel', message: blockerLabel('tone_channel', snap), totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    }
    if (!(hz >= 100 && hz <= snap.maxHz)) {
      return { ok: false, code: 'tone_frequency', message: blockerLabel('tone_frequency', snap), totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    }
    if (!Number.isInteger(ms) || ms < 1 || ms > 10000) {
      return { ok: false, code: 'tone_duration', message: blockerLabel('tone_duration', snap), totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
    }

    const now = Date.now();
    let totalV = snap.streamActive ? ui.stream.activeVolts : 0;
    let totalRippleA = snap.streamActive ? snap.streamRippleA : 0;
    for (let i = 0; i < CHANNEL_COUNT; i++) {
      const ch = ui.channels[i];
      const running = ch.active && ch.endsAt > now;
      const effV = i === channel ? Math.max(volts || 0, running ? ch.volts : 0) : (running ? ch.volts : 0);
      const effHz = i === channel ? hz : ch.hz;
      if (effV > 0) {
        totalV += effV;
        totalRippleA += estimateRipple(snap.scalars, effHz, effV);
      }
    }

    if (!(volts > 0 && totalV <= snap.maxVolts)) {
      return { ok: false, code: 'tone_voltage', message: blockerLabel('tone_voltage', snap), totalV, totalRippleA };
    }
    if (!(totalRippleA <= snap.rippleLimitA)) {
      return { ok: false, code: 'tone_current', message: blockerLabel('tone_current', snap), totalV, totalRippleA };
    }
    return { ok: true, code: '', message: '', totalV, totalRippleA, noteRipple: estimateRipple(snap.scalars, hz, volts) };
  }

  /** 按固件 ToneMelodyBlocker 对整段序列的所有音符做统一预检。 */
  function evaluateMelody(snap, melody, volts) {
    let worstRipple = 0;
    for (let i = 0; i < melody.notes.length; i++) {
      const [hz, ms] = melody.notes[i];
      const res = evaluateTone(snap, 0, hz, volts, ms + (i + 1 === melody.notes.length ? 0 : OVERLAP_MS));
      if (!res.ok) return { ...res, failHz: hz, worstRipple };
      worstRipple = Math.max(worstRipple, res.noteRipple);
    }
    return { ok: true, code: '', message: '', worstRipple };
  }

  /** 按固件 AudioParameterBlocker + ToneController::checkAudioStream 预检长音频流。 */
  function evaluateStream(snap) {
    const sampleHz = parseFinite(ui.stream.sampleHz);
    const volts = parseFinite(ui.stream.voltsText);
    const minHz = parseFinite(ui.stream.minHzText);
    const ripple = Number.isFinite(minHz) && minHz > 0 && Number.isFinite(volts) && volts > 0
      ? estimateRipple(snap.scalars, minHz, volts)
      : 0;
    const totalV = snap.activeVolts + (Number.isFinite(volts) && volts > 0 ? volts : 0);
    const totalRippleA = snap.activeRippleA + ripple;
    const base = { totalV, totalRippleA, ripple };

    if (snap.ds.unknown) return { ok: false, code: 'unknown', message: '输出状态未知，请先独立断电并只读核对。', ...base };
    if (snap.ds.disconnected) return { ok: false, code: 'disconnected', message: '请先连接设备后再发送音频。', ...base };
    if (!snap.supported) return { ok: false, code: 'tone_unsupported', message: blockerLabel('tone_unsupported', snap), ...base };
    if (!snap.audioStreamSupported) return { ok: false, code: 'audio_can', message: blockerLabel('audio_can', snap), ...base };
    if (snap.readyReply && !snap.readyReply.ready) {
      return { ok: false, code: snap.readyReply.reason, message: blockerLabel(snap.readyReply.reason, snap, snap.readyReply), ...base };
    }
    if (ui.stream.playing) return { ok: false, code: 'busy', message: '已有实时音频流正在播放，请先停止。', ...base };
    if (ui.stream.decoding) return { ok: false, code: 'audio_decoding', message: '正在解析本地音频文件…', ...base };
    if (ui.stream.decodeError) return { ok: false, code: 'audio_decode', message: ui.stream.decodeError, ...base };
    if (!ui.stream.file.trim()) return { ok: false, code: 'audio_file', message: blockerLabel('audio_file', snap), ...base };
    if (!(sampleHz >= 4000 && sampleHz <= snap.pwmHz)) {
      return { ok: false, code: 'audio_sample_rate', message: blockerLabel('audio_sample_rate', snap), ...base };
    }
    if (!(minHz >= 100 && minHz <= snap.maxHz)) {
      return { ok: false, code: 'audio_frequency', message: blockerLabel('audio_frequency', snap), ...base };
    }
    if (!(volts > 0 && totalV <= snap.maxVolts)) {
      return { ok: false, code: 'tone_voltage', message: blockerLabel('tone_voltage', snap), ...base };
    }
    if (!(totalRippleA <= snap.rippleLimitA)) {
      return { ok: false, code: 'tone_current', message: blockerLabel('tone_current', snap), ...base };
    }
    return { ok: true, code: '', message: '', ...base };
  }

  function streamCommandText() {
    const rate = ui.stream.playing ? ui.stream.activeSampleHz : ui.stream.sampleHz;
    const vText = ui.stream.playing ? ui.stream.activeVolts.toFixed(2) : (ui.stream.voltsText || '?');
    const axis = ui.stream.playing ? ui.stream.activeAxis : ui.stream.axis;
    const minHz = ui.stream.playing ? Math.round(ui.stream.activeMinHz) : (ui.stream.minHzText || '?');
    return `audio start ${rate} ${vText} ${axis} ${minHz}`;
  }

  function applyToneDemo(demo) {
    stopChannelsQuietly();
    ui.pickToken++;
    ui.stream = defaultStreamState();
    ui.activeDemo = demo || '';
    const now = Date.now();
    if (demo === 'chord') {
      const durationMs = 8000;
      const offset = 1800;
      [[0, 523], [1, 659], [2, 784]].forEach(([idx, hz]) => {
        ui.channels[idx] = {
          active: true, hz, volts: 0.25, durationMs,
          startedAt: now - offset, endsAt: now + (durationMs - offset),
          lastHz: hz, lastVolts: 0.25, lastMs: durationMs,
        };
      });
      ui.lastCommand = 'tone 2 784 0.25 8000';
      ui.lastNote = 'C 大三和弦 3 通道叠加中；播完自动释放并关桥。';
      ensureTickLoop();
    } else if (demo === 'stream') {
      const snap = readSnapshot();
      const volts = 0.28;
      const minHz = 180;
      ui.stream = {
        ...defaultStreamState(),
        file: 'demo-chime-16k.wav',
        fileDurationS: 18.0,
        sampleHz: '16000',
        codec: 'adpcm',
        axis: 'd',
        voltsText: volts.toFixed(2),
        minHzText: String(minHz),
        playing: true,
        phase: 'playing',
        startedAt: now,
        lastTickAt: now,
        activeSampleHz: 16000,
        activeCodec: 'adpcm',
        activeAxis: 'd',
        activeVolts: volts,
        activeMinHz: minHz,
        activeRippleA: estimateRipple(snap.scalars, minHz, volts),
        buffered: 368,
        thermalPct: 100,
        elapsedS: 4.2,
        totalS: 18.0,
      };
      ui.lastCommand = 'audio start 16000 0.28 d 180';
      ui.lastNote = '正在沿 d 轴实时流式播放（零转矩），按 @ 水位帧稳态喂帧至 380/512。';
      ensureTickLoop();
    } else if (demo === 'overlimit') {
      ui.custom = { channel: '0', hzText: '200', voltsText: '0.80', msText: '500' };
      ui.melodyVoltsText = '1.35';
      ui.stream = {
        ...defaultStreamState(),
        file: 'sub-bass-test.wav',
        fileDurationS: 10.0,
        voltsText: '0.85',
        minHzText: '120',
      };
      ui.lastCommand = 'tone 0 200 0.80 500';
      ui.lastNote = '200 Hz·0.80 V 预估纹波超限，提示音 1.35 V 与流参数均超过安全预算，已拦截。';
    } else {
      ui.custom = { channel: 'auto', hzText: '1000', voltsText: '0.30', msText: '500' };
      ui.melodyVoltsText = '0.30';
      ui.lastCommand = 'tone 0 1000 0.30 500';
      ui.lastNote = '空闲就绪；点击音阶、提示音或长音频流可零 Iq 自动开桥发声。';
    }
  }

  function applyUrlDemoOnce() {
    if (ui.demoInited) return;
    ui.demoInited = true;
    const demo = urlParams.get('toneDemo');
    if (demo) applyToneDemo(demo);
  }

  function stopStreamQuietly() {
    const st = ui.stream;
    st.playing = false;
    st.phase = 'idle';
    st.buffered = 0;
    st.elapsedS = 0;
    st.totalS = 0;
    st.activeVolts = 0;
    st.activeRippleA = 0;
  }

  function decodedRmsAt(meta, elapsedS) {
    if (!meta || !meta.rmsBins || !meta.rmsBins.length) return 1;
    const idx = Math.min(meta.rmsBins.length - 1, Math.max(0, Math.floor(elapsedS / meta.binStepS)));
    return meta.rmsBins[idx];
  }

  function advanceStream(now) {
    const st = ui.stream;
    if (!st.playing) return false;
    const snap = readSnapshot();
    if (snap.ds.disconnected || snap.ds.unknown || !snap.audioStreamSupported) {
      stopStreamQuietly();
      ui.lastNote = '连接中断或链路不支持，实时音频流已停止。';
      return false;
    }
    const dtS = Math.max(0, Math.min(0.25, (now - st.lastTickAt) / 1000));
    st.lastTickAt = now;
    if (st.phase === 'priming') {
      st.buffered = Math.min(st.capacity, Math.round(st.buffered + st.activeSampleHz * dtS));
      if (st.buffered >= 128) {
        st.phase = 'playing';
        st.buffered = 340;
        return false;
      }
      return true;
    }
    if (st.phase === 'releasing') {
      st.buffered = Math.max(0, Math.round(st.buffered - st.activeSampleHz * dtS));
      if (now - st.releaseAt >= 180 || st.buffered === 0) {
        stopStreamQuietly();
        ui.lastNote = '实时音频流已释放并安全关桥。';
        return false;
      }
      return true;
    }
    st.elapsedS = Math.min(st.totalS, st.elapsedS + dtS);
    const remainingSamples = (st.totalS - st.elapsedS) * st.activeSampleHz;
    if (remainingSamples <= 360) {
      st.buffered = Math.max(0, Math.round(remainingSamples));
    } else {
      const wave = Math.round(14 * Math.sin(now / 260));
      st.buffered = Math.max(240, Math.min(390, 366 + wave));
    }
    const rmsNorm = decodedRmsAt(st.decodedMeta, st.elapsedS);
    const effectiveRipple = snap.streamRippleA * rmsNorm;
    const targetThermal = effectiveRipple > snap.continuousLimitA
      ? Math.max(25, Math.round((100 * snap.continuousLimitA) / effectiveRipple))
      : 100;
    if (st.thermalPct > targetThermal) {
      st.thermalPct = Math.max(targetThermal, st.thermalPct - 2);
    } else if (st.thermalPct < targetThermal) {
      st.thermalPct = Math.min(targetThermal, st.thermalPct + 2);
    }
    if (st.elapsedS >= st.totalS) {
      st.phase = 'releasing';
      st.releaseAt = now;
      return false;
    }
    return true;
  }

  function ensureTickLoop() {
    if (ui.tickTimer) return;
    ui.tickTimer = setInterval(() => {
      const now = Date.now();
      let changed = false;
      let anyRunning = false;
      ui.channels.forEach(ch => {
        if (ch.active) {
          if (ch.endsAt <= now) {
            ch.active = false;
            changed = true;
          } else {
            anyRunning = true;
          }
        }
      });
      if (ui.melodyRun) {
        if (!advanceMelody(now)) changed = true;
        else anyRunning = true;
      }
      if (ui.stream.playing) {
        if (!advanceStream(now)) changed = true;
        if (ui.stream.playing) anyRunning = true;
      }
      if (!anyRunning) {
        clearInterval(ui.tickTimer);
        ui.tickTimer = null;
      }
      if (changed) {
        if (state.page === 'tone') window.render();
      } else if (state.page === 'tone') {
        patchProgressDom(now);
      }
    }, 80);
  }

  function advanceMelody(now) {
    const run = ui.melodyRun;
    if (!run) return false;
    const elapsed = now - run.startedAt;
    let cursor = 0;
    for (let i = 0; i < run.notes.length; i++) {
      const [hz, ms] = run.notes[i];
      if (elapsed < cursor + ms) {
        if (run.step !== i) {
          run.step = i;
          const dur = ms + (i + 1 === run.notes.length ? 0 : OVERLAP_MS);
          ui.channels[0] = {
            ...ui.channels[0],
            active: true, hz, volts: run.volts, durationMs: dur,
            startedAt: now, endsAt: now + dur,
            lastHz: hz, lastVolts: run.volts, lastMs: dur,
          };
          return false;
        }
        return true;
      }
      cursor += ms;
    }
    ui.melodyRun = null;
    ui.channels[0].active = false;
    return false;
  }

  function stopChannelsQuietly() {
    ui.melodyRun = null;
    ui.channels.forEach(ch => { ch.active = false; ch.endsAt = 0; });
  }

  function triggerSingle(channel, hz, volts, ms) {
    const snap = readSnapshot();
    const check = evaluateTone(snap, channel, hz, volts, ms);
    ui.lastCommand = `tone ${channel} ${Math.round(hz)} ${volts.toFixed(2)} ${ms}`;
    if (!check.ok) {
      ui.lastNote = check.message;
      window.render();
      return false;
    }
    ui.melodyRun = null;
    const now = Date.now();
    ui.channels[channel] = {
      active: true, hz, volts, durationMs: ms,
      startedAt: now, endsAt: now + ms,
      lastHz: hz, lastVolts: volts, lastMs: ms,
    };
    ui.lastNote = `已接受 · 估算纹波 ${(check.noteRipple * 1000).toFixed(0)} mA` +
      (hz < snap.bwHz ? `（低于带宽 ${snap.bwHz} Hz，音量将衰减）` : '。');
    ensureTickLoop();
    window.render();
    return true;
  }

  function triggerChord(chord) {
    const volts = parseFinite(ui.custom.voltsText);
    const ms = parseFinite(ui.custom.msText);
    stopChannelsQuietly();
    const snap = readSnapshot();
    for (const [chIdx, hz] of chord.notes) {
      const check = evaluateTone(snap, chIdx, hz, volts, ms);
      if (!check.ok) {
        stopChannelsQuietly();
        ui.lastCommand = `tone ${chIdx} ${hz} ${Number.isFinite(volts) ? volts.toFixed(2) : '?'} ${ms}`;
        ui.lastNote = `${chord.label}和弦被拦截：${check.message}`;
        window.render();
        return;
      }
      const now = Date.now();
      ui.channels[chIdx] = {
        active: true, hz, volts, durationMs: ms,
        startedAt: now, endsAt: now + ms,
        lastHz: hz, lastVolts: volts, lastMs: ms,
      };
    }
    ui.lastCommand = chord.notes.map(([c, h]) => `tone ${c} ${h} ${volts.toFixed(2)} ${ms}`).join(' ; ');
    ui.lastNote = `正在播放 ${chord.label}和弦（CH 0–${chord.notes.length - 1}）。`;
    ensureTickLoop();
    window.render();
  }

  function triggerMelody(melodyId) {
    const melody = MELODIES.find(m => m.id === melodyId);
    const snap = readSnapshot();
    const volts = parseFinite(ui.melodyVoltsText);
    if (!melody) {
      ui.lastNote = blockerLabel('tone_melody', snap);
      window.render();
      return;
    }
    ui.lastCommand = `tone play ${melody.id} ${Number.isFinite(volts) ? volts.toFixed(2) : '?'}`;
    const check = evaluateMelody(snap, melody, volts);
    if (!check.ok) {
      ui.lastNote = check.message;
      window.render();
      return;
    }
    stopChannelsQuietly();
    const now = Date.now();
    const [hz0, ms0] = melody.notes[0];
    const dur0 = ms0 + (melody.notes.length > 1 ? OVERLAP_MS : 0);
    ui.melodyRun = { id: melody.id, notes: melody.notes, volts, startedAt: now, step: 0 };
    ui.channels[0] = {
      ...ui.channels[0],
      active: true, hz: hz0, volts, durationMs: dur0,
      startedAt: now, endsAt: now + dur0,
      lastHz: hz0, lastVolts: volts, lastMs: dur0,
    };
    ui.lastNote = `正在播放「${melody.name}」，最坏单音纹波 ${(check.worstRipple * 1000).toFixed(0)} mA。`;
    ensureTickLoop();
    window.render();
  }

  function toggleStream() {
    const st = ui.stream;
    if (st.playing) {
      if (st.phase === 'releasing') return;
      st.phase = 'releasing';
      st.releaseAt = Date.now();
      ui.lastCommand = 'audio stop';
      ui.lastNote = '已发送 audio stop，平滑释放实时音频流。';
      ensureTickLoop();
      window.render();
      return;
    }
    const snap = readSnapshot();
    const check = evaluateStream(snap);
    ui.lastCommand = streamCommandText();
    if (!check.ok) {
      ui.lastNote = check.message;
      window.render();
      return;
    }
    const now = Date.now();
    const sampleHz = parseFinite(st.sampleHz);
    const volts = parseFinite(st.voltsText);
    const minHz = parseFinite(st.minHzText);
    st.playing = true;
    st.phase = 'priming';
    st.startedAt = now;
    st.lastTickAt = now;
    st.activeSampleHz = sampleHz;
    st.activeCodec = st.codec;
    st.activeAxis = st.axis;
    st.activeVolts = volts;
    st.activeMinHz = minHz;
    st.activeRippleA = check.ripple;
    st.buffered = 0;
    st.underruns = 0;
    st.drops = 0;
    st.thermalPct = 100;
    st.elapsedS = 0;
    st.totalS = st.fileDurationS > 0 ? st.fileDurationS : 12.0;
    const perFrame = st.activeCodec === 'pcm8' ? 62 : 125;
    const totalFrames = Math.ceil((st.totalS * sampleHz) / perFrame);
    ui.lastNote = st.decodedMeta
      ? `正在向仿真电机推流（${st.activeAxis} 轴 · ${sampleHz} Hz · ${totalFrames} 帧 · ${st.file}）。`
      : `已受理实时音频流演练（${st.activeAxis} 轴 · ${sampleHz} Hz · ${st.file}）。`;
    ensureTickLoop();
    window.render();
  }

  function parseWavAudio(buffer) {
    if (!buffer || buffer.byteLength < 44) return null;
    const view = new DataView(buffer);
    const tag = (off) => String.fromCharCode(
      view.getUint8(off), view.getUint8(off + 1), view.getUint8(off + 2), view.getUint8(off + 3));
    if (tag(0) !== 'RIFF' || tag(8) !== 'WAVE') return null;
    let formatTag = 0;
    let channels = 0;
    let sampleRate = 0;
    let bitsPerSample = 0;
    let dataOffset = 0;
    let dataSize = 0;
    let pos = 12;
    while (pos + 8 <= buffer.byteLength) {
      const size = view.getUint32(pos + 4, true);
      const body = pos + 8;
      if (body + size > buffer.byteLength) break;
      const id = tag(pos);
      if (id === 'fmt ' && size >= 16) {
        formatTag = view.getUint16(body, true);
        channels = view.getUint16(body + 2, true);
        sampleRate = view.getUint32(body + 4, true);
        bitsPerSample = view.getUint16(body + 14, true);
        if (formatTag === 0xfffe && size >= 40) {
          formatTag = view.getUint16(body + 24, true);
        }
      } else if (id === 'data' && !dataSize) {
        dataOffset = body;
        dataSize = size;
      }
      pos = body + size + (size & 1);
    }
    const validPcm = formatTag === 1 && (bitsPerSample === 8 || bitsPerSample === 16 || bitsPerSample === 24 || bitsPerSample === 32);
    const validFloat = formatTag === 3 && bitsPerSample === 32;
    if ((!validPcm && !validFloat) || !channels || !sampleRate || !dataSize) return null;

    const bytesPerSample = bitsPerSample >> 3;
    const frameBytes = bytesPerSample * channels;
    const frames = Math.floor(dataSize / frameBytes);
    if (!frames) return null;

    const mono = new Float32Array(frames);
    const invCh = 1 / channels;
    for (let f = 0; f < frames; f++) {
      let sum = 0;
      for (let ch = 0; ch < channels; ch++) {
        const off = dataOffset + (f * channels + ch) * bytesPerSample;
        let v = 0;
        if (formatTag === 3) {
          const fv = view.getFloat32(off, true);
          v = Number.isFinite(fv) ? Math.max(-1, Math.min(1, fv)) : 0;
        } else if (bitsPerSample === 8) {
          v = (view.getUint8(off) - 128) / 128;
        } else if (bitsPerSample === 16) {
          v = view.getInt16(off, true) / 32768;
        } else if (bitsPerSample === 24) {
          const raw = view.getUint8(off) | (view.getUint8(off + 1) << 8) | (view.getUint8(off + 2) << 16);
          const s24 = (raw & 0x800000) ? (raw | ~0xffffff) : raw;
          v = s24 / 8388608;
        } else {
          v = view.getInt32(off, true) / 2147483648;
        }
        sum += v;
      }
      mono[f] = Math.max(-1, Math.min(1, sum * invCh));
    }
    return { sampleRateHz: sampleRate, mono };
  }

  function downmixAudioBuffer(audioBuf) {
    const chCount = audioBuf.numberOfChannels;
    const len = audioBuf.length;
    if (!chCount || !len) return null;
    const mono = new Float32Array(len);
    const invCh = 1 / chCount;
    for (let c = 0; c < chCount; c++) {
      const data = audioBuf.getChannelData(c);
      for (let i = 0; i < len; i++) mono[i] += data[i] * invCh;
    }
    return { sampleRateHz: audioBuf.sampleRate, mono };
  }

  function summarizeMonoSamples(sampleRateHz, mono) {
    const durationS = mono.length / sampleRateHz;
    const binStepS = 0.05;
    const binLen = Math.max(1, Math.round(sampleRateHz * binStepS));
    const binCount = Math.max(1, Math.ceil(mono.length / binLen));
    const rmsBins = new Float32Array(binCount);
    let peak = 0;
    for (let b = 0; b < binCount; b++) {
      const start = b * binLen;
      const end = Math.min(mono.length, start + binLen);
      let sq = 0;
      for (let i = start; i < end; i++) {
        const v = mono[i];
        sq += v * v;
        const av = Math.abs(v);
        if (av > peak) peak = av;
      }
      rmsBins[b] = Math.min(1, Math.sqrt(sq / Math.max(1, end - start)));
    }
    return { sampleRateHz, durationS, sampleCount: mono.length, peakNorm: peak, binStepS, rmsBins };
  }

  async function decodeLocalAudioBytes(buf) {
    const wav = parseWavAudio(buf);
    if (wav) return summarizeMonoSamples(wav.sampleRateHz, wav.mono);
    const OfflineCtor = window.OfflineAudioContext || window.webkitOfflineAudioContext;
    if (!OfflineCtor) throw new Error('浏览器不支持离线音频解码');
    // 仅借用离线上下文在内存中解码压缩格式，不创建也不连接电脑音频输出设备。
    const offline = new OfflineCtor(1, 1, 44100);
    const audioBuf = await offline.decodeAudioData(buf.slice(0));
    const mixed = downmixAudioBuffer(audioBuf);
    if (!mixed) throw new Error('音频文件不包含有效采样帧');
    return summarizeMonoSamples(mixed.sampleRateHz, mixed.mono);
  }

  function loadPickedAudioFile(file) {
    if (!file) return;
    const token = ++ui.pickToken;
    const st = ui.stream;
    st.file = file.name;
    st.fileDurationS = 0;
    st.decodedMeta = null;
    st.decoding = true;
    st.decodeError = '';
    ui.activeDemo = '';
    window.render();

    file.arrayBuffer()
      .then(buf => decodeLocalAudioBytes(buf))
      .then(meta => {
        if (token !== ui.pickToken) return;
        st.decodedMeta = meta;
        st.fileDurationS = meta.durationS;
        st.decoding = false;
        st.decodeError = '';
        ui.lastNote = `已解析本地音频 ${file.name}（${(meta.sampleRateHz / 1000).toFixed(1)} kHz · ${meta.durationS.toFixed(1)} s），等待下发到电机。`;
        window.render();
      })
      .catch(() => {
        if (token !== ui.pickToken) return;
        st.decodedMeta = null;
        st.fileDurationS = 0;
        st.decoding = false;
        st.decodeError = `无法解码 ${file.name}（格式不受支持或文件已损坏）`;
        ui.lastNote = st.decodeError;
        window.render();
      });
  }

  function stopAll(immediate = false) {
    const hadChannels = ui.channels.some(ch => ch.active) || Boolean(ui.melodyRun);
    const hadStream = ui.stream.playing;
    stopChannelsQuietly();
    if (immediate) {
      stopStreamQuietly();
    } else if (hadStream) {
      ui.stream.phase = 'releasing';
      ui.stream.releaseAt = Date.now();
    }
    if (!ui.stream.playing && ui.tickTimer) { clearInterval(ui.tickTimer); ui.tickTimer = null; }
    if (ui.stream.playing) ensureTickLoop();
    ui.lastCommand = immediate ? 'stop' : (hadStream && !hadChannels ? 'audio stop' : 'tone stop');
    ui.lastNote = immediate ? '已执行急停：立即静音并关桥。' : '已发送停止指令（包络平滑释放）。';
    window.render();
  }

  function levelTag(ratio) {
    return ratio > 1 ? 'over' : ratio >= 0.8 ? 'warn' : 'ok';
  }

  function activeChannelInfo(ch, now) {
    const running = ch.active && ch.endsAt > now;
    const remMs = running ? Math.max(0, ch.endsAt - now) : 0;
    const pct = running && ch.durationMs > 0 ? Math.max(4, Math.round((remMs / ch.durationMs) * 100)) : 0;
    return { running, remMs, pct };
  }

  function streamStatusView(snap, check) {
    const st = ui.stream;
    const showError = !st.playing && !check.ok && (Boolean(st.decodeError) || Boolean(st.file.trim()) || !snap.audioStreamSupported || snap.ds.unknown || snap.ds.disconnected || !snap.supported);
    let text;
    if (st.playing) {
      text = `实时流 · ${st.activeSampleHz} Hz · ${st.activeCodec === 'pcm8' ? 'PCM8' : 'ADPCM'} · 纹波 ${(snap.streamRippleA * 1000).toFixed(0)} mA`;
    } else if (!check.ok) {
      text = check.message;
    } else if (st.decodedMeta) {
      const rate = parseFinite(st.sampleHz);
      const frames = Math.ceil((st.decodedMeta.durationS * rate) / (st.codec === 'pcm8' ? 62 : 125));
      text = `已解析 ${(st.decodedMeta.sampleRateHz / 1000).toFixed(1)} kHz · ${st.decodedMeta.durationS.toFixed(1)} s · ${frames} 帧`;
    } else {
      text = `流预检通过 · 估算纹波 ${(check.ripple * 1000).toFixed(0)} mA`;
    }
    return { showError, text };
  }

  function patchProgressDom(now) {
    document.querySelectorAll('[data-tone-ch-card]').forEach(card => {
      const idx = Number(card.dataset.toneChCard);
      const ch = ui.channels[idx];
      const { remMs, pct } = activeChannelInfo(ch, now);
      const bar = card.querySelector('.tone-ch-bar > i');
      const time = card.querySelector('.tone-ch-time');
      if (bar) bar.style.width = pct + '%';
      if (time) time.textContent = ch.active ? `${(remMs / 1000).toFixed(2)}s` : '空闲';
    });
    const st = ui.stream;
    const progBar = document.getElementById('tone-stream-prog-bar');
    const timeEl = document.getElementById('tone-stream-time');
    const bufMeter = document.getElementById('tone-stream-buf-meter');
    const bufBar = document.getElementById('tone-stream-buf-bar');
    const telemetryEl = document.getElementById('tone-stream-telemetry');
    if (progBar) {
      const pct = st.playing && st.totalS > 0 ? Math.min(100, Math.round((st.elapsedS / st.totalS) * 100)) : 0;
      progBar.style.width = pct + '%';
    }
    if (timeEl) {
      timeEl.textContent = st.playing
        ? `${st.elapsedS.toFixed(1)} / ${st.totalS.toFixed(1)} s`
        : `0.0 / ${(st.fileDurationS > 0 ? st.fileDurationS : 0).toFixed(1)} s`;
    }
    if (bufMeter && bufBar) {
      const ratio = st.playing && st.capacity > 0 ? st.buffered / st.capacity : 0;
      bufMeter.dataset.level = levelTag(ratio);
      bufBar.style.width = Math.min(100, Math.round(ratio * 100)) + '%';
    }
    if (telemetryEl) {
      telemetryEl.textContent = `缓冲 ${st.playing ? st.buffered : 0}/${st.capacity} · 欠载 ${st.playing ? st.underruns : 0} · 丢包 ${st.playing ? st.drops : 0} · 热限 ${st.playing ? st.thermalPct : 100}%`;
    }
  }

  /** 输入参数时就地更新预检反馈与按钮状态，不重绘整页以免丢失焦点。 */
  function patchLiveValidationDom() {
    const snap = readSnapshot();
    const resolvedCh = resolveChannel(ui.custom.channel);
    const customCheck = evaluateTone(
      snap, resolvedCh, parseFinite(ui.custom.hzText),
      parseFinite(ui.custom.voltsText), parseFinite(ui.custom.msText));
    const msgEl = document.getElementById('tone-custom-msg');
    if (msgEl) {
      msgEl.dataset.error = String(!customCheck.ok);
      const textSpan = msgEl.querySelector('span');
      if (textSpan) {
        textSpan.textContent = customCheck.ok
          ? `预检通过 · 估算纹波 ${(customCheck.noteRipple * 1000).toFixed(0)} mA`
          : customCheck.message;
      }
      const cmdCode = msgEl.querySelector('code');
      if (cmdCode) cmdCode.textContent = `tone ${resolvedCh} ${ui.custom.hzText || '?'} ${ui.custom.voltsText || '?'} ${ui.custom.msText || '?'}`;
    }
    const playBtn = document.getElementById('tone-custom-play');
    if (playBtn) playBtn.disabled = !customCheck.ok;
    const hzWrap = document.querySelector('[data-tone-box="hz"]');
    if (hzWrap) hzWrap.dataset.invalid = String(customCheck.code === 'tone_frequency');
    const vWrap = document.querySelector('[data-tone-box="volts"]');
    if (vWrap) vWrap.dataset.invalid = String(customCheck.code === 'tone_voltage' || customCheck.code === 'tone_current');
    const msWrap = document.querySelector('[data-tone-box="ms"]');
    if (msWrap) msWrap.dataset.invalid = String(customCheck.code === 'tone_duration');

    const mVolts = parseFinite(ui.melodyVoltsText);
    MELODIES.forEach(m => {
      const btn = document.querySelector(`[data-tone-melody="${m.id}"]`);
      if (!btn) return;
      const res = evaluateMelody(snap, m, mVolts);
      btn.disabled = !snap.supported || snap.ds.disconnected || snap.ds.unknown;
      const meta = btn.querySelector('.tone-melody-meta');
      if (meta) {
        meta.dataset.error = String(!res.ok);
        meta.textContent = res.ok
          ? `最坏纹波 ${(res.worstRipple * 1000).toFixed(0)} mA · 整段预检通过`
          : res.message;
      }
    });

    const st = ui.stream;
    const streamCheck = evaluateStream(snap);
    const streamView = streamStatusView(snap, streamCheck);
    const streamMsgEl = document.getElementById('tone-stream-msg');
    if (streamMsgEl) {
      streamMsgEl.dataset.error = String(streamView.showError);
      const textSpan = streamMsgEl.querySelector('span');
      if (textSpan) textSpan.textContent = streamView.text;
    }
    const streamBtn = document.getElementById('tone-stream-play');
    if (streamBtn) {
      streamBtn.disabled = st.playing ? (snap.ds.disconnected || st.phase === 'releasing') : !streamCheck.ok;
    }
    const fileBox = document.querySelector('[data-tone-stream-box="file"]');
    if (fileBox) fileBox.dataset.invalid = String(!st.playing && (streamCheck.code === 'audio_decode' || (streamCheck.code === 'audio_file' && Boolean(st.file.trim()))));
    const svBox = document.querySelector('[data-tone-stream-box="volts"]');
    if (svBox) svBox.dataset.invalid = String(!st.playing && (streamCheck.code === 'tone_voltage' || streamCheck.code === 'tone_current'));
    const sfBox = document.querySelector('[data-tone-stream-box="minHz"]');
    if (sfBox) sfBox.dataset.invalid = String(!st.playing && streamCheck.code === 'audio_frequency');
  }

  function renderBanner(snap) {
    if (snap.ds.unknown) {
      return `<div class="tone-alert" data-tone="danger" role="status">
        <div class="tone-alert-copy"><strong>输出状态未知</strong><span>已禁止发送音频，请先在设备状态栏独立断电并只读核对。</span></div>
        <button type="button" data-ds-command="recover">恢复核对</button>
      </div>`;
    }
    if (!snap.supported) {
      return `<div class="tone-alert" data-tone="danger" role="status">
        <div class="tone-alert-copy"><strong>当前固件不支持音频注入</strong><span>info.tone 未上报能力位，请升级固件。</span></div>
      </div>`;
    }
    if (!snap.ds.disconnected && snap.readyReply && !snap.readyReply.ready) {
      return `<div class="tone-alert" role="status">
        <div class="tone-alert-copy"><strong>未就绪（ready tone）</strong><span>${esc(snap.readyReply.description)}</span></div>
        ${snap.readyReply.id ? `<button type="button" data-ds-command="task" data-ds-id="${esc(snap.readyReply.id)}" data-ds-measure="${esc(snap.readyReply.measureId || 'result')}">前往处理 ›</button>` : ''}
      </div>`;
    }
    if (snap.spinRunning) {
      return `<div class="tone-alert" data-tone="info" role="status">
        <div class="tone-alert-copy"><strong>闭环试转运行中</strong><span>音频将直接叠加到所选轴（q/d）电压前馈。</span></div>
      </div>`;
    }
    return '';
  }

  function render() {
    applyUrlDemoOnce();
    const snap = readSnapshot();
    const now = Date.now();
    const st = ui.stream;
    const isPlaying = snap.activeCount > 0 || st.playing;
    const axisState = snap.ds.readback?.status?.state || 'offline';
    const readyOk = !snap.ds.disconnected && !snap.ds.unknown && snap.supported && (!snap.readyReply || snap.readyReply.ready);

    const resolvedCh = resolveChannel(ui.custom.channel);
    const customVolts = parseFinite(ui.custom.voltsText);
    const customHz = parseFinite(ui.custom.hzText);
    const customMs = parseFinite(ui.custom.msText);
    const customCheck = evaluateTone(snap, resolvedCh, customHz, customVolts, customMs);
    const streamCheck = evaluateStream(snap);
    const streamView = streamStatusView(snap, streamCheck);
    const showStreamError = streamView.showError;
    const streamValidationText = streamView.text;

    const meterVolts = isPlaying ? snap.activeVolts : (customCheck.totalV || 0);
    const meterRipple = isPlaying ? snap.activeRippleA : (customCheck.totalRippleA || 0);
    const vRatio = snap.maxVolts > 0 ? meterVolts / snap.maxVolts : 0;
    const iRatio = snap.rippleLimitA > 0 ? meterRipple / snap.rippleLimitA : 0;

    const readinessText = snap.ds.unknown ? '输出未知'
      : snap.ds.disconnected ? '未连接'
      : !snap.supported ? '固件不支持'
      : st.playing ? (st.phase === 'releasing' ? '音频流释放中' : st.phase === 'priming' ? '音频流缓冲中' : '实时播放中')
      : isPlaying ? `发声中 · ${snap.activeCount} 通道`
      : readyOk ? '设备就绪（空闲自动零 Iq 开桥）' : '待处理准入前提';

    const capTagText = st.playing
      ? `实时流 · ${st.activeAxis} 轴注入`
      : snap.supported ? '4 通道 · q/d 轴注入' : 'info.tone = 0';

    const mVolts = parseFinite(ui.melodyVoltsText);

    return `<main class="page guide-page" aria-label="电机音频">
      <h1 class="gh-sr-title">电机音频</h1>
      ${guideUI.deviceHeaderHtml()}
      <div class="guide-scroll" data-route="tone">
        <div class="tone-page">
          <div class="tone-top">
            <div class="tone-top-left">
              <h2>电机音频</h2>
              <span class="tone-cap-tag" data-tone="${snap.supported ? 'ok' : 'danger'}">${esc(capTagText)}</span>
              <span class="cal-ready" data-ready="${readyOk ? 'true' : 'false'}">${esc(readinessText)}</span>
            </div>
            <div class="tone-top-actions">
              <button type="button" data-tone-action="stop-all" ${isPlaying ? '' : 'disabled'}>停止发声</button>
              <button type="button" class="danger" data-tone-action="estop" ${snap.ds.disconnected ? 'disabled' : ''}>急停</button>
            </div>
          </div>

          ${renderBanner(snap)}

          <section class="tone-budget" aria-label="实时安全预算">
            <div class="tone-budget-cell">
              <div class="tone-budget-head"><span>允许频段</span><span>PWM/4 · 带宽 ${snap.bwHz} Hz</span></div>
              <div class="tone-budget-val">100 – ${Math.round(snap.maxHz)} <small>Hz</small></div>
              <div class="tone-budget-hint">PWM 量化底限约 ${(snap.quantFloorV * 1000).toFixed(1)} mV</div>
            </div>
            <div class="tone-budget-cell">
              <div class="tone-budget-head"><span>总注入电压</span><span>可用相压 25%</span></div>
              <div class="tone-budget-val">${meterVolts.toFixed(2)} / ${snap.maxVolts.toFixed(2)} <small>V</small></div>
              <div class="tone-meter" data-level="${levelTag(vRatio)}"><i style="width:${Math.min(100, vRatio * 100).toFixed(0)}%"></i></div>
            </div>
            <div class="tone-budget-cell">
              <div class="tone-budget-head"><span>估算电流纹波</span><span>过流余量 50%</span></div>
              <div class="tone-budget-val">${(meterRipple * 1000).toFixed(0)} / ${(snap.rippleLimitA * 1000).toFixed(0)} <small>mA</small></div>
              <div class="tone-meter" data-level="${levelTag(iRatio)}"><i style="width:${Math.min(100, iRatio * 100).toFixed(0)}%"></i></div>
            </div>
          </section>

          <div class="tone-layout">
            <section class="tone-card" aria-label="单音与 4 通道合成">
              <div class="tone-sec-head">
                <h3>即时发声与 4 通道合成</h3>
                <span>点击音阶或和弦直接按当前幅值与时长发声</span>
              </div>

              <div class="tone-custom-row">
                <label class="tone-field">
                  <span>通道</span>
                  <select aria-label="音频通道" data-tone-input="channel">
                    <option value="auto" ${ui.custom.channel === 'auto' ? 'selected' : ''}>自动</option>
                    ${[0, 1, 2, 3].map(idx => `<option value="${idx}" ${ui.custom.channel === String(idx) ? 'selected' : ''}>CH ${idx}</option>`).join('')}
                  </select>
                </label>
                <label class="tone-field">
                  <span>频率</span>
                  <span class="tone-input-box" data-tone-box="hz" data-invalid="${customCheck.code === 'tone_frequency'}">
                    <input type="text" inputmode="decimal" aria-label="音频频率" data-tone-input="hzText" value="${esc(ui.custom.hzText)}">
                    <em>Hz</em>
                  </span>
                </label>
                <label class="tone-field">
                  <span>幅值</span>
                  <span class="tone-input-box" data-tone-box="volts" data-invalid="${customCheck.code === 'tone_voltage' || customCheck.code === 'tone_current'}">
                    <input type="text" inputmode="decimal" aria-label="音频幅值" data-tone-input="voltsText" value="${esc(ui.custom.voltsText)}">
                    <em>V</em>
                  </span>
                </label>
                <label class="tone-field">
                  <span>时长</span>
                  <span class="tone-input-box" data-tone-box="ms" data-invalid="${customCheck.code === 'tone_duration'}">
                    <input type="text" inputmode="numeric" aria-label="音频时长" data-tone-input="msText" value="${esc(ui.custom.msText)}">
                    <em>ms</em>
                  </span>
                </label>
                <button type="button" id="tone-custom-play" class="primary tone-custom-play" data-tone-action="play-custom" ${customCheck.ok ? '' : 'disabled'}>播放单音</button>
              </div>

              <div class="tone-inline-msg" id="tone-custom-msg" data-error="${!customCheck.ok}">
                <span>${esc(customCheck.ok ? `预检通过 · 估算纹波 ${(customCheck.noteRipple * 1000).toFixed(0)} mA` : customCheck.message)}</span>
                <code>${esc(`tone ${resolvedCh} ${ui.custom.hzText || '?'} ${ui.custom.voltsText || '?'} ${ui.custom.msText || '?'}`)}</code>
              </div>

              <div class="tone-keys" role="group" aria-label="C5 至 C6 音阶">
                ${NOTES.map(([name, hz]) => {
                  const playing = ui.channels.some(ch => ch.active && ch.endsAt > now && Math.abs(ch.hz - hz) < 2);
                  return `<button type="button" class="tone-key ${playing ? 'playing' : ''}" data-tone-note="${hz}" ${snap.ds.disconnected || snap.ds.unknown || !snap.supported ? 'disabled' : ''}>
                    <strong>${name}</strong><small>${hz} Hz</small>
                  </button>`;
                }).join('')}
              </div>

              <div class="tone-presets-row">
                <div class="tone-chip-cluster">
                  <span class="tone-chip-label">工程频点</span>
                  ${QUICK_FREQS.map(hz => {
                    const playing = ui.channels.some(ch => ch.active && ch.endsAt > now && Math.abs(ch.hz - hz) < 2);
                    return `<button type="button" class="tone-chip ${playing ? 'playing' : ''}" data-tone-note="${hz}" ${snap.ds.disconnected || snap.ds.unknown || !snap.supported ? 'disabled' : ''}>${hz} Hz</button>`;
                  }).join('')}
                </div>
                <div class="tone-chip-cluster">
                  <span class="tone-chip-label">多音和弦</span>
                  ${CHORDS.map(c =>
                    `<button type="button" class="tone-chip" data-tone-chord="${c.id}" ${snap.ds.disconnected || snap.ds.unknown || !snap.supported ? 'disabled' : ''}>${c.label}</button>`
                  ).join('')}
                </div>
              </div>

              <div class="tone-channels-block">
                <div class="tone-sec-head">
                  <h3>4 通道状态</h3>
                  <span>${snap.activeCount} / 4 活动</span>
                </div>
                <div class="tone-channels">
                  ${ui.channels.map((ch, idx) => {
                    const { running, remMs, pct } = activeChannelInfo(ch, now);
                    const chRipple = running ? estimateRipple(snap.scalars, ch.hz, ch.volts) : 0;
                    return `<div class="tone-ch-card" data-tone-ch-card="${idx}" data-active="${running}">
                      <div class="tone-ch-top">
                        <div class="tone-ch-title">
                          <span class="tone-ch-id"><i aria-hidden="true"></i>CH ${idx}</span>
                          <span class="tone-ch-freq">${running ? `${esc(noteNameForHz(ch.hz))}${Math.round(ch.hz)} Hz` : '空闲'}</span>
                        </div>
                        <div class="tone-ch-ops">
                          <button type="button" data-tone-replay="${idx}" ${snap.ds.disconnected || snap.ds.unknown || !snap.supported ? 'disabled' : ''}>重播</button>
                          <button type="button" data-tone-stop-ch="${idx}" ${running ? '' : 'disabled'}>停</button>
                        </div>
                      </div>
                      <div class="tone-ch-bottom">
                        <span class="tone-ch-meta">${running ? `${ch.volts.toFixed(2)}V · ${(chRipple * 1000).toFixed(0)}mA` : `上次 ${Math.round(ch.lastHz)} Hz`}</span>
                        <div class="tone-ch-bar"><i style="width:${pct}%"></i></div>
                        <span class="tone-ch-time">${running ? `${(remMs / 1000).toFixed(2)}s` : '空闲'}</span>
                      </div>
                    </div>`;
                  }).join('')}
                </div>
              </div>
            </section>

            <section class="tone-card" aria-label="内置提示音与协议状态">
              <div class="tone-sec-head">
                <h3>内置提示音</h3>
                <label class="tone-inline-v">
                  <span>幅值</span>
                  <span class="tone-input-box">
                    <input type="text" inputmode="decimal" aria-label="提示音统一幅值" data-tone-melody-v value="${esc(ui.melodyVoltsText)}">
                    <em>V</em>
                  </span>
                </label>
              </div>

              <div class="tone-melody-list">
                ${MELODIES.map(m => {
                  const playing = ui.melodyRun?.id === m.id;
                  const res = evaluateMelody(snap, m, mVolts);
                  return `<button type="button" class="tone-melody-btn" data-tone-melody="${m.id}" data-playing="${playing}" ${snap.ds.disconnected || snap.ds.unknown || !snap.supported ? 'disabled' : ''}>
                    <div class="tone-melody-top">
                      <strong>${esc(m.name)}</strong>
                      <code>tone play ${esc(m.id)}</code>
                    </div>
                    <div class="tone-melody-notes">
                      ${m.notes.map(([hz, ms], idx) => `<span class="tone-note-pill ${playing && ui.melodyRun?.step === idx ? 'active' : ''}">${hz}Hz·${ms}ms</span>`).join('')}
                    </div>
                    <span class="tone-melody-meta" data-error="${!res.ok}">${esc(res.ok ? `最坏纹波 ${(res.worstRipple * 1000).toFixed(0)} mA · 整段预检通过` : res.message)}</span>
                  </button>`;
                }).join('')}
              </div>

              <div class="tone-stream-card">
                <div class="tone-sec-head">
                  <h3>实时长音频流</h3>
                  <span>! ADPCM / PCM8 · q/d 轴</span>
                </div>
                <div class="tone-stream-file-row">
                  <span class="tone-input-box tone-stream-file-box" data-tone-stream-box="file" data-invalid="${!st.playing && (streamCheck.code === 'audio_decode' || (streamCheck.code === 'audio_file' && Boolean(st.file.trim())))}">
                    <input type="text" placeholder="选择 WAV / 解码音频文件..." aria-label="音频文件路径" data-tone-stream="file" value="${esc(st.file)}" ${st.playing ? 'disabled' : ''}>
                  </span>
                  <input type="file" hidden accept=".wav,.mp3,.flac,.ogg,.m4a,audio/*" data-tone-stream-picker>
                  <button type="button" class="tone-chip" data-tone-action="browse-stream" ${st.playing || st.decoding ? 'disabled' : ''}>选择</button>
                </div>
                <div class="tone-stream-grid">
                  <label class="tone-field"><span>采样率</span><select aria-label="音频流采样率" data-tone-stream="sampleHz" ${st.playing ? 'disabled' : ''}>${STREAM_RATES.map(hz => `<option value="${hz}" ${String(st.sampleHz) === String(hz) ? 'selected' : ''}>${hz / 1000} kHz</option>`).join('')}</select></label>
                  <label class="tone-field"><span>编码</span><select aria-label="音频流编码" data-tone-stream="codec" ${st.playing ? 'disabled' : ''}>${STREAM_CODECS.map(([val, label]) => `<option value="${val}" ${st.codec === val ? 'selected' : ''}>${label}</option>`).join('')}</select></label>
                  <label class="tone-field"><span>轴</span><select aria-label="音频流注入轴" data-tone-stream="axis" ${st.playing ? 'disabled' : ''}>${STREAM_AXES.map(([val, label]) => `<option value="${val}" ${st.axis === val ? 'selected' : ''}>${label}</option>`).join('')}</select></label>
                  <label class="tone-field"><span>幅值</span><span class="tone-input-box" data-tone-stream-box="volts" data-invalid="${!st.playing && (streamCheck.code === 'tone_voltage' || streamCheck.code === 'tone_current')}"><input type="text" inputmode="decimal" aria-label="音频流幅值" data-tone-stream="voltsText" value="${esc(st.voltsText)}" ${st.playing ? 'disabled' : ''}><em>V</em></span></label>
                  <label class="tone-field"><span>最低频</span><span class="tone-input-box" data-tone-stream-box="minHz" data-invalid="${!st.playing && streamCheck.code === 'audio_frequency'}"><input type="text" inputmode="decimal" aria-label="音频流最低估计频率" data-tone-stream="minHzText" value="${esc(st.minHzText)}" ${st.playing ? 'disabled' : ''}><em>Hz</em></span></label>
                  <button type="button" id="tone-stream-play" class="primary tone-stream-play" data-tone-action="toggle-stream" ${(st.playing ? (snap.ds.disconnected || st.phase === 'releasing') : !streamCheck.ok) ? 'disabled' : ''}>${st.playing ? '停止音频' : '播放音频'}</button>
                </div>
                <div class="tone-inline-msg tone-stream-msg" id="tone-stream-msg" data-error="${showStreamError}">
                  <span>${esc(streamValidationText)}</span>
                </div>
                <div class="tone-stream-meters">
                  <div class="tone-stream-meter-row">
                    <div class="tone-meter"><i id="tone-stream-prog-bar" style="width:${st.playing && st.totalS > 0 ? Math.min(100, Math.round((st.elapsedS / st.totalS) * 100)) : 0}%"></i></div>
                    <span class="tone-stream-time" id="tone-stream-time">${st.playing ? `${st.elapsedS.toFixed(1)} / ${st.totalS.toFixed(1)} s` : `0.0 / ${(st.fileDurationS > 0 ? st.fileDurationS : 0).toFixed(1)} s`}</span>
                  </div>
                  <div class="tone-stream-meter-row">
                    <div class="tone-meter" id="tone-stream-buf-meter" data-level="${levelTag(st.playing ? st.buffered / st.capacity : 0)}"><i id="tone-stream-buf-bar" style="width:${st.playing ? Math.min(100, Math.round((st.buffered / st.capacity) * 100)) : 0}%"></i></div>
                    <span class="tone-stream-stat" id="tone-stream-telemetry">缓冲 ${st.playing ? st.buffered : 0}/${st.capacity} · 欠载 ${st.playing ? st.underruns : 0} · 丢包 ${st.playing ? st.drops : 0} · 热限 ${st.playing ? st.thermalPct : 100}%</span>
                  </div>
                </div>
              </div>

              <footer class="tone-side-foot">
                <div class="tone-foot-row"><span>轴与 CAN 映射</span><code>${esc(axisState)}${axisState === 'tone' ? ' (9)' : ''} · ${st.playing ? '!/@ UART' : 'opcode 12'}</code></div>
                <div class="tone-foot-row"><span>最近指令</span><code>${esc(ui.lastCommand)}</code></div>
                <p class="tone-foot-note">${esc(ui.lastNote)}</p>
              </footer>
            </section>
          </div>
        </div>
      </div>
    </main>`;
  }

  document.addEventListener('input', e => {
    if (!e.target.closest('.tone-page')) return;
    const field = e.target.getAttribute('data-tone-input');
    if (field) {
      ui.custom[field] = e.target.value;
      patchLiveValidationDom();
      return;
    }
    const streamField = e.target.getAttribute('data-tone-stream');
    if (streamField) {
      ui.stream[streamField] = e.target.value;
      if (streamField === 'file') {
        ui.pickToken++;
        ui.stream.fileDurationS = 0;
        ui.stream.decodedMeta = null;
        ui.stream.decoding = false;
        ui.stream.decodeError = '';
      }
      patchLiveValidationDom();
      return;
    }
    if (e.target.hasAttribute('data-tone-melody-v')) {
      ui.melodyVoltsText = e.target.value;
      patchLiveValidationDom();
    }
  });

  document.addEventListener('change', e => {
    if (!e.target.closest('.tone-page')) return;
    if (e.target.getAttribute('data-tone-input') === 'channel') {
      ui.custom.channel = e.target.value;
      patchLiveValidationDom();
      return;
    }
    if (e.target.hasAttribute('data-tone-stream-picker')) {
      loadPickedAudioFile(e.target.files?.[0]);
      e.target.value = '';
      return;
    }
    const streamField = e.target.getAttribute('data-tone-stream');
    if (streamField) {
      ui.stream[streamField] = e.target.value;
      patchLiveValidationDom();
    }
  });

  document.addEventListener('click', e => {
    const btn = e.target.closest('button');
    if (!btn || btn.disabled || !btn.closest('.tone-page')) return;

    if (btn.hasAttribute('data-tone-note')) {
      const hz = Number(btn.getAttribute('data-tone-note'));
      const ch = resolveChannel(ui.custom.channel);
      ui.custom.hzText = String(hz);
      triggerSingle(ch, hz, parseFinite(ui.custom.voltsText), parseFinite(ui.custom.msText));
      return;
    }
    if (btn.hasAttribute('data-tone-chord')) {
      const chord = CHORDS.find(c => c.id === btn.getAttribute('data-tone-chord'));
      if (chord) triggerChord(chord);
      return;
    }
    if (btn.hasAttribute('data-tone-melody')) {
      triggerMelody(btn.getAttribute('data-tone-melody'));
      return;
    }
    if (btn.hasAttribute('data-tone-replay')) {
      const chIdx = Number(btn.getAttribute('data-tone-replay'));
      const ch = ui.channels[chIdx];
      if (ch) triggerSingle(chIdx, ch.lastHz, ch.lastVolts, ch.lastMs);
      return;
    }
    if (btn.hasAttribute('data-tone-stop-ch')) {
      const chIdx = Number(btn.getAttribute('data-tone-stop-ch'));
      if (ui.melodyRun && chIdx === 0) ui.melodyRun = null;
      ui.channels[chIdx].active = false;
      ui.channels[chIdx].endsAt = 0;
      ui.lastCommand = 'tone stop';
      ui.lastNote = `已停止 CH ${chIdx}。`;
      window.render();
      return;
    }
    const action = btn.getAttribute('data-tone-action');
    if (action === 'play-custom') {
      triggerSingle(
        resolveChannel(ui.custom.channel), parseFinite(ui.custom.hzText),
        parseFinite(ui.custom.voltsText), parseFinite(ui.custom.msText));
    } else if (action === 'browse-stream') {
      document.querySelector('[data-tone-stream-picker]')?.click();
    } else if (action === 'toggle-stream') {
      toggleStream();
    } else if (action === 'stop-all') {
      stopAll(false);
    } else if (action === 'estop') {
      stopAll(true);
    }
  });

  window.TonePage = {
    render,
    applyDemo(name) {
      applyToneDemo(name);
    },
    activeDemo() {
      return ui.activeDemo;
    },
    active() {
      const now = Date.now();
      return ui.channels.some(ch => ch.active && ch.endsAt > now) || ui.stream.playing;
    },
    idlePlaying() {
      return !window.SpinGuide?.running?.() && this.active();
    },
    statusSummary() {
      const snap = readSnapshot();
      if (!this.active()) return null;
      const linkMap = { can: 'CAN 在线', serial: '串口在线', demo: '模拟' };
      const linkText = linkMap[window.guideUI?.linkMode?.() || 'serial'] || '设备在线';
      if (ui.stream.playing) {
        const prefix = snap.spinRunning ? '闭环 + 实时音频流' : '实时音频流 (tone)';
        const detail = snap.activeCount > 0
          ? `${ui.stream.activeAxis} 轴流 + ${snap.activeCount} 通道 · ${snap.activeVolts.toFixed(2)} V`
          : `${ui.stream.activeAxis} 轴 ${ui.stream.activeVolts.toFixed(2)} V`;
        return [linkText, prefix, detail, 'busy'];
      }
      if (window.SpinGuide?.running?.()) {
        return [linkText, `闭环 + 音频 ${snap.activeCount} 通道`, `q 轴 ${snap.activeVolts.toFixed(2)} V`, 'busy'];
      }
      return [linkText, '音频发声 (tone)', `${snap.activeCount} 通道 · ${snap.activeVolts.toFixed(2)} V`, 'busy'];
    },
    stopAll,
    emergencyStop() { stopAll(true); },
  };
})();
