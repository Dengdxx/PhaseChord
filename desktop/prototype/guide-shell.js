/**
 * 工作台外壳：连接状态、主导航、顶栏、提示条，以及跨页面共用的急停、清故障、保存和关闭流程。
 *
 * 各页面只管自己的内容。谁在输出、能不能开始、出事后怎么恢复，都从这里取同一份结论。
 */
const guideUI = (() => {
  const PAGES = [
    ['board', '设备', '<path d="M6 6h12v12H6ZM9.5 2.5V6m5-3.5V6m-5 12v3.5m5-3.5v3.5M2.5 9.5H6m-3.5 5H6m12-5h3.5M18 14.5h3.5"/>'],
    ['calibration', '标定', '<path d="M3 7h8m5 0h5M3 17h3m5 0h10"/><circle cx="13.5" cy="7" r="2.5"/><circle cx="8.5" cy="17" r="2.5"/>'],
    ['spin', '试转', '<path d="M21 12a9 9 0 1 1-3-6.7"/><path d="M21 3v6h-6"/><circle cx="12" cy="12" r="2.2"/>'],
    ['tone', '音频', '<path d="M9 18V5.5l10-2V16"/><circle cx="6.5" cy="18" r="2.5"/><circle cx="16.5" cy="16" r="2.5"/>'],
    ['diagnose', '排查', '<path d="M2 12h5l3-8 4 16 3-8h5"/>'],
    ['wave', '波形', '<path d="M3.5 3.5v17h17M7 15c2-9 4-9 6-3.5s4 3.5 7-4.5"/>'],
    ['motors', '档案', '<path d="M6 3h8.5L19 7.5V21H6ZM9.5 12h6m-6 4h6"/>'],
    ['appearance', '外观', '<circle cx="12" cy="12" r="8.5"/><path d="M12 3.5v17M12 8h7m-7 4h8m-8 4h7"/>']
  ];
  const DEVICE_SECTIONS = ['board', 'calibration', 'spin', 'diagnose'];
  const SOURCES = { serial: '串口', can: 'CAN', demo: '模拟' };
  const CAN_MODES = { fd: 'CAN FD 1M/5M', classic: 'CAN 2.0 1M' };
  const OWNERS = { spin: '试转', calibration: '标定', tone: '音频' };
  const CONNECT_DELAY_MS = 700;
  const READ_DELAY_MS = 400;
  const aliases = { power: 'power.first-dcbus', params: 'config.bench-params', sense: 'sense.static', aux: 'fw.flash', pwm: 'pwm.single-duty', cal_r: 'cal.r', save: 'config.save' };
  const legacy = urlParams.get('preview') === 'layout' || urlParams.has('anim_t');

  let section = 'board', item = '', measurement = '';

  // link：none 未连接，opening 连接中，on 已连接，lost 输出途中断线。source 是表单所选，active 是已连上的来源。
  let link = 'none', source = 'serial', active = '', canMode = 'fd', port = 'COM5';
  let linkError = '', formOpen = false;
  let unknown = null;   // 输出未知：{ why: 'cut' | 'estop' | 'timeout', off: 已断电, reading: 正在读取 }
  let note = null;      // 提示条：{ text, label, attr }
  let ask = '';         // 打开的对话框：'' | 'save' | 'close' | 'leave'
  let clearing = false, saving = false, closing = false, closed = false;
  let demoEvent = '';
  let dialogOpener = null;

  const isUnknown = () => state.status === 'unknown';
  /** 生成按钮上的命令属性，命令名见下方 commands。 */
  const act = command => `data-gh-act="${escapeAttr(command)}"`;
  const button = (label, attr, cls = '', off = false) => `<button type="button" class="${cls}" ${attr} ${off ? 'disabled' : ''}>${escapeHtml(label)}</button>`;

  // ── 地址栏与导航 ─────────────────────────────────────────────────────────

  function readUrl(params) {
    const old = params.get('task');
    const task = GuideLibrary.task(params.get('item') || aliases[old] || old);
    item = task?.id || '';
    const oldMeasure = (params.get('measure') || '').replaceAll('_', '-');
    const requested = params.get('measurement') || ({ vgs: 'vgs-supply', 'vgs-all': 'vgs-low-a' }[oldMeasure] || oldMeasure);
    measurement = task?.measurements.find(m => m.id === requested)?.id || task?.measurements[0]?.id || '';
    section = item ? 'diagnose' : DEVICE_SECTIONS.includes(params.get('section')) ? params.get('section') : 'board';
  }
  function readLink(params) {
    source = Object.hasOwn(SOURCES, params.get('link')) ? params.get('link') : (params.has('toneDemo') ? 'demo' : 'serial');
    canMode = Object.hasOwn(CAN_MODES, params.get('canMode')) ? params.get('canMode') : 'fd';
    if (source === 'demo' || params.get('connected') === '1') { link = 'on'; active = source; }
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
    if (source !== 'serial') url.searchParams.set('link', source);
    else url.searchParams.delete('link');
    if (source === 'can' && canMode !== 'fd') url.searchParams.set('canMode', canMode);
    else url.searchParams.delete('canMode');
  }
  function navigate(replace = false) {
    state.page = 'device';
    syncUrl(!replace);
    render();
  }
  const here = () => state.page === 'device' ? section : state.page;
  const navLocked = () => ['spin', 'calibration'].includes(outputOwner());

  /** 试转或标定输出中只能停在当前页；拦下跳转并说明原因，返回是否已拦下。 */
  function heldByOutput(target) {
    if (!navLocked() || target === here()) return false;
    const owner = outputOwner();
    note = { text: `${OWNERS[owner]}正在输出，其他页面先锁定，停下来就恢复。`, label: owner === 'spin' ? '停止试转' : '取消标定', attr: act('stop') };
    render();
    return true;
  }
  /** 切换页面。arg 依页面而定：标定步骤、试转模式或症状序号，可省略。 */
  function go(id, arg = '') {
    if (heldByOutput(id)) return;
    note = null;
    if (!DEVICE_SECTIONS.includes(id)) return updateState({ page: id });
    if (state.page === 'motors' && !MotorProfiles.confirmLeave()) return;
    if (arg) ({ calibration: CalibrationGuide.select, spin: SpinGuide.selectMode, diagnose: GuideLibrary.choose })[id](arg);
    section = id; item = ''; measurement = '';
    navigate();
  }
  /** 打开一个任务：连接、标定与试转类任务直达对应页面，其余在排查页显示测点。 */
  function openTask(id, measure) {
    const step = CalibrationGuide.stepOf(id);
    if (step) return go('calibration', step);
    if (id === 'link.identify') return go('board');
    if (id === 'spin.bench' || id === 'config.bench-params') {
      SpinGuide.showParams('bench');
      return go('spin');
    }
    if (['spin.outer', 'config.position-params', 'position.hold', 'position.small-move'].includes(id)) return go('spin', 'cascade');
    if (id === 'current.step') return go('spin', 'current');
    const task = GuideLibrary.task(id);
    if (!task || heldByOutput('diagnose')) return;
    const sameTask = item === task.id;
    section = 'diagnose';
    item = task.id;
    measurement = task.measurements.find(m => m.id === measure)?.id || task.measurements[0]?.id || '';
    navigate(sameTask);
  }

  // ── 连接 ─────────────────────────────────────────────────────────────────

  function portName() {
    const of = active || source;
    return of === 'serial' ? port : of === 'can' ? 'CAN 节点 1' : '模拟板卡';
  }
  function release() {
    link = 'none'; active = ''; formOpen = false;
    if (GuideTask.verifyStage() === 'wait') GuideTask.setVerifyStage('off');
  }
  function connect() {
    const lost = link === 'lost';
    const target = lost ? active : source;
    if (link === 'on') release();
    link = 'opening'; linkError = ''; note = null;
    render();
    setTimeout(() => {
      if (target === 'serial' && port === 'COM3') {
        link = 'none'; active = '';
        linkError = 'COM3 打不开，端口正被别的程序占用。';
        return render();
      }
      const afterSave = GuideTask.verifyStage() === 'off';
      const dropped = GuideTask.pendingChanges().length;
      if (lost || afterSave) GuideTask.powerCycle();
      if (afterSave) GuideTask.setVerifyStage('ready');
      link = 'on'; active = target; formOpen = false; unknown = null; state.status = 'normal';
      if (lost) note = { text: '重新连上了，只读核对结果是空闲、已关桥。' + (dropped ? `板卡断过电，RAM 里没存的 ${dropped} 项改动已经丢了。` : '') };
      else if (afterSave) note = { text: '是同一块板卡，可以核对 Flash 了。', label: '去核对', attr: act('go:calibration/verify') };
      syncUrl(); render();
    }, CONNECT_DELAY_MS);
  }
  /** 停掉当前动作并立即连上指定来源，供演练入口使用。 */
  function connectNow(mode) {
    haltAll('');
    source = mode; active = mode; link = 'on'; linkError = ''; unknown = null;
    state.status = 'normal';
    syncUrl();
  }
  function disconnect() {
    release();
    go('board');
    if (GuideTask.verifyStage() === 'off') {
      note = { text: '已断开。给板卡断电，再上电，然后重新连接。' };
      render();
    }
  }

  // ── 输出、急停与恢复 ─────────────────────────────────────────────────────

  /** 当前占用输出的一方：'spin'、'calibration'、'tone' 或空串。 */
  function outputOwner() {
    return SpinGuide.running() ? 'spin' : CalibrationGuide.running() ? 'calibration' : TonePage.active() ? 'tone' : '';
  }
  function haltAll(reason) {
    SpinGuide.halt(reason);
    CalibrationGuide.halt();
    TonePage.halt();
    note = null; ask = ''; closing = false;
  }
  function latch(code, reason) {
    const owner = outputOwner();
    haltAll(reason);
    unknown = null; state.status = 'normal';
    GuideTask.latchFault(owner, code);
    render();
  }
  function estop() {
    if (takeDemoEvent('estop-lost')) loseOutput('estop');
    else latch('estop', '急停');
  }
  /** 输出状态无法确认（cut 断线、estop 急停未确认、timeout 指令无应答）：锁住全部动作，直到断电重连或读回状态。 */
  function loseOutput(why) {
    haltAll({ cut: '运行中断线', estop: '急停没有确认', timeout: '指令没有应答' }[why]);
    unknown = { why, off: false, reading: false };
    state.status = 'unknown';
    if (why === 'cut') link = 'lost';
    render();
  }
  function cutCable() {
    if (link !== 'on') return;
    if (outputOwner() || isUnknown()) return loseOutput('cut');
    const name = portName();
    release();
    note = { text: `${name} 断开了：设备被拔出或掉电。`, label: '去连接', attr: act('go:board') };
    render();
  }
  function probe() {
    unknown.reading = true;
    render();
    setTimeout(() => {
      if (!unknown) return;
      const estopped = unknown.why === 'estop';
      unknown = null; state.status = 'normal';
      if (estopped) GuideTask.latchFault('', 'read');
      else note = { text: '读回结果是空闲、已关桥，刚才的动作没有继续。' };
      render();
    }, READ_DELAY_MS);
  }
  function clearFault() {
    clearing = true;
    render();
    setTimeout(() => {
      clearing = false;
      GuideTask.clearFault();
      note = { text: '故障已清除，已确认空闲关桥。RAM 参数和上次波形都还在，不会自动继续。' };
      render();
    }, READ_DELAY_MS);
  }
  function stopActive() {
    note = null;
    const owner = outputOwner();
    if (owner === 'spin') SpinGuide.stop();
    else if (owner === 'calibration') CalibrationGuide.cancel();
    else if (owner === 'tone') TonePage.stopAll();
  }

  /** 返回当前不能开始任何输出的公共原因 { text, danger, label, attr }；没有则为 null。 */
  function gate() {
    if (isUnknown()) return { text: '输出状态未知，所有动作都锁住了。先按上面的提示核对。', danger: true };
    if (link !== 'on') return { text: '还没有连接板卡。', label: '去连接', attr: act('go:board') };
    if (GuideTask.fault()) return { text: '故障锁存中，清除后才能继续。', danger: true };
    if (demoEvent === 'remote') return { text: '其他客户端正在控制，这里只能看状态或急停。' };
    if (outputOwner() === 'tone') return { text: '电机音频正在输出，停声后才能开始。', label: '停止发声', attr: act('stop') };
    if (saving) return { text: '正在保存到 Flash，不要断电。' };
    if (GuideTask.writeState() === 'unsure') return { text: '刚才的写入没有读回确认，部分值可能已经生效。先重新读取 RAM。', label: '重新读取 RAM', attr: act('reread') };
    return null;
  }

  // ── 保存与关闭 ───────────────────────────────────────────────────────────

  function saveFlash() {
    ask = ''; saving = true;
    render();
    setTimeout(() => {
      saving = false;
      GuideTask.saveConfiguration();
      note = { text: '已存进 Flash。断电重启后再核对一次，才算确认。', label: '怎么核对', attr: act('go:calibration/verify') };
      render();
    }, CONNECT_DELAY_MS);
  }
  function askClose() {
    if (outputOwner()) ask = 'close';
    else if (link === 'on' && GuideTask.pendingChanges().length) ask = 'leave';
    else return closeApp();
    render();
  }
  function closeApp() {
    closing = false; closed = true; ask = ''; note = null; unknown = null;
    state.status = 'normal';
    release();
    render();
  }

  // ── 演练事件（原型底栏触发，不属于产品界面） ─────────────────────────────

  function setDemoEvent(name) {
    demoEvent = '';
    if (name === 'cut') cutCable();
    else if (name === 'trip') { if (link === 'on') latch('trip', '过流保护，已关桥'); }
    else demoEvent = name;
    render();
  }
  /** 一次性演练事件被用到时返回 true 并失效。 */
  function takeDemoEvent(name) {
    if (demoEvent !== name) return false;
    demoEvent = '';
    return true;
  }

  // ── 渲染 ─────────────────────────────────────────────────────────────────

  function flashStatus(owner) {
    if (saving) return ['正在保存，不要断电', 'warn', ''];
    const changes = GuideTask.pendingChanges().length, stage = GuideTask.verifyStage();
    if (changes) {
      const off = Boolean(owner || GuideTask.fault() || GuideTask.writeState() === 'busy');
      return [`${changes} 项改动只在 RAM`, 'warn', button('保存到 Flash', act('ask:save'), '', off)];
    }
    if (stage) return [stage === 'ready' ? '可以核对 Flash 了' : '已存 Flash，等重启核对', 'warn', button('去核对', act('go:calibration/verify'), '', Boolean(owner))];
    return ['RAM 与 Flash 一致', '', ''];
  }

  function topBar() {
    const owner = outputOwner(), on = link === 'on';
    const energized = owner && !(owner === 'calibration' && !CalibrationGuide.energized());
    const output = isUnknown() ? ['未知', 'danger']
      : SpinGuide.stopping() || CalibrationGuide.stopping() ? ['正在关桥', 'hot']
        : energized ? [OWNERS[owner] + '输出中', 'hot']
          : demoEvent === 'remote' ? ['其他客户端输出中', 'hot'] : ['已关桥', 'ok'];
    const protection = isUnknown() ? ['未知', 'danger'] : GuideTask.fault() ? ['故障锁存', 'danger'] : ['正常', 'ok'];
    const chip = { none: ['未连接', '', ''], opening: ['正在连接…', '', ''], on: [portName(), 'fw 6', 'ok'], lost: [portName(), '已断线', 'danger'] }[link];
    const [flashText, flashTone, flashButton] = flashStatus(owner);
    const reading = ([value, tone]) => `<strong data-tone="${tone}">${value}</strong>`;
    return `<header class="gh-top">
      <div class="gh-brand"><svg width="22" height="22" viewBox="0 0 20 20" aria-hidden="true"><rect width="20" height="20" rx="5"/><path d="M6.95 5L17.18 5A8.8 8.8 0 0 1 18.11 8L8.68 8ZM14.11 9L9 17.86A8.8 8.8 0 0 1 5.93 17.16L10.65 9ZM7.06 13.2L1.95 4.34A8.8 8.8 0 0 1 4.08 2.04L8.8 10.2Z"/></svg><strong>PhaseChord</strong></div>
      <button type="button" class="gh-chip" ${act('go:board')}><i data-tone="${chip[2]}" aria-hidden="true"></i>${chip[0]}${chip[1] ? `<span>${chip[1]}</span>` : ''}</button>
      ${on || isUnknown() ? `<div class="gh-readings" role="status">
        <span>输出 ${reading(output)}</span><span>母线 <b class="mono">${on ? GuideTask.ram().bus_voltage_v.toFixed(1) + ' V' : '—'}</b></span><span>保护 ${reading(protection)}</span>
      </div>` : ''}
      <div class="gh-spacer"></div>
      ${on && !isUnknown() ? `<div class="gh-flash"><span data-tone="${flashTone}">${flashText}</span>${flashButton}</div>` : ''}
      ${owner === 'tone' && state.page !== 'tone' ? button('停止发声', act('stop')) : ''}
      <button type="button" class="gh-estop" ${act('estop')} ${on ? '' : 'disabled'}>急停</button>
      <div class="gh-window">
        <button type="button" aria-label="最小化"><svg width="12" height="12" viewBox="0 0 12 12"><path d="M1 6H11"/></svg></button>
        <button type="button" aria-label="最大化"><svg width="12" height="12" viewBox="0 0 12 12"><path d="M1 1H11V11H1Z"/></svg></button>
        <button type="button" aria-label="关闭" ${act('close')}><svg width="12" height="12" viewBox="0 0 12 12"><path d="M1.5 1.5L10.5 10.5M10.5 1.5L1.5 10.5"/></svg></button>
      </div>
    </header>`;
  }

  const FAULT_TEXT = {
    trip: '板卡触发过流保护，已确认关桥。先查短路、零偏和限流，再清除故障。',
    estop: '已急停，确认关桥。确认可以继续后再清除。',
    motion: '标定时轴位置变化 6 码，门限 4 码，已关桥。锁紧轴后再清除。',
    read: '读回确认已关桥，故障仍然锁存。查清原因后再清除。'
  };
  /** 顶栏下的提示条，同一时间只说一件事：输出未知优先，其次故障锁存，再次一般提示。 */
  function strip() {
    const fault = link === 'on' && GuideTask.fault();
    let tone = 'danger', title = '', text, buttons;
    if (isUnknown()) {
      title = '输出状态未知';
      if (unknown.why === 'cut') {
        text = unknown.off ? '板卡已断电。重新上电后再连接，工作台只做只读核对，不会继续刚才的动作。' : '运行中断线，停机没有得到确认。先切断板卡电源，不要靠近转轴。';
        buttons = unknown.off
          ? button(link === 'opening' ? '正在连接…' : '重新连接 ' + portName(), act('connect'), '', link === 'opening')
          : button('板卡已断电', act('powered-off'));
      } else {
        text = unknown.why === 'estop' ? '急停命令没有得到确认，电机可能还在出力。先切断板卡电源；如果断不了，读取一次状态。'
          : '指令没有收到应答，电机可能在转。先急停，或读取一次状态。';
        buttons = button(unknown.reading ? '正在读取…' : '读取状态', act('probe'), '', unknown.reading);
      }
    } else if (fault) {
      title = '故障锁存';
      text = FAULT_TEXT[fault.code] + (fault.from === 'calibration' ? '本步没有写入结果。' : '');
      buttons = button('看排查步骤', act('go:diagnose/4')) + button(clearing ? '正在清除…' : '清除故障', act('clear-fault'), '', clearing);
    } else if (note) {
      tone = 'note';
      text = note.text;
      buttons = (note.label ? button(note.label, note.attr) : '') + button('知道了', act('dismiss'));
    } else return '';
    return `<div class="gh-strip" data-tone="${tone}" role="alert">${title ? `<strong>${title}</strong>` : ''}<span>${escapeHtml(text)}</span>${buttons}</div>`;
  }

  function nav() {
    return `<nav class="gh-nav" aria-label="主导航">${PAGES.map(([id, label, mark]) => {
      const current = here() === id;
      return `<button type="button" ${act('go:' + id)} ${current ? 'aria-current="page"' : ''} ${navLocked() && !current ? 'aria-disabled="true"' : ''}>
        <svg width="20" height="20" viewBox="0 0 24 24" aria-hidden="true">${mark}</svg><span>${label}</span></button>`;
    }).join('')}</nav>`;
  }

  /** 把当前页面的内容放进工作台外壳。 */
  function frame(body) {
    if (closed) return `${topBar()}<main class="page gh-closed"><h1>工作台已关闭</h1><p>连接已经释放，其他程序可以使用端口了。</p>${button('重新打开', act('reopen'))}</main>`;
    return `${topBar()}${strip()}<div class="gh-body">${nav()}<div class="gh-main">${body}</div></div>`;
  }

  /** 设备、标定、试转与排查四页的主体。 */
  function view() {
    const body = section === 'board' ? DeviceStatus.render()
      : section === 'calibration' ? CalibrationGuide.render()
        : section === 'spin' ? SpinGuide.render()
          : GuideLibrary.render(item, measurement);
    return `<main class="page guide-page"><div class="guide-scroll" data-route="${escapeAttr([section, item, measurement].join('/'))}">${body}</div></main>`;
  }

  // ── 对话框 ───────────────────────────────────────────────────────────────

  function askContent() {
    const drafts = GuideTask.dirtyKeys().length, changes = GuideTask.pendingChanges(), busy = GuideTask.writeState() === 'busy';
    const cancel = button(ask === 'close' ? '继续运行' : '取消', act('dismiss-ask'));
    if (ask === 'save' && drafts) return ['还有新值没写入 RAM', `<p>有 ${drafts} 项新值只在界面上。保存只会存 RAM 里的值，先决定这些新值要不要。</p>`,
      cancel + button('放弃新值', act('drop-drafts'), '', busy) + button(busy ? '写入中…' : '先写入 RAM', act('write'), 'primary', busy)];
    if (ask === 'save') return ['保存到 Flash', `<p>整份 RAM 和两张补偿表会覆盖 Flash 里的旧配置。保存期间不要断电。这次的改动：</p><ul>${changes.map(line => `<li>${escapeHtml(line)}</li>`).join('')}</ul>`,
      cancel + button('确认保存', act('save'), 'primary')];
    if (ask === 'close') return [`${OWNERS[outputOwner()]}还在输出`, '<p>要先停机并确认关桥，才能关闭工作台。</p>', cancel + button('停机并关闭', act('stop-close'), 'primary')];
    return [`有 ${changes.length} 项改动还没存`, '<p>这些改动只在 RAM 里，板卡一断电就丢。</p>',
      cancel + button('直接关闭', act('close-now')) + button('先保存', act('ask:save'), 'primary')];
  }
  /** 按 ask 打开、刷新或收起对话框。 */
  function syncDialog() {
    let el = document.getElementById('guide-dialog');
    if (ask === 'close' && !outputOwner()) ask = '';
    if (ask === 'save' && !GuideTask.dirtyKeys().length && !GuideTask.pendingChanges().length) ask = '';
    if (!ask) { if (el?.open) el.close(); return; }
    if (!el) {
      el = document.createElement('dialog');
      el.id = 'guide-dialog';
      el.setAttribute('aria-labelledby', 'gh-dialog-title');
      document.body.append(el);
      el.addEventListener('close', () => { ask = ''; dialogOpener?.focus({ preventScroll: true }); });
    }
    if (!el.open) dialogOpener = document.activeElement;
    const [title, body, buttons] = askContent();
    el.innerHTML = `<h2 id="gh-dialog-title">${title}</h2>${body}<div class="gh-dialog-actions">${buttons}</div>`;
    if (!el.open) el.showModal();
  }
  /** 每次整页渲染后调用，让对话框和“停机后关闭”跟上最新状态。 */
  function afterRender() {
    if (closing && !outputOwner()) return closeApp();
    syncDialog();
  }

  // ── 事件 ─────────────────────────────────────────────────────────────────

  const commands = {
    go: target => go(...target.split('/')),
    task: ref => openTask(...ref.split('/')),
    status: () => DeviceStatus.open(),
    connect, disconnect, estop, probe,
    'powered-off': () => { unknown.off = true; render(); },
    'clear-fault': clearFault,
    dismiss: () => { note = null; render(); },
    stop: stopActive,
    ask: kind => { ask = kind; render(); },
    'dismiss-ask': () => { ask = ''; syncDialog(); },
    save: saveFlash,
    write: () => GuideTask.writeDrafts(),
    reread: () => {
      const [written, left] = GuideTask.rereadRam();
      note = { text: `已重新读取 RAM：${written} 项写进去了${left ? `，${left} 项没有，仍留作新值` : ''}。` };
      render();
    },
    'drop-drafts': () => { GuideTask.dropDrafts(); render(); },
    refresh: () => { note = { text: '已只读刷新：身份、状态和就绪条件都已更新。' }; render(); },
    'toggle-form': () => { formOpen = !formOpen; render(); },
    source: mode => { source = mode; linkError = ''; syncUrl(); render(); },
    close: askClose,
    'close-now': closeApp,
    'stop-close': () => { ask = ''; closing = true; stopActive(); },
    reopen: () => { closed = false; section = 'board'; navigate(true); }
  };
  document.addEventListener('click', e => {
    const b = e.target.closest('[data-gh-act]');
    if (!b || b.disabled) return;
    const [name, ...rest] = b.dataset.ghAct.split(':');
    commands[name](rest.join(':'));
  });
  document.addEventListener('change', e => {
    if (e.target.matches('[data-gh-port]')) { port = e.target.value; linkError = ''; render(); }
    else if (e.target.matches('[data-gh-can-mode]')) { canMode = e.target.value; syncUrl(); render(); }
  });
  window.addEventListener('popstate', () => {
    if (navLocked()) {
      syncUrl(true);
      heldByOutput('');
      return;
    }
    const params = new URLSearchParams(location.search);
    readUrl(params);
    state.page = ['tone', 'wave', 'motors', 'appearance'].includes(params.get('page')) ? params.get('page') : 'device';
    note = null;
    syncUrl();
    render();
  });

  function start() {
    readUrl(urlParams);
    readLink(urlParams);
    if (urlParams.get('scenario') === 'unknown') state.status = 'unknown';
    if (!legacy) {
      if (isUnknown()) {
        active = source; link = 'lost';
        unknown = { why: 'cut', off: false, reading: false };
      } else state.status = 'normal';
      SpinGuide.seedFromUrl();
    }
    syncUrl();
    render();
    if (!legacy && state.page === 'device' && urlParams.get('diag') === 'status') DeviceStatus.open();
  }

  return {
    legacy, frame, view, afterRender, writeUrl, start, act, button, go, openTask, gate, navLocked,
    loseOutput, connectNow, setDemoEvent, takeDemoEvent, isUnknown,
    demoEvent: () => demoEvent, isConnected: () => link === 'on', linkState: () => link,
    linkMode: () => active || source, canMode: () => canMode,
    /** 连接页需要的全部连接信息。 */
    connection: () => ({ link, source, active, port, name: portName(), canMode, error: linkError, formOpen, sources: SOURCES, canModes: CAN_MODES }),
    say(text) { note = { text }; }
  };
})();
window.guideUI = guideUI;
guideUI.start();
