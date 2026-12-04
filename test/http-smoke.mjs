// HTTP 层进程内冒烟测试：不绑定端口，用模拟 req/res 驱动 createRequestHandler，
// 覆盖静态页面与全部 JSON 路由（含升级、取消、迁移失败、迟到定时器）。
import assert from 'node:assert/strict';
import {Readable} from 'node:stream';
import {ExtensionHost} from '../server/host.mjs';
import {createRequestHandler} from '../server/http-app.mjs';

function mockReq(method, url, body) {
  const stream = body === undefined
    ? Readable.from([])
    : Readable.from([Buffer.from(JSON.stringify(body))]);
  return Object.assign(stream, {method, url, headers: {host: 'localhost'}});
}

function mockRes() {
  return {
    status: null,
    headers: null,
    chunks: [],
    writeHead(status, headers) { this.status = status; this.headers = headers; },
    end(chunk) { if (chunk) this.chunks.push(Buffer.from(chunk)); this.ended = true; },
    json() { return JSON.parse(Buffer.concat(this.chunks).toString('utf8')); }
  };
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const host = new ExtensionHost();
await host.start('v1');
const handler = createRequestHandler(host);

async function call(method, url, body) {
  const req = mockReq(method, url, body);
  const res = mockRes();
  await handler(req, res);
  assert.ok(res.ended, `${url} 必须结束响应`);
  return res;
}

// 静态页面
const page = await call('GET', '/');
assert.equal(page.status, 200);
assert.match(page.headers['content-type'], /text\/html/);
const js = await call('GET', '/app.js');
assert.equal(js.status, 200);
assert.match(js.headers['content-type'], /javascript/);

// 状态
let res = await call('GET', '/api/state');
assert.equal(res.json().state.activeGeneration, 1);

// 同步调用
res = await call('POST', '/api/invoke', {value: 21});
assert.equal(res.json().output, 22);
assert.equal(res.json().generation, 1);

// 非整数被拒
res = await call('POST', '/api/invoke', {value: 1.5});
assert.equal(res.status, 400);
assert.equal(res.json().ok, false);

// 活动调用 + 手动释放
res = await call('POST', '/api/invoke-async', {value: 7, holdMs: 20000});
const {callId} = res.json();
assert.ok(callId);
await sleep(20);
res = await call('GET', '/api/state');
assert.equal(res.json().state.activeCalls.length, 1);
res = await call('POST', '/api/release', {callId});
assert.equal(res.json().ok, true);
await sleep(20);
res = await call('GET', '/api/state');
assert.equal(res.json().state.activeCalls.length, 0);

// 迁移失败回滚
res = await call('POST', '/api/upgrade', {target: 'v2', failMigration: true});
let body = res.json();
assert.equal(body.ok, false);
assert.equal(body.reason, 'migration-failed');
assert.equal(body.activeGeneration, 1);

// 成功升级 + 命令/事件/迟到定时器
res = await call('POST', '/api/upgrade', {target: 'v2'});
assert.equal(res.json().ok, true);
res = await call('POST', '/api/command', {name: 'extension.ping'});
assert.deepEqual(res.json().result, {pong: '2.0.0'});
res = await call('POST', '/api/event', {eventName: 'document:saved'});
assert.equal(res.json().delivered, 1);
res = await call('POST', '/api/late-timer', {});
assert.equal(res.json().verdict, 'ignored-stale');

// 等待中取消升级
res = await call('POST', '/api/invoke-async', {value: 1, holdMs: 20000});
const blockedId = res.json().callId;
const upPromise = call('POST', '/api/upgrade', {target: 'v3', timeoutMs: 8000});
await sleep(30);
res = await call('POST', '/api/cancel-upgrade', {});
assert.equal(res.json().ok, true);
body = (await upPromise).json();
assert.equal(body.ok, false);
assert.equal(body.reason, 'cancelled');
assert.equal(body.activeGeneration, 2);
// 取消后旧调用仍存活，这里手动释放它再收尾。
res = await call('POST', '/api/release', {callId: blockedId});
assert.equal(res.json().ok, true);
await sleep(20);

// 404
res = await call('GET', '/nope');
assert.equal(res.status, 404);

await host.close();
console.log('HTTP_SMOKE_OK routes covered');
