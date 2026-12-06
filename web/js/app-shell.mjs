// web/js/app-shell.mjs
//
// 浏览器应用壳：把无 DOM 依赖的视口引擎接到真实页面上。
// 两条观测通道严格区分：
//   sim  —— ViewportModel 面板重放，标签 sim；
//   real —— window.visualViewport 实时观测，标签 real。
// resize / scroll / focusin 全部进同一个帧调度器，一帧内只按最新几何调整一次。

import {
  SOURCE, Scheduler, AnchorTracker, buildObservation, computeScrollPlan, r3,
} from './viewport-engine.mjs';
import { ViewportModel, DEVICE_PRESETS } from './viewport-model.mjs';

const $ = (sel) => document.querySelector(sel);
const device = $('#device');
const toolbar = $('#toolbar');
const scroller = $('#scroller');
const formScroll = $('#form-scroll');
const form = $('#the-form');
const actionbar = $('#actionbar');
const overlay = $('#keyboard-overlay');
const panel = $('#panel');
const logEl = $('#obs-log');
const stateEl = $('#model-state');
const barStatus = $('#bar-status');

const FIELD_KEYS = ['a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l'];

// ---- 构造内层滚动表单（足够多的字段以产生内层滚动） ----
for (const key of FIELD_KEYS) {
  const wrap = document.createElement('div');
  wrap.className = 'field';
  const label = document.createElement('label');
  label.htmlFor = 'f-' + key;
  label.textContent = `字段 ${key.toUpperCase()}（内层表单）`;
  const input = document.createElement(key === 'f' || key === 'l' ? 'textarea' : 'input');
  input.id = 'f-' + key;
  input.name = 'field-' + key;
  if (input.tagName === 'INPUT') input.type = key === 'e' ? 'email' : 'text';
  input.placeholder = '点击聚焦，观察光标矩形锚定';
  wrap.append(label, input);
  form.appendChild(wrap);
}
// 长内容填充块，保证外层确实可滚
for (const [fillerId, count] of [['#filler', 10], ['#filler2', 6]]) {
  const host = $(fillerId);
  for (let i = 1; i <= count; i++) {
    const div = document.createElement('div');
    div.className = 'filler-item';
    div.textContent = `长内容占位 ${fillerId.slice(1)} #${i}`;
    host.appendChild(div);
  }
}

const model = new ViewportModel();
const scheduler = new Scheduler();
const anchors = new AnchorTracker();
const logs = [];
let mode = SOURCE.SIM;
let toolbarCollapsed = false;
// 程序化滚动期间为 true：抑制这些 scroll 事件回灌调度器，避免复检帧与反馈环
let applying = false;

const KEYBOARD_H = 300;

function setCssVars(patch) {
  const root = document.documentElement.style;
  for (const [k, v] of Object.entries(patch)) root.setProperty(k, v);
}

function reflectModelToDom(snap) {
  setCssVars({
    '--toolbar-h': snap.toolbarHeight + 'px',
    '--bar-h': snap.barHeight + 'px',
    '--sat': snap.safe.top + 'px',
    '--sar': snap.safe.right + 'px',
    '--sab': snap.safe.bottom + 'px',
    '--sal': snap.safe.left + 'px',
    '--kb-h': snap.keyboardHeight + 'px',
  });
  overlay.hidden = snap.keyboardHeight <= 0;
  // 旋转：互换设备框宽高（桌面 framed 模式）
  if (device.dataset.frame === 'phone') {
    const preset = snap.orientation === 'portrait'
      ? DEVICE_PRESETS.phonePortrait : DEVICE_PRESETS.phoneLandscape;
    device.style.width = `min(${preset.layoutWidth}px, 100%)`;
    device.style.height = `min(${preset.layoutHeight}px, 96vh)`;
  }
}

function metrics(el) {
  return {
    scrollTop: r3(el.scrollTop),
    scrollHeight: el.scrollHeight,
    clientHeight: el.clientHeight,
  };
}

