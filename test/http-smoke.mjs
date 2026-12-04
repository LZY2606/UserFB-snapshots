// HTTP 层冒烟测试：不绑定端口（沙箱禁止 listen），用 mock req/res 驱动 src/server.mjs 的完整请求处理。
// 覆盖：静态资源、事件接入、两阶段已读/清除、回复丢失后的同请求重试、动作幂等、时钟、按住释放、撤销。
import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import { createApp, store } from '../src/server.mjs';

const app = createApp();

class MockReq extends EventEmitter {
  constructor({ method = 'GET', url = '/', headers = {}, body }) {
    super();
    this.method = method;
    this.url = url;
    this.headers = headers;
    this._body = body === undefined ? '' : JSON.stringify(body);
    this.destroyed = false;
  }
  destroy() {
    this.destroyed = true;
    this.emit('close');
  }
  pump() {
    if (this._body) queueMicrotask(() => this.emit('data', this._body));
    queueMicrotask(() => this.emit('end'));
  }
}

class MockRes extends EventEmitter {
  constructor() {
    super();
    this.statusCode = 200;
    this.headers = {};
    this.chunks = [];
    this.ended = false;
  }
  writeHead(status, headers = {}) {
    this.statusCode = status;
    Object.assign(this.headers, headers);
  }
  write(chunk) {
    this.chunks.push(Buffer.from(chunk));
  }
  end(chunk) {
    if (chunk) this.chunks.push(Buffer.from(chunk));
    this.ended = true;
    this.emit('close');
  }
  get json() {
    return JSON.parse(Buffer.concat(this.chunks).toString('utf8'));
  }
  get text() {
    return Buffer.concat(this.chunks).toString('utf8');
  }
}

class DropReplyError extends Error {
  constructor() {
    super('simulated lost reply: server destroyed the request');
    this.code = 'DROP_REPLY';
  }
}

function call({ method, url, headers, body }) {
  return new Promise((resolve, reject) => {
    const req = new MockReq({ method, url, headers, body });
    const res = new MockRes();
    req.on('close', () => {
      if (req.destroyed) return reject(new DropReplyError());
    });
    res.on('close', () => {
      if (req.destroyed) return; // 已由 req close 分支处理
      resolve(res);
    });
    app.emit('request', req, res);
    req.pump();
  });
}

