/* 设备页只消费本轮的只读回执；任务执行和记录仍由原任务页负责。 */
(() => {
  'use strict';

  const actionNames = {
    current:'电流闭环', position:'位置闭环', impedance:'阻抗控制', tone:'电机音频', r:'相电阻标定', l:'相电感标定',
    commutation:'换相标定', encoder:'编码器修正', encoder_refine:'高阶滑行精修', cogging:'齿槽标定'
  };
  const lastRefresh = new Map();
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

  function summary(state) {
    if (state.unknown) return ['连接待核对','输出未知','故障未读','danger'];
    if (state.linkFailed) return ['连接异常','输出未读','故障未读','danger'];
    if (state.disconnected) return ['未连接','输出未读','故障未读','offline'];
    const spin = window.SpinGuide?.statusSummary?.();
    if (spin) return spin;
    const tone = window.TonePage?.statusSummary?.();
    if (tone) return tone;
    if (state.running) return ['已连接','演练动作中','故障待读','busy'];
    if (!state.readback) return ['待连接','输出未读','故障未读','offline'];
    const {state:axis, pwm, armed, fault, board_fault:boardFault} = state.readback.status;
    const stopped = axis === 'idle' && pwm === 0 && armed === 0;
    const protection = wireProtection(state.readback.status);
    return ['已连接', stopped ? '空闲 · 已关桥' : axis + ' · PWM ' + pwm,
      protection === 'fault' ? '故障 ' + (fault ?? '未读') + ' / ' + (boardFault ?? '未读') :
        protection === 'normal' ? '无固件故障' : '故障未读',
      protection === 'fault' ? 'danger' : 'connected'];
  }

  function refreshButton(state) {
    if (state.unknown) return '<button type="button" class="danger" data-ds-command="recover">恢复核对</button>';
    const spinRunning = window.SpinGuide?.running?.() || false;
    const toneActive = window.TonePage?.active?.() || false;
    const disabled = state.disconnected || state.running || spinRunning || toneActive || state.initialChecks.length > 0;
    const title = state.disconnected ? '请先连接设备' :
      (state.running || spinRunning || toneActive) ? '当前动作结束后可刷新' :
      state.initialChecks.length ? '请先核对首次供电条件，也可离线查看板图' : '仅刷新设备只读信息';
    return `<button type="button" class="ds-refresh" data-ds-command="refresh" ${disabled ? 'disabled' : ''} title="${esc(title)}">${state.linkFailed ? '重连并读取' : '只读刷新'}</button>`;
  }

  /** 渲染常驻摘要，展示本轮连接和输出状态，不发起读取。 */
  function render() {
    const state = GuideTask.deviceState();
    const [link, output, fault, tone] = summary(state);
    const uid = state.readback?.info.board_uid;
    const fw = state.readback?.info.fw;
    return `<div class="ds-strip" aria-label="设备状态">
      <span class="ds-link" data-tone="${tone}"><i aria-hidden="true"></i>${link}</span>
      <span class="ds-board" title="${uid ? 'UID: ' + esc(uid) + ' · 固件: v' + esc(fw) : '尚未读取板卡 UID 与固件版本'}">${uid ? 'G431 · ' + esc(uid.slice(-6)) : '板卡未识别'}</span>
      <span class="ds-output">${esc(output)}</span><span class="ds-fault">${esc(fault)}</span>
      <div class="ds-tools">${refreshButton(state)}<button type="button" data-ds-command="open" aria-haspopup="dialog">状态详情</button></div>
    </div>`;
  }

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
    const [link,output,fault] = summary(state);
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
    } else {
      data = `<section><h3>当前设备</h3>${rows([['连接',link],['输出',output],['固件故障',fault]])}</section>
        ${state.initialChecks.length ? `<section><h3>连接前的准备</h3><ul class="ds-needs">${state.initialChecks.map(item =>
          `<li><span>${esc(item.reason)}</span>${taskLink(item.id,item.measureId,item.title)}</li>`).join('')}</ul></section>` : ''}
        ${state.linkFailed ? '<p>本轮未收到板卡应答。检查模拟连接后可重新读取。</p>' : ''}`;
    }
    const at = lastRefresh.get(guideUI.sessionKey());
    const sourceLabel = ({ serial: '串口', can: 'CAN', demo: '模拟' })[guideUI.linkMode()] || '串口';
    return `<header><div><h2 id="ds-title">设备状态详情</h2><p>${sourceLabel} · 只读</p></div>
      <button type="button" data-ds-command="close" aria-label="关闭状态详情">关闭</button></header>
      <div class="ds-dialog-body">${data}
        <section class="ds-board-links"><h3>工程板图</h3>
          ${taskLink('power.first-dcbus','vcc','VCC 数字供电')}${taskLink('power.first-dcbus','vcca','VCCA 模拟供电')}
          ${taskLink('sense.static','result','IA 采样')}${taskLink('fw.flash','result','下载口 U12')}
        </section>
      </div><footer><small role="status">${at ? '最近只读刷新 ' + esc(at) : ''}</small>${refreshButton(state)}</footer>`;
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
    const wasOpen = dialog.open;
    const scroll = dialog.querySelector('.ds-dialog-body')?.scrollTop || 0;
    const unfolded = dialog.querySelector('[data-ds-cfg]')?.open;
    if (!wasOpen) opener = document.activeElement;
    dialog.innerHTML = dialogContent(GuideTask.deviceState());
    if (!wasOpen) dialog.showModal();
    else {
      const cfg = dialog.querySelector('[data-ds-cfg]');
      if (cfg && unfolded) cfg.open = true;
      dialog.querySelector('.ds-dialog-body').scrollTop = scroll;
      dialog.querySelector('footer [data-ds-command="refresh"]')?.focus({preventScroll:true});
    }
  }

  function refresh(button) {
    const dialog = document.getElementById('ds-dialog');
    const withinDialog = dialog?.open;
    const state = GuideTask.refreshDevice();
    if (state.readback) lastRefresh.set(guideUI.sessionKey(), new Date().toLocaleTimeString('zh-CN', {hour12:false}));
    window.render();
    if (withinDialog) open();
    else if (!button.isConnected) document.querySelector('.ds-strip [data-ds-command="refresh"]')?.focus({preventScroll:true});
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
      case 'open': open(); break;
      case 'recover':
        document.getElementById('ds-dialog')?.close();
        guideUI.recover();
        break;
      case 'refresh': refresh(b); break;
      case 'close': document.getElementById('ds-dialog')?.close(); break;
      case 'backup': backup(); break;
      case 'task':
        document.getElementById('ds-dialog')?.close();
        guideUI.openStatusTask(b.dataset.dsId,b.dataset.dsMeasure);
        break;
    }
  });
  window.DeviceStatus = {render, open, wireProtection};
  if (new URLSearchParams(location.search).get('statusDialog') === '1') {
    setTimeout(() => { if (!document.getElementById('ds-dialog')?.open) open(); }, 120);
  }
})();
