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

  const emptyChannels = () =>
    Array.from({ length: CHANNEL_COUNT }, () => ({
      active: false, hz: 0, volts: 0, durationMs: 0, startedAt: 0, endsAt: 0, lastHz: 1000, lastVolts: 0.3, lastMs: 500,
    }));

  const ui = {
    melodyVoltsText: '0.30',
    custom: { channel: 'auto', hzText: '1000', voltsText: '0.30', msText: '500' },
    channels: emptyChannels(),
    melodyRun: null,
    lastCommand: 'tone 0 1000 0.30 500',
    lastNote: '空闲就绪；点击音阶或提示音可零 Iq 自动开桥发声。',
    demoInited: false,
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

    return {
      ds, readback, scalars, pwmHz, bwHz, maxHz, maxVolts, rippleLimitA, quantFloorV,
      activeCount, activeVolts, activeRippleA,
      spinRunning: Boolean(window.SpinGuide?.running?.()),
      supported: !readback || readback.info?.tone !== 0,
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
    let totalV = 0;
    let totalRippleA = 0;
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

  function applyUrlDemoOnce() {
    if (ui.demoInited) return;
    ui.demoInited = true;
    const demo = urlParams.get('toneDemo');
    if (demo === 'chord') {
      const now = Date.now();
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
    } else if (demo === 'overlimit') {
      ui.custom = { channel: '0', hzText: '200', voltsText: '0.80', msText: '500' };
      ui.melodyVoltsText = '1.35';
      ui.lastCommand = 'tone 0 200 0.80 500';
      ui.lastNote = '200 Hz·0.80 V 预估纹波超限，提示音 1.35 V 超过电压上限，已拦截。';
    }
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

  function stopAll(immediate = false) {
    stopChannelsQuietly();
    if (ui.tickTimer) { clearInterval(ui.tickTimer); ui.tickTimer = null; }
    ui.lastCommand = immediate ? 'stop' : 'tone stop';
    ui.lastNote = immediate ? '已执行急停：立即静音并关桥。' : '已发送 tone stop（包络平滑释放）。';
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
        <div class="tone-alert-copy"><strong>闭环试转运行中</strong><span>音频将直接叠加到 q 轴电压前馈。</span></div>
      </div>`;
    }
    return '';
  }

  function render() {
    applyUrlDemoOnce();
    const snap = readSnapshot();
    const now = Date.now();
    const isPlaying = snap.activeCount > 0;
    const axisState = snap.ds.readback?.status?.state || 'offline';
    const readyOk = !snap.ds.disconnected && !snap.ds.unknown && snap.supported && (!snap.readyReply || snap.readyReply.ready);

    const resolvedCh = resolveChannel(ui.custom.channel);
    const customVolts = parseFinite(ui.custom.voltsText);
    const customHz = parseFinite(ui.custom.hzText);
    const customMs = parseFinite(ui.custom.msText);
    const customCheck = evaluateTone(snap, resolvedCh, customHz, customVolts, customMs);

    const meterVolts = isPlaying ? snap.activeVolts : (customCheck.totalV || 0);
    const meterRipple = isPlaying ? snap.activeRippleA : (customCheck.totalRippleA || 0);
    const vRatio = snap.maxVolts > 0 ? meterVolts / snap.maxVolts : 0;
    const iRatio = snap.rippleLimitA > 0 ? meterRipple / snap.rippleLimitA : 0;

    const readinessText = snap.ds.unknown ? '输出未知'
      : snap.ds.disconnected ? '未连接'
      : !snap.supported ? '固件不支持'
      : isPlaying ? `发声中 · ${snap.activeCount} 通道`
      : readyOk ? '设备就绪（空闲自动零 Iq 开桥）' : '待处理准入前提';

    const mVolts = parseFinite(ui.melodyVoltsText);

    return `<main class="page guide-page" aria-label="电机音频">
      <h1 class="gh-sr-title">电机音频</h1>
      ${guideUI.deviceHeaderHtml()}
      <div class="guide-scroll" data-route="tone">
        <div class="tone-page">
          <div class="tone-top">
            <div class="tone-top-left">
              <h2>电机音频</h2>
              <span class="tone-cap-tag" data-tone="${snap.supported ? 'ok' : 'danger'}">${snap.supported ? '4 通道 · q 轴注入' : 'info.tone = 0'}</span>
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

              <footer class="tone-side-foot">
                <div class="tone-foot-row"><span>轴与 CAN 映射</span><code>${esc(axisState)}${axisState === 'tone' ? ' (9)' : ''} · opcode 12</code></div>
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
    } else if (action === 'stop-all') {
      stopAll(false);
    } else if (action === 'estop') {
      stopAll(true);
    }
  });

  window.TonePage = {
    render,
    active() {
      const now = Date.now();
      return ui.channels.some(ch => ch.active && ch.endsAt > now);
    },
    idlePlaying() {
      return !window.SpinGuide?.running?.() && this.active();
    },
    statusSummary() {
      const snap = readSnapshot();
      if (!this.active()) return null;
      const linkMap = { can: 'CAN 在线', serial: '串口在线', demo: '模拟' };
      const linkText = linkMap[window.guideUI?.linkMode?.() || 'serial'] || '设备在线';
      if (window.SpinGuide?.running?.()) {
        return [linkText, `闭环 + 音频 ${snap.activeCount} 通道`, `q 轴 ${snap.activeVolts.toFixed(2)} V`, 'busy'];
      }
      return [linkText, '音频发声 (tone)', `${snap.activeCount} 通道 · ${snap.activeVolts.toFixed(2)} V`, 'busy'];
    },
    stopAll,
    emergencyStop() { stopAll(true); },
  };
})();