function currentObservation() {
  if (mode === SOURCE.REAL && window.visualViewport) {
    const vv = window.visualViewport;
    const appStyle = getComputedStyle($('#app'));
    const px = (name) => parseFloat(appStyle.getPropertyValue(name)) || 0;
    return buildObservation({
      source: SOURCE.REAL,
      layoutWidth: document.documentElement.clientWidth,
      layoutHeight: document.documentElement.clientHeight,
      visual: {
        offsetLeft: vv.offsetLeft, offsetTop: vv.offsetTop,
        width: vv.width, height: vv.height, scale: vv.scale,
      },
      safe: { top: px('padding-top'), right: px('padding-right'), bottom: px('padding-bottom'), left: px('padding-left') },
      toolbarHeight: toolbar.offsetHeight,
      barHeight: actionbar.offsetHeight,
    });
  }
  return model.observe();
}

function renderState() {
  const snap = model.snapshot();
  const obs = model.observe();
  stateEl.textContent = JSON.stringify({
    mode,
    orientation: snap.orientation,
    layout: snap.layout,
    visual: snap.visual,
    safe: snap.safe,
    toolbarHeight: snap.toolbarHeight,
    barHeight: snap.barHeight,
    keyboardHeight: snap.keyboardHeight,
    visible: {
      top: r3(obs.visible.top), bottom: r3(obs.visible.bottom),
      left: r3(obs.visible.left), right: r3(obs.visible.right),
      height: r3(obs.visible.height),
    },
    occludedBottom: obs.occludedBottom,
  }, null, 1);
}

function pushLog(entry) {
  logs.push(entry);
  if (logs.length > 60) logs.shift();
  const li = document.createElement('li');
  const tag = document.createElement('span');
  tag.className = 'tag ' + entry.source;
  tag.textContent = entry.source === SOURCE.SIM ? 'SIM 模拟' : 'REAL 真实';
  const pre = document.createElement('pre');
  pre.textContent = JSON.stringify(entry, null, 1);
  li.append(tag, pre);
  logEl.appendChild(li);
  logEl.scrollTop = logEl.scrollHeight;
}

function focusedControl() {
  const el = document.activeElement;
  if (!el || !/^(INPUT|TEXTAREA)$/.test(el.tagName)) return null;
  return el;
}

/**
 * 唯一的调整入口：在帧回调里读取“此刻最新”的几何重新计算，
 * 因此无论本帧合并了多少 resize/scroll/focus 事件，都不会累加旧补偿。
 */
function adjust(seq, merged) {
  const obs = currentObservation();
  const el = focusedControl();
  const run = {
    seq, source: obs.source, time: Date.now(),
    coalesced: merged,
    visible: {
      top: r3(obs.visible.top), bottom: r3(obs.visible.bottom),
      left: r3(obs.visible.left), right: r3(obs.visible.right),
    },
    visual: {
      top: r3(obs.visual.top), bottom: r3(obs.visual.bottom),
      height: r3(obs.visual.height),
    },
    occluder: { top: r3(obs.occluder.top), height: r3(obs.occluder.height) },
  };

  if (!el) {
    run.reason = 'no-focus';
    run.deltaInner = 0; run.deltaOuter = 0; run.total = 0;
    pushLog(run);
    barStatus.textContent = '无焦点控件，未调整';
    renderState();
    return;
  }

  // 光标矩形：取焦点控件在布局视口坐标下的外接矩形（textarea 取整框，保守可见）
  const rect = el.getBoundingClientRect();
  const caret = { top: rect.top, bottom: rect.bottom, left: rect.left, right: rect.right };
  run.caretBefore = { top: r3(caret.top), bottom: r3(caret.bottom), left: r3(caret.left), right: r3(caret.right) };

  const plan = computeScrollPlan({
    caret,
    inner: metrics(formScroll),
    outer: metrics(scroller),
    observation: obs,
    margin: 6,
  });

  // 只按计划位移一次：内层优先，余量才到外层。
  // applying 期间屏蔽这两个容器的 scroll 事件，防止程序化滚动回灌形成反馈环。
  applying = true;
  if (plan.deltaInner !== 0) formScroll.scrollTop += plan.deltaInner;
  if (plan.deltaOuter !== 0) scroller.scrollTop += plan.deltaOuter;
  // scroll 事件在多数浏览器异步派发，帧末再解除屏蔽
  requestAnimationFrame(() => { applying = false; });

  Object.assign(run, {
    reason: plan.reason,
    needed: plan.needed,
    capacityInner: plan.capacityInner,
    capacityOuter: plan.capacityOuter,
    deltaInner: plan.deltaInner,
    deltaOuter: plan.deltaOuter,
    total: plan.total,
    inner: plan.inner,
    outer: plan.outer,
    caretAfter: plan.caretAfter,
    satisfied: plan.satisfied,
  });
  pushLog(run);
  barStatus.textContent =
    `内层Δ=${plan.deltaInner} 外层Δ=${plan.deltaOuter}（${obs.source}）` +
    (plan.satisfied ? '' : ' 已达滚动边界');
  renderState();
}

