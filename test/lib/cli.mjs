// test/lib/cli.mjs —— 通过子进程驱动真实 Go 二进制（-cli 行分隔 JSON）。
// 与浏览器访问的 HTTP 服务共用同一个 service.Service，因此这里的断言
// 覆盖的是真实服务端实现，而不是测试替身。
import { spawn, spawnSync } from 'node:child_process';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
export const REPO_ROOT = path.resolve(here, '../..');
export const BIN = path.join(REPO_ROOT, 'bin', 'treeserver');

// 编译真实二进制（幂等：每次检查都重新构建，确保测的是当前源码）。
export function buildBinary() {
  const r = spawnSync('go', ['build', '-o', BIN, './cmd/treeserver'], {
    cwd: REPO_ROOT,
    encoding: 'utf8',
    env: { ...process.env, GOTELEMETRY: 'off' },
  });
  if (r.status !== 0) throw new Error('go build failed: ' + (r.stderr || r.stdout));
}

// 运行 Go 单元测试，返回是否全部通过。
export function goTest() {
  const r = spawnSync('go', ['test', './...'], {
    cwd: REPO_ROOT,
    encoding: 'utf8',
    env: { ...process.env, GOTELEMETRY: 'off' },
  });
  return { ok: r.status === 0, output: (r.stdout || '') + (r.stderr || '') };
}

export class CliSession {
  constructor() {
    this.proc = spawn(BIN, ['-cli'], { cwd: REPO_ROOT });
    this.queue = [];
    this.buffer = '';
    this.proc.stdout.setEncoding('utf8');
    this.proc.stdout.on('data', (chunk) => {
      this.buffer += chunk;
      let nl;
      while ((nl = this.buffer.indexOf('\n')) >= 0) {
        const line = this.buffer.slice(0, nl).trim();
        this.buffer = this.buffer.slice(nl + 1);
        if (!line) continue;
        const waiter = this.queue.shift();
        if (waiter) waiter(JSON.parse(line));
      }
    });
    this.proc.stderr.on('data', (d) => process.stderr.write('[treeserver] ' + d));
  }

  send(req) {
    return new Promise((resolve, reject) => {
      this.queue.push(resolve);
      this.proc.stdin.write(JSON.stringify(req) + '\n', (err) => err && reject(err));
    });
  }

  // 便捷封装：直接返回 result，失败时抛出带 error 的异常。
  async call(req) {
    const out = await this.send(req);
    if (!out.ok) throw new Error(`${req.op} failed: ${out.error}`);
    return out.result;
  }

  close() {
    this.proc.stdin.end();
  }
}
