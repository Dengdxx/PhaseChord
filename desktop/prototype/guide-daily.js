/* 日常调试页面只维护本轮演练；任务证据和历史经宿主查询与追加。 */
(() => {
  const goals = {
    current: ['验证小电流', '正向、负向阶跃', 'activity'],
    position: ['验证位置', '保持与双向小位移', 'move'],
  };
  const operations = {
    positive: { title: '正向小电流', command: '正向 Iq 阶跃', fixture: '锁轴夹具已固定，限流和独立断电手段已核对。', result: '正向 Iq 跟踪通过', amplitude: '+0.10 A', unit: '电流目标' },
    negative: { title: '负向小电流', command: '负向 Iq 阶跃', fixture: '锁轴夹具保持固定，本次使用负向目标。', result: '负向 Iq 跟踪通过', amplitude: '−0.10 A', unit: '电流目标' },
    hold: { title: '当前位置保持', command: '位置保持', fixture: '已解除锁轴；机械参考、可用行程和独立断电手段已核对。', result: '保持漂移在演练限值内', amplitude: '当前位置', unit: '位置目标' },
    forward: { title: '正向小位移', command: '正向小位移', fixture: '正向有效行程与限位已核对，运动范围内无人。', result: '正向跟踪通过', amplitude: '+0.02 rev', unit: '相对位移' },
    reverse: { title: '反向小位移', command: '反向小位移', fixture: '反向有效行程与限位已核对，运动范围内无人。', result: '反向跟踪通过', amplitude: '−0.02 rev', unit: '相对位移' },
  };
  function fresh(scenario = 'verified', goal = 'current') {
    return { scenario, goal, step: 'positive', readback: null,
      requested: false, started: false, running: false, failed: false, linkFailed: scenario === 'link-fault', reviewStep: '',
      saved: false, snapshot: '', rebooted: false, saveError: '', baseline: null,
      ended: false, result: '', passed: [], quit: false };
  }
  let run = fresh();
  let boardSide = urlParams.get('pcb') === 'back' ? 'back' : 'front';
  const locked = () => state.status === 'unknown';
  const log = (title, detail, outcome) => window.guideUI.log(title, detail, outcome);
  function record(task, measure, outcome, detail) {
    return window.guideUI.record(task, measure, { outcome, detail, source:'simulation', hardwarePass:false, files:[] });
  }
  function recordMotion(outcome, detail) {
    if (['positive','negative'].includes(run.step)) return record('current.step',run.step,outcome,detail);
    if (run.step === 'hold') return record('position.hold','result',outcome,detail);
    return record('position.small-move','result',outcome === 'passed' && run.step === 'forward' ? 'pending' : outcome,detail);
  }
  function button(action, text, options = {}) {
    const { primary = false, off = false, value = '', quiet = false } = options;
    return `<button type="button" data-daily-action="${action}" data-daily-value="${value}" class="${primary ? 'primary' : quiet ? 'daily-text-button' : ''}" ${off ? 'disabled' : ''}>${text}</button>`;
  }
  const marks = { activity: 'M2 13h5l3-8 4 15 3-8h5', move: 'M3 12h18m-4-4 4 4-4 4M7 8l-4 4 4 4' };
  function goalIcon(key) {
    return `<svg viewBox="0 0 24 24" width="23" height="23" fill="none" stroke="currentColor" stroke-width="1.65" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${marks[key]}"/></svg>`;
  }
  function sessionCurrentBaseline() {
    if (window.guideUI.measureStatus('current.step') !== 'unmeasured') return window.guideUI.completed('current.step');
    return run.scenario === 'verified' || run.scenario === 'link-fault';
  }
  function currentBaselineApplies() {
    return run.baseline ?? sessionCurrentBaseline();
  }
  function readyForPosition() {
    return ['hold','forward','reverse'].includes(run.step);
  }
  function steps() {
    const list = [];
    if (run.goal === 'current' || (run.goal === 'position' && !currentBaselineApplies())) list.push(['positive', '正负小电流']);
    if (run.goal === 'position') list.push(['position', '位置验证']);
    list.push(['summary', '本轮结果']);
    return list;
  }
  function group() {
    if (readyForPosition()) return 'position';
    if (run.step === 'negative') return 'positive';
    if (['save', 'verify', 'done'].includes(run.step)) return 'summary';
    return run.step;
  }
  function missingTasks() {
    if (run.scenario !== 'new') return [];
    return [['sense.trust','采样可信性'],['protection.prepare','保护准备']].filter(([id]) => !window.guideUI.completed(id));
  }
  function initialBoardChecks() {
    if (run.scenario !== 'new') return [];
    if (!window.guideUI.completed('board.unpowered')) return [{id:'board.unpowered',title:'断电检查',measureId:'result',reason:'待核对断电条件'}];
    return [['power.first-dcbus','母线电压','dcbus'], ['power.first-dcbus','限流供电时的静态电流','static-current']]
      .filter(([id,,measure]) => {
        const history = window.guideUI.records(id,measure);
        return !['passed','in-range'].includes(history[0]?.outcome) || needsRetest(history);
      })
      .map(([id,title,measureId]) => ({id,title,measureId,reason:'待核对首次供电条件'}));
  }
  function correctionButton({id,measureId,title}, primary = false) {
    const actions = {'sense.zero':'去校零','cal.r':'去测相电阻','cal.l':'去测相电感','cal.commutation':'去校准换相',
      'config.bench-params':'设置台架参数','config.position-params':'设置位置参数','board.unpowered':'打开断电检查'};
    return button('task', actions[id] || escapeHtml(title), {value:measureId ? id + '/' + measureId : id, primary, quiet:!primary});
  }
  function remainingChecks(items) {
    if (!items.length) return '';
    return `<details class="daily-exceptions"><summary>其他待处理项（${items.length}）</summary>
      <ul class="daily-requirements">${items.map(item =>
        `<li><span>${escapeHtml(item.reason || item.title)}</span>${correctionButton(item)}</li>`).join('')}</ul></details>`;
  }
  function needsRetest(history) {
    let inRange = false;
    // 记录由新到旧排列。范围内读数只解除先前的数值越限，人工异常须明确复核。
    for (const entry of history) {
      if (entry.outcome === 'passed') break;
      if (entry.outcome === 'in-range') inRange = true;
      if (entry.outcome === 'failed' && (!inRange || entry.rangeCheck !== 'outside' || entry.manualFailure)) return true;
    }
    return false;
  }
  function unresolvedFailures(position) {
    const failures = [];
    for (const task of GuideLibrary.tasks) {
      const relevant = /^(power\.|sense\.|protect(?:ion)?\.|fault\.|driver\.|pwm\.|encoder\.)/.test(task.id) ||
        ['board.unpowered','config.bench-params','cal.r','cal.l','cal.commutation','cal.encoder-basic'].includes(task.id) ||
        (position && ['current.step','config.position-params','torque.kt','motion.limits'].includes(task.id));
      if (!relevant) continue;
      for (const measure of task.measurements) {
        const history = window.guideUI.records(task.id,measure.id);
        if (needsRetest(history))
          failures.push({id:task.id,measureId:measure.id,title:measure.id === 'result' ? task.title : measure.title || measure.id.toUpperCase(),reason:'上次判定失败，需重新测量',failed:true});
      }
    }
    return failures;
  }
  /** 查询当前工况下目标动作的缺项，返回可直接打开的任务和测项。 */
  function actionBlockers(goal) {
    const device = deviceState();
    if (device.initialChecks.length) return device.initialChecks;
    if (device.linkFailed) return [{id:'link.identify',measureId:'result',title:'连接无应答',reason:'请先在设备状态栏重新连接'}];
    const position = goal === 'position';
    const result = unresolvedFailures(position);
    result.push(...missingTasks().map(([id,title]) => ({
      id, title, measureId:'result', reason:'本装配缺少适用的演练记录'
    })));
    if (position && !sessionCurrentBaseline()) {
      for (const [id,title] of [['positive','正向小电流'],['negative','负向小电流']]) {
        if (window.guideUI.measureStatus('current.step',id) !== 'passed')
          result.push({id:'current.step',measureId:id,title,reason:'位置验证需要适用的双向电流基线'});
      }
    }
    result.push(...GuideTask.configurationBlockers(goal));
    const unique = new Map();
    for (const blocker of result) {
      const key = blocker.id + '/' + blocker.measureId;
      const previous = unique.get(key);
      if (!previous) unique.set(key, {...blocker, title:blocker.title === blocker.reason ? GuideLibrary.task(blocker.id).title : blocker.title});
      else if (!previous.reason.includes(blocker.reason)) previous.reason += '；' + blocker.reason;
    }
    return [...unique.values()];
  }
  function goalPicker() {
    const choosing = !run.started && !run.ended && !run.quit;
    return `<fieldset class="daily-targets"><legend>本次目标</legend><div>${Object.entries(goals).map(([id, [title, hint, icon]]) =>
      `<button type="button" data-daily-action="goal" data-daily-value="${id}" aria-pressed="${id === run.goal}" ${locked() || !choosing ? 'disabled' : ''}>
        <span class="daily-target-icon">${goalIcon(icon)}</span><span><strong>${title}</strong><small>${hint}</small></span><i class="daily-radio" aria-hidden="true"></i>
      </button>`).join('')}</div></fieldset>`;
  }
  function rail() {
    const list = steps(), index = list.findIndex(([id]) => id === group());
    return `<aside class="daily-rail"><h3>本轮步骤</h3><ol>${list.map(([id, text], i) => {
      const done = i < index || (run.ended && run.result === 'completed');
      const enabled = !locked() && !run.running && !run.quit && (i === index || (done && run.result !== 'aborted'));
      return `<li class="${done ? 'done' : i === index ? 'current' : ''}" ${i === index ? 'aria-current="step"' : ''}><button type="button" data-daily-action="inspect-step" data-daily-value="${id}" ${enabled ? '' : 'disabled'}><span class="daily-number">${done ? '✓' : i + 1}</span><span>${text}</span></button></li>`;
    }).join('')}</ol>${run.started && !run.running && !run.ended && !locked() && !run.quit ? button('exit', '结束本轮', {quiet:true}) : ''}</aside>`;
  }
  function stage(title, body, content, actions = '') {
    return `<article class="daily-stage"><header><h2>${title}</h2>${body ? `<p>${body}</p>` : ''}</header><div class="daily-stage-content">${content}</div>
      ${actions ? `<div class="daily-actions">${actions}</div>` : ''}</article>`;
  }
  function rows(data) {
    return `<dl class="daily-data">${data.map(([label, value]) => `<div><dt>${label}</dt><dd>${value}</dd></div>`).join('')}</dl>`;
  }
  function boardCard(nextCheck, device) {
    const setup = device.unknown ? '先独立切断主电源，再用新连接核对输出。' :
      device.linkFailed ? '检查端口、USB 连接和供电来源，再重新读取。' : nextCheck && GuideLibrary.task(nextCheck.id)?.setup;
    const isBack = boardSide === 'back';
    const sideLabel = isBack ? '反面' : '正面';
    const boardImg = isBack ? '../assets/hardware_guide/pcb-back.png' : '../assets/hardware_guide/pcb-front.png';
    return `<aside class="daily-equipment" aria-label="PCB 视图"><div class="daily-equipment-heading"><span class="daily-board-tag">PCB</span><button type="button" class="daily-board-side" data-daily-action="toggle-board-side" aria-pressed="${isBack}" title="点击切换至 PCB ${isBack ? '正面' : '反面'}">${sideLabel}</button></div>
      <div class="daily-board-art"><img src="${boardImg}" width="280" height="280" alt="PhaseChord 驱动板 PCB ${sideLabel}工程图"></div>
      <div class="daily-board-caption"><strong>PhaseChord</strong><span>STM32G431</span></div>${setup ? `<p class="daily-setup">${escapeHtml(setup)}</p>` : ''}</aside>`;
  }
  function check(text) {
    return `<label class="daily-check"><input type="checkbox" data-daily-check ${run.requested ? 'checked' : ''}> <span>${text}</span></label>`;
  }

  /** 返回设备状态与当前任务目标；未连接、动作运行中、输出未知或首次供电未核对时不展示历史读回。 */
  function deviceState() {
    const disconnected = window.guideUI?.isConnected ? !window.guideUI.isConnected() : false;
    const unknown = locked();
    const initialChecks = initialBoardChecks();
    if (disconnected || unknown || run.running || initialChecks.length || run.linkFailed) {
      run.readback = null;
    } else if (!run.readback) {
      run.readback = GuideTask.deviceReadback();
    }
    return {readback:run.readback, disconnected, linkFailed:run.linkFailed, running:run.running,
      unknown, initialChecks, goal:run.goal};
  }

  /** 重新读取设备状态，保留当前任务，不提交记录或发起动作。 */
  function refreshDevice() {
    const disconnected = window.guideUI?.isConnected ? !window.guideUI.isConnected() : false;
    if (!disconnected && !locked() && !run.running && !initialBoardChecks().length) {
      run.linkFailed = false;
      run.readback = GuideTask.deviceReadback();
    }
    return deviceState();
  }

  /** 按实际演练后的设备状态核对本次任务，撤销已失效的执行确认。 */
  function recheckAfterTask(id) {
    if (id && !locked() && !run.running) {
      run.requested = false;
      run.readback = null;
    }
    return deviceState();
  }
  function operationStage() {
    const op = operations[run.step];
    if (run.failed) return stage(op.title + '未通过', '已停止本次动作。核对台架条件后可单独重测。', rows([['检查结果', '跟踪误差超出演练限值'], ['停机读回', '空闲 · PWM 关闭']]),
      button('retry-op', '重试本项', {primary:true}) + button('exit', '结束本轮'));
    if (run.running) return stage(op.title + '进行中', '本次模拟动作已发出。收尾后将检查停机状态。', rows([[op.unit, op.amplitude], ['动作窗口', '单次 · 限时演练']]),
      button('stop', '收尾并读回停机状态', {primary:true}) +
      `<details class="daily-exceptions"><summary>演练异常</summary>${button('fail', '模拟判据失败')}${button('unknown', '模拟通信中断')}</details>`);
    if (run.passed.includes(run.step)) {
      const next = { positive:['negative','进入负向阶跃'], negative:run.goal === 'position' ? ['hold','进入位置保持'] : ['summary','查看本轮结果'],
        hold:['forward','进入正向小位移'], forward:['reverse','进入反向小位移'], reverse:['summary','查看本轮结果'] }[run.step];
      return stage(op.title + '已完成', op.result + '。', rows([['停机读回', '空闲 · PWM 关闭'], [op.unit, op.amplitude]]), button('advance', next[1], {value:next[0], primary:true}));
    }
    return stage(op.title, run.step === 'negative' || run.step === 'reverse' ? '上一动作已收尾。请单独确认本次方向。' : '按当前台架条件单独确认本次动作。',
      rows([[op.unit + '（演练值）', op.amplitude], ['动作结束', '读回空闲与 PWM 关断']]),
      check(op.fixture) + button('execute', '执行' + op.command, {primary:true, off:!run.requested}));
  }
  function resultStage() {
    const names = run.passed.map(id => operations[id].title);
    if (run.step === 'save') return stage('保存整份 RAM', run.saveError || '将当前模拟板的完整配置写入 Flash。', rows([['模拟快照', snapshotLabel(GuideTask.configurationSummary())]]) +
      check('已核对本板完整 RAM 快照，确认保存整份配置。'), button('write', '模拟保存到 Flash', {primary:true, off:!run.requested}) + button('review', '返回结果'));
    if (run.step === 'verify') return stage('重启后核对配置', run.saveError || '模拟人工重启并重连后，比对已保存的快照。', rows([['保存结果', '写入成功'], ['核对范围', run.snapshot]]) +
      check('已完成模拟重启与重连。'), button('verify', '全量读回并核对', {primary:true, off:!run.requested}) + button('finish', '结束本轮') +
      `<details class="daily-exceptions"><summary>演练异常</summary>${button('verify-difference', '模拟读回差异', {off:!run.requested})}</details>`);
    return stage(run.ended ? (run.result === 'completed' ? '本轮已结束' : '本轮已提前结束') : '本轮结果',
      run.result === 'aborted' ? '已完成的项目已保存到历史记录。' : '', rows([
        ['调试目标', goals[run.goal][0]], ['已完成动作', names.length ? names.join('、') : '无'],
        ...(run.saved ? [['Flash', run.rebooted ? '重启读回一致 · '+run.snapshot : run.saveError || '已写入 · 跨重启待核对']] : [])]),
      run.ended ? button('again','开始新一轮',{primary:true}) + button('history','查看历史') :
        button('finish','结束本轮',{primary:true}) + (!run.saved ? button('save','保存配置…') : ''));
  }
  function snapshotLabel(snapshot) {
    return snapshot.count + ' 个标量、' + snapshot.tableCount + ' 张 ' + snapshot.tableSize + ' 点表';
  }
  function pastStage() {
    const id = run.reviewStep;
    const title = steps().find(([step]) => step === id)[1];
    const data = run.passed.filter(key => id === 'positive' ? ['positive','negative'].includes(key) : ['hold','forward','reverse'].includes(key))
          .map(key => [operations[key].title,'通过 · 已关桥']);
    return stage(title + '记录', '', rows(data), button('live', '返回当前步骤',{primary:true}));
  }
  function page() {
    const device = deviceState();
    const atGate = operations[run.step] && !run.running && !run.failed && !run.passed.includes(run.step);
    const blockers = atGate ? actionBlockers(readyForPosition() ? 'position' : 'current') : [];
    let card;
    if (device.unknown || device.linkFailed) {
      run.requested = false;
      card = stage('动作已暂停', device.unknown ? '恢复输出状态后，可重新确认单项动作。' : '重新连接后，可继续当前目标。', '');
    } else if (device.disconnected) {
      run.requested = false;
      card = stage('等待连接设备', '请在上方连接串口或 CAN，或将数据来源切换为「模拟」。', '');
    } else if (run.quit) card = stage('提前结束本轮？', '已完成的项目将保留，未执行的项目仍可在新一轮验证。', '', button('confirm-exit','确认结束',{primary:true}) + button('stay','返回当前步骤'));
    else if (run.reviewStep) card = pastStage();
    else if (blockers.length) {
      run.requested = false;
      const [first, ...remaining] = blockers;
      const title = first.failed ? first.title + '需复测' : first.reason || first.title;
      card = stage(escapeHtml(title), '当前目标 · ' + operations[run.step].title, remainingChecks(remaining), correctionButton(first, true));
    }
    else if (operations[run.step]) card = operationStage();
    else card = resultStage();
    return `<section class="daily-workspace" aria-label="当前任务">${goalPicker()}<div class="daily-layout">${rail()}${card}${boardCard(blockers[0], device)}</div></section>`;
  }
  function move(step) {
    run.step = step; run.reviewStep = ''; run.requested = false; run.running = false; run.failed = false;
  }
  function selectGoal(goal) {
    run.goal = goal;
    run.baseline = sessionCurrentBaseline();
    move(goal === 'position' && run.baseline ? 'hold' : 'positive');
  }
  function scenario(id) {
    run = fresh(id);
    if (id === 'unknown') state.status = 'unknown';
  }
  function handle(action, value) {
    if (action === 'toggle-board-side') {
      boardSide = boardSide === 'front' ? 'back' : 'front';
      render();
      document.querySelector('[data-daily-action="toggle-board-side"]')?.focus({ preventScroll: true });
      return;
    }
    if (locked()) return;
    if (action === 'history' || action === 'diagnose') { window.guideUI.openSection(action); return; }
    if (action === 'task') { window.guideUI.openTask(...value.split('/')); return; }
    switch (action) {
      case 'goal':
        if (run.goal !== value && !run.started) selectGoal(value);
        break;
      case 'inspect-step': run.reviewStep = value === group() ? '' : value; break;
      case 'live': run.reviewStep = ''; break;
      case 'advance': move(value); break;
      case 'execute':
        if (!run.requested || run.running || !operations[run.step]) return;
        if (actionBlockers(readyForPosition() ? 'position' : 'current').length) { run.requested = false; break; }
        run.started = true; run.running = true; run.requested = false; run.readback = null;
        log(operations[run.step].command, '本次动作已单独确认。','开始');
        break;
      case 'stop':
        if (!run.running) return;
        run.passed.push(run.step); run.running = false;
        recordMotion('passed', operations[run.step].result + (run.step === 'forward' ? '；反向待验证' : '') + '；已读回关桥。'); break;
      case 'fail':
        if (!run.running) return;
        run.running = false; run.failed = true;
        recordMotion('failed',operations[run.step].title + '跟踪误差超出演练限值；已读回关桥。'); break;
      case 'unknown':
        if (!run.running) return;
        run.running = false;
        recordMotion('pending',operations[run.step].title + '通信中断，输出未知；停机无法确认。');
        state.status = 'unknown'; break;
      case 'retry-op': run.failed = false; run.requested = false; break;
      case 'exit': run.quit = true; break;
      case 'stay': run.quit = false; break;
      case 'confirm-exit': run.quit = false; run.ended = true; run.result = 'aborted'; move('done'); log('结束本轮', '保留已完成的演练项目。','提前结束'); break;
      case 'review': move('summary'); break;
      case 'save': move('save'); break;
      case 'write':
        if (!run.requested) return;
        {
          const snapshot = GuideTask.saveConfiguration();
          if (!snapshot) { run.saveError = '当前无法保存模拟配置。'; break; }
          run.saved = true; run.snapshot = snapshotLabel(snapshot); run.saveError = '';
          record('config.save','result','pending','已写入模拟配置快照（'+run.snapshot+'），等待重启核对。');
          move('verify');
        }
        break;
      case 'verify':
      case 'verify-difference':
        if (!run.requested) return;
        {
          const check = GuideTask.verifyConfiguration({simulateDifference:action === 'verify-difference'});
          if (check) recheckAfterTask('config.save');
          if (!check || !check.matches) {
            run.requested = false;
            run.saveError = check ? '读回差异：'+check.differences.join('、') : '当前无法读取保存快照。';
            record('config.save','result',check ? 'failed' : 'pending',run.saveError);
            break;
          }
          run.rebooted = true; run.snapshot = snapshotLabel(check); run.saveError = '';
          record('config.save','result','passed','模拟重启后，'+run.snapshot+'与保存快照一致。');
          move('summary');
        }
        break;
      case 'finish': run.ended = true; run.result = 'completed'; move('done'); log('本轮调试完成',goals[run.goal][0]); break;
      case 'again': {
        const {goal,readback,linkFailed} = run;
        run = fresh(run.scenario, goal);
        run.readback = readback; run.linkFailed = linkFailed;
        selectGoal(goal);
        break;
      }
      default: return;
    }
    render();
    const focus = document.querySelector('.daily-stage .daily-actions button:not(:disabled), .daily-stage input');
    if (action !== 'goal') focus?.focus({preventScroll:true});
    else document.querySelector(`[data-daily-action="goal"][data-daily-value="${value}"]`)?.focus({preventScroll:true});
  }
  document.addEventListener('click', event => {
    const target = event.target.closest('[data-daily-action]');
    if (target && !target.disabled) handle(target.dataset.dailyAction, target.dataset.dailyValue);
  });
  document.addEventListener('change', event => {
    if (!event.target.matches('[data-daily-check]') || locked()) return;
    run.requested = event.target.checked;
    document.querySelectorAll('.daily-stage .daily-actions button.primary, [data-daily-action="verify-difference"]').forEach(button => {
      button.disabled = !run.requested;
    });
  });
  window.DailyGuide = { render:page, scenario, deviceState, refreshDevice, recheckAfterTask, actionBlockers, running:() => run.running && !locked() };
})();
