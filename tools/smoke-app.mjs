// tools/smoke-app.mjs —— 无浏览器环境下的 app.js 加载/渲染冒烟：
// 用 Go 核心 CLI 回放内置递归脚本的首条快照（真实 SnapshotDTO），
// 在 vm 中以桩 DOM 执行 web/app.js 的 init()，确保所有渲染路径不抛异常。
// 这不是浏览器测试的替代品；真实浏览器操作步骤见 README。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

const binCandidates = [
  process.env.DEBUGLAB_BIN,
  path.join(root, '..', 'cache', 'debuglab'),
  path.join(os.tmpdir(), 'debuglab-check-cache', 'debuglab'),
].filter(Boolean);
const bin = binCandidates.find((p) => fs.existsSync(p));
if (!bin) {
  console.log('SMOKE_SKIP: 找不到 Go 二进制，跳过 app.js 冒烟');
  process.exit(0);
}
const log = JSON.parse(fs.readFileSync(path.join(root, 'web/examples/recursion-replace.actions.json'), 'utf8'));
const replay = spawnSync(bin, ['replay'], { input: JSON.stringify(log), encoding: 'utf8', timeout: 60000 });
if (replay.status !== 0) throw new Error(replay.stderr);
const report = JSON.parse(replay.stdout);
const initialSnapshot = report.trace[0].snapshot;

// 通用桩元素：任何属性读取都返回可用的函数/对象，赋值均可记录。
function fakeElement() {
  const el = {
    classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
    style: {},
    dataset: {},
    files: [],
    selectedOptions: [],
    children: [],
    textContent: '',
    innerHTML: '',
    value: '',
    className: '',
    disabled: false,
    selectionStart: 0,
    selectionEnd: 0,
    addEventListener() {},
    removeEventListener() {},
    appendChild() {},
    remove() {},
    click() {},
    scrollIntoView() {},
    setAttribute() {},
    closest() { return null; },
    querySelector() { return fakeElement(); },
    querySelectorAll() { return []; },
  };
  return new Proxy(el, {
    get(t, prop) {
      if (prop in t) return t[prop];
      if (typeof prop === 'symbol') return undefined;
      return () => fakeElement();
    },
    set(t, prop, value) { t[prop] = value; return true; },
  });
}

const ids = new Set([...fs.readFileSync(path.join(root, 'web/index.html'), 'utf8').matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const documentStub = {
  getElementById(id) {
    if (!ids.has(id)) throw new Error('app.js 访问了不存在的元素 #' + id);
    return fakeElement();
  },
  querySelectorAll() { return []; },
  createElement() { return fakeElement(); },
  addEventListener(type, fn) { if (type === 'DOMContentLoaded') documentStub._ready = fn; },
  body: fakeElement(),
};

const fetchStub = async (url) => {
  if (String(url).includes('/api/state')) return { ok: true, json: async () => ({ snapshot: initialSnapshot }) };
  if (String(url).includes('/api/examples')) return { ok: true, json: async () => ([]) };
  return { ok: false, status: 404, json: async () => ({ error: 'unexpected ' + url }) };
};

const sandbox = {
  document: documentStub,
  window: { addEventListener() {} },
  fetch: fetchStub,
  console,
  setTimeout, clearTimeout,
  URL: { createObjectURL: () => 'blob:stub', revokeObjectURL() {} },
  Blob: class { constructor() {} },
  FileReader: class {},
  Date,
};
sandbox.globalThis = sandbox;
vm.createContext(sandbox);
const appCode = fs.readFileSync(path.join(root, 'web/app.js'), 'utf8');
vm.runInContext(appCode, sandbox, { filename: 'app.js' });

await documentStub._ready();
// 等待 init 内的 await 链（apiGet 等）跑完。
await new Promise((r) => setTimeout(r, 200));

console.log('SMOKE_OK: app.js 经真实快照完成 init 与渲染路径，未抛出异常');
