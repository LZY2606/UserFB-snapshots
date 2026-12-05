// replay.mjs — 可重放输入控制：内置确定性演示脚本 + 用户操作录制/回放。
// 所有脚本动作都调用 CompareApp 的公开 API，最终走同一条 applyInput / 仲裁 / 投影管线，
// 因此重放与真实用户输入具有完全相同的序号、回声抑制与代次守卫语义。
// 本模块不直接操作滚动仲裁内部状态，只通过 app 的公开方法驱动（鸭子类型）。

const esc = (s) => String(s ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;')
  .replace(/>/g, '&gt;');

// 每个事件：{ type, ...参数, wait?: 动作前等待 ms, settle?: 动作后等待 ms }
// 特殊 type:'burst'：其中子动作在同一同步任务内连续下发（模拟两栏几乎同时输入）。
export const SCENARIOS = [
  {
    id: 'tour',
    name: '全流程导览（七个要点一次看完）',
    desc: [
      '① G2 一对多：原文 1 块 ↔ 改写 3 块，按组内比例投影真实高度',
      '② 空对应：o-admin-1 不在表中 → 目标保持 200 级原位并显示“无对照”',
      '③ 折叠：r-5-2 / r-4-3 折叠后组高变化或归零，按稳定块 ID 重算',
      '④ 双侧交替 + 同帧突发：序号后者为准，回声被抑制、无抖动',
      '⑤ 拖改栏宽：真实换行高度变化后重算',
      '⑥ 对应表 v1→v2：新补 G14/G13、合并 G10，块 ID 不变',
      '⑦ 关联动分别读 → 选定左栏 → 恢复联动',
    ],
    events: [
      { type: 'log', text: '【1/7】一对多：定位原文 G2（o-2-2 单块），右侧 G2 为 r-2-1/r-2-2/r-2-3 三块', settle: 200 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.05, settle: 600 },
      { type: 'wheel', pane: 'left', dy: 240, settle: 320 },
      { type: 'wheel', pane: 'left', dy: 260, settle: 320 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.9, settle: 700 },

      { type: 'log', text: '【2/7】空对应：滚到未入表的 o-admin-1（考勤签到）。右侧 r-admin-1 内容相近但 v1 表未配对——程序不会按相似度跳转', settle: 200 },
      { type: 'goto-block', pane: 'left', id: 'o-admin-1', settle: 650 },
      { type: 'wheel', pane: 'left', dy: 120, settle: 500 },
      { type: 'goto-block', pane: 'right', id: 'r-admin-1', settle: 650 },
      { type: 'wheel', pane: 'right', dy: 100, settle: 500 },

      { type: 'log', text: '【3/7】折叠：折叠右侧 G10 的长块 r-5-2，G10 目标总高变小，同一比例落点改变', settle: 200 },
      { type: 'goto', pane: 'left', gid: 'G10', ratio: 0.25, settle: 500 },
      { type: 'collapse', id: 'r-5-2', collapsed: true, settle: 600 },
      { type: 'goto', pane: 'left', gid: 'G10', ratio: 0.6, settle: 700 },
      { type: 'log', text: '折叠 G8 唯一右侧块 r-4-3 → 目标组总高为 0：规则要求不移动并提示“无可见对照”', settle: 200 },
      { type: 'collapse', id: 'r-4-3', collapsed: true, settle: 500 },
      { type: 'goto', pane: 'left', gid: 'G8', ratio: 0.3, settle: 700 },
      { type: 'collapse', id: 'r-4-3', collapsed: false, settle: 400 },
      { type: 'collapse', id: 'r-5-2', collapsed: false, settle: 500 },

      { type: 'log', text: '【4/7】双侧交替：先同帧突发 4 个输入（左/右/左/右），rAF 合并后只执行最新序号；再交替滚动', settle: 200 },
      {
        type: 'burst', settle: 600,
        events: [
          { type: 'wheel', pane: 'left', dy: 320 },
          { type: 'wheel', pane: 'right', dy: 320 },
          { type: 'wheel', pane: 'left', dy: 260 },
          { type: 'wheel', pane: 'right', dy: 260 },
        ],
      },
      { type: 'wheel', pane: 'left', dy: 220, settle: 280 },
      { type: 'wheel', pane: 'right', dy: 220, settle: 280 },
      { type: 'wheel', pane: 'left', dy: 260, settle: 280 },
      { type: 'wheel', pane: 'right', dy: 260, settle: 600 },
      { type: 'summary', settle: 200 },

      { type: 'log', text: '【5/7】改栏宽到 34%：块换行改变真实高度，ResizeObserver/代次失效后按稳定 ID 重算', settle: 200 },
      { type: 'split', pct: 34, settle: 700 },
      { type: 'goto', pane: 'left', gid: 'G3', ratio: 0.5, settle: 700 },
      { type: 'split', pct: 50, settle: 600 },

      { type: 'log', text: '【6/7】更新对应表到 manual-v2：o-admin-1↔r-admin-1 经人工补登为 G14，r-end-1 成为单侧 G13；原 G10/G11 合并', settle: 200 },
      { type: 'mapping', version: 'alt', settle: 800 },
      { type: 'goto-block', pane: 'left', id: 'o-admin-1', settle: 700 },
      { type: 'locate', gid: 'G13', settle: 700 },
      { type: 'mapping', version: 'v1', settle: 800 },

      { type: 'log', text: '【7/7】关闭联动，右栏独立滚动；再选定左栏并恢复联动 → 立即以左栏当前位置投影', settle: 200 },
      { type: 'goto', pane: 'left', gid: 'G5', ratio: 0.4, settle: 500 },
      { type: 'link', on: false, settle: 300 },
      { type: 'wheel', pane: 'right', dy: 620, settle: 500 },
      { type: 'select', pane: 'left', settle: 300 },
      { type: 'link', on: true, settle: 900 },
      { type: 'summary', settle: 200 },
    ],
  },
  {
    id: 'one-to-many',
    name: '① 一对多投影（G2：1 → 3）',
    desc: [
      '源组块高 [100,100] 类比例来自 cases.json normal：偏移 50/200 = 0.25',
      '目标块高 [50,150,100]：目标偏移 75，落在第二块 25px 处',
      '本脚本在真实 DOM 中定位 G2 并连续滚轮，状态条与轨迹给出实测比例/落点',
    ],
    events: [
      { type: 'log', text: '用例公式：ratio = 组内偏移 / 源可见块总高；目标偏移 = ratio × 目标总高（夹到组范围）' },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.0, settle: 700 },
      { type: 'wheel', pane: 'left', dy: 120, settle: 350 },
      { type: 'wheel', pane: 'left', dy: 120, settle: 350 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.5, settle: 700 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 1.0, settle: 800 },
      { type: 'summary' },
    ],
  },
  {
    id: 'empty',
    name: '② 空对应与“无对照”',
    desc: [
      'o-admin-1 / o-admin-2 / o-4-admin 等未入表块在原栏保留位置并标“无对照”',
      'v1 表中 r-admin-1 内容与 o-admin-1 相近，但未配对：滚动经过时目标保持不动',
      'G12 是右侧为空的单侧组：投影到该组时提示“无可见对照”',
    ],
    events: [
      { type: 'goto-block', pane: 'left', id: 'o-admin-1', settle: 700 },
      { type: 'wheel', pane: 'left', dy: 140, settle: 500 },
      { type: 'log', text: '对应 counterexample：source_block=unmatched, target_position=200 → 目标仍 200，显示无对照' },
      { type: 'goto-block', pane: 'right', id: 'r-admin-1', settle: 700 },
      { type: 'wheel', pane: 'right', dy: 160, settle: 500 },
      { type: 'goto', pane: 'left', gid: 'G12', ratio: 0.2, settle: 800 },
      { type: 'summary' },
    ],
  },
  {
    id: 'collapse',
    name: '③ 折叠段落与零高度组',
    desc: [
      '折叠块被占位条替代、不进入块几何（高度 0），布局代次 +1 后基于稳定 ID 重算',
      '折叠 G10 的 r-5-2：目标组仍有 r-5-1，投影继续但比例分母改变',
      '折叠 G8 唯一目标块 r-4-3：目标组总高 0 → 不移动并提示“无可见对照”',
    ],
    events: [
      { type: 'goto', pane: 'left', gid: 'G10', ratio: 0.2, settle: 500 },
      { type: 'collapse', id: 'r-5-2', collapsed: true, settle: 600 },
      { type: 'goto', pane: 'left', gid: 'G10', ratio: 0.7, settle: 800 },
      { type: 'collapse', id: 'r-5-2', collapsed: false, settle: 500 },
      { type: 'collapse', id: 'r-4-3', collapsed: true, settle: 500 },
      { type: 'goto', pane: 'left', gid: 'G8', ratio: 0.4, settle: 800 },
      { type: 'log', text: '此时右栏 G8 无可见块：状态条应显示“无可见对照”，右栏 scrollTop 不被投影改写' },
      { type: 'collapse', id: 'r-4-3', collapsed: false, settle: 600 },
      { type: 'goto', pane: 'left', gid: 'G8', ratio: 0.4, settle: 800 },
      { type: 'summary' },
    ],
  },
  {
    id: 'alternate',
    name: '④ 双侧交替与序号仲裁',
    desc: [
      '同帧突发 L/R/L/R：应用按接收顺序分配 #1..#4，rAF 只执行最后（R）的投影',
      '随后逐次交替输入，观察每条轨迹的序号递增、echo 抑制行与无反向抖动',
      '对应 recovery：后到的右侧输入为主导，迟到的旧程序滚动不能夺回主导',
    ],
    events: [
      {
        type: 'burst', settle: 700,
        events: [
          { type: 'wheel', pane: 'left', dy: 260 },
          { type: 'wheel', pane: 'right', dy: 260 },
          { type: 'wheel', pane: 'left', dy: 220 },
          { type: 'wheel', pane: 'right', dy: 220 },
        ],
      },
      { type: 'log', text: '突发结束：主导应为最后接收的右栏输入（序号最大）；左栏收到的程序滚动已被回声抑制' },
      { type: 'wheel', pane: 'left', dy: 200, settle: 260 },
      { type: 'wheel', pane: 'right', dy: 200, settle: 260 },
      { type: 'wheel', pane: 'left', dy: 240, settle: 260 },
      { type: 'wheel', pane: 'right', dy: 240, settle: 260 },
      { type: 'key', pane: 'left', key: 'PageDown', settle: 400 },
      { type: 'key', pane: 'right', key: 'PageDown', settle: 400 },
      { type: 'summary' },
    ],
  },
  {
    id: 'width',
    name: '⑤ 改栏宽后按真实高度重算',
    desc: [
      '拖动中间分隔条或运行本脚本切换 50% → 30% → 70%',
      '中文换行改变块 offsetHeight，ResizeObserver 防抖后升布局代次并重投影',
    ],
    events: [
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.4, settle: 500 },
      { type: 'split', pct: 30, settle: 800 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.4, settle: 700 },
      { type: 'split', pct: 70, settle: 800 },
      { type: 'goto', pane: 'left', gid: 'G2', ratio: 0.4, settle: 700 },
      { type: 'split', pct: 50, settle: 700 },
      { type: 'summary' },
    ],
  },
  {
    id: 'mapping',
    name: '⑥ 更新对应表（稳定块 ID 重算）',
    desc: [
      'v1 → manual-v2：新增 G14（o-admin-1↔r-admin-1，人工补登）',
      '新增单侧 G13（空 left）；G10 合并原 G10/G11；块 ID 全部不变',
      '可在“块对应表”抽屉中编辑 JSON，经 Go /api/mapping/validate 校验后应用',
    ],
    events: [
      { type: 'mapping', version: 'alt', settle: 900 },
      { type: 'goto-block', pane: 'left', id: 'o-admin-1', settle: 800 },
      { type: 'locate', gid: 'G14', settle: 800 },
      { type: 'locate', gid: 'G13', settle: 800 },
      { type: 'mapping', version: 'v1', settle: 900 },
      { type: 'summary' },
    ],
  },
  {
    id: 'link',
    name: '⑦ 关闭联动 → 分别读 → 选定恢复',
    desc: [
      '关闭联动后两栏各自滚动，互不投影',
      '点击左栏栏头（或“原文·左”按钮）选定主窗格',
      '重新开启联动：立即以选定窗格当前组位置投影到另一边',
    ],
    events: [
      { type: 'goto', pane: 'left', gid: 'G7', ratio: 0.3, settle: 600 },
      { type: 'link', on: false, settle: 300 },
      { type: 'wheel', pane: 'right', dy: 700, settle: 500 },
      { type: 'key', pane: 'right', key: 'PageDown', settle: 400 },
      { type: 'select', pane: 'left', settle: 300 },
      { type: 'link', on: true, settle: 1000 },
      { type: 'summary' },
    ],
  },
];

