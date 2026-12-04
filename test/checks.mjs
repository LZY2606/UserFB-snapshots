import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

// 构建真实实现（Go 受控 fetch 客户端），之后各组检查都调用同一个二进制。
let bin = null;
function build() {
  if (bin) return bin;
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ssrf-demo-'));
  bin = path.join(dir, 'preview');
  const cache = path.resolve('..', 'cache');
  const env = {
    ...process.env,
    GOCACHE: path.join(cache, 'go-build'),
    GOPATH: path.join(cache, 'gopath'),
    GOTELEMETRY: 'off',
  };
  const r = spawnSync('go', ['build', '-o', bin, './cmd/preview'], {encoding: 'utf8', env});
  if (r.status !== 0) throw new Error('go build 失败: ' + r.stderr);
  return bin;
}

function fetchURL(args) {
  const r = spawnSync(build(), ['fetch', ...args], {encoding: 'utf8'});
  if (r.status !== 0) throw new Error('preview fetch 失败: ' + r.stderr + r.stdout);
  return JSON.parse(r.stdout);
}

export const checks = [
  {
    // 对应 materials/cases.json 的 normal：validation_dns 为 203.0.113.10，
    // later_dns 为 127.0.0.1，只允许 203.0.113.0/24 —— 只拨固定地址，不查 later_dns。
    name: 'normal',
    async run(c) {
      const res = fetchURL(['http://rebind.example.test/']);
      c.ok(res.ok, '校验时安全的目标应能取回公开内容');
      c.equal(res.dialed.length, 1, '整个请求只应拨号一次');
      c.equal(res.dialed[0], '203.0.113.10:80', '只拨校验时固定的 203.0.113.10');
      c.equal(res.dnsLookups['rebind.example.test'], 1, '拨号阶段不得重新查询 DNS（later_dns 不应被使用）');
      c.ok(!res.body.includes('INTERNAL'), '不得取到 127.0.0.1 上的内部内容');

      const multi = fetchURL(['http://cdn.example.test/']);
      c.ok(multi.ok, '多地址目标应正常通过');
      c.equal(multi.hops[0].resolved.length, 3, '应展示全部 A/AAAA 解析结果');
      c.equal(multi.hops[0].pinned, '203.0.113.11', '所有地址允许后固定其一拨号');

      const rel = fetchURL(['http://pages.example.test/start']);
      c.ok(rel.ok, '相对跳转应可正常跟随');
      c.equal(rel.hops.length, 2, '相对跳转应产生两跳记录');
      c.equal(rel.hops[0].location, '/final', '第一跳应返回相对 Location');
      c.equal(rel.finalUrl, 'http://pages.example.test/final', '相对跳转应基于当前 URL 解析');
    },
  },
  {
    // 对应 materials/cases.json 的 counterexample：allow_hosts 为 example.test，
    // url_host 为 example.test.evil —— 不能按包含或后缀误匹配。
    name: 'counterexample',
    async run(c) {
      const evil = fetchURL(['--allow', 'example.test', 'http://example.test.evil/']);
      c.ok(!evil.ok, 'example.test.evil 后缀碰瓷必须被拒绝');
      c.ok(evil.error.includes('白名单'), '拒绝原因应说明不在白名单');
      c.equal(evil.dialed.length, 0, '后缀碰瓷目标不应产生任何拨号');

      const exact = fetchURL(['--allow', 'example.test', 'http://example.test/b']);
      c.ok(exact.ok, '规范化完整名称精确匹配应通过');

      const upper = fetchURL(['--allow', 'example.test', 'http://EXAMPLE.test./b']);
      c.ok(upper.ok, '大小写与单个末尾点属于允许的规范化形式');

      const esc = fetchURL(['http://allowed.example.test/escape']);
      c.ok(!esc.ok, '白名单主机跳转到禁止目标必须被拦截');
      c.equal(esc.hops.length, 2, '应记录到第二跳');
      c.equal(esc.hops[0].allowed, true, '第一跳白名单主机本身应允许');
      c.equal(esc.hops[1].host, 'forbidden.internal', '第二跳目标应为 forbidden.internal');
      c.ok(!esc.hops[1].allowed, '第二跳不在白名单应被拒绝');
    },
  },
  {
    // 对应 materials/cases.json 的 recovery：https://example.test/a 跳转到
    // http://example.test/b —— 拒绝降级跳转；并覆盖 TLS 主机名校验与跳转上限。
    name: 'recovery',
    async run(c) {
      const down = fetchURL(['https://example.test/a']);
      c.ok(!down.ok, 'HTTPS 降级到 HTTP 必须被拒绝');
      c.ok(down.error.includes('降级'), '拒绝原因应说明禁止降级');
      c.equal(down.dialed.length, 1, '降级目标不应被拨号');
      c.equal(down.hops.length, 2, '应记录到被拒绝的第二跳');

      const secure = fetchURL(['https://secure.example.test/']);
      c.ok(secure.ok, '正常 https 应通过');
      c.equal(secure.hops[0].tlsServerName, 'secure.example.test', 'TLS 校验必须使用原目标主机名');
      c.equal(secure.hops[0].tlsCertName, 'secure.example.test', '证书名称应与目标主机一致');

      const spoof = fetchURL(['https://tls.example.test/']);
      c.ok(!spoof.ok, '用固定 IP 冒充证书名称必须被拒绝');
      c.ok(spoof.error.includes('证书'), '拒绝原因应说明证书名称不符');
      c.equal(spoof.hops[0].tlsServerName, 'tls.example.test', '即使固定 IP 拨号，TLS 仍校验原主机名');

      const chain = fetchURL(['http://hop.example.test/0']);
      c.ok(!chain.ok, '第四个 Location 必须被拒绝');
      c.ok(chain.error.includes('跳转'), '拒绝原因应说明超过最大跳转次数');
      c.equal(chain.hops.length, 4, '最多跟随 3 次后应在第四跳停下');
    },
  },
];