const scheduleAdjust = () => scheduler.schedule(adjust);

// ---- 面板重放动作：改模型 + 反映到 DOM，随后统一只调度一次调整 ----
const REPLAYS = {
  'keyboard-open': () => {
    anchors.capture({
      id: 'anchor-h1',
      outerScrollTop: scroller.scrollTop,
      viewportTop: $('#anchor-h1').getBoundingClientRect().top,
    });
    model.apply({ type: 'keyboard', height: KEYBOARD_H });
  },
  'keyboard-close': () => {
    model.apply({ type: 'keyboard', height: 0 });
    // 键盘收起：尝试恢复键盘弹出前捕获的外层阅读锚点；会重遮光标则保留漂移
    const a = anchors.anchor;
    if (a) {
      const outerDelta = scroller.scrollTop - a.outerScrollTop;
      if (outerDelta !== 0) {
        const el = focusedControl();
        const rect = el?.getBoundingClientRect();
        const obs = model.observe();
        const caretAfter = rect
          ? { top: rect.top, bottom: rect.bottom, left: rect.left, right: rect.right }
          : { top: obs.visible.top, bottom: obs.visible.top, left: 0, right: 0 };
        const rp = anchors.restorePlan(outerDelta, caretAfter, obs.visible);
        if (!rp.blocked) {
          applying = true;
          scroller.scrollTop = a.outerScrollTop;
          requestAnimationFrame(() => { applying = false; });
        }
        pushLog({
          source: SOURCE.SIM,
          reason: rp.blocked ? 'anchor-drift' : 'anchor-restored',
          restore: rp.restore, drift: rp.drift, blocked: rp.blocked,
          outerScrollTop: r3(scroller.scrollTop),
        });
      }
      anchors.anchor = null;
    }
  },
  'toolbar-collapse': () => {
    toolbarCollapsed = true;
    // 浏览器地址栏收起：工具栏变矮 16px，同时布局视口增高 60px（grow），
    // 这正是“整页多滚一次”的来源；合并调度保证它与键盘/焦点事件只触发一次调整
    model.apply({ type: 'toolbar', toolbarHeight: 36, collapsed: true, grow: 60 });
  },
  'toolbar-expand': () => {
    toolbarCollapsed = false;
    model.apply({ type: 'toolbar', toolbarHeight: DEVICE_PRESETS.phonePortrait.toolbarHeight, collapsed: false, grow: -60 });
  },
  rotate: () => model.apply({
    type: 'rotate',
    safe: model.orientation === 'portrait'
      ? DEVICE_PRESETS.phoneLandscape.safe : DEVICE_PRESETS.phonePortrait.safe,
  }),
  'safe-change': () => {
    const grow = !model.base.safe.bottom || model.base.safe.bottom < 48;
    model.apply({
      type: 'safe',
      safe: grow
        ? { top: 59, right: 0, bottom: 48, left: 0 }
        : { ...DEVICE_PRESETS.phonePortrait.safe },
    });
  },
  combo: () => {
    model.replay([
      { type: 'keyboard', height: KEYBOARD_H },
      { type: 'toolbar', toolbarHeight: 36, collapsed: true, grow: 0 },
      { type: 'rotate', safe: DEVICE_PRESETS.phoneLandscape.safe },
      { type: 'safe', safe: { top: 12, right: 21, bottom: 30, left: 21 } },
    ]);
  },
  reset: () => {
    model.reset();
    anchors.anchor = null;
    formScroll.scrollTop = 0;
    scroller.scrollTop = 0;
  },
};