function sleepMs(ms, p) {
  return new Promise((resolve) => {
    const wait = () => {
      if (p.stopped) return resolve();
      if (p.paused) { setTimeout(wait, 100); return; }
      setTimeout(resolve, Math.max(0, ms / (p.speed || 1)));
    };
    wait();
  });
}

function normalizeRecorded(ev) {
  // 把 app 记录的动作归一化为执行器事件。
  if (ev.type === 'input') {
    if (ev.kind === 'wheel') return { type: 'wheel', pane: ev.pane, dy: ev.deltaY || 0 };
    if (ev.kind === 'key') return { type: 'key', pane: ev.pane, key: ev.key };
    if (ev.kind === 'touchmove' || ev.kind === 'touchstart') {
      return { type: 'touch', pane: ev.pane, dy: ev.deltaY || 60 };
    }
    if (ev.kind === 'select-header') return { type: 'select', pane: ev.pane };
    if (ev.kind?.startsWith('replay-')) return null; // 回放自身不会被录制
    return null; // pointer 等无位移输入由 scroll-to 记录覆盖
  }
  if (ev.type === 'scroll-to') return { type: 'scroll-to', pane: ev.pane, y: ev.y };
  if (ev.type === 'collapse') return { type: 'collapse', id: ev.id, collapsed: ev.collapsed };
  if (ev.type === 'split') return { type: 'split', pct: ev.pct };
  if (ev.type === 'link') return { type: 'link', on: ev.on };
  if (ev.type === 'select') return { type: 'select', pane: ev.pane };
  if (ev.type === 'mapping') return { type: 'mapping', version: ev.version };
  if (ev.type === 'mapping-json') return { type: 'mapping-json', json: ev.json };
  return null;
}

