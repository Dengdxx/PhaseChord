/* 设备页：连接表单、下一步建议、动作就绪表，以及只读的状态详情对话框。不向设备发送动作。 */
(() => {
  'use strict';

  const actionNames = {
    current:'电流闭环', position:'位置闭环', impedance:'阻抗控制', tone:'电机音频', r:'相电阻标定', l:'相电感标定',
    commutation:'换相标定', encoder:'编码器修正', encoder_refine:'高阶滑行精修', cogging:'齿槽标定'
  };
  const REQUIRED_STEPS = ['zero', 'rl', 'sweep', 'identify'];
  const EXTRA_STEPS = ['encoder_refine', 'cogging'];
  let opener = null;

  function esc(value) {
    return String(value ?? '').replace(/[&<>"']/g, char =>
      ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'})[char]);
  }

  function wireProtection(status) {
    const flag = value => typeof value === 'boolean' || typeof value === 'number';
    if (!status) return 'unknown';
    if (status.state === 'fault' || (flag(status.fault) && status.fault) ||
        (flag(status.board_fault) && status.board_fault)) return 'fault';
    return status.ok !== false && status.state && flag(status.fault) && flag(status.board_fault)
      ? 'normal' : 'unknown';
  }

  // ── 连接卡片 ─────────────────────────────────────────────────────────────

  function sourceFields(c, off) {
    const disabled = off ? 'disabled' : '';
    if (c.source === 'serial') return `<label class="ds-field"><span>端口</span><span class="ds-port"><select data-gh-port ${disabled}>
        ${[['COM5', 'COM5 · USB-SERIAL CH343'], ['COM3', 'COM3 · 通信端口']].map(([id, name]) => `<option value="${id}" ${c.port === id ? 'selected' : ''}>${name}</option>`).join('')}
      </select><button type="button" ${disabled}>重扫</button></span></label>`;
    if (c.source === 'can') return `<div class="ds-can">
        <label class="ds-field"><span>后端</span><select ${disabled}><option>peakcan</option></select></label>
        <label class="ds-field"><span>通道</span><input type="text" value="PCAN_USBBUS1" ${disabled}></label>
        <label class="ds-field"><span>节点（1–127）</span><input type="number" min="1" max="127" value="1" ${disabled}></label>
        <label class="ds-field"><span>模式</span><select data-gh-can-mode ${disabled}>${Object.entries(c.canModes).map(([k, v]) => `<option value="${k}" ${c.canMode === k ? 'selected' : ''}>${v}</option>`).join('')}</select></label>
        <label class="ds-check"><input type="checkbox" ${disabled}> 接收周期状态</label>
      </div>`;
    return '';
  }

  function connectForm(c) {
    const { act, button } = guideUI;
    const opening = c.link === 'opening', off = opening || guideUI.isUnknown(), on = c.link === 'on', same = on && c.source === c.active;
    const hint = guideUI.isUnknown() ? '先按上面的提示断电，再重新连接。'
      : { serial: '连接只做只读查询，不会转动电机。', can: '模式要和板卡的 can_fd 参数一致。', demo: '不接硬件，走一遍完整流程。结果不能代替实板验证。' }[c.source];
    const label = opening ? '正在连接，只读查询…' : same ? '正在用这个来源' : on ? '断开并连接' : '连接';
    return `<h2>${on ? '换一个来源' : '连接板卡'}</h2>
      <div class="segmented ds-sources" role="group" aria-label="数据来源">${Object.entries(c.sources).map(([k, name]) =>
        `<button type="button" class="${c.source === k ? 'active' : ''}" aria-pressed="${c.source === k}" ${act('source:' + k)} ${off ? 'disabled' : ''}>${name}</button>`).join('')}</div>
      ${sourceFields(c, off)}
      ${button(label, act('connect'), 'gh-big' + (on ? '' : ' primary'), off || same)}
      ${c.error ? `<p class="ds-error" role="alert">${esc(c.error)} ${button('看排查步骤', act('go:diagnose/0'), 'gh-link')}</p>` : ''}
      <p class="ds-hint">${hint}</p>`;
  }

  function linkCard(c, info) {
    if (c.link !== 'on') return connectForm(c);
    const { act, button } = guideUI;
    const busy = Boolean(TonePage.active());
    const linkText = { serial: `串口 ${c.port} · 921600`, can: `${c.canModes[c.canMode]} · 节点 1`, demo: '模拟，不接硬件' }[c.active];
    return `<div class="ds-link-head"><h2>${c.name}</h2><strong>已连接</strong></div>
      <dl class="ds-board"><dt>链路</dt><dd>${linkText}</dd><dt>固件</dt><dd>模拟构建 · 协议 v${info.fw}</dd><dt>UID</dt><dd class="mono">${info.board_uid}</dd></dl>
      <div class="ds-actions">${button('只读刷新', act('refresh'), '', busy)}${button('断开', act('disconnect'), '', busy)}${button(c.formOpen ? '收起' : '换来源', act('toggle-form'), '', busy)}</div>
      ${busy ? '<p class="ds-warn">音频正在输出，停声后才能断开或换来源。</p>' : ''}
      ${c.formOpen && !busy ? connectForm(c) : ''}`;
  }

  // ── 下一步与就绪表 ───────────────────────────────────────────────────────

  function progress() {
    const states = GuideTask.calibrationFlowState().states;
    const has = id => ['done', 'stale'].includes(states[id]);
    return {
      missing: REQUIRED_STEPS.find(id => !has(id)),
      doneCount: REQUIRED_STEPS.filter(has).length,
      dead: EXTRA_STEPS.find(id => states[id] === 'invalidated'),
      extra: EXTRA_STEPS.find(id => !has(id))
    };
  }

  /** 按“故障 → 必做标定 → 失效重标 → 保存 → 核对 → 试转”的次序给出唯一的下一步。 */
  function nextStep(changes, stage) {
    const { missing, dead, extra } = progress();
    const name = id => `标定第 ${CalibrationGuide.info(id).num} 步：${CalibrationGuide.info(id).title}`;
    const recommend = extra ? [`做推荐的第 ${CalibrationGuide.info(extra).num} 步`, 'go:calibration/' + extra] : null;
    if (GuideTask.fault()) return ['先处理故障', '排除诱因后，在页面顶部清除故障。', ['看排查步骤', 'go:diagnose/4']];
    if (missing === 'identify') return ['做' + name(missing), '还缺力矩常数 Kt，串联、单环和阻抗都要用它。', ['去标定', 'go:calibration/identify'], ['先用电流模式试转', 'go:spin/current']];
    if (missing) return ['做' + name(missing), '闭环控制要用这一步的结果。', ['去标定', 'go:calibration/' + missing], ['先用开环模式试转', 'go:spin/open']];
    if (dead) return ['重跑' + name(dead), '上游重跑过，这一步的旧结果已经停用。', ['去重跑', 'go:calibration/' + dead]];
    if (changes) return [`把 ${changes} 项改动存进 Flash`, '现在只在 RAM 里，板卡一断电就丢。', ['保存到 Flash', 'ask:save'], recommend];
    if (stage) return ['断电重启，核对一次 Flash', '核对通过，才算真的存住了。', ['去核对', 'go:calibration/verify'], ['先试转', 'go:spin']];
    if (!SpinGuide.lastRun()) return ['试转一次', '标定齐了，也存好了。先用小目标确认方向和跟踪。', ['去试转', 'go:spin/cascade'], recommend];
    return ['可以继续调参了', '标定齐全，RAM 与 Flash 一致。', ['去试转', 'go:spin'], ['看波形', 'go:wave']];
  }

  function readyTable(read) {
    const { act, button } = guideUI;
    const lack = mode => GuideTask.configurationBlockers(mode)[0];
    const noReference = !ImpedanceGuide.state.referenceValid && { reason: '还没定机械零点', act: 'go:spin/impedance', label: '去设零点' };
    const rows = [
      ['开环试转', null, 'go:spin/open'],
      ['电流环试转', lack('current'), 'go:spin/current'],
      ['串联、单环试转', lack('position'), 'go:spin/cascade'],
      ['阻抗试转', read.info.serial_impedance ? lack('impedance') || noReference : { reason: '固件没有启用阻抗控制' }, 'go:spin/impedance'],
      ['电机音频', read.info.tone ? lack('current') : { reason: '固件没有启用音频' }, 'go:tone'],
      ['编码器高阶精修', lack('encoder_refine'), 'go:calibration/encoder_refine'],
      ['齿槽力矩标定', lack('cogging'), 'go:calibration/cogging']
    ];
    const link = (blocker, target) => {
      if (!blocker) return button(target.includes('calibration') ? '去标定' : target === 'go:tone' ? '去发声' : '去试转', act(target), 'gh-link');
      if (blocker.act) return button(blocker.label, act(blocker.act), 'gh-link');
      if (!blocker.id) return '';
      const step = CalibrationGuide.stepOf(blocker.id);
      return button(step ? `标定第 ${CalibrationGuide.info(step).num} 步` : '去改参数', act('task:' + blocker.id), 'gh-link');
    };
    return `<table class="ds-table"><thead><tr><th scope="col">现在能做什么</th><th scope="col">状态</th><th scope="col">还差什么</th><th scope="col">去处理</th></tr></thead>
      <tbody>${rows.map(([name, blocker, target]) => `<tr><th scope="row">${name}</th><td data-ok="${!blocker}">${blocker ? '还不行' : '可以做'}</td>
        <td>${blocker ? esc(blocker.reason) : '不缺'}</td><td>${link(blocker, target)}</td></tr>`).join('')}</tbody></table>`;
  }

  function overview(read) {
    const { act, button } = guideUI;
    const changes = GuideTask.pendingChanges().length, stage = GuideTask.verifyStage();
    const { missing, doneCount } = progress();
    const [title, text, primary, secondary] = nextStep(changes, stage);
    const last = SpinGuide.lastRun();
    const stages = [
      ['连接', '已连接', true, 'go:board'],
      ['标定', `${doneCount} / ${REQUIRED_STEPS.length} 个必做步骤`, !missing, 'go:calibration/' + (missing || 'encoder_refine')],
      ['保存并核对', changes ? `${changes} 项待保存` : stage ? '等重启核对' : '已同步', !changes && !stage, 'go:calibration/' + (stage && !changes ? 'verify' : 'save')],
      ['试转调参', last || '还没转过', Boolean(last), 'go:spin']
    ];
    const validity = v => v ? '有效' : '无效';
    const { status } = read;
    return `<div class="ds-next"><div><small>下一步</small><h1>${title}</h1><p>${text}</p></div>
        <div class="ds-actions">${secondary ? button(secondary[0], act(secondary[1]), 'gh-big') : ''}${button(primary[0], act(primary[1]), 'gh-big primary')}</div></div>
      <div class="ds-stages">${stages.map(([name, state, ok, target], i) =>
        `<button type="button" ${act(target)}><strong>${i + 1}. ${name}</strong><span data-ok="${ok}">${state}</span></button>`).join('')}</div>
      ${readyTable(read)}
      <dl class="ds-samples">
        <div><dt>快环采样</dt><dd>${status.pwm_hz / 1000} kHz，${validity(status.fresh)}</dd></div>
        <div><dt>编码器与位置</dt><dd>${validity(status.encoder_valid)} / ${validity(status.position_valid)}</dd></div>
        <div><dt>相电流 A / B / C</dt><dd>${status.current_valid.map(validity).join(' / ')}</dd></div>
        <div><dt>机械参考</dt><dd>${ImpedanceGuide.state.referenceValid ? '已设零点' : '还没设'}</dd></div>
      </dl>
      <div class="ds-actions"><button type="button" data-ds-command="backup">导出 RAM 备份</button><button type="button" ${act('status')} aria-haspopup="dialog">状态详情</button></div>`;
  }

  function emptyOverview(link) {
    const { act, button } = guideUI;
    const [title, text] = guideUI.isUnknown() ? ['连接断了，先处理上面的提示', '输出状态确认之前，标定、试转和音频都不能开始。']
      : link === 'opening' ? ['正在读取板卡', '依次读取身份、状态和就绪条件，全程不会转动电机。']
        : ['还没有连接板卡', '左边选好来源再连接。没有板卡也能看波形、电机档案和排查步骤。'];
    return `<div class="ds-empty"><h1>${title}</h1><p>${text}</p>
      <div class="ds-actions">${button('连不上？看排查步骤', act('go:diagnose/0'), 'gh-link')}${button('打开历史录波', act('go:wave'), 'gh-link')}</div></div>`;
  }

  function render() {
    const c = guideUI.connection();
    const read = GuideTask.deviceState().readback;
    return `<div class="ds-page"><section class="gh-card ds-link" aria-label="连接">${linkCard(c, read?.info)}</section>
      <section class="gh-card ds-overview" aria-label="板卡概览">${read ? overview(read) : emptyOverview(c.link)}</section></div>`;
  }

  // ── 状态详情对话框 ───────────────────────────────────────────────────────

  function rows(items) {
    return `<dl class="ds-list">${items.map(([label,value]) =>
      `<div><dt>${esc(label)}</dt><dd>${esc(value)}</dd></div>`).join('')}</dl>`;
  }

  function taskLink(id, measure, label) {
    return `<button type="button" class="ds-inline" data-ds-command="task" data-ds-id="${esc(id)}" data-ds-measure="${esc(measure)}">${esc(label)} ›</button>`;
  }

  function actionRows(readback) {
    return `<section class="ds-ready-card"><div class="ds-ready-title">动作就绪</div>
      <div class="ds-ready-head"><span>动作</span><span>状态</span></div>
      <div class="ds-ready">${Object.entries(actionNames).map(([key,name]) => {
      const reply = readback.ready[key];
      if (!reply) return `<div><span>${esc(name)}</span><span class="ds-status-cell"><i class="ds-dot is-idle"></i>未读回</span></div>`;
      return `<div><span>${esc(name)}</span><span class="ds-status-cell">${reply.ready
        ? '<i class="ds-dot is-ok"></i>已就绪'
        : '<i class="ds-dot is-warn"></i>' + esc(reply.description || reply.reason) + (reply.id ? ' ' + taskLink(reply.id, reply.measureId, '处理') : '')}</span></div>`;
    }).join('')}</div></section>`;
  }

  function configuration(readback) {
    const config = readback.configuration;
    if (!config) return '';
    const entries = Object.entries(config.scalars);
    const tables = Object.entries(config.tables);
    return `<details class="ds-config" data-ds-cfg><summary>本轮 RAM 读回 · ${entries.length} 个标量、${tables.length} 张表</summary>
      <div class="ds-config-tools"><button type="button" data-ds-command="backup">导出 RAM 备份（JSON）</button></div>
      ${rows(entries)}
      ${tables.map(([key,nodes]) => `<details><summary>${esc(key)} · ${nodes.length} 点</summary><code>${esc(nodes.join(', '))}</code></details>`).join('')}
    </details>`;
  }

  function dialogContent(state) {
    const read = state.readback;
    let data;
    if (read) {
      const {info,status} = read;
      const validity = v => v ? '有效' : '无效';
      const readyEntries = Object.keys(actionNames).filter(k => read.ready[k]);
      const readyOk = readyEntries.filter(k => read.ready[k].ready).length;
      const axisTxt = status.state === 'idle' ? '空闲' : (status.state === 'fault' ? '故障' : status.state);
      const prot = wireProtection(status);
      const protTxt = prot === 'fault' ? '故障锁存' : (prot === 'normal' ? '无故障' : '未知');
      const summaryStrip = `<div class="ds-summary-strip">
        <div><small>动作已就绪</small><strong>${readyOk} / ${readyEntries.length}</strong></div>
        <div><small>轴状态</small><strong>${esc(axisTxt)}</strong></div>
        <div><small>快环采样</small><strong>${status.pwm_hz / 1000} kHz</strong></div>
        <div><small>保护状态</small><strong class="ds-prot-${prot}">${protTxt}</strong></div>
      </div>`;
      data = `${summaryStrip}<div class="ds-inspect-grid">${actionRows(read)}<section class="ds-sample-card"><h3>板卡与采样</h3>${rows([
        ['板卡 UID', info.board_uid],
        ['固件版本', (info.build_revision || '模拟构建') + ' · 协议 v' + info.fw],
        ['PWM 输出', status.pwm ? 'PWM 开启' : 'PWM 关闭'],
        ['快环样本', (status.fresh ? '采样有效' : '样本过期')],
        ['编码器与位置', [status.encoder_valid,status.position_valid].map(validity).join(' / ')],
        ['相电流 A / B / C', status.current_valid.map(validity).join(' / ')],
        ['故障码（轴 / 板）', status.fault + ' / ' + status.board_fault]
      ])}</section></div>${configuration(read)}`;
    } else data = '<p>还没有读到板卡。先在设备页连接。</p>';
    const sourceLabel = ({ serial: '串口', can: 'CAN', demo: '模拟' })[guideUI.linkMode()] || '串口';
    return `<header><div><h2 id="ds-title">设备状态详情</h2><p>${sourceLabel} · 只读</p></div>
      <button type="button" data-ds-command="close" aria-label="关闭状态详情">关闭</button></header>
      <div class="ds-dialog-body">${data}
        <section class="ds-board-links"><h3>工程板图</h3>
          ${taskLink('power.first-dcbus','vcc','VCC 数字供电')}${taskLink('power.first-dcbus','vcca','VCCA 模拟供电')}
          ${taskLink('sense.static','result','IA 采样')}${taskLink('fw.flash','result','下载口 U12')}
        </section>
      </div>`;
  }

  /** 打开当前设备的只读详情；保留原导航上下文，不向设备发送动作。 */
  function open() {
    let dialog = document.getElementById('ds-dialog');
    if (!dialog) {
      dialog = document.createElement('dialog');
      dialog.id = 'ds-dialog';
      dialog.setAttribute('aria-labelledby','ds-title');
      document.body.append(dialog);
      dialog.addEventListener('close', () => {
        if (opener?.isConnected) opener.focus({preventScroll:true});
        opener = null;
      });
    }
    if (dialog.open) return;
    opener = document.activeElement;
    dialog.innerHTML = dialogContent(GuideTask.deviceState());
    dialog.showModal();
  }

  function backup() {
    const read = GuideTask.deviceState().readback;
    if (!read?.configuration) return;
    const data = {source:'simulation', board_uid:read.info.board_uid, fw:read.info.fw, ...read.configuration};
    const url = URL.createObjectURL(new Blob([JSON.stringify(data,null,2)],{type:'application/json'}));
    const a = document.createElement('a');
    a.download = 'phasechord-simulated-ram-' + read.info.board_uid + '.json';
    a.href = url; a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  document.addEventListener('click', e => {
    const b = e.target.closest?.('[data-ds-command]');
    if (!b || b.disabled) return;
    switch (b.dataset.dsCommand) {
      case 'close': document.getElementById('ds-dialog')?.close(); break;
      case 'backup': backup(); break;
      case 'task':
        document.getElementById('ds-dialog')?.close();
        guideUI.openTask(b.dataset.dsId, b.dataset.dsMeasure);
        break;
    }
  });
  window.DeviceStatus = {render, open, wireProtection};
  if (new URLSearchParams(location.search).get('statusDialog') === '1') {
    setTimeout(() => { if (!document.getElementById('ds-dialog')?.open) open(); }, 120);
  }
})();