async function main() {
  // 静态资源
  const index = await call({ method: 'GET', url: '/' });
  assert.equal(index.statusCode, 200);
  assert.match(index.headers['content-type'], /text\/html/);
  assert.match(index.text, /通知中心/);
  const js = await call({ method: 'GET', url: '/app.js' });
  assert.equal(js.statusCode, 200);
  assert.match(js.headers['content-type'], /javascript/);

  // 重置，保证独立可重复运行
  await call({ method: 'POST', url: '/api/reset', body: {} });

  // 事件接入（含按住队列）
  const ingest = await call({
    method: 'POST', url: '/api/events',
    body: [
      { id: 'h-e1', docId: 'doc-A', reason: 'mention', ttl: 60000 },
      { id: 'h-e2', docId: 'doc-A', reason: 'mention', ttl: 60000 },
      { id: 'h-held', docId: 'doc-A', reason: 'mention', hold: true },
      { id: 'h-act', docId: 'doc-A', reason: 'share', kind: 'action', actionId: 'grant', actionLabel: '允许', version: 2, ttl: 30000 },
    ],
  });
  assert.equal(ingest.json.results.length, 4);

  let state = (await call({ method: 'GET', url: '/api/state' })).json;
  const mention = state.groups.find((g) => g.reason === 'mention');
  assert.equal(mention.count, 2, '同文档同原因在一个聚合内');
  assert.deepEqual(mention.members.map((m) => m.id), ['h-e1', 'h-e2'], '原始身份保留');
  assert.equal(state.heldCount, 1, '按住事件计数为 1');

  // 清除 begin 后、complete 前新到事件：新事件不能被连带清除
  const begin = (await call({ method: 'POST', url: '/api/ops/begin', body: { type: 'clear', memberIds: ['h-e1', 'h-e2'] } })).json;
  assert.deepEqual(begin.memberIds, ['h-e1', 'h-e2']);
  await call({ method: 'POST', url: '/api/events', body: [{ id: 'h-e3', docId: 'doc-A', reason: 'mention', ttl: 60000 }] });

  // 回复丢失：服务端已执行但连接被掐断
  await assert.rejects(
    call({ method: 'POST', url: '/api/ops/complete', headers: { 'x-simulate-drop-reply': '1' }, body: { token: begin.token } }),
    (err) => err.code === 'DROP_REPLY',
  );
  state = (await call({ method: 'GET', url: '/api/state' })).json;
  assert.equal(state.counters.cleared, 2, '回复丢失但服务端已完成清除');

  // 同一请求重试：返回原回执，不重复执行
  const retry = (await call({ method: 'POST', url: '/api/ops/complete', body: { token: begin.token } })).json;
  assert.deepEqual(retry.affected, ['h-e1', 'h-e2'], '重试返回原回执');
  state = (await call({ method: 'GET', url: '/api/state' })).json;
  assert.equal(state.counters.cleared, 2, '重试未重复执行');
  const e3 = state.groups.flatMap((g) => g.members).find((m) => m.id === 'h-e3');
  assert.ok(e3 && !e3.cleared && !e3.read, '等待期新到的 h-e3 仍可见未读');

  // 撤销清除
  const undo = (await call({ method: 'POST', url: '/api/undo', body: {} })).json;
  assert.deepEqual(undo.restored, ['h-e1', 'h-e2']);

  // 动作：版本校验 + 回复丢失 + 同 requestId 幂等重试
  const badVersion = (await call({
    method: 'POST', url: '/api/action',
    body: { eventId: 'h-act', requestId: 'req-h-1', expectedVersion: 1 },
  })).json;
  assert.equal(badVersion.code, 'VERSION_MISMATCH');

  await assert.rejects(
    call({
      method: 'POST', url: '/api/action', headers: { 'x-simulate-drop-reply': '1' },
      body: { eventId: 'h-act', requestId: 'req-h-2', expectedVersion: 2 },
    }),
    (err) => err.code === 'DROP_REPLY',
  );
  const actionRetry = (await call({
    method: 'POST', url: '/api/action',
    body: { eventId: 'h-act', requestId: 'req-h-2', expectedVersion: 2 },
  })).json;
  assert.equal(actionRetry.duplicate, true, '动作重试命中幂等');
  assert.equal(actionRetry.receiptNo, 1, '返回原回执编号');
  state = (await call({ method: 'GET', url: '/api/state' })).json;
  assert.equal(state.counters.actionsExecuted, 1, '动作只执行一次');
  assert.equal(state.counters.blockedVersion, 1, '版本拦截计数为 1');

  // 再投递一条尚未执行的短 TTL 动作事件，推进时钟使其过期：保留说明、拒绝执行
  await call({
    method: 'POST', url: '/api/events',
    body: [{ id: 'h-act2', docId: 'doc-A', reason: 'share', kind: 'action', actionId: 'grant', actionLabel: '允许', version: 1, ttl: 10000 }],
  });
  await call({ method: 'POST', url: '/api/clock/advance', body: { ms: 31000 } });
  const expired = (await call({
    method: 'POST', url: '/api/action',
    body: { eventId: 'h-act2', requestId: 'req-h-3', expectedVersion: 1 },
  })).json;
  assert.equal(expired.code, 'EXPIRED');
  state = (await call({ method: 'GET', url: '/api/state' })).json;
  const actView = state.groups.flatMap((g) => g.members).find((m) => m.id === 'h-act2');
  assert.equal(actView.expired, true, '过期事件仍在视图中并带过期标记');
  assert.equal(actView.actionExecuted, false, '过期事件未执行，历史说明保留');
  const doneView = state.groups.flatMap((g) => g.members).find((m) => m.id === 'h-act');
  assert.equal(doneView.actionExecuted, true, '已执行事件的历史动作说明保留');

  // 释放迟到事件
  const release = (await call({ method: 'POST', url: '/api/held/release', body: {} })).json;
  assert.deepEqual(release.released, ['h-held']);
  state = (await call({ method: 'GET', url: '/api/state' })).json;
  assert.equal(state.heldCount, 0);
  assert.ok(state.groups.flatMap((g) => g.members).some((m) => m.id === 'h-held'));

  // 404 与坏请求
  const notFound = await call({ method: 'GET', url: '/api/nope' });
  assert.equal(notFound.statusCode, 404);
  const bad = await call({ method: 'POST', url: '/api/clock/advance', body: { ms: -1 } });
  assert.equal(bad.statusCode, 400);

  console.log('HTTP_SMOKE_OK');
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
