/*
 * 静态服务器无端口冒烟测试：用 mock req/res 驱动真实请求处理函数，
 * 验证资源路由、MIME、目录回退与路径越界拦截（沙箱禁止绑端口时也能跑）。
 */
import {Writable} from 'node:stream';
import {createHandler, isInside, resolveAssetPath, root} from '../tools/static-server.mjs';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

async function call(url) {
  const chunks = [];
  const head = {};
  const w = new Writable({
    write(chunk, _enc, cb) { chunks.push(Buffer.from(chunk)); cb(); },
  });
  w.writeHead = (status, headers) => {
    head.status = status;
    Object.assign(head, headers || {});
  };
  createHandler(root)({url}, w);
  await new Promise((resolve) => w.on('finish', resolve));
  return {head, body: Buffer.concat(chunks).toString('utf8')};
}

const index = await call('/');
assert.equal(index.head.status, 200);
assert.match(index.head['Content-Type'], /text\/html/);
assert.ok(index.body.includes('bridge-core.js'), 'index.html 引用核心脚本');

const core = await call('/bridge-core.js');
assert.equal(core.head.status, 200);
assert.match(core.head['Content-Type'], /javascript/);
assert.ok(core.body.includes('CoreState'), '提供真实核心实现');

const sample = await call('/samples/example.txt');
assert.equal(sample.head.status, 200);
assert.ok(sample.body.includes('Hello local document'));

/* WHATWG URL 会先归一化点段，越界保护直接对路径函数做白盒验证 */
assert.equal(isInside(root, root), true);
assert.equal(isInside(root, path.join(root, 'app.js')), true);
assert.equal(isInside(root, path.join(root, '..', 'etc', 'passwd')), false,
  '目录之外的目标必须被判定越界');
assert.equal(resolveAssetPath(root, '/nope.txt').status, 404);
assert.equal(resolveAssetPath(root, '/samples/../app.js').file,
  path.join(root, 'app.js'), '目录内点段正常归一化');

assert.ok(fs.existsSync(path.join(root, 'app.js')));
console.log('SERVER_SMOKE_OK 5 个请求场景全部通过（未绑定端口）');
