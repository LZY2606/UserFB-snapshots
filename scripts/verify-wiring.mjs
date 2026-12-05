// scripts/verify-wiring.mjs — 静态接线自检（不依赖浏览器）：
//  1. index.html 中存在 app.js / replay.mjs 引用的全部元素 id；
//  2. web/ 模块的相对导入文件都存在；
//  3. 回放脚本引用的 group id / block id 在两份数据 + 两个对应表版本中存在；
//  4. app.js 调用的 /api/... 路径都在 main.go 路由中注册。
// 运行：node scripts/verify-wiring.mjs
import { readFile } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { SCENARIOS } from '../web/replay.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = (rel) => readFile(path.join(root, rel), 'utf8');
let failures = 0;
const fail = (msg) => { failures += 1; console.error('WIRING FAIL:', msg); };
const ok = (msg) => console.log('WIRING OK:', msg);

const html = await read('web/index.html');
const appJs = await read('web/app.js');
const replayJs = await read('web/replay.mjs');
const mainGo = await read('main.go');

// 1) 元素 id：收集 HTML 中 id="..."，再收集 app/replay 中 $('...') / getElementById('...')。
const htmlIds = new Set([...html.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));
const referencedIds = new Set();
for (const src of [appJs, replayJs]) {
  for (const m of src.matchAll(/\$\('([a-z0-9-]+)'\)/gi)) referencedIds.add(m[1]);
  for (const m of src.matchAll(/getElementById\('([a-z0-9-]+)'\)/gi)) referencedIds.add(m[1]);
}
for (const id of referencedIds) {
  if (!htmlIds.has(id)) fail(`元素 id #${id} 被 JS 引用但 index.html 中不存在`);
}
ok(`JS 引用的 ${referencedIds.size} 个元素 id 均在 index.html 中`);

// 2) 相对导入文件存在（web/ 内模块相对 web/，test/checks.mjs 相对 test/）。
const importRe = /from\s+'(\.[^']+\.mjs)'/g;
for (const [sourceRel, source] of [['web/app.js', appJs], ['web/replay.mjs', replayJs]]) {
  for (const m of source.matchAll(importRe)) {
    const target = path.join(root, path.dirname(sourceRel), m[1]);
    if (!existsSync(target)) fail(`导入文件不存在：${sourceRel} -> ${m[1]}`);
  }
}
const checksJs = await read('test/checks.mjs');
for (const m of checksJs.matchAll(importRe)) {
  const target = path.join(root, 'test', m[1]);
  if (!existsSync(target)) fail(`导入文件不存在：test/checks.mjs -> ${m[1]}`);
}
for (const rel of ['web/engine.mjs', 'web/arbitrator.mjs', 'web/app.js', 'web/replay.mjs', 'web/styles.css']) {
  if (!existsSync(path.join(root, rel))) fail(`缺少前端文件 ${rel}`);
}
ok('前端模块与样式文件齐全，相对导入可解析');

// 3) 回放脚本引用的 id 合法。
const original = JSON.parse(await read('data/original.json'));
const rewrite = JSON.parse(await read('data/rewrite.json'));
const v1 = JSON.parse(await read('data/mapping.json'));
const v2 = JSON.parse(await read('data/mapping-alt.json'));
const blockIds = new Set([...original.blocks.map((b) => b.id), ...rewrite.blocks.map((b) => b.id)]);
const groupIds = new Set([...v1.groups.map((g) => g.id), ...v2.groups.map((g) => g.id)]);

function walkEvents(events, cb) {
  for (const ev of events || []) {
    cb(ev);
    if (ev.type === 'burst') walkEvents(ev.events, cb);
  }
}
let checked = 0;
for (const sc of SCENARIOS) {
  walkEvents(sc.events, (ev) => {
    checked += 1;
    if (ev.gid && !groupIds.has(ev.gid)) fail(`脚本 ${sc.id} 引用未知组 ${ev.gid}`);
    if (ev.gids) for (const g of ev.gids) if (!groupIds.has(g)) fail(`脚本 ${sc.id} 引用未知组 ${g}`);
    if (ev.id && (ev.type === 'goto-block' || ev.type === 'collapse')) {
      if (!blockIds.has(ev.id)) fail(`脚本 ${sc.id} 引用未知块 ${ev.id}`);
    }
    if (ev.version && !['v1', 'alt'].includes(ev.version)) fail(`脚本 ${sc.id} 引用未知表版本 ${ev.version}`);
  });
}
ok(`${SCENARIOS.length} 个脚本 / ${checked} 个事件引用的组、块、表版本均存在`);

// 4) API 路径与 Go 路由对齐：把 Go 的 "METHOD /path/{id}" 模式转成正则匹配具体调用。
const apiCalls = new Set([...appJs.matchAll(/fetch\(`?['"`](\/api\/[a-z0-9/_{}$?=&.-]+)/g)].map((m) => m[1].split('?')[0]));
const routePatterns = [...mainGo.matchAll(/HandleFunc\("(?:GET|POST)\s+([^"]+)"/g)].map((m) => m[1]);
const escapeRe = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
const routeMatches = (call) => routePatterns.some((pat) => {
  const re = new RegExp('^' + pat.split(/\{[^}]+\}/).map(escapeRe).join('[^/]+') + '$');
  return re.test(call);
});
for (const call of apiCalls) {
  if (!routeMatches(call)) fail(`前端调用 ${call} 但 main.go 路由 ${JSON.stringify(routePatterns)} 无法匹配`);
}
ok(`前端 API 调用：${[...apiCalls].join(', ')} 均匹配 Go 路由（${routePatterns.length} 条）`);

if (failures) {
  console.error(`\nWIRING_FAILED ${failures} 项`);
  process.exit(1);
}
console.log('\nWIRING_ALL_OK');