export function mountReplayConsole(app) {
  const $ = (id) => document.getElementById(id);
  const ui = {
    toggle: $('btn-replay-toggle'),
    dockTop: $('btn-replay-dock'),
    controls: $('replay-controls'),
    body: $('replay-body'),
    select: $('scenario-select'),
    desc: $('scenario-desc'),
    play: $('btn-play'),
    pause: $('btn-pause'),
    stop: $('btn-stop'),
    speed: $('speed-select'),
    record: $('btn-record'),
    replayRecord: $('btn-replay-record'),
    state: $('replay-state'),
  };

  const controller = {
    recording: false,
    async runScenario(id) {
      const sc = SCENARIOS.find((s) => s.id === id) || SCENARIOS[0];
      ui.select.value = sc.id;
      renderDesc();
      return playScenario(sc);
    },
    record(ev) {
      if (recorder.active) recorder.events.push({ ...ev, t: performance.now() - recorder.t0 });
    },
  };
  app.replayController = controller;

  const recorder = { active: false, events: [], t0: 0 };
  let player = null;

  function setDockOpen(open) {
    ui.body.hidden = !open;
    ui.controls.hidden = !open;
    ui.toggle.setAttribute('aria-expanded', String(open));
    ui.toggle.textContent = open ? '▼ 回放控制台' : '▶ 回放控制台';
  }
  ui.toggle.addEventListener('click', () => setDockOpen(ui.body.hidden));
  ui.dockTop.addEventListener('click', () => setDockOpen(true));

  for (const s of SCENARIOS) {
    const o = document.createElement('option');
    o.value = s.id;
    o.textContent = s.name;
    ui.select.appendChild(o);
  }
  function currentScenario() { return SCENARIOS.find((s) => s.id === ui.select.value) || SCENARIOS[0]; }
  function renderDesc() {
    const s = currentScenario();
    ui.desc.innerHTML = s.desc.map((d) => `<li>${esc(d)}</li>`).join('');
  }
  ui.select.addEventListener('change', renderDesc);
  renderDesc();

  async function perform(ev) {
    switch (ev.type) {
      case 'log': app.logInfo(ev.text); break;
      case 'wheel': app.replayWheel(ev.pane, ev.dy); break;
      case 'touch': app.replayTouch(ev.pane, ev.dy); break;
      case 'key': app.replayKey(ev.pane, ev.key); break;
      case 'goto': app.replayGotoGroup(ev.pane, ev.gid, ev.ratio ?? 0); break;
      case 'goto-block': app.replayGotoBlock(ev.pane, ev.id); break;
      case 'scroll-to': app.replayScrollTo(ev.pane, ev.y); break;
      case 'collapse': app.toggleCollapse(ev.id, { replay: true, collapsed: ev.collapsed }); break;
      case 'split': app.setSplit(ev.pct); break;
      case 'mapping': await app.loadMappingVersion(ev.version); break;
      case 'mapping-json': app.applyMapping(ev.json, { select: 'custom' }); break;
      case 'link': app.setLink(ev.on); break;
      case 'select': app.selectPane(ev.pane, true); break;
      case 'locate': app.locateGroup(ev.gid); break;
      case 'summary': {
        const d = app.arb.driver;
        app.logInfo(`脚本小结：当前主导 = ${d ? `${d.pane} / 输入序号 #${d.seq}` : '无'}（后接收的输入序号为准；程序滚动仅作回声，不夺权）`);
        break;
      }
      default: break;
    }
  }

  async function runEvent(ev, sleep) {
    if (ev.wait) await sleep(ev.wait);
    if (ev.type === 'burst') {
      for (const sub of ev.events || []) await perform(sub);
      await sleep(ev.settle ?? 420);
      return;
    }
    await perform(ev);
    await sleep(ev.settle ?? 150);
  }

  async function playScenario(scenario, recorded = false) {
    if (player) { ui.state.textContent = '已有脚本在播放，请先停止'; return; }
    // 播放脚本时退出录制态，避免脚本动作被记进录制轨迹。
    if (recorder.active) {
      recorder.active = false;
      controller.recording = false;
      ui.record.classList.remove('recording');
      ui.record.textContent = '● 录制我的操作';
    }
    setDockOpen(true);
    const p = { stopped: false, paused: false, speed: Number(ui.speed.value) || 1 };
    player = p;
    ui.play.disabled = true;
    ui.pause.disabled = false;
    ui.pause.textContent = '暂停';
    ui.state.textContent = `播放中：${scenario.name}`;
    try {
      await app.resetDemo();
      app.logInfo(`── 回放${recorded ? '录制' : '脚本'}：${scenario.name}（${p.speed}×，动作数 ${scenario.events.length}）──`);
      const sleep = (ms) => sleepMs(ms, p);
      for (const ev of scenario.events) {
        if (p.stopped) break;
        while (p.paused && !p.stopped) await sleep(120);
        if (p.stopped) break;
        await runEvent(ev, sleep);
      }
      ui.state.textContent = p.stopped ? '已停止' : `完成：${scenario.name}`;
      if (!p.stopped) app.logInfo('── 回放结束：可切换脚本 / 调速 / 再次播放，或直接手动操作 ──');
    } catch (err) {
      ui.state.textContent = '回放出错';
      app.showToast?.(`回放出错：${err.message}`, 'err');
      app.logInfo(`回放异常：${String(err && err.message || err)}`);
    } finally {
      player = null;
      ui.play.disabled = false;
      ui.pause.disabled = true;
    }
  }

  ui.play.addEventListener('click', () => playScenario(currentScenario()));
  ui.pause.addEventListener('click', () => {
    if (!player) return;
    player.paused = !player.paused;
    ui.pause.textContent = player.paused ? '继续' : '暂停';
    ui.state.textContent = player.paused ? '已暂停' : '播放中…';
  });
  ui.stop.addEventListener('click', () => {
    if (player) player.stopped = true;
    ui.state.textContent = '正在停止…';
  });

  ui.record.addEventListener('click', () => {
    if (!recorder.active) {
      recorder.active = true;
      recorder.events = [];
      recorder.t0 = performance.now();
      controller.recording = true;
      ui.record.classList.add('recording');
      ui.record.textContent = '■ 停止录制';
      ui.replayRecord.disabled = true;
      ui.state.textContent = '● 录制中：请在两栏操作（滚轮/触摸/键盘/折叠/栏宽/对应表/联动）';
      setDockOpen(true);
    } else {
      recorder.active = false;
      controller.recording = false;
      ui.record.classList.remove('recording');
      ui.record.textContent = '● 录制我的操作';
      ui.replayRecord.disabled = recorder.events.length === 0;
      ui.state.textContent = `录制完成：${recorder.events.length} 个原始动作，可“回放录制”`;
    }
  });

  ui.replayRecord.addEventListener('click', () => {
    const timed = [...recorder.events].sort((a, b) => a.t - b.t);
    const events = [];
    let prevT = 0;
    for (const raw of timed) {
      const norm = normalizeRecorded(raw);
      if (!norm) continue;
      const gap = clampNum(raw.t - prevT, 0, 420);
      prevT = raw.t;
      if (gap > 30) events.push({ type: 'log', text: `（间隔 ${Math.round(gap)}ms）`, settle: 0 });
      events.push({ ...norm, wait: gap });
    }
    if (!events.length) { ui.state.textContent = '录制中没有可回放的动作'; return; }
    playScenario({ id: 'recorded', name: '我的录制（可重放输入）', desc: ['来自你刚才的真实操作，经同一仲裁管线重放'], events }, true);
  });

  return controller;
}

function clampNum(v, lo, hi) { return Math.min(hi, Math.max(lo, v || 0)); }
