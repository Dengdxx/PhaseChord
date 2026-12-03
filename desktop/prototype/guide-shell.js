/** 硬件引导原型的页内导航、演练记录和输出未知恢复。所有记录只存在于当前页面。 */
const guideUI = (() => {
  const sections = {
    daily: ['当前任务', 'route'], calibration: ['标定校准', 'calibration'], spin: ['电机试转', 'spin'], diagnose: ['故障排查', 'pulse'],
    history: ['本次记录', 'history']
  };
  const scenarios = { verified: '已验证装配', new: '新板首次上电', swap: '已验收板换机', 'link-fault': '连接异常', unknown: '输出未知' };
  const linkModes = { serial: '串口', can: 'CAN', demo: '模拟' };
  const marks = {
    route: '<circle cx="5" cy="6" r="2"/><circle cx="19" cy="18" r="2"/><path d="M7 6h8a4 4 0 0 1 0 8H9a2 2 0 0 0 0 4h8"/>',
    spin: '<path d="M21 12a9 9 0 1 1-3-6.7"/><path d="M21 3v6h-6"/><circle cx="12" cy="12" r="2.2"/>',
    pulse: '<path d="M2 12h5l3-8 4 16 3-8h5"/>',
    calibration: '<path d="M3 7h8m5 0h5M3 17h3m5 0h10"/><circle cx="13.5" cy="7" r="2.5"/><circle cx="8.5" cy="17" r="2.5"/>',
    history: '<path d="M3 11a9 9 0 1 1 2 7M3 5v6h6m3-4v5l3 2"/>'
  };
  const results = {passed: '模拟通过', 'in-range': '读数在范围内', failed: '失败', pending: '待补', unmeasured: '未测', cancelled: '已取消'};
  const events = [];
  const taskTrail = [];
  const aliases = {power:'power.first-dcbus', params:'config.bench-params', sense:'sense.static', aux:'fw.flash', pwm:'pwm.single-duty', cal_r:'cal.r', save:'config.save'};
  const legacy = urlParams.get('preview') === 'layout' || urlParams.has('anim_t');
  let section = 'daily', item = '', measurement = '', session = 'verified', linkMode = 'serial', linkConnected = false;
  let historyScope = 'current', historyResult = 'all';
  let recoveryStage = 0;
  let dialogOpener = null;

  function icon(name, size = 18) {
    return '<svg class="guide-icon" width="' + Number(size) + '" height="' + Number(size) + '" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.65" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' + marks[name] + '</svg>';
  }
  function readUrl(params) {
    taskTrail.length = 0;
    section = Object.hasOwn(sections, params.get('section')) ? params.get('section') : 'daily';
    const old = params.get('task');
    const task = GuideLibrary.task(params.get('item') || aliases[old] || old);
    item = task?.id || '';
    const oldMeasure = (params.get('measure') || '').replaceAll('_', '-');
    const requested = params.get('measurement') || ({vgs:'vgs-supply','vgs-all':'vgs-low-a'}[oldMeasure] || oldMeasure);
    measurement = task?.measurements.find(m => m.id === requested)?.id || task?.measurements[0]?.id || '';
    if (!params.has('section') && item) section = 'diagnose';
    linkMode = Object.hasOwn(linkModes, params.get('link')) ? params.get('link') : 'serial';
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
    url.searchParams.set('section', section);
    if (linkMode !== 'serial') url.searchParams.set('link', linkMode);
    else url.searchParams.delete('link');
    for (const [key, value] of [['item',item], ['measurement',measurement]]) {
      if (value) url.searchParams.set(key, value);
      else url.searchParams.delete(key);
    }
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
    const task = GuideLibrary.task(id);
    if (!task) return;
    const sameTask = item === task.id;
    if (fromStatus || (item && !sameTask)) taskTrail.push({section,item,measurement,fromStatus});
    if (fromStatus) section = 'daily';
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
  function isBusy() { return DailyGuide.running() || (window.SpinGuide?.running?.() || false); }
  function changeScenario(next) {
    if (!Object.hasOwn(scenarios, next) || state.status === 'unknown' || isBusy()) return;
    if (next !== 'unknown') session = next;
    state.status = next === 'unknown' ? 'unknown' : 'normal';
    if (state.status === 'unknown') {
      state.waveLive = false;
      log('输出状态未知','模拟连接中断，等待断电、重新连接与关桥核对。','输出未知');
    }
    recoveryStage = 0;
    historyResult = 'all';
    taskTrail.length = 0;
    section = 'daily'; item = ''; measurement = '';
    DailyGuide.scenario(next);
    window.SpinGuide?.scenario?.(next);
    syncUrl(); render();
  }
  function log(title, detail, outcome = '完成', taskId = '', measureId = '', extra = {}) {
    const time = new Date().toLocaleTimeString('zh-CN', {hour12:false});
    events.unshift({...extra, key:events.length + 1, time, session, title, detail, outcome, taskId, measureId});
  }
  function records(id, measureId) {
    return events.filter(e => e.session === session && e.taskId === id && (!measureId || e.measureId === measureId));
  }
  function measureStatus(id, measureId) {
    if (measureId) return records(id, measureId)[0]?.outcome || 'unmeasured';
    const values = GuideLibrary.task(id)?.measurements.map(m => measureStatus(id, m.id)) || [];
    if (values.includes('failed')) return 'failed';
    if (values.length && values.every(v => v === 'passed')) return 'passed';
    return values.some(v => v !== 'unmeasured') ? 'pending' : 'unmeasured';
  }
  function record(id, measureId, data) {
    const task = GuideLibrary.task(id);
    const m = task?.measurements.find(m => m.id === measureId);
    if (!m || state.status === 'unknown' || isBusy()) return false;
    log(m.title, data.detail || m.title, data.outcome, id, measureId, data);
    return true;
  }
  function resultName(outcome) { return results[outcome] || outcome; }
  function historyView() {
    const inScope = events.filter(e => historyScope === 'all' || e.session === session);
    const shown = inScope.filter(e => historyResult === 'all' || e.outcome === historyResult);
    const outcomes = [...new Set(inScope.map(e => e.outcome))];
    return `<section class="guide-history"><div class="gh-heading"><div><h2>本次记录</h2><p>当前页面内的操作与测量结果，重测按次追加。</p></div>
      <div class="gh-filters"><select aria-label="记录结果" data-gh-result><option value="all">全部结果</option>${outcomes.map(v => `<option value="${escapeAttr(v)}" ${v === historyResult ? 'selected' : ''}>${escapeHtml(resultName(v))}</option>`).join('')}</select></div></div>
      ${shown.length ? `<ol class="gh-log">${shown.map(e => `<li><time>${e.time}</time><div class="gh-log-copy"><strong>${escapeHtml(e.title)}</strong><span>${escapeHtml(e.detail)}</span>${e.measureId ? `<small>${escapeHtml(e.measureId)}</small>` : ''}</div><span class="gh-outcome" data-tone="${escapeAttr(e.outcome)}">${escapeHtml(resultName(e.outcome))}</span><button data-gh-detail="${e.key}">查看</button></li>`).join('')}</ol>` :
        `<div class="gh-empty">${icon('history',30)}<h3>${inScope.length ? '没有符合筛选的记录' : '还没有记录'}</h3><p>${inScope.length ? '调整上方筛选可查看其他结果。' : '执行任务或记录测量后，可以在这里回看。'}</p><button data-gh-section="daily">返回当前任务</button></div>`}
      </section>`;
  }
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
        <button type="button" ${lockedLink ? 'disabled' : ''}>重扫通道</button>
        <button type="button" class="${linkConnected ? '' : 'primary'}" data-gh-toggle-connect ${isBusy() ? 'disabled' : ''}>${linkConnected ? '断开' : '连接'}</button>
        <label class="gh-check"><input type="checkbox" aria-label="CAN 周期状态" ${lockedLink ? 'disabled' : ''}> 周期状态</label>
      </div>`;
    }
    return '';
  }
  function view() {
    const count = events.filter(e => e.session === session).length;
    const body = item ? GuideTask.render(item, measurement, section) : section === 'daily' ? DailyGuide.render() : section === 'spin' ? SpinGuide.render() : section === 'calibration' ? CalibrationGuide.render() : section === 'history' ? historyView() : GuideLibrary.render();
    const spinRunning = window.SpinGuide?.running?.() || false;
    const busyBanner = DailyGuide.running() && (item || section !== 'daily')
      ? '<div class="gh-warning" role="status"><strong>日常调试动作正在进行</strong><button data-gh-section="daily">返回动作并收尾</button></div>'
      : spinRunning && (item || section !== 'spin')
      ? '<div class="gh-warning" role="status"><strong>电机试转正在运行</strong><button data-gh-section="spin">返回电机试转</button></div>'
      : '';
    return `<main class="page guide-page" aria-label="设备调试">${item ? '' : '<h1 class="gh-sr-title">设备调试</h1>'}<header class="gh-device-top">
      ${DeviceStatus.render()}<label class="gh-scenario"><span>数据来源</span><select aria-label="数据来源" data-gh-link ${isBusy() ? 'disabled' : ''}>${Object.entries(linkModes).map(([k,v])=>`<option value="${k}" ${linkMode === k ? 'selected' : ''}>${v}</option>`).join('')}</select></label></header>${linkBar()}
      <nav class="gh-nav" aria-label="设备调试工作区">${Object.entries(sections).map(([key,[label,mark]])=>`<button data-gh-section="${key}" ${section === key ? 'aria-current="page"' : ''}>${icon(mark)}<span>${label}</span>${key === 'history' && count ? `<small>${count}</small>` : ''}</button>`).join('')}</nav>
      ${busyBanner}
      <div class="guide-scroll" data-route="${escapeAttr([section,item,measurement,session].join('/'))}">${body}</div></main>`;
  }
  function closeDialog() {
    const dialog = document.getElementById('guide-dialog');
    if (dialog?.open) dialog.close();
  }
  function dialog(title, content) {
    let el = document.getElementById('guide-dialog');
    if (!el) {
      el = document.createElement('dialog'); el.id = 'guide-dialog';
      el.setAttribute('aria-labelledby','gh-dialog-title'); document.body.append(el);
      el.addEventListener('close', () => { dialogOpener?.focus({preventScroll:true}); });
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
      log('输出状态恢复','已模拟独立断电，新连接核对关桥，原动作保持停止。');
      state.status = 'normal';
      DailyGuide.scenario(session);
      window.SpinGuide?.scenario?.(session);
      syncUrl(); render();
    } else if (b.hasAttribute('data-gh-toggle-connect')) {
      linkConnected = !linkConnected;
      render();
    } else if (b.hasAttribute('data-gh-detail')) {
      const entry = events.find(e => e.key === Number(b.dataset.ghDetail));
      if (!entry) return;
      dialog(entry.title, `<p class="gh-detail-meta">${entry.time} · ${scenarios[entry.session]} · ${escapeHtml(resultName(entry.outcome))}</p><p>${escapeHtml(entry.detail)}</p>${entry.taskId && entry.session === session ? `<button class="primary" data-gh-inspect="${entry.key}">打开对应测项</button>` : ''}`);
    } else if (b.hasAttribute('data-gh-inspect')) {
      const entry = events.find(e => e.key === Number(b.dataset.ghInspect));
      if (entry) { closeDialog(); openTask(entry.taskId, entry.measureId); }
    }
  });
  document.addEventListener('change', e => {
    if (e.target.matches('[data-gh-link]')) {
      linkMode = e.target.value;
      linkConnected = linkMode === 'demo';
      session = 'verified';
      state.status = 'normal';
      DailyGuide.scenario('verified');
      window.SpinGuide?.scenario?.('verified');
      syncUrl();
      render();
    }
    else if (e.target.matches('[data-gh-scenario]')) changeScenario(e.target.value);
    else if (e.target.matches('[data-gh-scope]')) {historyScope = e.target.value; historyResult = 'all'; render();}
    else if (e.target.matches('[data-gh-result]')) {historyResult = e.target.value; render();}
    else if (e.target.matches('[data-gh-off]')) document.querySelector('[data-gh-read-recovery]').disabled = !e.target.checked;
  });
  window.addEventListener('popstate', () => {
    const params = new URLSearchParams(location.search);
    readUrl(params);
    state.page = ['wave','motors','appearance'].includes(params.get('page')) ? params.get('page') : 'device';
    // 历史导航只恢复视图，当前台架和未收尾动作继续属于本轮会话。
    syncUrl();
    render();
  });
  function start() {
    readUrl(urlParams);
    const initial = urlParams.get('scenario');
    session = 'verified';
    if (initial === 'unknown') state.status = 'unknown';
    if (state.status === 'unknown') state.waveLive = false;
    if (!legacy) { DailyGuide.scenario(session); window.SpinGuide?.scenario?.(session); }
    syncUrl();
    render();
    if (!legacy && state.page === 'device' && urlParams.get('diag') === 'status') DeviceStatus.open();
  }
  return {legacy,icon,view,writeUrl,start,log,record,records,measureStatus,resultName,openSection,openTask,openStatusTask,recover,back,dialog,closeDialog,
    completed:id => measureStatus(id) === 'passed',
    isUnknown:() => state.status === 'unknown', isBusy, linkMode:() => linkMode, isConnected:() => linkMode === 'demo' || linkConnected, sessionKey:() => session};
})();
window.guideUI = guideUI;
guideUI.start();
