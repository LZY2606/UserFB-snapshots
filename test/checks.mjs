// 应用检查：三组检查均调用真实实现（public/i18n-core.js + 随包语言包）并断言。
// 语言包加载优先走真实 Java HTTP 服务（编译并启动 server/src/DeviceConfigServer.java）；
// 若运行环境禁止本地端口绑定，则回退为直接读取随包语言包文件，延迟/失败语义保持一致。
import { spawn, execFileSync } from 'node:child_process';
import fs from 'node:fs';
import {
  createLocaleManager,
  createDraftField,
  directionOf,
  validateNumber,
  formatError,
} from '../public/i18n-core.js';

// --- 编译真实 Java 服务（编译失败则检查失败） ---
fs.mkdirSync('build', { recursive: true });
execFileSync('javac', ['-d', 'build', 'server/src/DeviceConfigServer.java'], { stdio: 'inherit' });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// 回退加载器：直接读随包文件，模拟相同的 delay/fail 语义
async function loadPackFromFile(locale, { delayMs = 0, fail = false } = {}) {
  if (delayMs > 0) await sleep(delayMs);
  if (fail) throw new Error('simulated pack-load failure');
  return JSON.parse(fs.readFileSync(`public/i18n/${locale}.json`, 'utf8'));
}

// 尝试启动真实 HTTP 服务；成功则 load 走 HTTP（含 ?delay/?fail 参数），失败则回退文件加载
async function createBackend() {
  const port = await new Promise((resolve) => {
    const server = spawn('java', ['-cp', 'build', 'DeviceConfigServer', '0', 'public'],
      { stdio: ['ignore', 'pipe', 'pipe'] });
    let buf = '';
    let done = false;
    const finish = (p) => {
      if (done) return;
      done = true;
      if (p === null) server.kill();
      else {
        server.unref();
        if (server.stdout.unref) server.stdout.unref();
        process.on('exit', () => { try { server.kill(); } catch { /* 已退出 */ } });
      }
      resolve(p);
    };
    server.stdout.on('data', (d) => {
      buf += d;
      const m = buf.match(/PORT=(\d+)/);
      if (m) finish(Number(m[1]));
    });
    server.on('exit', () => finish(null));
    server.on('error', () => finish(null));
    setTimeout(() => finish(null), 15000);
  });
  if (port === null) {
    return { mode: 'file', load: loadPackFromFile };
  }
  const base = `http://127.0.0.1:${port}`;
  return {
    mode: 'http',
    async load(locale, { delayMs = 0, fail = false } = {}) {
      const q = new URLSearchParams();
      if (delayMs > 0) q.set('delay', String(delayMs));
      if (fail) q.set('fail', '1');
      const qs = q.toString();
      const res = await fetch(`${base}/i18n/${locale}.json${qs ? '?' + qs : ''}`);
      if (!res.ok) throw new Error('HTTP ' + res.status);
      return res.json();
    },
  };
}

const backend = await createBackend();
console.error(`[checks] pack backend: ${backend.mode}`);
const zhPack = await backend.load('zh');

export const checks = [
  {
    // 慢包返回 + 连续切换只发布最后一次 + 失败保持旧语言并可重试
    name: 'normal',
    async run(c) {
      // 1) 下载失败：保持旧语言，允许重试
      let fail = false;
      const m1 = createLocaleManager({
        initialLocale: 'zh',
        initialPack: zhPack,
        load: (l) => backend.load(l, { fail }),
      });
      fail = true;
      const r1 = await m1.switchTo('en');
      c.ok(!r1.applied, '下载失败不应发布新语言');
      c.equal(m1.getState().locale, 'zh', '失败后保持旧语言 zh');
      c.equal(m1.getState().error.code, 'pack-load', '失败原因记录为错误码');
      fail = false;
      const r2 = await m1.retry();
      c.ok(r2.applied, '重试应成功应用');
      c.equal(m1.getState().locale, 'en', '重试后切换到 en');

      // 2) 连续切两次：en 慢包（1200ms）、ar 立即返回，只发布 ar
      const published = [];
      const m2 = createLocaleManager({
        initialLocale: 'zh',
        initialPack: zhPack,
        load: (l) => backend.load(l, { delayMs: l === 'en' ? 1200 : 0 }),
      });
      m2.subscribe((s) => { if (s.status === 'ready') published.push(s.locale); });
      const slow = m2.switchTo('en');
      const fast = m2.switchTo('ar');
      const [rs, rf] = await Promise.all([slow, fast]);
      c.ok(rf.applied, 'ar 应被发布');
      c.ok(!rs.applied && rs.stale, '迟到的 en 包不应覆盖');
      c.equal(m2.getState().locale, 'ar', '最终为ar，en迟到不覆盖');
      c.equal(published, ['ar'], '连续切两次只发布最后一次选择的资源');
      c.equal(directionOf(m2.getState().locale), 'rtl', '阿拉伯语应为 RTL 方向');
    },
  },
  {
    // 非法数字草稿：切换语言后原始字符串保留，不被重新解析抹去
    name: 'counterexample',
    async run(c) {
      const field = createDraftField({
        raw: '12.',
        validate: (r) => validateNumber(r, { min: 0, max: 100 }),
      });
      c.equal(field.getError().code, 'number', '"12." 是未完成的非法数字草稿');
      const m = createLocaleManager({
        initialLocale: 'zh',
        initialPack: zhPack,
        load: (l) => backend.load(l),
      });
      await m.switchTo('ar');
      c.equal(field.getRaw(), '12.', '切到 ar 后草稿原始字符串12.保留，不被重新解析抹去');
      const arMsg = formatError(m.getState().pack, field.getError());
      c.ok(arMsg.includes('12.'), '阿拉伯语错误消息仍携带原始参数 12.');
      const zhMsg = formatError(zhPack, field.getError());
      c.ok(arMsg !== zhMsg, '同一错误码在不同语言下消息不同');
      const ok = validateNumber('12.5', { min: 0, max: 100 });
      c.ok(ok.ok && ok.value === 12.5, '合法草稿才解析为标准数值 12.5');
    },
  },
  {
    // 校验消息存错误码与参数，在新语言下重新格式化
    name: 'recovery',
    async run(c) {
      const stored = { code: 'min', params: { min: 5 } };
      const m = createLocaleManager({
        initialLocale: 'zh',
        initialPack: zhPack,
        load: (l) => backend.load(l),
      });
      const zhMsg = formatError(m.getState().pack, stored);
      await m.switchTo('en');
      const enMsg = formatError(m.getState().pack, stored);
      c.ok(zhMsg.includes('5') && enMsg.includes('5'), '约束值 5 在两种语言中都保留');
      c.ok(!/[一-鿿]/.test(enMsg), '英文消息不残留旧语言（中文）字符串');
      c.equal(stored, { code: 'min', params: { min: 5 } }, '存储的仍是错误码与参数');
      await m.switchTo('zh');
      c.equal(formatError(m.getState().pack, stored), zhMsg, '切回中文可按同一错误码复现消息');
    },
  },
];
