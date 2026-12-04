// 服务器路由测试：沙箱禁止绑定端口，这里不 listen，
// 直接用可写流作为响应对象调用导出的 handleRequest，验证只读方法限制、
// 静态文件服务与目录穿越防护。可独立运行：node test/server.test.mjs

import { Writable } from 'node:stream';
import { handleRequest } from '../server.mjs';

// 直接继承 Writable，使 fs.createReadStream().pipe(res) 可用。
class MockResponse extends Writable {
  constructor() {
    super();
    this.chunks = [];
    this.statusCode = null;
    this.headers = {};
  }
  writeHead(status, headers) {
    this.statusCode = status;
    Object.assign(this.headers, headers || {});
  }
  _write(chunk, _enc, cb) {
    this.chunks.push(chunk);
    cb();
  }
  text() {
    return Buffer.concat(this.chunks).toString('utf8');
  }
}

function call(method, url) {
  return new Promise((resolve, reject) => {
    const res = new MockResponse();
    res.on('finish', () =>
      resolve({ status: res.statusCode, headers: res.headers, text: res.text() }),
    );
    res.on('error', reject);
    handleRequest({ method, url, headers: { host: '127.0.0.1' } }, res);
  });
}

export async function runServerChecks(c) {
  const root = await call('GET', '/');
  c.equal(root.status, 302, '根路径重定向到页面');
  c.equal(root.headers.Location, '/web/index.html', '重定向目标为检查器页面');

  const page = await call('GET', '/web/index.html');
  c.equal(page.status, 200, '页面返回 200');
  c.ok(page.headers['Content-Type'].includes('text/html'), '页面 MIME 为 text/html');
  c.ok(page.text.includes('IndexedDB 存储检查器'), '页面内容正确');

  const engine = await call('GET', '/src/plan.mjs');
  c.equal(engine.status, 200, '引擎模块可作为静态资源加载');
  c.ok(engine.headers['Content-Type'].includes('javascript'), '引擎 MIME 为 javascript');

  // 后端不得提供删除浏览器数据的入口：任何非只读方法一律 405。
  for (const method of ['POST', 'PUT', 'DELETE', 'PATCH']) {
    const r = await call(method, '/api/delete-browser-data');
    c.equal(r.status, 405, `${method} 删除类请求被服务器拒绝（405）`);
  }

  const traversal = await call('GET', '/../../etc/passwd');
  c.ok(traversal.status === 403 || traversal.status === 404, '目录穿越被拦截');

  const missing = await call('GET', '/web/nope.html');
  c.equal(missing.status, 404, '不存在的文件返回 404');
}
