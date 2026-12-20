/** 硬件引导原型的页内导航与输出未知恢复。 */
const guideUI = (() => {
  const sections = {
    calibration: ['标定校准', 'calibration'],
    spin: ['电机试转', 'spin'],
    diagnose: ['故障排查', 'pulse']
  };
  const scenarios = { verified: '已验证装配', new: '新板首次上电', swap: '已验收板换机', 'link-fault': '连接异常', unknown: '输出未知' };
  const linkModes = { serial: '串口', can: 'CAN', demo: '模拟' };
  const canModes = { fd: 'CAN FD 1M/5M', classic: 'CAN 2.0 1M' };
  const marks = {
    spin: '<path d="M21 12a9 9 0 1 1-3-6.7"/><path d="M21 3v6h-6"/><circle cx="12" cy="12" r="2.2"/>',
    pulse: '<path d="M2 12h5l3-8 4 16 3-8h5"/>',
    calibration: '<path d="M3 7h8m5 0h5M3 17h3m5 0h10"/><circle cx="13.5" cy="7" r="2.5"/><circle cx="8.5" cy="17" r="2.5"/>'
  };
  const taskTrail = [];
  const aliases = { power: 'power.first-dcbus', params: 'config.bench-params', sense: 'sense.static', aux: 'fw.flash', pwm: 'pwm.single-duty', cal_r: 'cal.r', save: 'config.save' };
  const legacy = urlParams.get('preview') === 'layout' || urlParams.has('anim_t');
  let section = 'calibration', item = '', measurement = '', session = 'verified', linkMode = 'serial', canMode = 'fd', linkConnected = false;
  let recoveryStage = 0;
  let dialogOpener = null;

  function icon(name, size = 18) {
    return '<svg class="guide-icon" width="' + Number(size) + '" height="' + Number(size) + '" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.65" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' + marks[name] + '</svg>';
  }
  function readUrl(params) {
    taskTrail.length = 0;
    section = Object.hasOwn(sections, params.get('section')) ? params.get('section') : 'calibration';
    const old = params.get('task');
    const task = GuideLibrary.task(params.get('item') || aliases[old] || old);
    item = task?.id || '';
    const oldMeasure = (params.get('measure') || '').replaceAll('_', '-');
    const requested = params.get('measurement') || ({ vgs: 'vgs-supply', 'vgs-all': 'vgs-low-a' }[oldMeasure] || oldMeasure);
    measurement = task?.measurements.find(m => m.id === requested)?.id || task?.measurements[0]?.id || '';
    if (!params.has('section') && item) section = 'diagnose';
    linkMode = Object.hasOwn(linkModes, params.get('link')) ? params.get('link') : (params.has('toneDemo') ? 'demo' : 'serial');
    canMode = Object.hasOwn(canModes, params.get('canMode')) ? params.get('canMode') : 'fd';
    linkConnected = linkMode === 'demo' || params.get('connected') === '1';
  }
  function writeUrl(url) {
    url.searchParams.delete('diag');
    url.searchParams.delete('scenario');
    if (legacy) {
      url.searchParams.set('task', state.task);
      url.searchParams.set('measure', state.measure);
      return;
    }
    url.searchParams.delete('task');
    url.searchParams.delete('measure');
    if (state.page === 'device') {
      url.searchParams.set('section', section);
      for (const [key, value] of [['item', item], ['measurement', measurement]]) {
        if (value) url.searchParams.set(key, value);
        else url.searchParams.delete(key);
      }
    } else {
      url.searchParams.delete('section');
      url.searchParams.delete('item');
      url.searchParams.delete('measurement');
    }
    if (linkMode !== 'serial') url.searchParams.set('link', linkMode);
    else url.searchParams.delete('link');
    if (linkMode === 'can' && canMode !== 'fd') url.searchParams.set('canMode', canMode);
    else url.searchParams.delete('canMode');
  }
  function navigate(replace = false) {
    state.page = 'device';
    const url = new URL(location.href);
    url.searchParams.set('page', 'device');
    writeUrl(url);
    if (url.href !== location.href) {
      if (replace) history.replaceState(null, '', url);
      else history.pushState(null, '', url);
    }
    render();
  }
  function openSection(name) {
    if (!Object.hasOwn(sections, name)) return;
    taskTrail.length = 0;
    section = name; item = ''; measurement = '';
    navigate();
  }
  function openTask(id, measure, fromStatus = false) {
    const calibrationTasks = ['sense.zero', 'cal.r', 'cal.l', 'cal.deadtime', 'cal.commutation', 'cal.encoder-basic', 'cal.encoder', 'cal.identify', 'cal.encoder-refine', 'algorithm.cogging-calibration', 'config.save'];
    if (calibrationTasks.includes(id)) {
      taskTrail.length = 0;
      section = 'calibration'; item = ''; measurement = '';
      window.CalibrationGuide?.selectTask?.(id);
      navigate();
      return;
    }
    if (id === 'config.bench-params') {
      taskTrail.length = 0;
      section = 'calibration'; item = ''; measurement = '';
      navigate();
      window.CalibrationGuide?.openParams?.();
      return;
    }
    if (id === 'spin.bench') {
      taskTrail.length = 0;
      section = 'spin'; item = ''; measurement = '';
      navigate();
      window.SpinGuide?.openBenchDialog?.();
      return;
    }
    if (id === 'spin.outer' || id === 'config.position-params' || id === 'position.hold' || id === 'position.small-move') {
      taskTrail.length = 0;
      section = 'spin'; item = ''; measurement = '';
      window.SpinGuide?.selectMode?.('outer');
      navigate();
      return;
    }
    if (id === 'current.step') {
      taskTrail.length = 0;
      section = 'spin'; item = ''; measurement = '';
      window.SpinGuide?.selectMode?.('current');
      navigate();
      return;
    }
    const task = GuideLibrary.task(id);
    if (!task) return;
    const sameTask = item === task.id;
    if (fromStatus || (item && !sameTask)) taskTrail.push({ section, item, measurement, fromStatus });
    item = task.id;
    measurement = task.measurements.find(m => m.id === measure)?.id || task.measurements[0]?.id || '';
    navigate(sameTask);
  }
  function back() {
    const previous = taskTrail.pop();
    if (!previous) return openSection(section);
    section = previous.section;
    item = previous.item;
    measurement = previous.measurement;
    navigate(true);
    if (previous.fromStatus) DeviceStatus.open();
  }
  function openStatusTask(id, measure) {
    openTask(id, measure, true);
  }
  function isBusy() {
    return Boolean(window.SpinGuide?.running?.() || window.TonePage?.active?.());
  }
  function changeScenario(next) {
    if (!Object.hasOwn(scenarios, next) || state.status === 'unknown' || isBusy()) return;
    if (next !== 'unknown') session = next;
    state.status = next === 'unknown' ? 'unknown' : 'normal';
    recoveryStage = 0;
    taskTrail.length = 0;
    section = 'calibration'; item = ''; measurement = '';
    window.SpinGuide?.scenario?.(next);
    syncUrl(); render();
  }
  function log() {}
  function linkBar() {
    if (linkMode === 'serial') {
      const lockedLink = isBusy() || linkConnected;
      return `<div class="gh-link-bar" aria-label="串口连接参数">
        <label><span>端口</span><select aria-label="串口" ${lockedLink ? 'disabled' : ''}><option>COM5 · USB-SERIAL CH343</option></select></label>
        <button type="button" ${lockedLink ? 'disabled' : ''}>重扫端口</button>
        <button type="button" class="${linkConnected ? '' : 'primary'}" data-gh-toggle-connect ${isBusy() ? 'disabled' : ''}>${linkConnected ? '断开' : '连接'}</button>
      </div>`;
    }
    if (linkMode === 'can') {
      const lockedLink = isBusy() || linkConnected;
      return `<div class="gh-link-bar" aria-label="CAN 连接参数">
        <label><span>后端</span><select aria-label="CAN 后端" ${lockedLink ? 'disabled' : ''}><option>peakcan</option></select></label>
        <label><span>通道</span><input type="text" aria-label="CAN 通道" value="PCAN_USBBUS1" ${lockedLink ? 'disabled' : ''}></label>
        <label><span>节点</span><input type="number" min="1" max="127" aria-label="CAN 节点" value="1" ${lockedLink ? 'disabled' : ''}></label>
        <label><span>模式</span><select aria-label="CAN 模式" data-gh-can-mode ${lockedLink ? 'disabled' : ''}>${Object.entries(canModes).map(([k, v]) => `<option value="${k}" ${canMode === k ? 'selected' : ''}>${v}</option>`).join('')}</select></label>
        <button type="button" ${lockedLink ? 'disabled' : ''}>重扫通道</button>
        <button type="button" class="${linkConnected ? '' : 'primary'}" data-gh-toggle-connect ${isBusy() ? 'disabled' : ''}>${linkConnected ? '断开' : '连接'}</button>
        <label class="gh-check"><input type="checkbox" aria-label="CAN 周期状态" ${lockedLink ? 'disabled' : ''}> 周期状态</label>
      </div>`;
    }
    return '';
  }
  /** 渲染联机顶层页共用的设备状态摘要栏与串口/CAN 参数行。 */
  function deviceHeaderHtml() {
    return `<header class="gh-device-top">
      ${DeviceStatus.render()}<label class="gh-scenario"><span>数据来源</span><select aria-label="数据来源" data-gh-link ${isBusy() ? 'disabled' : ''}>${Object.entries(linkModes).map(([k, v]) => `<option value="${k}" ${linkMode === k ? 'selected' : ''}>${v}</option>`).join('')}</select></label></header>${linkBar()}`;
  }
  function view() {
    const body = item
      ? GuideTask.render(item, measurement, section)
      : section === 'spin'
        ? SpinGuide.render()
        : section === 'calibration'
          ? CalibrationGuide.render()
          : GuideLibrary.render();
    const spinRunning = window.SpinGuide?.running?.() || false;
    const busyBanner = spinRunning && (item || section !== 'spin')
      ? '<div class="gh-warning" role="status"><strong>电机试转正在运行</strong><button data-gh-section="spin">返回电机试转</button></div>'
      : '';
    return `<main class="page guide-page" aria-label="设备调试">${item ? '' : '<h1 class="gh-sr-title">设备调试</h1>'}${deviceHeaderHtml()}
      <nav class="gh-nav" aria-label="设备调试工作区">${Object.entries(sections).map(([key, [label, mark]]) => `<button data-gh-section="${key}" ${section === key ? 'aria-current="page"' : ''}>${icon(mark)}<span>${label}</span></button>`).join('')}</nav>
      ${busyBanner}
      <div class="guide-scroll" data-route="${escapeAttr([section, item, measurement, session].join('/'))}">${body}</div></main>`;
  }
  function closeDialog() {
    const dialog = document.getElementById('guide-dialog');
    if (dialog?.open) dialog.close();
  }
  function dialog(title, content) {
    let el = document.getElementById('guide-dialog');
    if (!el) {
      el = document.createElement('dialog'); el.id = 'guide-dialog';
      el.setAttribute('aria-labelledby', 'gh-dialog-title'); document.body.append(el);
      el.addEventListener('close', () => { dialogOpener?.focus({ preventScroll: true }); });
    }
    if (!el.open) dialogOpener = document.activeElement;
    el.innerHTML = `<div class="gh-dialog-head"><h2 id="gh-dialog-title">${escapeHtml(title)}</h2><button aria-label="关闭" data-gh-close>×</button></div>${content}`;
    if (!el.open) el.showModal();
  }
  function recover() {
    if (state.status !== 'unknown') return;
    const checked = recoveryStage === 1;
    dialog('恢复未知输出', checked
      ? '<p>新连接已返回模拟板卡身份，当前为 IDLE，PWM 和 armed 均为 0。</p><button class="primary" data-gh-confirm-recovery>确认恢复到只读状态</button>'
      : '<p>上一轮未取得关桥读回。先模拟独立切断台架主电源，再重新读取设备状态。</p><label class="gh-check"><input type="checkbox" data-gh-off> 已独立断开主电源</label><button disabled class="primary" data-gh-read-recovery>新连接只读核对</button>');
  }
  document.addEventListener('click', e => {
    const b = e.target.closest('button');
    if (!b || b.disabled) return;
    if (b.hasAttribute('data-gh-section')) openSection(b.dataset.ghSection);
    else if (b.hasAttribute('data-gh-status')) DeviceStatus.open();
    else if (b.hasAttribute('data-gh-close')) closeDialog();
    else if (b.hasAttribute('data-gh-read-recovery') && document.querySelector('[data-gh-off]')?.checked) { recoveryStage = 1; recover(); }
    else if (b.hasAttribute('data-gh-confirm-recovery') && recoveryStage === 1) {
      closeDialog(); recoveryStage = 0;
      state.status = 'normal';
      window.SpinGuide?.scenario?.(session);
      syncUrl(); render();
    } else if (b.hasAttribute('data-gh-toggle-connect')) {
      linkConnected = !linkConnected;
      render();
    }
  });
  document.addEventListener('change', e => {
    if (e.target.matches('[data-gh-link]')) {
      linkMode = e.target.value;
      linkConnected = linkMode === 'demo';
      session = 'verified';
      state.status = 'normal';
      window.SpinGuide?.scenario?.('verified');
      syncUrl();
      render();
    }
    else if (e.target.matches('[data-gh-can-mode]')) {
      if (Object.hasOwn(canModes, e.target.value)) {
        canMode = e.target.value;
        syncUrl();
        render();
      }
    }
    else if (e.target.matches('[data-gh-scenario]')) changeScenario(e.target.value);
    else if (e.target.matches('[data-gh-off]')) document.querySelector('[data-gh-read-recovery]').disabled = !e.target.checked;
  });
  window.addEventListener('popstate', () => {
    const params = new URLSearchParams(location.search);
    readUrl(params);
    state.page = ['tone', 'wave', 'motors', 'appearance'].includes(params.get('page')) ? params.get('page') : 'device';
    syncUrl();
    render();
  });
  function start() {
    readUrl(urlParams);
    const initial = urlParams.get('scenario');
    session = 'verified';
    if (initial === 'unknown') state.status = 'unknown';
    if (state.status === 'unknown') state.waveLive = false;
    if (!legacy) window.SpinGuide?.scenario?.(session);
    syncUrl();
    render();
    if (!legacy && state.page === 'device' && urlParams.get('diag') === 'status') DeviceStatus.open();
    if (!legacy && state.page === 'device' && section === 'calibration' && !item && urlParams.get('calParams') === '1') {
      window.CalibrationGuide?.openParams?.();
    }
  }
  function setLinkMode(nextMode, connect = false) {
    if (!Object.hasOwn(linkModes, nextMode) || isBusy()) return;
    linkMode = nextMode;
    linkConnected = nextMode === 'demo' ? true : Boolean(connect);
    session = 'verified';
    state.status = 'normal';
    syncUrl();
    render();
  }
  return {
    legacy, icon, deviceHeaderHtml, view, writeUrl, start, log, openSection, openTask, openStatusTask, recover, back, dialog, closeDialog, setLinkMode,
    isUnknown: () => state.status === 'unknown', isBusy, linkMode: () => linkMode, canMode: () => canMode, isConnected: () => linkMode === 'demo' || linkConnected, sessionKey: () => session
  };
})();
window.guideUI = guideUI;
guideUI.start();
