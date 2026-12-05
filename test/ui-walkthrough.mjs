// 浏览器面板的无头行走测试（不需要监听端口，也不需要真实浏览器进程）。
//
// 用 Node 的 PassThrough 直接驱动 server 的请求处理函数；再用一个轻量
// DOM 存根运行 public/app.js，验证"界面点击 → 宿主状态"这条链路。
// 真实浏览器的鼠标操作步骤见 README。

import {PassThrough} from 'node:stream';
import fs from 'node:fs';
import {createHandler} from '../src/host/server.mjs';
import {InspectionHost} from '../src/host/session.mjs';

/* ── 不监听端口的 HTTP 驱动 ── */

function inProcessFetch(handler) {
  return function request(method, urlPath, body = null) {
    return new Promise((resolve, reject) => {
      const payload = body === null ? '' : JSON.stringify(body);
      const req = new PassThrough();
      req.method = method;
      req.url = urlPath;
      req.headers = {'content-type': 'application/json'};
      const chunks = [];
      let statusCode = 200;
      const headers = {};
      const res = {
        writeHead(code, responseHeaders = {}) {
          statusCode = code;
          Object.assign(headers, responseHeaders);
        },
        setHeader(name, value) { headers[String(name).toLowerCase()] = value; },
        end(chunk) {
          if (chunk) chunks.push(Buffer.from(chunk));
          const text = Buffer.concat(chunks).toString('utf8');
          const contentType = headers['content-type'] || '';
          let json = null;
          if (contentType.includes('application/json')) {
            try { json = JSON.parse(text); } catch (error) { reject(error); return; }
          }
          resolve({
            status: statusCode,
            headers: {get: (name) => headers[String(name).toLowerCase()] || headers[name] || null},
            text: async () => text,
            json: async () => json,
          });
        },
        destroy(error) { reject(error || new Error('request destroyed')); },
      };
      try {
        handler(req, res);
      } catch (error) {
        reject(error);
        return;
      }
      req.end(payload);
    });
  };
}

/* ── 最小 DOM 存根 ── */

class ClassList {
  constructor() { this.values = new Set(); }
  add(...names) { for (const name of names) this.values.add(name); }
  remove(...names) { for (const name of names) this.values.delete(name); }
  toggle(name, force) {
    const on = force === undefined ? !this.values.has(name) : Boolean(force);
    if (on) this.values.add(name); else this.values.delete(name);
    return on;
  }
  contains(name) { return this.values.has(name); }
  toString() { return [...this.values].join(' '); }
}

