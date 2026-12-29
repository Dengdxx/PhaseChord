/**
 * @file 电机音频顶层页原型脚本（对应 PR #18 固件 4 通道音频注入与提示音序列）。
 *
 * 左侧是安全预算、单音参数、音阶和和弦；右侧是四个通道、内置提示音和长音频流。
 * 页首一行说明只讲最要紧的一件事：不能发声的原因、参数超限，或上一次操作的结果。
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

  const STREAM_RATES = Object.freeze([0, 20000, 16000, 12000, 10000, 8000]);
  const STREAM_CODECS = Object.freeze([['adpcm', 'IMA-ADPCM'], ['pcm8', 'PCM-8'], ['pcm16', 'PCM-16']]);
  const STREAM_AXES = Object.freeze([['q', 'q 轴'], ['d', 'd 轴']]);

  const IDLE_NOTE = '点音条就发声，条越长音越低。发声时试转和标定会锁住。';

  const emptyChannels = () =>
    Array.from({ length: CHANNEL_COUNT }, () => ({
      active: false, hz: 0, volts: 0, durationMs: 0, startedAt: 0, endsAt: 0, lastHz: 1000, lastVolts: 0.3, lastMs: 500,
    }));

  const defaultStreamState = () => ({
    file: '',
    fileDurationS: 0,
    sampleHz: '0',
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
    custom: { channel: 'auto', hzText: '1000', voltsText: '0.30', msText: '500' },
    stream: defaultStreamState(),
    channels: emptyChannels(),
    melodyRun: null,
    lastNote: IDLE_NOTE,
    demoInited: false,
    activeDemo: '',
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
    const ds = GuideTask.deviceState();
    const readback = ds.readback;
    const scalars = readback?.configuration?.scalars || {};
    const pwmHz = Number(scalars.pwm_hz || 20000);
    const minDuty = Number(scalars.min_duty || 0.15);
    const busV = Number(scalars.bus_voltage_v || 0);
    const deadCompV = Number(scalars.deadtime_comp_v || 0);
    const limitA = Number(scalars.current_limit_a || 0);
    const tripA = Number(scalars.trip_current_a || 0);
    const bwHz = Number(scalars.current_bandwidth_hz || 200);

    const axisState = readback?.status?.state || 'idle';
    const idleBudget = axisState === 'idle' || axisState === 'tone';
    const maxHz = Math.max(100, pwmHz * 0.25);
    const availableV = Math.max(0, ((1 - 2 * minDuty) * busV - 2 * deadCompV) * SQRT3_INV);
    const maxVolts = Math.max(0, (idleBudget ? 0.75 : 0.25) * availableV);
    const rippleLimitA = Math.max(
      0,
      idleBudget ? 0.75 * Math.min(limitA, tripA) : 0.5 * (tripA - limitA)
    );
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

    const linkMode = guideUI.linkMode();
    const lock = activeCount || streamActive ? null : guideUI.gate();
    const supported = !readback || readback.info?.tone !== 0;
    return {
      ds, lock, readback, scalars, pwmHz, bwHz, maxHz, idleBudget, maxVolts, rippleLimitA, quantFloorV, continuousLimitA,
      activeCount, activeVolts, activeRippleA, streamActive, streamRippleA, linkMode,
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
      case 'tone_channel': return '通道须为 0 至 3';
      case 'tone_frequency': return `频率须在 100–${Math.round(snap.maxHz)} Hz`;
      case 'tone_duration': return '时长须为 1–10000 ms';
      case 'tone_voltage': return `总幅值超出相压预算（上限 ${snap.maxVolts.toFixed(2)} V）`;
      case 'tone_current': return `估算纹波超出电流预算（上限 ${(snap.rippleLimitA * 1000).toFixed(0)} mA）`;
      case 'tone_melody': return '未知内置序列';
      case 'tone_unsupported': return '当前固件未启用音频能力（info.tone = 0）';
      case 'tone_state': return '当前轴状态禁止音频注入';
      case 'audio_can': return '实时音频流当前仅支持 USB 串口连接（CAN FD 暂未接入音频流）';
      case 'audio_file': return '请先选择要播放的 WAV / 音频文件';
      case 'audio_sample_rate': return `流采样率须在 4000–${Math.round(snap.pwmHz)} Hz`;
      case 'audio_frequency': return `高通与纹波估算下限须在 100–${Math.round(snap.maxHz)} Hz`;
      default: return blockerObj?.description || '设备还没就绪';
    }
  }

  /** 按固件 ToneStateBlocker + ToneParameterBlocker 计算单音准入与总预算。 */
  function evaluateTone(snap, channel, hz, volts, ms) {
    if (snap.lock) return { ok: false, code: 'locked', message: snap.lock.text, totalV: snap.activeVolts, totalRippleA: snap.activeRippleA };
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

  function resolveStreamHz(snap) {
    const raw = parseFinite(ui.stream.sampleHz);
    if (raw === 0) return Math.round(snap.pwmHz || 20000);
    return raw;
  }

  /** 按固件 AudioParameterBlocker + ToneController::checkAudioStream 预检长音频流。 */
  function evaluateStream(snap) {
    const sampleHz = resolveStreamHz(snap);
    const volts = parseFinite(ui.stream.voltsText);
    const minHz = parseFinite(ui.stream.minHzText);
    const ripple = Number.isFinite(minHz) && minHz > 0 && Number.isFinite(volts) && volts > 0
      ? estimateRipple(snap.scalars, minHz, volts)
      : 0;
    const totalV = snap.activeVolts + (Number.isFinite(volts) && volts > 0 ? volts : 0);
    const totalRippleA = snap.activeRippleA + ripple;
    const base = { totalV, totalRippleA, ripple };

    if (snap.lock) return { ok: false, code: 'locked', message: snap.lock.text, ...base };
    if (!snap.supported) return { ok: false, code: 'tone_unsupported', message: blockerLabel('tone_unsupported', snap), ...base };
    if (!snap.audioStreamSupported) return { ok: false, code: 'audio_can', message: blockerLabel('audio_can', snap), ...base };
    if (snap.readyReply && !snap.readyReply.ready) {
      return { ok: false, code: snap.readyReply.reason, message: blockerLabel(snap.readyReply.reason, snap, snap.readyReply), ...base };
    }
    if (ui.stream.playing) return { ok: false, code: 'busy', message: '已有实时音频流正在播放，请先停止。', ...base };
    if (!ui.stream.file.trim()) return { ok: false, code: 'audio_file', message: blockerLabel('audio_file', snap), ...base };
    if (!(sampleHz >= 4000 && sampleHz <= snap.pwmHz)) {
      return { ok: false, code: 'audio_sample_rate', message: blockerLabel('audio_sample_rate', snap), ...base };
    }
    const perFrame = ui.stream.codec === 'pcm16' ? 31 : (ui.stream.codec === 'pcm8' ? 62 : 125);
    if ((sampleHz / perFrame) * 980 > 921600 * 0.85) {
      return { ok: false, code: 'audio_bandwidth', message: '当前采样率与编码超出 921600 baud 串口安全带宽', ...base };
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

  function applyToneDemo(demo) {
    stopChannelsQuietly();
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
      ui.lastNote = 'C 大三和弦在响，3 个通道叠加，播完自动关桥。';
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
      ui.lastNote = '正在沿 d 轴播放长音频，不产生转矩。';
      ensureTickLoop();
    } else if (demo === 'overlimit') {
      ui.custom = { channel: '0', hzText: '200', voltsText: '4.00', msText: '500' };
      ui.stream = {
        ...defaultStreamState(),
        file: 'sub-bass-test.wav',
        fileDurationS: 10.0,
        voltsText: '3.80',
        minHzText: '120',
      };
      ui.lastNote = '4.00 V 超出相压预算，没有发送。';
    } else {
      ui.custom = { channel: 'auto', hzText: '1000', voltsText: '0.30', msText: '500' };
      ui.lastNote = IDLE_NOTE;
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

  function advanceStream(now) {
    const st = ui.stream;
    if (!st.playing) return false;
    const snap = readSnapshot();
    if (snap.ds.disconnected || snap.ds.unknown || !snap.audioStreamSupported) {
      stopStreamQuietly();
      ui.lastNote = '连接断了或不支持长音频，已停止播放。';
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
        ui.lastNote = '长音频放完了，已关桥。';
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
    const effectiveRipple = snap.streamRippleA;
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
    ui.lastNote = `已发送 ${noteNameForHz(hz)}${Math.round(hz)} Hz，估算纹波 ${(check.noteRipple * 1000).toFixed(0)} mA。` +
      (hz < snap.bwHz ? `频率低于电流环带宽 ${snap.bwHz} Hz，声音会变小。` : '');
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
        ui.lastNote = `${chord.label}和弦没有发送：${check.message}`;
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
    ui.lastNote = `正在播放${chord.label}和弦，占用 CH 0 到 CH ${chord.notes.length - 1}。`;
    ensureTickLoop();
    window.render();
  }

  function triggerMelody(melodyId) {
    const melody = MELODIES.find(m => m.id === melodyId);
    const snap = readSnapshot();
    const volts = parseFinite(ui.custom.voltsText);
    if (!melody) {
      ui.lastNote = blockerLabel('tone_melody', snap);
      window.render();
      return;
    }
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
    ui.lastNote = `正在播放${melody.name}，单音纹波最大 ${(check.worstRipple * 1000).toFixed(0)} mA。`;
    ensureTickLoop();
    window.render();
  }

  function toggleStream() {
    const st = ui.stream;
    if (st.playing) {
      if (st.phase === 'releasing') return;
      st.phase = 'releasing';
      st.releaseAt = Date.now();
      ui.lastNote = '正在停止长音频。';
      ensureTickLoop();
      window.render();
      return;
    }
    const snap = readSnapshot();
    const check = evaluateStream(snap);
    if (!check.ok) {
      ui.lastNote = check.message;
      window.render();
      return;
    }
    const now = Date.now();
    const sampleHz = resolveStreamHz(readSnapshot());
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
    ui.lastNote = `正在播放 ${st.file}。`;
    ensureTickLoop();
    window.render();
  }

  /** 立即静音，不渲染；由外壳在急停、断线等场合统一调用。 */
  function halt() {
    stopChannelsQuietly();
    stopStreamQuietly();
    ui.lastNote = IDLE_NOTE;
  }

  /** 正常停声：单音立即结束，长音频先平滑释放。 */
  function stopAll() {
    stopChannelsQuietly();
    if (ui.stream.playing) {
      ui.stream.phase = 'releasing';
      ui.stream.releaseAt = Date.now();
      ui.lastNote = '正在停止长音频。';
    } else {
      ui.lastNote = '已停声，确认静音。';
    }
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

  function canAttemptTone(snap) {
    return !snap.lock && snap.supported && (!snap.readyReply || snap.readyReply.ready);
  }

  /** 页首说明：不能发声的原因优先，其次是自定单音的参数错误，最后是上一次操作的结果。 */
  function noteView(snap, customCheck) {
    if (snap.lock) return { ...snap.lock, tone: snap.lock.danger ? 'danger' : 'warn' };
    if (!snap.supported) return { tone: 'danger', text: '当前固件不支持电机音频，需要先升级固件。' };
    if (snap.readyReply && !snap.readyReply.ready) {
      const { description, id } = snap.readyReply;
      return { tone: 'warn', text: description, label: id && '去处理', attr: id && guideUI.act('task:' + id) };
    }
    if (!customCheck.ok && !snap.activeCount && !snap.streamActive) return { tone: 'danger', text: `${customCheck.message}。` };
    return { tone: '', text: ui.lastNote };
  }

  const noteHtml = view => `<span data-tone="${view.tone}">${esc(view.text)}</span>${view.label ? guideUI.button(view.label, view.attr) : ''}`;

  /** 三项安全预算；空闲时按当前单音参数预估，发声时显示合计。 */
  function budgetHtml(snap, customCheck) {
    const playing = snap.activeCount > 0 || snap.streamActive;
    const volts = playing ? snap.activeVolts : customCheck.totalV || 0;
    const amps = playing ? snap.activeRippleA : customCheck.totalRippleA || 0;
    const cell = (name, rule, value, ratio) => `<div>
      <span>${name}</span><span>${rule}</span>
      <strong>${value}</strong>
      <div class="tone-meter" data-level="${levelTag(ratio)}" data-live="${playing}"><i style="width:${Math.min(100, ratio * 100).toFixed(0)}%"></i></div>
    </div>`;
    return cell('允许频段', 'PWM 频率的 1/4', `100–${Math.round(snap.maxHz)} Hz`, 0)
      + cell(playing ? '合计电压' : '下一音电压', snap.idleBudget ? '空闲相压 75%' : '闭环相压 25%', snap.ds.disconnected ? '—' : `${volts.toFixed(2)} / ${snap.maxVolts.toFixed(2)} V`, snap.maxVolts > 0 ? volts / snap.maxVolts : 0)
      + cell(playing ? '合计纹波' : '下一音纹波', snap.idleBudget ? '空闲限流 75%' : '过流余量 50%', snap.ds.disconnected ? '—' : `${(amps * 1000).toFixed(0)} / ${(snap.rippleLimitA * 1000).toFixed(0)} mA`, snap.rippleLimitA > 0 ? amps / snap.rippleLimitA : 0);
  }

  function streamStatusView(snap, check) {
    const st = ui.stream;
    if (st.playing) return { showError: false, text: `正在播放，估算纹波 ${(snap.streamRippleA * 1000).toFixed(0)} mA。` };
    if (!canAttemptTone(snap)) return { showError: false, text: '' };
    if (!check.ok) return { showError: true, text: `${check.message}。` };
    return { showError: false, text: `可以播放，估算纹波 ${(check.ripple * 1000).toFixed(0)} mA。` };
  }

  const streamTime = st => st.playing
    ? `${st.elapsedS.toFixed(1)} / ${st.totalS.toFixed(1)} s`
    : `${st.fileDurationS.toFixed(1)} s`;
  const streamStat = st => `缓冲 ${st.buffered}/${st.capacity}，欠载 ${st.underruns}，丢包 ${st.drops}，热限 ${st.thermalPct}%`;

  function patchProgressDom(now) {
    document.querySelectorAll('[data-tone-ch-card]').forEach(card => {
      const idx = Number(card.dataset.toneChCard);
      const ch = ui.channels[idx];
      const { remMs, pct } = activeChannelInfo(ch, now);
      card.querySelector('.tone-meter > i').style.width = pct + '%';
      card.querySelector('.tone-ch-time').textContent = ch.active ? `${(remMs / 1000).toFixed(1)} s` : '';
    });
    const st = ui.stream;
    const progBar = document.getElementById('tone-stream-prog-bar');
    const timeEl = document.getElementById('tone-stream-time');
    const telemetryEl = document.getElementById('tone-stream-telemetry');
    if (progBar) {
      const pct = st.playing && st.totalS > 0 ? Math.min(100, Math.round((st.elapsedS / st.totalS) * 100)) : 0;
      progBar.style.width = pct + '%';
    }
    if (timeEl) timeEl.textContent = streamTime(st);
    if (telemetryEl) telemetryEl.textContent = streamStat(st);
  }

  function streamInvalidState(st, streamCheck) {
    const active = !st.playing;
    return {
      sampleHz: active && (streamCheck.code === 'audio_sample_rate' || streamCheck.code === 'audio_bandwidth'),
      codec: active && streamCheck.code === 'audio_bandwidth',
      volts: active && (streamCheck.code === 'tone_voltage' || streamCheck.code === 'tone_current'),
      minHz: active && streamCheck.code === 'audio_frequency',
    };
  }

  function melodyStatusView(snap, melody, res) {
    const totalMs = melody.notes.reduce((sum, [, ms]) => sum + ms, 0);
    if (canAttemptTone(snap) && !snap.activeCount && !snap.streamActive && !res.ok) return { showError: true, text: `${res.message}。` };
    return { showError: false, text: `${melody.notes.length} 个音，共 ${totalMs} ms` };
  }

  /** 输入参数时就地更新预检反馈与按钮状态，不重绘整页以免丢失焦点。 */
  function patchLiveValidationDom() {
    const snap = readSnapshot();
    const resolvedCh = resolveChannel(ui.custom.channel);
    const customHz = parseFinite(ui.custom.hzText);
    const customVolts = parseFinite(ui.custom.voltsText);
    const customMs = parseFinite(ui.custom.msText);
    const customCheck = evaluateTone(snap, resolvedCh, customHz, customVolts, customMs);
    document.querySelector('[data-tone-note-line]').innerHTML = noteHtml(noteView(snap, customCheck));
    document.querySelector('[data-tone-budget]').innerHTML = budgetHtml(snap, customCheck);
    const playBtn = document.getElementById('tone-custom-play');
    if (playBtn) playBtn.disabled = !customCheck.ok;
    const invalidFields = {
      hzText: customCheck.code === 'tone_frequency',
      voltsText: ['tone_voltage', 'tone_current'].includes(customCheck.code),
      msText: customCheck.code === 'tone_duration',
    };
    for (const [name, invalid] of Object.entries(invalidFields)) {
      document.querySelector(`[data-tone-input="${name}"]`).dataset.invalid = String(invalid);
    }

    MELODIES.forEach(m => {
      const meta = document.querySelector(`[data-tone-melody-meta="${m.id}"]`);
      const mView = melodyStatusView(snap, m, evaluateMelody(snap, m, customVolts));
      meta.dataset.error = String(mView.showError);
      meta.textContent = mView.text;
    });

    const st = ui.stream;
    const streamCheck = evaluateStream(snap);
    const streamInvalid = streamInvalidState(st, streamCheck);
    const streamView = streamStatusView(snap, streamCheck);
    const streamBtn = document.getElementById('tone-stream-play');
    if (!streamBtn) return;
    const streamMsgEl = document.getElementById('tone-stream-msg');
    streamMsgEl.dataset.error = String(streamView.showError);
    streamMsgEl.textContent = streamView.text;
    streamBtn.disabled = st.playing ? st.phase === 'releasing' : !streamCheck.ok;
    for (const [name, key] of [['sampleHz', 'sampleHz'], ['codec', 'codec'], ['voltsText', 'volts'], ['minHzText', 'minHz']]) {
      document.querySelector(`[data-tone-stream="${name}"]`).dataset.invalid = String(streamInvalid[key]);
    }
  }

  /** 提示音的音高走势：横向是时间，越高音越高。 */
  function melodyShape(notes) {
    let x = 2;
    return notes.map(([hz, ms]) => {
      const width = ms / 600 * 78;
      const segment = `M${x.toFixed(1)} ${(28 - (hz - 600) / 1000 * 24).toFixed(1)}h${(width - 2).toFixed(1)}`;
      x += width;
      return segment;
    }).join('');
  }

  function renderStream(snap) {
    const st = ui.stream;
    const head = '<h3>长音频流</h3>';
    const picker = '<input type="file" hidden accept=".wav,.m4a,.mp3,.flac,.ogg,audio/*" data-tone-stream-picker>';
    if (!snap.audioStreamSupported && snap.supported) return `${head}<p>播放 WAV 或 M4A 文件，只支持 USB 串口连接，CAN 连接用不了。</p>
      <div class="tone-row">${guideUI.button('换成串口连接', guideUI.act('go:board'))}</div>`;
    if (!st.file.trim()) return `${head}<p>播放 WAV 或 M4A 文件，只支持 USB 串口连接。</p>
      <div class="tone-row">${picker}${guideUI.button('选择文件…', 'data-tone-action="browse-stream"')}${guideUI.button('用示例', 'data-tone-action="load-demo-wav"')}</div>`;

    const check = evaluateStream(snap);
    const invalid = streamInvalidState(st, check);
    const status = streamStatusView(snap, check);
    const off = st.playing ? 'disabled' : '';
    const pct = st.totalS > 0 ? Math.min(100, Math.round((st.elapsedS / st.totalS) * 100)) : 0;
    return `${head}
      <div class="tone-row"><strong class="tone-file">${esc(st.file)}</strong><span class="mono" id="tone-stream-time">${streamTime(st)}</span>
        ${picker}${guideUI.button('换文件', 'data-tone-action="browse-stream"', '', st.playing)}</div>
      <div class="tone-stream-grid">
        <label class="tone-field"><span>采样率</span><select title="跟随 PWM 时按 1:1 直出，没有插值衰减，但占用的串口带宽最高。" data-tone-stream="sampleHz" data-invalid="${invalid.sampleHz}" ${off}>${STREAM_RATES.map(hz => `<option value="${hz}" ${String(st.sampleHz) === String(hz) ? 'selected' : ''}>${hz === 0 ? '跟随 PWM' : `${hz / 1000} kHz`}</option>`).join('')}</select></label>
        <label class="tone-field"><span>编码</span><select title="IMA-ADPCM 最省带宽；PCM-8 带噪声整形；PCM-16 无损，占用带宽最高。" data-tone-stream="codec" data-invalid="${invalid.codec}" ${off}>${STREAM_CODECS.map(([val, label]) => `<option value="${val}" ${st.codec === val ? 'selected' : ''}>${label}</option>`).join('')}</select></label>
        <label class="tone-field"><span>注入轴</span><select title="q 轴沿力矩方向；d 轴沿磁链方向，静止时振动更小。" data-tone-stream="axis" ${off}>${STREAM_AXES.map(([val, label]) => `<option value="${val}" ${st.axis === val ? 'selected' : ''}>${label}</option>`).join('')}</select></label>
        <label class="tone-field"><span>幅值 / V</span><input type="text" inputmode="decimal" data-tone-stream="voltsText" data-invalid="${invalid.volts}" value="${esc(st.voltsText)}" ${off}></label>
        <label class="tone-field"><span>最低频率 / Hz</span><input type="text" inputmode="decimal" data-tone-stream="minHzText" data-invalid="${invalid.minHz}" value="${esc(st.minHzText)}" ${off}></label>
        <button type="button" id="tone-stream-play" class="${st.playing ? '' : 'primary'}" data-tone-action="toggle-stream" ${(st.playing ? st.phase === 'releasing' : !check.ok) ? 'disabled' : ''}>${st.playing ? '停止播放' : '播放'}</button>
      </div>
      <p id="tone-stream-msg" data-error="${status.showError}">${esc(status.text)}</p>
      ${st.playing ? `<div class="tone-meter" data-live="true"><i id="tone-stream-prog-bar" style="width:${pct}%"></i></div>
      <span class="mono" id="tone-stream-telemetry">${streamStat(st)}</span>` : ''}`;
  }

  function render() {
    applyUrlDemoOnce();
    const snap = readSnapshot();
    const now = Date.now();
    const playing = snap.activeCount > 0 || snap.streamActive;
    const canPlay = canAttemptTone(snap);
    const customVolts = parseFinite(ui.custom.voltsText);
    const customCheck = evaluateTone(
      snap, resolveChannel(ui.custom.channel), parseFinite(ui.custom.hzText), customVolts, parseFinite(ui.custom.msText));
    const sounding = hz => ui.channels.some(ch => ch.active && ch.endsAt > now && Math.abs(ch.hz - hz) < 2);
    const pressed = on => `aria-pressed="${on}" ${canPlay ? '' : 'disabled'}`;
    const field = (label, name, invalid) => `<label class="tone-field"><span>${label}</span>
      <input type="text" inputmode="decimal" data-tone-input="${name}" data-invalid="${invalid}" value="${esc(ui.custom[name])}"></label>`;

    return `<main class="page guide-page">
      <div class="guide-scroll" data-route="tone"><div class="tone-page">
        <section class="gh-card tone-synth" aria-label="即时发声">
          <div class="tone-head"><h2>电机音频</h2><div class="tone-note" data-tone-note-line role="status">${noteHtml(noteView(snap, customCheck))}</div>
            ${guideUI.button('停止发声', 'data-tone-action="stop-all"', '', !playing || ui.stream.phase === 'releasing')}</div>
          <div class="tone-budget" data-tone-budget>${budgetHtml(snap, customCheck)}</div>
          <div class="tone-custom">
            ${field('幅值 / V', 'voltsText', ['tone_voltage', 'tone_current'].includes(customCheck.code))}
            ${field('时长 / ms', 'msText', customCheck.code === 'tone_duration')}
            <label class="tone-field"><span>通道</span><select data-tone-input="channel">
              <option value="auto" ${ui.custom.channel === 'auto' ? 'selected' : ''}>自动</option>
              ${ui.channels.map((_, idx) => `<option value="${idx}" ${ui.custom.channel === String(idx) ? 'selected' : ''}>CH ${idx}</option>`).join('')}
            </select></label>
            ${field('自定频率 / Hz', 'hzText', customCheck.code === 'tone_frequency')}
            <button type="button" id="tone-custom-play" class="primary" data-tone-action="play-custom" ${customCheck.ok ? '' : 'disabled'}>播放单音</button>
          </div>
          <div class="tone-keys" role="group" aria-label="音阶，条越长音越低">
            ${NOTES.map(([name, hz]) => `<button type="button" data-tone-note="${hz}" ${pressed(sounding(hz))} style="height:${Math.round(100 * NOTES[0][1] / hz)}%">
              <strong>${name}</strong><small class="mono">${hz} Hz</small></button>`).join('')}
          </div>
          <div class="tone-row"><span>工程频点</span>${QUICK_FREQS.map(hz => `<button type="button" data-tone-note="${hz}" ${pressed(sounding(hz))}>${hz} Hz</button>`).join('')}
            <span>和弦</span>${CHORDS.map(c => `<button type="button" data-tone-chord="${c.id}" ${pressed(c.notes.every(([, hz]) => sounding(hz)))}>${c.label}</button>`).join('')}</div>
        </section>

        <div class="tone-side">
          <section class="gh-card" aria-label="通道">
            <h3>4 个通道<span>${snap.activeCount ? `${snap.activeCount} 个在响` : '全部空闲'}</span></h3>
            ${ui.channels.map((ch, idx) => {
              const { running, remMs, pct } = activeChannelInfo(ch, now);
              return `<div class="tone-ch" data-tone-ch-card="${idx}" data-active="${running}">
                <span>CH ${idx}</span><b>${running ? `${noteNameForHz(ch.hz)}${Math.round(ch.hz)} Hz，${ch.volts.toFixed(2)} V` : `上次 ${Math.round(ch.lastHz)} Hz`}</b>
                <span class="tone-ch-time mono">${running ? `${(remMs / 1000).toFixed(1)} s` : ''}</span>
                ${running ? `<button type="button" data-tone-stop-ch="${idx}">停</button>` : `<button type="button" data-tone-replay="${idx}" ${canPlay ? '' : 'disabled'}>重播</button>`}
                <div class="tone-meter" data-live="true"><i style="width:${pct}%"></i></div>
              </div>`;
            }).join('')}
          </section>
          <section class="gh-card" aria-label="内置提示音">
            <h3>内置提示音</h3>
            ${MELODIES.map(m => {
              const view = melodyStatusView(snap, m, evaluateMelody(snap, m, customVolts));
              return `<div class="tone-melody" data-playing="${ui.melodyRun?.id === m.id}">
                <div><b>${esc(m.name)}</b><span data-tone-melody-meta="${m.id}" data-error="${view.showError}">${esc(view.text)}</span></div>
                <svg width="84" height="32" viewBox="0 0 84 32" aria-hidden="true"><path d="${melodyShape(m.notes)}"/></svg>
                <button type="button" data-tone-melody="${m.id}" ${canPlay ? '' : 'disabled'}>播放</button>
              </div>`;
            }).join('')}
          </section>
          <section class="gh-card tone-stream" aria-label="长音频流">${renderStream(snap)}</section>
        </div>
      </div></div>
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
      const file = e.target.files?.[0];
      if (file) {
        ui.stream.file = file.name;
        ui.stream.fileDurationS = 18.0;
        ui.activeDemo = '';
        ui.lastNote = `已选好 ${file.name}，可以调整参数后播放。`;
        window.render();
      }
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
      ui.lastNote = `CH ${chIdx} 已停。`;
      window.render();
      return;
    }
    const action = btn.getAttribute('data-tone-action');
    if (action === 'play-custom') {
      triggerSingle(
        resolveChannel(ui.custom.channel), parseFinite(ui.custom.hzText),
        parseFinite(ui.custom.voltsText), parseFinite(ui.custom.msText));
    } else if (action === 'load-demo-wav') {
      const [name, dur] = ['demo-chime-20k.wav', 12.0];
      ui.stream.file = name;
      ui.stream.fileDurationS = dur;
      ui.activeDemo = '';
      ui.lastNote = `已选好 ${name}，可以调整参数后播放。`;
      window.render();
    } else if (action === 'browse-stream') {
      document.querySelector('[data-tone-stream-picker]')?.click();
    } else if (action === 'toggle-stream') {
      toggleStream();
    } else if (action === 'stop-all') {
      stopAll();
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
    halt,
    stopAll,
  };
})();
