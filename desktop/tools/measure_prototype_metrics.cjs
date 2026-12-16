/** @file measure_prototype_metrics.cjs
 *  @brief 在 Chromium 中对照两版原型的显示周期计算、完整模型状态及最终指标。
 *  从仓库根运行，首个参数为基线脚本目录；需可用的 playwright 与 Chromium。
 */
const fs = require('fs');
const path = require('path');
const assert = require('node:assert/strict');
const { chromium } = require('playwright');

(async () => {
  const browser = await chromium.launch({executablePath: process.env.PHASECHORD_CHROMIUM, headless: true,
    args: ['--no-sandbox', '--disable-dev-shm-usage']});
  const results = [];
  for (const [label, directory] of [['baseline', process.argv[2] || 'build/issue24/probes/prototype-baseline'],
                                   ['candidate', 'desktop/prototype']]) {
    const page = await browser.newPage({viewport: {width: 1200, height: 760}, deviceScaleFactor: 1});
    await page.setContent('<!doctype html><body></body>');
    await page.addScriptTag({content: fs.readFileSync(path.join(directory, 'guide-ref-curve.js'), 'utf8')});
    let source = fs.readFileSync(path.join(directory, 'guide-spin.js'), 'utf8');
    source = source.replace(/\}\)\(\);\s*$/, 'window.__probe = {state: uiState, step: recordTelemetrySample};})();');
    await page.addScriptTag({content: source});
    const result = await page.evaluate(async () => {
      const probe = window.__probe;
      Object.assign(probe.state, {activeMode: 'outer', phase: 'running', excitation: 'sine',
        outerCmd: 'pos', durationMode: 'continuous'});
      let calls = 0;
      const metrics = window.RefCurveGuide.computeMetrics;
      window.RefCurveGuide.computeMetrics = (...args) => { ++calls; return metrics(...args); };
      const longTasks = [];
      const observer = new PerformanceObserver(list => longTasks.push(...list.getEntries().map(x => x.duration)));
      observer.observe({type: 'longtask', buffered: true});
      let elapsed = 0;
      for (let frame = 0; frame < 1500; ++frame) {
        const started = performance.now();
        probe.step();
        elapsed += performance.now() - started;
        await new Promise(resolve => setTimeout(resolve, 0));
      }
      await new Promise(resolve => setTimeout(resolve, 50));
      observer.disconnect();
      return {calls, elapsed_ms: elapsed, longTasks, state: JSON.parse(JSON.stringify(probe.state))};
    });
    results.push(result);
    console.log(JSON.stringify({label, frames: 1500, calls: result.calls, elapsed_ms: result.elapsed_ms,
      samples: result.state.runSamples.length, long_tasks: result.longTasks}));
    await page.close();
  }
  assert.equal(results[0].calls, 3000);
  assert.equal(results[1].calls, 1500);
  const baseline = results[0].state, candidate = results[1].state;
  assert.deepEqual(candidate.runSamples, baseline.runSamples);
  for (const key of Object.keys(baseline.lastMetrics)) {
    const a = baseline.lastMetrics[key], b = candidate.lastMetrics[key];
    if (typeof a === 'number') assert.ok(Math.abs(a - b) <= 1e-10 * Math.max(1, Math.abs(a)), key);
    else assert.deepEqual(b, a, key);
  }
  delete baseline.lastMetrics; delete candidate.lastMetrics;
  assert.deepEqual(candidate, baseline);
  console.log('Model state, all retained samples, and final metrics match.');
  await browser.close();
})().catch(error => { console.error(error); process.exit(1); });