class ElementStub {
  constructor(tag) {
    this.tagName = String(tag).toUpperCase();
    this.children = [];
    this.parentNode = null;
    this.listeners = new Map();
    this.dataset = {};
    this.attributes = {};
    this._className = '';
    this.classList = new ClassList();
    this._text = '';
    this.disabled = false;
    this.checked = false;
    this.value = '';
    this.type = '';
    this.title = '';
    this.scrollTop = 0;
    this.scrollHeight = 0;
  }
  set className(value) {
    this._className = String(value ?? '');
    this.classList.values = new Set(this._className.split(/\s+/).filter(Boolean));
  }
  get className() { return this._className; }
  set textContent(value) {
    this._text = String(value ?? '');
    if (value === '') this.children = [];
  }
  get textContent() {
    if (this.children.length) return this.children.map((child) => child.textContent).join('');
    return this._text;
  }
  appendChild(node) {
    node.parentNode = this;
    this.children.push(node);
    return node;
  }
  remove() {
    if (!this.parentNode) return;
    const index = this.parentNode.children.indexOf(this);
    if (index >= 0) this.parentNode.children.splice(index, 1);
    this.parentNode = null;
  }
  addEventListener(type, handler) {
    if (!this.listeners.has(type)) this.listeners.set(type, []);
    this.listeners.get(type).push(handler);
  }
  dispatch(type, init = {}) {
    for (const handler of this.listeners.get(type) || []) handler({type, target: this, ...init});
  }
  setAttribute(name, value) { this.attributes[name] = String(value); }
  getAttribute(name) { return this.attributes[name] ?? null; }
  querySelectorAll(selector) {
    const out = [];
    const walk = (node) => {
      for (const child of node.children) {
        if (matches(child, selector)) out.push(child);
        walk(child);
      }
    };
    walk(this);
    return out;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
  get childElementCount() { return this.children.length; }
  get isConnected() { return Boolean(this.parentNode); }
}

function matches(node, selector) {
  const compound = selector.match(/^\.([A-Za-z0-9_-]+)\.([A-Za-z0-9_-]+)$/);
  if (compound) return node.classList.contains(compound[1]) && node.classList.contains(compound[2]);
  const descendant = selector.match(/^\.([A-Za-z0-9_-]+)\s+([A-Za-z0-9_-]+)$/);
  if (descendant) {
    return node.tagName === descendant[2].toUpperCase() && hasAncestorWithClass(node, descendant[1]);
  }
  if (selector.startsWith('.')) return node.classList.contains(selector.slice(1));
  if (selector.startsWith('#')) return node.attributes.id === selector.slice(1);
  return node.tagName === selector.toUpperCase();
}

function hasAncestorWithClass(node, className) {
  let current = node.parentNode;
  while (current) {
    if (current.classList && current.classList.contains(className)) return true;
    current = current.parentNode;
  }
  return false;
}

class DocumentStub {
  constructor() {
    this.body = new ElementStub('body');
    this.byId = new Map();
  }
  createElement(tag) { return new ElementStub(tag); }
  createTextNode(text) {
    const node = new ElementStub('text');
    node.textContent = text;
    return node;
  }
  getElementById(id) { return this.byId.get(id) || null; }
  querySelector(selector) { return this.body.querySelector(selector); }
  querySelectorAll(selector) { return this.body.querySelectorAll(selector); }
  register(id) {
    const node = new ElementStub('button');
    node.attributes.id = id;
    this.byId.set(id, node);
    this.body.appendChild(node);
    return node;
  }
}

/* ── 断言 ── */

const failures = [];
let count = 0;
function ok(condition, message) {
  count += 1;
  if (!condition) failures.push(message);
}
function equal(actual, expected, message) {
  count += 1;
  if (!deepEqual(actual, expected)) failures.push(`${message}：实际 ${JSON.stringify(actual)}，期望 ${JSON.stringify(expected)}`);
}
function deepEqual(a, b) {
  if (Object.is(a, b)) return true;
  if (typeof a !== typeof b || a === null || b === null) return false;
  if (typeof a === 'object') {
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    return ka.every((key) => deepEqual(a[key], b[key]));
  }
  return false;
}

const wait = () => new Promise((resolve) => setTimeout(resolve, 200));

/* ── 主流程 ── */

async function main() {
  // 协议层用独立宿主；DOM 行走使用全新宿主与全新计数，避免互相干扰。
  const protocolHost = new InspectionHost();
  const httpFetch = inProcessFetch(createHandler({host: protocolHost}));

  const api = async (method, params = {}) => {
    const response = await httpFetch('POST', '/api', {method, params});
    return response.json();
  };

  // 1. 静态页面可达（通过真实处理函数，不监听端口）
  for (const urlPath of ['/', '/app.js', '/style.css']) {
    const response = await httpFetch('GET', urlPath);
    equal(response.status, 200, `静态资源 ${urlPath} 可访问`);
    ok((response.headers.get('content-type') || '').length > 0, `${urlPath} 有 content-type`);
  }
  const html = await (await httpFetch('GET', '/')).text();
  ok(html.includes('opt-inherited'), '页面含继承开关');
  ok(html.includes('btn-new-generation'), '页面含新代次按钮');
  ok(html.includes('replies'), '页面含求值回复面板');
  ok(html.includes('metric-total'), '页面含调用计数面板');
  ok(html.includes('<script type="module" src="./app.js">'), '页面加载原生 ES module');

  // 2. 协议层的正常路径
  const paused = await api('pause');
  equal(paused.ok, true, 'HTTP 暂停成功');
  const counterHandle = paused.roots.find((r) => r.id === 'getter-with-counter').handle;
  const expanded = await api('expand', {handle: counterHandle, includeInherited: false, pauseId: paused.pauseId});
  equal(expanded.ok, true, 'HTTP 展开成功');
  const counted = expanded.own.find((x) => x.key === 'counted');
  equal(counted.descriptor.state, 'unevaluated', 'HTTP 展开后访问器尚未求值');
  const metrics0 = await api('metrics');
  equal(metrics0.total, 0, 'HTTP 展开不增加 getter 计数');

  const evaluated = await api('evaluate', {handle: counterHandle, key: 'counted', pauseId: paused.pauseId});
  equal(evaluated.getterCallsDelta, 1, 'HTTP 求值恰好一次');
  equal(evaluated.queued, true, '回复进入待释放队列');
  const pending = await api('pending', {pauseId: paused.pauseId});
  equal(pending.replies.length, 1, '待处理回复可见');
  const released = await api('release', {replyId: evaluated.replyId, pauseId: paused.pauseId});
  equal(released.ok, true, 'HTTP 手动释放成功');

  // 3. 恢复 → 新暂停 → 旧回复携带同号句柄
  await api('resume');
  const stale = await api('expand', {handle: counterHandle, pauseId: paused.pauseId});
  equal(stale.ok, false, '恢复后旧句柄被拒绝');
  equal(stale.reason, 'stale-pause', '拒绝原因为旧代次');
  const paused2 = await api('pause');
  const newHandle = paused2.roots.find((r) => r.id === 'getter-with-counter').handle;
  equal(newHandle, counterHandle, '新代次恰好复用同号句柄号');
  const applyOld = await api('apply', {replyId: evaluated.replyId, pauseId: paused.pauseId});
  equal(applyOld.ok, false, '旧回复不能在新树应用');
  equal(applyOld.discarded, true, '旧回复被丢弃');
  const applyOldUnderNew = await api('apply', {replyId: evaluated.replyId, pauseId: paused2.pauseId});
  equal(applyOldUnderNew.ok, false, '旧回复冒充新代次也被拒绝');

  // 4. 副作用 / 抛错经 HTTP 展示
  const effectsHandle = paused2.roots.find((r) => r.id === 'throwing-and-side-effects').handle;
  const mutator = await api('evaluate', {handle: effectsHandle, key: 'mutator', pauseId: paused2.pauseId});
  equal(mutator.state, 'value', '副作用 getter 返回结果');
  ok(mutator.refresh.length >= 1, '副作用回复列出刷新节点');
  equal(mutator.getterCallsDelta, 1, '副作用 getter 调用仅一次');
  const thrower = await api('evaluate', {handle: effectsHandle, key: 'thrower', pauseId: paused2.pauseId});
  equal(thrower.state, 'error', '抛错 getter 经 HTTP 仍是 error');
  equal(thrower.error.name, 'TypeError', '错误名经 HTTP 保留');
  equal(thrower.value, null, '错误不是空字符串值');

  // 5. 非法请求与路径穿越被拒
  const bad = await api('drop-table', {});
  equal(bad.error, 'unknown-method', '未知方法被拒绝');
  const traversal = await httpFetch('GET', '/../../package.json');
  equal(traversal.status, 404, '路径穿越被拒绝');
  const unknownStatic = await httpFetch('GET', '/src/host/session.mjs');
  equal(unknownStatic.status, 404, '源码文件不暴露给浏览器');

  // 6. 用 DOM 存根运行未改写的 public/app.js（独立宿主，计数从 0 开始）
  const appSource = fs.readFileSync('public/app.js', 'utf8');
  const appHost = new InspectionHost();
  const appFetch = inProcessFetch(createHandler({host: appHost}));
  const dom = await runAppAgainst(appFetch, appSource);
  equal(dom.rootChips, 5, '界面渲染 5 个根节点');
  equal(dom.totalAfterExpand, 0, '界面点击展开后计数仍为 0');
  equal(dom.throwerDelta, 1, '界面点击抛错 getter 求值，计数只 +1');
  equal(dom.mutatorDelta, 1, '界面点击副作用 getter 求值，计数只 +1');
  equal(dom.countedDelta, 1, '界面点击计数器 getter 求值，计数只 +1');
  equal(dom.callsAfterRelease, dom.callsAfterEval, '界面手动释放不改变计数');
  equal(dom.repliesAfterRelease, 0, '释放后回复面板清空');
  ok(dom.hasReleaseButton, '回复面板提供手动释放按钮');
  ok(dom.treeHasBackRef, '界面树中循环边显示回链');
  ok(dom.treeShowsUnevaluated, '访问器在界面显示“尚未求值”');
  ok(dom.treeShowsInheritedShadow, '界面把继承同名项显示为“继承·被遮蔽”');
  ok(dom.replyShowsRefresh, '副作用求值回复在界面列出需要刷新的节点');
  ok(dom.replyShowsError, '抛错求值回复在界面显示错误而不是空字符串');

  if (failures.length) {
    console.error(`UI_WALKTHROUGH_FAILED ${failures.length}/${count}`);
    for (const failure of failures) console.error(' - ' + failure);
    process.exitCode = 1;
    return;
  }
  console.log(`UI_WALKTHROUGH_OK assertions=${count}`);
}

async function runAppAgainst(httpFetch, appSource) {
  const result = {
    rootChips: 0, totalAfterExpand: null, callsAfterEval: null, repliesAfterEval: null,
    hasReleaseButton: false, callsAfterRelease: null, treeHasBackRef: false,
    repliesAfterRelease: null, treeShowsUnevaluated: false, treeShowsInheritedShadow: false,
    replyShowsRefresh: false, replyShowsError: false,
    throwerDelta: null, mutatorDelta: null, countedDelta: null,
  };
  const document = new DocumentStub();
  for (const id of ['pause-badge', 'generation', 'btn-pause', 'btn-resume', 'btn-new-generation', 'opt-inherited',
    'roots', 'tree', 'replies', 'btn-refresh-replies', 'metrics', 'metric-total', 'metric-baseline',
    'btn-baseline', 'log', 'btn-clear-log']) {
    document.register(id);
  }
  const optInherited = document.getElementById('opt-inherited');
  optInherited.type = 'checkbox';
  optInherited.checked = false;

  const metricsRequest = () => httpFetch('POST', '/api', {method: 'metrics', params: {}}).then((r) => r.json());

  const originalFetch = globalThis.fetch;
  const documentDescriptor = Object.getOwnPropertyDescriptor(globalThis, 'document');
  globalThis.fetch = (url, init) => {
    const parsed = String(url).startsWith('/') ? String(url) : new URL(String(url), 'http://127.0.0.1/').pathname;
    const body = init && init.body ? JSON.parse(init.body) : null;
    return httpFetch(init?.method || 'GET', parsed, body);
  };
  globalThis.document = document;
  try {
    new Function(appSource)();
    result.ran = true;
    await wait();

    document.getElementById('btn-pause').dispatch('click');
    await wait();
    const rootsBox = document.getElementById('roots');
    result.rootChips = rootsBox.children.length;

    // 循环引用对象：展开后应显示回链
    rootsBox.children[1].dispatch('click');
    await wait();
    result.treeHasBackRef = document.getElementById('tree').textContent.includes('回链');
    result.totalAfterExpand = (await metricsRequest()).total;

    // 继承对象：勾选“同时读取继承属性”，再展开
    optInherited.checked = true;
    optInherited.dispatch('change');
    rootsBox.children[2].dispatch('click');
    await wait();
    const treeText = document.getElementById('tree').textContent;
    result.treeShowsInheritedShadow = treeText.includes('继承·被遮蔽');

    // 抛错对象：只点 thrower 的求值按钮
    rootsBox.children[3].dispatch('click');
    await wait();
    const baseTotal = (await metricsRequest()).total;
    const throwerButtons = document.querySelectorAll('.action.eval')
      .filter((button) => button.dataset.evalKey === 'thrower');
    ok(throwerButtons.length === 1, '抛错对象有一个 thrower 求值按钮');
    for (const button of throwerButtons) button.dispatch('click');
    await wait(300);
    result.throwerDelta = (await metricsRequest()).total - baseTotal;
    const repliesText = document.getElementById('replies').textContent;
    result.replyShowsError = repliesText.includes('错误 TypeError');

    // 副作用对象：只点 mutator，检查需要刷新节点
    const beforeMutator = (await metricsRequest()).total;
    const mutatorButtons = document.querySelectorAll('.action.eval')
      .filter((button) => button.dataset.evalKey === 'mutator');
    for (const button of mutatorButtons) button.dispatch('click');
    await wait(300);
    result.mutatorDelta = (await metricsRequest()).total - beforeMutator;
    result.replyShowsRefresh = document.getElementById('replies').textContent.includes('需要刷新');

    // 计数器对象：只点 counted 的求值并手动释放
    optInherited.checked = false;
    optInherited.dispatch('change');
    rootsBox.children[0].dispatch('click');
    await wait();
    result.treeShowsUnevaluated = document.getElementById('tree').textContent.includes('尚未求值');
    const counterButtons = document.querySelectorAll('.action.eval')
      .filter((button) => button.dataset.evalKey === 'counted');
    ok(counterButtons.length === 1, '计数器对象有一个 counted 求值按钮');
    const beforeCounted = (await metricsRequest()).total;
    for (const button of counterButtons) button.dispatch('click');
    await wait(300);
    result.countedDelta = (await metricsRequest()).total - beforeCounted;
    result.callsAfterEval = (await metricsRequest()).total;
    result.repliesAfterEval = document.getElementById('replies').children.length;
    result.hasReleaseButton = document.getElementById('replies').textContent.includes('手动释放');
    const releaseButtons = document.querySelectorAll('.reply-actions button')
      .filter((node) => node.textContent === '手动释放（丢弃）');
    ok(releaseButtons.length >= 1, '找到手动释放按钮');
    for (const button of releaseButtons) button.dispatch('click');
    await wait(300);
    result.callsAfterRelease = (await metricsRequest()).total;
    // 面板在无待处理回复时会保留一条“空状态”提示，据此判断是否清空。
    const emptyState = document.getElementById('replies').children[0];
    result.repliesAfterRelease = emptyState && emptyState.classList.contains('reply-empty') ? 0 : document.getElementById('replies').children.length;
  } finally {
    globalThis.fetch = originalFetch;
    if (documentDescriptor) Object.defineProperty(globalThis, 'document', documentDescriptor);
    else delete globalThis.document;
  }
  return result;
}

main().catch((error) => {
  console.error('UI_WALKTHROUGH_FAILED', error);
  process.exitCode = 1;
});
