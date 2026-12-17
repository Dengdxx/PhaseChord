/** @file 标定校准原型。所有动作复用当前演练 RAM、设备读回和保存快照，并提供精简的标定参数弹窗。 */
(() => {
  'use strict';

  const groups = [
    ['电流采样', ['zero']], ['电机电气参数', ['rl']],
    ['编码器与换相', ['sweep']], ['齿槽补偿', ['cogging']]
  ];
  const actions = {
    zero: { title: '三相电流校零', description: '测量三相零电流时的 ADC 偏置。', setup: '保持关桥，确认三相实际电流均为零。' },
    rl: {
      title: '相电阻与相电感',
      description: '先用两档电压和稳态电流辨识相电阻，再用电流瞬态和刚测得的相电阻估算相电感。两步连续执行，相电阻失败时不再测相电感。',
      setup: '固定电机轴，核对台架的限压、限流和独立断电条件。'
    },
    sweep: {
      title: '换相与编码器',
      description: '正反向扫转，确定编码器方向和换相电角度偏置；勾选误差表时，同一次扫转还会生成 256 点角度校正表。',
      setup: '核对极对数，卸除外载，确认转轴可低负载自由转动，正反两个方向均有整圈以上行程。'
    },
    cogging: {
      title: '齿槽标定',
      description: '正反向变速闭环扫转，在 256 个机械位置学习抵消齿槽力矩所需的电流。',
      setup: '确认电流环和位置保持已验证，卸除周期性外负载，并留出双向多圈转动行程。'
    }
  };
  const CAL_PARAM_SPECS = [
    ['calibration_voltage_v', '校准电压上限', 'V', 0, 60, 0.05, 2, 0.6],
    ['calibration_current_a', '校准电流上限', 'A', 0, 30, 0.05, 2, 0.5],
    ['calibration_resistance_target_a', '测阻目标电流', 'A', 0, 30, 0.05, 2, 0],
    ['calibration_resistance_max_beta_ratio', '测阻正交电流比上限', '', 0, 5, 0.05, 2, 0],
    ['calibration_settle_s', '校准稳定等待', 's', 0.01, 10, 0.05, 2, 0.1],
    ['calibration_speed_turns_s', '校准扫转转速', 'rev/s', 0.01, 10, 0.05, 2, 0.2]
  ];

  let selected = urlParams.get('calFault') === 'motion' ? 'rl' : 'sweep';
  let encoderTable = true;
  let verifyMessage = '';
  const latest = new Map();
  let paramDraft = {};
  let paramBaseline = {};
  let writtenSession = null;

  const fmt = (value, places = 3) => String(Number(Number(value).toFixed(places)));
  const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);

  function fwKinds(id) {
    if (id === 'rl') return ['r', 'l'];
    if (id === 'sweep') return [encoderTable ? 'encoder' : 'commutation'];
    return [id];
  }

  function actionEffect(id) {
    if (id !== 'sweep') return '';
    return encoderTable
      ? '更新方向与换相偏置，启用新的编码器误差表，并停用旧齿槽补偿。'
      : '更新方向与换相偏置，停用旧编码器误差表和齿槽补偿。';
  }

  function summary(kind, p) {
    if (!p) return '未读回';
    switch (kind) {
      case 'zero': return [1, 2, 4].every(bit => p.current_zero_valid_mask & bit) ? '三相有效' : '待校零';
      case 'rl':
        if (p.phase_resistance_ohm > 0 && p.phase_inductance_h > 0) {
          return fmt(p.phase_resistance_ohm) + ' Ω · ' + fmt(p.phase_inductance_h * 1000) + ' mH';
        }
        return p.phase_resistance_ohm > 0 ? 'R 已标定 · L 待标定' : '待标定';
      case 'sweep':
        if (!p.commutation_calibrated) return '待标定';
        return p.encoder_correction_enabled ? '换相有效 · 误差表启用' : '换相有效 · 误差表未启用';
      case 'cogging': return p.cogging_enabled ? '补偿已启用' : '补偿未启用';
    }
  }

  function summaryTone(kind, p) {
    if (!p) return 'idle';
    switch (kind) {
      case 'zero': return [1, 2, 4].every(bit => p.current_zero_valid_mask & bit) ? 'done' : 'idle';
      case 'rl':
        if (p.phase_resistance_ohm > 0 && p.phase_inductance_h > 0) return 'done';
        return p.phase_resistance_ohm > 0 ? 'partial' : 'idle';
      case 'sweep':
        if (!p.commutation_calibrated) return 'idle';
        return p.encoder_correction_enabled ? 'done' : 'partial';
      case 'cogging': return p.cogging_enabled ? 'done' : 'idle';
      default: return 'idle';
    }
  }

  function metrics(kind, p) {
    const value = (key, scale = 1, places = 3) => p ? fmt(p[key] * scale, places) : '—';
    const dir = !p?.commutation_calibrated ? '—' : p.direction > 0 ? '+1' : '−1';
    const offset = p?.commutation_calibrated ? value('electrical_offset_rad', 1, 4) : '—';
    switch (kind) {
      case 'zero': return ['a', 'b', 'c'].map((phase, i) => [phase.toUpperCase() + ' 相零偏',
        p && (p.current_zero_valid_mask & (1 << i)) ? value('offset_' + phase, 1, 1) : '—', 'counts']);
      case 'rl': return [
        ['相电阻 R', p?.phase_resistance_ohm ? value('phase_resistance_ohm') : '—', 'Ω'],
        ['相电感 L', p?.phase_inductance_h ? value('phase_inductance_h', 1000) : '—', 'mH'],
        ['校准电流上限', value('calibration_current_a'), 'A']];
      case 'sweep': return [['编码器方向', dir, ''], ['换相偏置', offset, 'rad'],
        ['校正满幅', p?.encoder_correction_enabled ? value('encoder_correction_scale_turns', 360) : '—', '°']];
      case 'cogging': return [['补偿满幅', p?.cogging_enabled ? value('cogging_scale_a') : '—', 'A'],
        ['运行限流', value('current_limit_a'), 'A'], ['转矩常数 Kt', value('torque_constant_nm_per_a'), 'N·m/A']];
    }
  }

  function tablePlot(kind, config) {
    const encoder = kind === 'sweep';
    const key = encoder ? 'encoder_correction' : 'cogging';
    const label = encoder ? '角度校正量' : '补偿电流';
    const unit = encoder ? '°' : 'mA';
    if (!config?.scalars[key + '_enabled']) {
      return `<figure class="cal-plot is-empty"><figcaption><strong>${label} <small>/ ${unit}</small></strong><span>机械角度 · 256 点</span></figcaption>
        <div class="cal-plot-empty">256 点表尚未启用或读回 · 执行标定或读取 RAM 后显示曲线</div></figure>`;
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

  function block(read) {
    if (!read) return '请先连接设备并读取状态。';
    if (!canUseStoppedDevice(read.status)) return '等待设备空闲并确认关桥。';
    const p = read.configuration.scalars;
    if (selected !== 'zero' && p.soft_min_turns < p.soft_max_turns) return '软行程已启用，无法执行带电标定。';
    return selected === 'zero' ? '' : GuideTask.configurationBlockers(fwKinds(selected)[0])[0]?.reason || '';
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
    else if (taskId === 'cal.commutation' || taskId === 'cal.encoder-basic' || taskId === 'cal.encoder' || taskId === 'cal.sweep') {
      selected = 'sweep';
      if (taskId === 'cal.commutation') encoderTable = false;
      else if (taskId === 'cal.encoder-basic' || taskId === 'cal.encoder') encoderTable = true;
    } else if (taskId === 'algorithm.cogging-calibration') selected = 'cogging';
  }

  function renderPage() {
    const read = GuideTask.deviceState().readback;
    const config = read?.configuration, p = config?.scalars;
    const a = actions[selected], reason = block(read);
    const effect = actionEffect(selected);
    const optionHtml = selected === 'sweep'
      ? `<label class="cal-option"><input type="checkbox" data-cal-option="encoderTable" ${encoderTable ? 'checked' : ''}> 生成并启用编码器误差表</label>`
      : '';
    const stepsHtml = selected === 'rl'
      ? '<p class="cal-steps">将依次执行相电阻（cal r）和相电感（cal l）。</p>'
      : '';
    const runs = latest.get(guideUI.sessionKey());
    const last = runs?.get(selected);
    const feedback = read?.status.state === 'fault' && read.status.cal_failure === 6
      ? '标定期间轴位置变化 6 码，门限 4 码。'
      : reason || (last ? last.time + ' 已读回 · ' + last.change : '');
    const saved = GuideTask.configurationSummary();
    const hasSaved = saved.savedCount !== null;
    const idle = canUseStoppedDevice(read?.status);
    const faulted = DeviceStatus.wireProtection(read?.status) === 'fault';
    const nav = groups.map(([group, ids]) => `<div class="cal-group"><h3>${group}</h3>${ids.map(id =>
      `<button type="button" data-cal-select="${id}" aria-pressed="${selected === id}"><span class="cal-nav-title"><i class="cal-dot" data-tone="${summaryTone(id, p)}" aria-hidden="true"></i><strong>${actions[id].title}</strong></span>
       <small>${summary(id, p)}</small></button>`).join('')}</div>`).join('');
    const saveText = verifyMessage || (!read
      ? '等待读取 RAM'
      : saved.saved
        ? '当前 RAM 与已保存快照一致'
        : runs?.size
          ? '标定结果已写入 RAM，尚未保存到 Flash。'
          : '保存整份 RAM 配置，包含两张补偿表。');
    return `<section class="cal-page">
      <header class="cal-top">
        <h2>标定校准</h2>
        <div class="cal-top-actions">
          <button type="button" data-cal-action="open-params" ${!guideUI.isConnected() || guideUI.isBusy() ? 'disabled' : ''}>标定参数…</button>
          <button type="button" data-cal-action="read" ${!guideUI.isConnected() || guideUI.isBusy() ? 'disabled' : ''}>读取 RAM</button>
        </div>
      </header>
      ${faulted ? `<div class="cal-fault" role="alert"><span><strong>${read.status.cal_failure === 6 ? '标定失败 · 检测到轴移动' : '设备故障已锁存'}</strong><small>fault=${esc(read.status.fault ?? '未读')} · board_fault=${esc(read.status.board_fault ?? '未读')} · cal_failure=${esc(read.status.cal_failure ?? '未读')}</small></span><button data-cal-action="clear" ${canUseStoppedDevice(read.status, true) ? '' : 'disabled'}>清除故障</button></div>` : ''}
      <div class="cal-layout"><nav class="cal-list" aria-label="标定项目">${nav}</nav>
      <article class="cal-detail"><div class="cal-title"><h3>${a.title}</h3><span class="cal-ready" data-ready="${!reason}">${reason ? '未就绪' : '设备就绪'}</span></div>
      <p class="cal-description">${a.description}</p>
      <section class="cal-results"><div class="cal-section-head"><h4>当前 RAM</h4><span>${p && ['sweep', 'cogging', 'zero'].includes(selected) ? summary(selected, p) : ''}</span></div>
      <dl class="cal-metrics">${metrics(selected, p).map(([label, value, unit]) =>
        `<div><dt>${label}</dt><dd>${value} <small>${unit}</small></dd></div>`).join('')}</dl>
      ${selected === 'sweep' || selected === 'cogging' ? tablePlot(selected, config) : ''}</section>
      <section class="cal-prep"><h4>执行条件</h4><p>${a.setup}</p>${stepsHtml}${optionHtml}${effect ? `<p class="cal-effect">${effect}</p>` : ''}</section>
      <div class="cal-run"><button type="button" class="primary" data-cal-action="prepare" ${reason ? 'disabled' : ''}>开始标定</button>
      <span role="status">${feedback}</span></div>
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
      case 'prepare': {
        if (block(read)) return;
        const effect = actionEffect(selected);
        const stepsHtml = selected === 'rl'
          ? '<p class="cal-steps">将依次执行相电阻（cal r）和相电感（cal l）。</p>'
          : '';
        guideUI.dialog(a.title, `<p>${a.setup}</p>${stepsHtml}${effect ? '<p>' + effect + '</p>' : ''}
          <div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-cal-action="run">确认并模拟标定</button></div>`);
        return;
      }
      case 'run': {
        guideUI.closeDialog();
        if (block(read)) break;
        const before = summary(selected, read.configuration.scalars);
        const kinds = fwKinds(selected);
        for (const k of kinds) GuideTask.applyCalibration(k);
        const after = summary(selected, GuideTask.refreshDevice().readback.configuration.scalars);
        const change = before === after ? after : before + ' → ' + after;
        const key = guideUI.sessionKey();
        if (!latest.has(key)) latest.set(key, new Map());
        latest.get(key).set(selected, { time: new Date().toLocaleTimeString('zh-CN', { hour12: false }), change });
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
      return;
    }
    const opt = e.target.closest('[data-cal-option="encoderTable"]');
    if (!opt) return;
    encoderTable = Boolean(opt.checked);
    window.render();
  });

  // 256 点表悬停十字游标：按真实样本下标计算机械角度与补偿物理量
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
    if (lineEl) {
      lineEl.setAttribute('x1', cx.toFixed(1));
      lineEl.setAttribute('x2', cx.toFixed(1));
      lineEl.hidden = false;
    }
    if (dotEl) {
      dotEl.setAttribute('cx', cx.toFixed(1));
      dotEl.setAttribute('cy', cy.toFixed(1));
      dotEl.hidden = false;
    }
    const readout = svg.closest('.cal-plot')?.querySelector('[data-cal-readout]');
    if (readout) {
      readout.textContent = `θ = ${deg.toFixed(1)}° (#${idx}) · ${physVal >= 0 ? '+' : ''}${fmt(physVal)} ${unit}`;
    }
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

  window.CalibrationGuide = { render: renderPage, selectTask, openParams };
})();
