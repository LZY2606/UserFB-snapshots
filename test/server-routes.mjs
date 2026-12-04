// 不绑定端口的路由级验证：用假 req/res 驱动真实的 handleRequest。
// 独立于 test/checks.mjs（后者名称必须严格为 normal/counterexample/recovery 三组）。
import assert from 'node:assert/strict';
import { handleRequest } from '../server.mjs';

function call(url, method = 'GET') {
  return new Promise((resolve) => {
    const chunks = [];
    const res = {
      statusCode: 200,
      headers: {},
      writeHead(code, headers) {
        this.statusCode = code;
        Object.assign(this.headers, headers || {});
      },
      write(d) { chunks.push(Buffer.from(d)); },
      end(d) {
        if (d) chunks.push(Buffer.from(d));
        resolve({ status: this.statusCode, headers: this.headers, body: Buffer.concat(chunks) });
      },
    };
    handleRequest({ url, method }, res);
  });
}

const cases = [
  { url: '/', expect: 200, contains: '<!doctype html>' },
  { url: '/page.js', expect: 200, ctype: 'text/javascript' },
  { url: '/shared-worker.js', expect: 200, ctype: 'text/javascript' },
  { url: '/src/lifecycle.mjs', expect: 200, ctype: 'text/javascript' },
  { url: '/src/page-controller.mjs', expect: 200, ctype: 'text/javascript' },
  { url: '/data/chapters.json', expect: 200, ctype: 'application/json' },
  { url: '/health', expect: 200, contains: '"offline":true' },
  { url: '/../package.json', expect: 403 }, // 跳出 public 允许目录 -> 拒绝
  { url: '/missing.txt', expect: 404 },
];

for (const tc of cases) {
  const r = await call(tc.url);
  assert.equal(r.status, tc.expect, `${tc.url} 状态码`);
  if (tc.ctype) assert.ok((r.headers['content-type'] || '').startsWith(tc.ctype), `${tc.url} MIME`);
  if (tc.contains) assert.ok(r.body.toString('utf8').includes(tc.contains), `${tc.url} 内容`);
}
const json = JSON.parse((await call('/data/chapters.json')).body.toString('utf8'));
assert.equal(json.schema, 1);
assert.ok(json.chapters.length >= 3, '随包短文本章节齐全');
console.log('SERVER_ROUTES_OK cases=' + cases.length);