function runReplay(name) {
  const fn = REPLAYS[name];
  if (!fn) return;
  fn();
  reflectModelToDom(model.snapshot());
  // 组合重放内部产生多次状态变化，但调整只调度一次（中间态被合并）
  scheduleAdjust();
}

// ---- 事件接线 ----
document.addEventListener('focusin', scheduleAdjust);
window.addEventListener('resize', scheduleAdjust);
window.addEventListener('orientationchange', scheduleAdjust);
// 捕获内/外层滚动；程序化调整（applying）与日志面板自身滚动都不触发重新调整
document.addEventListener('scroll', (e) => {
  if (applying) return;
  if (e.target !== scroller && e.target !== formScroll && e.target !== document) return;
  scheduleAdjust();
}, true);
if (window.visualViewport) {
  window.visualViewport.addEventListener('resize', scheduleAdjust);
  window.visualViewport.addEventListener('scroll', scheduleAdjust);
}

document.addEventListener('click', (e) => {
  const replayBtn = e.target.closest('[data-replay]');
  if (replayBtn) return runReplay(replayBtn.dataset.replay);
  const actBtn = e.target.closest('[data-act]');
  if (!actBtn) return;
  switch (actBtn.dataset.act) {
    case 'toggle-panel': panel.hidden = !panel.hidden; break;
    case 'close-panel': panel.hidden = true; break;
    case 'toggle-toolbar':
      runReplay(toolbarCollapsed ? 'toolbar-expand' : 'toolbar-collapse');
      break;
    case 'clear-log':
      logs.length = 0; logEl.innerHTML = ''; break;
    case 'submit':
      barStatus.textContent = '已提交（演示）';
      break;
  }
});

document.querySelectorAll('input[name="obs-source"]').forEach((radio) => {
  radio.addEventListener('change', () => {
    mode = radio.value;
    device.dataset.mode = mode;
    if (mode === SOURCE.REAL) {
      // 真实模式：交还给浏览器自身的 env(safe-area-inset-*) 与 visualViewport，
      // 清除模型写死的安全区/键盘变量，避免模拟数据冒称真实结果
      ['--sat', '--sar', '--sab', '--sal', '--kb-h'].forEach((k) => {
        document.documentElement.style.removeProperty(k);
      });
      overlay.hidden = true;
      if (device.dataset.frame !== 'phone') {
        // 真机铺满；桌面 framed 演示保留外框，但观测仍取自真实 visualViewport
      }
    } else {
      reflectModelToDom(model.snapshot());
    }
    renderState();
    const probe = currentObservation();
    pushLog({
      source: mode,
      reason: 'source-switch',
      note: mode === SOURCE.REAL
        ? (window.visualViewport ? '已切换到 visualViewport 真实观测' : '此浏览器不支持 visualViewport')
        : '已切换到面板模型模拟观测',
      visible: {
        top: r3(probe.visible.top), bottom: r3(probe.visible.bottom),
        left: r3(probe.visible.left), right: r3(probe.visible.right),
      },
    });
  });
});

// ---- 初始状态 ----
// 桌面/无触摸环境用手机外框按预设逻辑像素展示；真机上铺满屏幕
if (!window.matchMedia?.('(pointer: coarse)').matches) {
  device.dataset.frame = 'phone';
}
reflectModelToDom(model.snapshot());
renderState();
pushLog({ source: SOURCE.SIM, reason: 'boot', note: '应用壳就绪，默认模拟观测；真实设备请切到 real' });

// 调试/自动化入口（真实浏览器演示脚本通过 CDP 访问）
window.__viewportApp = {
  SOURCE,
  model,
  scheduler,
  anchors,
  get logs() { return logs; },
  get mode() { return mode; },
  setMode(m) {
    const radio = document.querySelector(`input[name="obs-source"][value="${m}"]`);
    radio.checked = true; radio.dispatchEvent(new Event('change'));
  },
  replay: runReplay,
  focusField(key) {
    const el = document.getElementById('f-' + key);
    el.focus();
    return el.getBoundingClientRect().toJSON();
  },
  metrics: () => ({ inner: metrics(formScroll), outer: metrics(scroller) }),
  observation: () => currentObservation(),
  async nextFrame() {
    await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  },
};
