/** @file 标定校准原型。所有动作复用当前演练会话的 RAM、设备读回和保存快照。列表项按依赖顺序合并为 4 项；rl 和 sweep 在上位机按顺序调用固件单项动作，CLI 仍保留单项命令。 */
(() => {
  'use strict';

  const groups = [
    ['电流采样', ['zero']], ['电机电气参数', ['rl']],
    ['编码器与换相', ['sweep']], ['齿槽补偿', ['cogging']]
  ];
  const actions = {
    zero: {title:'三相电流校零', description:'测量三相零电流时的 ADC 偏置。', setup:'保持关桥，确认三相实际电流均为零。'},
    rl: {
      title:'相电阻与相电感',
      description:'先用两档电压和稳态电流辨识相电阻，再用电流瞬态和刚测得的相电阻估算相电感。两步连续执行，相电阻失败时不再测相电感。',
      setup:'固定电机轴，核对台架的限压、限流和独立断电条件。'
    },
    sweep: {
      title:'换相与编码器',
      description:'正反向扫转，确定编码器方向和换相电角度偏置；勾选误差表时，同一次扫转还会生成 256 点角度校正表。',
      setup:'核对极对数，卸除外载，确认转轴可低负载自由转动，正反两个方向均有整圈以上行程。'
    },
    cogging: {title:'齿槽标定', description:'在 256 个机械位置双向驻留，测量抵消齿槽力矩所需的电流。', setup:'确认电流环和位置保持已验证，卸除周期性外负载，并留出完整行程。'}
  };
  let selected = urlParams.get('calFault') === 'motion' ? 'rl' : 'sweep';
  let encoderTable = true;
  const latest = new Map();
  const fmt = (value, places = 3) => String(Number(value.toFixed(places)));

  function fwKinds(id) {
    if (id === 'rl') return ['r', 'l'];
    if (id === 'sweep') return [encoderTable ? 'encoder' : 'commutation'];
    return [id];
  }

  function actionEffect(id) {
    if (id !== 'sweep') return actions[id]?.effect || '';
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

  function metrics(kind, p) {
    const value = (key, scale = 1, places = 3) => p ? fmt(p[key] * scale, places) : '—';
    const dir = !p?.commutation_calibrated ? '—' : p.direction > 0 ? '+1' : '−1';
    const offset = p?.commutation_calibrated ? value('electrical_offset_rad', 1, 4) : '—';
    switch (kind) {
      case 'zero': return ['a','b','c'].map((phase, i) => [phase.toUpperCase() + ' 相零偏',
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
    if (!config?.scalars[key + '_enabled']) return '';
    const values = config.tables[key];
    const unit = encoder ? '°' : 'mA';
    const scale = encoder ? config.scalars.encoder_correction_scale_turns * 360 : config.scalars.cogging_scale_a * 1000;
    const maxCode = encoder ? 127 : 32767;
    const left = 62, right = 683, mid = 70, amp = 44;
    const points = [...values, values[0]].map((v, i) =>
      (left + (right - left) * i / values.length).toFixed(2) + ',' + (mid - amp * v / maxCode).toFixed(2)).join(' ');
    const horizontal = [1,0,-1].map(n => `<line x1="${left}" x2="${right}" y1="${mid-n*amp}" y2="${mid-n*amp}"/>
      <text x="${left-10}" y="${mid-n*amp+4}" text-anchor="end">${fmt(n*scale)}</text>`).join('');
    const vertical = [0,90,180,270,360].map((d, i) => {
      const x = left + (right-left)*i/4;
      return `<line x1="${x}" x2="${x}" y1="26" y2="114"/><text x="${x}" y="138" text-anchor="middle">${d}°</text>`;
    }).join('');
    const label = encoder ? '角度校正量' : '补偿电流';
    return `<figure class="cal-plot"><figcaption><strong>${label} <small>/ ${unit}</small></strong><span>机械角度 · ${values.length} 点</span></figcaption>
      <svg role="img" aria-label="${label}随单圈机械角度的变化" viewBox="0 0 710 148">${horizontal}${vertical}
      <polyline points="${points}" /></svg></figure>`;
  }

  function block(read) {
    if (!read) return '请先连接设备并读取状态。';
    if (guideUI.isUnknown() || guideUI.isBusy() || read.status.state !== 'idle' || read.status.pwm || read.status.armed) return '等待设备空闲并确认关桥。';
    const p = read.configuration.scalars;
    if (selected !== 'zero' && p.soft_min_turns < p.soft_max_turns) return '软行程已启用，无法执行带电标定。';
    return selected === 'zero' ? '' : GuideTask.configurationBlockers(fwKinds(selected)[0])[0]?.reason || '';
  }

  function renderPage() {
    const read = DailyGuide.deviceState().readback;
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
    const nav = groups.map(([group, ids]) => `<div class="cal-group"><h3>${group}</h3>${ids.map(id =>
      `<button type="button" data-cal-select="${id}" aria-pressed="${selected === id}"><strong>${actions[id].title}</strong>
       <small>${summary(id,p)}</small></button>`).join('')}</div>`).join('');
    return `<section class="cal-page">
      <header class="cal-top"><h2>标定校准</h2><button type="button" data-cal-action="read" ${!guideUI.isConnected() || guideUI.isBusy() ? 'disabled' : ''}>读取 RAM</button></header>
      ${read?.status.state === 'fault' ? `<div class="cal-fault" role="alert"><span><strong>标定失败 · 检测到轴移动</strong><small>fault=${read.status.fault} · board_fault=${read.status.board_fault} · cal_failure=${read.status.cal_failure}</small></span><button data-cal-action="clear" ${guideUI.isBusy() || guideUI.isUnknown() || read.status.pwm || read.status.armed || read.status.zero_active ? 'disabled' : ''}>清除故障</button></div>` : ''}
      <div class="cal-layout"><nav class="cal-list" aria-label="标定项目">${nav}</nav>
      <article class="cal-detail"><div class="cal-title"><h3>${a.title}</h3><span class="cal-ready" data-ready="${!reason}">${reason ? '未就绪' : '设备就绪'}</span></div>
      <p class="cal-description">${a.description}</p>
      <section class="cal-results"><div class="cal-section-head"><h4>当前 RAM</h4><span>${p && ['sweep','cogging','zero'].includes(selected) ? summary(selected,p) : ''}</span></div>
      <dl class="cal-metrics">${metrics(selected,p).map(([label,value,unit]) =>
        `<div><dt>${label}</dt><dd>${value} <small>${unit}</small></dd></div>`).join('')}</dl>
      ${selected === 'sweep' || selected === 'cogging' ? tablePlot(selected,config) : ''}</section>
      <section class="cal-prep"><h4>执行条件</h4><p>${a.setup}</p>${stepsHtml}${optionHtml}${effect ? `<p class="cal-effect">${effect}</p>` : ''}</section>
      <div class="cal-run"><button type="button" class="primary" data-cal-action="prepare" ${reason ? 'disabled' : ''}>开始标定</button>
      <span role="status">${feedback}</span></div>
      </article></div>
      <footer class="cal-footer"><div><strong>配置保存</strong><span>${!read ? '等待读取 RAM' : saved.saved ? '当前 RAM 与已保存快照一致' : runs?.size ? '标定结果已写入 RAM，尚未保存到 Flash。' : '保存整份 RAM 配置，包含两张补偿表。'}</span></div>
      <button type="button" data-cal-action="save" ${!read || read.status.state !== 'idle' || guideUI.isBusy() || guideUI.isUnknown() || saved.saved ? 'disabled' : ''}>保存到 Flash</button></footer>
    </section>`;
  }

  document.addEventListener('click', e => {
    const b = e.target.closest('[data-cal-select], [data-cal-action]');
    if (!b || b.disabled) return;
    if (b.dataset.calSelect) { selected = b.dataset.calSelect; window.render(); return; }
    const read = DailyGuide.deviceState().readback, a = actions[selected];
    switch (b.dataset.calAction) {
      case 'clear':
        if (read?.status.state !== 'fault' || read.status.pwm || read.status.armed || read.status.zero_active || guideUI.isBusy() || guideUI.isUnknown()) return;
        GuideTask.clearCalibrationFault();
        DailyGuide.refreshDevice();
        break;
      case 'read': DailyGuide.refreshDevice(); break;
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
        const after = summary(selected, DailyGuide.refreshDevice().readback.configuration.scalars);
        const change = before === after ? after : before + ' → ' + after;
        const key = guideUI.sessionKey();
        if (!latest.has(key)) latest.set(key, new Map());
        latest.get(key).set(selected, {time:new Date().toLocaleTimeString('zh-CN', {hour12:false}), change});
        guideUI.log(a.title, '模拟标定读回（' + kinds.map(k => 'cal ' + k).join(' → ') + '）· ' + change, '已执行');
        break;
      }
      case 'save':
        guideUI.dialog('保存到 Flash', '<p>将当前 RAM 的完整配置写入模拟 Flash，包括标量参数、编码器误差表和齿槽补偿表。</p><div class="cal-dialog-actions"><button data-gh-close>取消</button><button class="primary" data-cal-action="confirm-save">确认保存</button></div>');
        return;
      case 'confirm-save':
        guideUI.closeDialog();
        if (GuideTask.saveConfiguration()) guideUI.log('保存到 Flash', '已保存当前模拟 RAM 的完整快照。', '已保存');
        break;
    }
    window.render();
  });

  document.addEventListener('change', e => {
    const opt = e.target.closest('[data-cal-option="encoderTable"]');
    if (!opt) return;
    encoderTable = Boolean(opt.checked);
    window.render();
  });

  window.CalibrationGuide = {render:renderPage};
})();
