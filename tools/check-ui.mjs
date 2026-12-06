// tools/check-ui.mjs —— 静态核对浏览器界面接线：
// 1) app.js 中 $('...') 引用的元素 ID 必须存在于 index.html；
// 2) app.js 调用的 /api/* 路由必须在 internal/debuglab/server.go 注册。
// 不执行浏览器代码，只做契约一致性检查。
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const html = fs.readFileSync(path.join(root, 'web/index.html'), 'utf8');
const app = fs.readFileSync(path.join(root, 'web/app.js'), 'utf8');
const server = fs.readFileSync(path.join(root, 'internal/debuglab/server.go'), 'utf8');

let failures = 0;
const fail = (m) => { console.error('UI-CHECK FAIL: ' + m); failures++; };

const htmlIds = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const refIds = new Set([...app.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]));
for (const id of refIds) {
  if (!htmlIds.has(id)) fail(`app.js 引用了 index.html 中不存在的元素 #${id}`);
}
console.log(`元素 ID 核对：app.js 引用 ${refIds.size} 个，HTML 定义 ${htmlIds.size} 个`);

const calledRoutes = new Set([...app.matchAll(/api(?:Get|Post)\('([^']+)'/g)].map((m) => m[1].split('?')[0]));
// app.js 还会 fetch(file) 读取 /examples 下的静态 JSON，不属于 /api。
for (const route of calledRoutes) {
  const pathOnly = route.replace(/^\/api/, '/api');
  if (!server.includes(`"${pathOnly}`) && !server.includes(`HandleFunc("${pathOnly}`) &&
      !server.includes(`"GET ${pathOnly}"`) && !server.includes(`"POST ${pathOnly}"`)) {
    // 路由可能带方法前缀注册，做宽松包含判断
    if (!server.includes(pathOnly)) fail(`app.js 调用的路由 ${route} 在 server.go 中找不到`);
  }
}
console.log('API 路由核对：' + [...calledRoutes].join(', '));

// 内置动作日志必须是合法 JSON 且含 load 动作。
for (const f of fs.readdirSync(path.join(root, 'web/examples')).filter((x) => x.endsWith('.actions.json'))) {
  const log = JSON.parse(fs.readFileSync(path.join(root, 'web/examples', f), 'utf8'));
  if (!Array.isArray(log.actions) || log.actions[0]?.type !== 'load') {
    fail(`${f} 必须以 load 动作开头`);
  }
  console.log(`动作日志 ${f}: ${log.actions.length} 条动作`);
}

if (failures) {
  console.error(`UI_CHECK_FAILED count=${failures}`);
  process.exit(1);
}
console.log('UI_CHECK_OK');
