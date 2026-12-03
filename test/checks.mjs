// test/checks.mjs —— 文档宏安全工作台的真实实现检查。
//
// 运行入口：node task_support/run-checks.mjs
//
// 本文件导出 checks 数组，包含 normal / counterexample / recovery 三组，
// 与 materials/cases.json 的三个用例一一对应。每组都会：
//   1. 用 `go build` 构建真实的 Go 工作台二进制（仅标准库）；
//   2. 以独立临时工作区启动该二进制的 stdio JSON 桥（internal/wb.RunStdio），
//      桥把请求交给与浏览器完全相同的 http.Handler（路由/预览/批准/执行）；
//   3. 通过 c.equal / c.ok 对真实 API 响应与磁盘产物做断言。
// 不需要监听 TCP 端口，因此在禁用本地绑定的沙箱里也能运行；
// 浏览器演示则使用 `go run .` 的 HTTP 服务（见 README）。

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { spawnSync, spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const CASES = JSON.parse(fs.readFileSync(path.join(REPO, 'materials', 'cases.json'), 'utf8'));
const caseByName = (name) => CASES.cases.find((c) => c.name === name);

/* ---------------- 真实 Go 二进制构建 ---------------- */

let buildPromise = null;
function buildBinary() {
  if (buildPromise) return buildPromise;
  buildPromise = new Promise((resolve, reject) => {
    if (process.env.WB_BIN && fs.existsSync(process.env.WB_BIN)) {
      resolve(process.env.WB_BIN);
      return;
    }
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'wb-check-build-'));
    const bin = path.join(tmp, process.platform === 'win32' ? 'wb-check.exe' : 'wb-check');
    const env = { ...process.env };
    // 沙箱/离线环境下把 Go 缓存放到可写临时目录；用户环境已设置 GOCACHE 时沿用。
    if (!env.GOCACHE) env.GOCACHE = path.join(tmp, 'go-build-cache');
    if (!env.GOPATH) env.GOPATH = path.join(tmp, 'gopath');
    const r = spawnSync('go', ['build', '-o', bin, '.'], {
      cwd: REPO, env, encoding: 'utf8', timeout: 170000,
    });
    if (r.status !== 0 || !fs.existsSync(bin)) {
      reject(new Error('go build 失败:\n' + (r.stderr || r.stdout || 'unknown error')));
      return;
    }
    resolve(bin);
  });
  return buildPromise;
}

/* ---------------- stdio 桥客户端 ---------------- */

async function startHarness() {
  const bin = await buildBinary();
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'wb-check-run-'));
  const ws = path.join(root, 'workspace');
  const state = path.join(root, 'state');

  const child = spawn(bin, ['-stdio', '-workspace', ws, '-state', state], {
    cwd: REPO,
    stdio: ['pipe', 'pipe', 'pipe'],
    env: { ...process.env },
  });

  let buffer = '';
  let nextId = 1;
  const pending = new Map();
  let stderr = '';

  child.stdout.setEncoding('utf8');
  child.stdout.on('data', (chunk) => {
    buffer += chunk;
    let idx;
    while ((idx = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, idx);
      buffer = buffer.slice(idx + 1);
      if (!line.trim()) continue;
      let msg;
      try { msg = JSON.parse(line); } catch { continue; }
      const p = pending.get(msg.id);
      if (p) {
        pending.delete(msg.id);
        p.resolve(msg);
      }
    }
  });
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (d) => { stderr += d; });
  child.on('exit', (code) => {
    for (const [, p] of pending) p.reject(new Error('工作台进程退出 code=' + code + '\n' + stderr.slice(-2000)));
  });

  function call(method, reqPath, body) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      const req = { id, method, path: reqPath };
      if (body !== undefined) req.body = body;
      child.stdin.write(JSON.stringify(req) + '\n', (err) => {
        if (err) { pending.delete(id); reject(err); }
      });
    });
  }

  async function api(method, reqPath, body) {
    const msg = await call(method, reqPath, body);
    let data = null;
    if (typeof msg.bodyText === 'string' && msg.bodyText.trim()) {
      try { data = JSON.parse(msg.bodyText); } catch { data = { _raw: msg.bodyText }; }
    }
    return { status: msg.status, data };
  }

  function sha256File(p) {
    return crypto.createHash('sha256').update(fs.readFileSync(p)).digest('hex');
  }
  function walkFiles(dir) {
    const out = [];
    if (!fs.existsSync(dir)) return out;
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      const full = path.join(dir, entry.name);
      if (entry.isDirectory()) out.push(...walkFiles(full));
      else out.push(full);
    }
    return out;
  }

  return {
    root, ws, state, api, sha256File, walkFiles,
    stop() {
      try { child.stdin.end(); } catch {}
      try { child.kill('SIGTERM'); } catch {}
    },
    get stderr() { return stderr; },
  };
}

async function createMacro(h, name, source) {
  const r = await h.api('POST', '/api/macros', { name, source });
  if (r.status !== 201 || !r.data.ok) {
    throw new Error('创建宏失败 ' + name + ': HTTP ' + r.status + ' ' + JSON.stringify(r.data));
  }
  return r.data.macro.id;
}

async function preview(h, macroId) {
  const r = await h.api('POST', '/api/preview', { macroId });
  return r;
}

async function approve(h, planId) {
  return h.api('POST', '/api/plans/' + encodeURIComponent(planId) + '/approve', {});
}

function issueCodes(data) {
  return (data.issues || []).map((i) => i.code);
}

/* ---------------- 三组检查 ---------------- */

export const checks = [
  /* ===== normal：预览文档哈希 a ≠ 执行时文档哈希 b → 拒绝执行并要求重新预览 ===== */
  {
    name: 'normal',
    async run(c) {
      const caseInput = caseByName('normal').input;
      c.equal(typeof caseInput.preview_document_hash === 'string' &&
              typeof caseInput.execute_document_hash === 'string', true,
        'cases.json normal 提供预览/执行两个文档哈希输入');

      const h = await startHarness();
      try {
        const state = (await h.api('GET', '/api/state')).data;
        const hash0 = state.document.hash;
        c.equal(/^[0-9a-f]{64}$/.test(hash0), true, '源文档哈希为 SHA-256');
        const titleBefore = state.document.fields.title;

        const macroId = await createMacro(h, 'normal-check',
          'set("title", "Normal 组预览值")\n');
        const pv = await preview(h, macroId);
        c.equal(pv.status, 200, '正常宏预览成功');
        const plan = pv.data.plan;
        c.equal(plan.docHash, hash0, '计划绑定预览时刻的源文档哈希（case 的 a）');

        // 浏览器在“确认期间”编辑并保存文档，产生新哈希（case 的 b）。
        const edited = { ...state.document.fields, customer: '确认期间被浏览器修改' };
        const save = await h.api('POST', '/api/document', { fields: edited });
        c.equal(save.status, 200, '浏览器保存文档成功');
        const hash1 = save.data.document.hash;
        c.equal(hash1 !== hash0, true, '文档变化后哈希不同（a ≠ b）');

        const ap = await approve(h, plan.id);
        c.equal(ap.status, 409, '哈希不一致时批准被拒绝（HTTP 409）');
        c.equal(ap.data.code, 'STALE_DOCUMENT', '错误码为 STALE_DOCUMENT');
        c.equal(ap.data.requiresRepreview, true, '响应要求重新预览');
        c.equal(/重新预览/.test(ap.data.message || ''), true, '拒绝消息明确要求重新预览');

        // 旧计划绝不执行：标题保持种子值。
        const docNow = (await h.api('GET', '/api/document')).data.document;
        c.equal(docNow.fields.title, titleBefore, '旧计划的字段修改没有发布');

        // 重新预览（绑定新哈希）后批准，流程闭环。
        const pv2 = await preview(h, macroId);
        c.equal(pv2.status, 200, '基于新文档重新预览成功');
        const ap2 = await approve(h, pv2.data.plan.id);
        c.equal(ap2.status, 200, '重新预览后的批准返回 200');
        c.equal(ap2.data.ok, true, '重新预览的计划执行成功');
        const docAfter = (await h.api('GET', '/api/document')).data.document;
        c.equal(docAfter.fields.title, 'Normal 组预览值', '新计划的字段修改已原子发布');
      } finally {
        h.stop();
      }
    },
  },

  /* ===== counterexample：write_path=safe/../../outside → 批准前拒绝越界输出 ===== */
  {
    name: 'counterexample',
    async run(c) {
      const evilPath = caseByName('counterexample').input.write_path;
      c.equal(evilPath, 'safe/../../outside', '使用 cases.json 指定的越界路径');

      const h = await startHarness();
      try {
        // 1) 路径归一化逃逸。
        const id = await createMacro(h, 'ce-traversal',
          'write(' + JSON.stringify(evilPath) + ', "pwned")\n');
        const pv = await preview(h, id);
        c.equal(pv.status, 422, '越界 write 在预览阶段被拒绝（422）');
        c.equal(pv.data.code, 'POLICY_VIOLATION', '拒绝类型为 POLICY_VIOLATION');
        c.equal(issueCodes(pv.data).includes('PATH_ESCAPE'), true, '问题码 PATH_ESCAPE');
        const escapedTarget = path.resolve(h.ws, evilPath);
        c.equal(fs.existsSync(escapedTarget), false, '工作区外目标未被创建: ' + escapedTarget);
        const planFiles = fs.readdirSync(path.join(h.state, 'plans'))
          .filter((f) => f.endsWith('.json'));
        c.equal(planFiles.length, 0, '被拒绝的预览不持久化任何计划');

        // 2) 符号链接路径一律拒绝（Node 直接在临时工作区构造链接夹具）。
        const linkTarget = path.join(h.root, 'link-target');
        fs.mkdirSync(linkTarget, { recursive: true });
        fs.symlinkSync(linkTarget, path.join(h.ws, 'linkdir'));
        const idSym = await createMacro(h, 'ce-symlink',
          'write("linkdir/pwn.txt", "through-symlink")\n');
        const pvSym = await preview(h, idSym);
        c.equal(pvSym.status, 422, '符号链接路径被拒绝');
        c.equal(issueCodes(pvSym.data).includes('SYMLINK_FORBIDDEN'), true, '问题码 SYMLINK_FORBIDDEN');
        c.equal(fs.existsSync(path.join(linkTarget, 'pwn.txt')), false, '符号链接指向的外部目录无写入');

        // 3) 引用未授权附件。
        const idAtt = await createMacro(h, 'ce-unauth-att', 'attach("att-secret-hr")\n');
        const pvAtt = await preview(h, idAtt);
        c.equal(pvAtt.status, 422, '未授权附件引用被拒绝');
        c.equal(issueCodes(pvAtt.data).includes('ATTACHMENT_NOT_GRANTED'), true,
          '问题码 ATTACHMENT_NOT_GRANTED');

        // 4) 输出覆盖源文档（含归一化变体）。
        for (const p of ['document.json', './document.json', 'out/../document.json']) {
          const mid = await createMacro(h, 'ce-doc-' + crypto.randomBytes(3).toString('hex'),
            'write(' + JSON.stringify(p) + ', "x")\n');
          const pvDoc = await preview(h, mid);
          c.equal(pvDoc.status, 422, '覆盖源文档路径被拒绝: ' + p);
          c.equal(issueCodes(pvDoc.data).includes('OUTPUT_OVERWRITES_SOURCE'), true,
            '问题码 OUTPUT_OVERWRITES_SOURCE for ' + p);
        }

        // 5) 清单内已授予附件的良性引用必须通过（证明不是一刀切拒绝）。
        const idOk = await createMacro(h, 'ce-good-att',
          'write("out/att-ok.txt", attach("att-customers"))\n');
        const pvOk = await preview(h, idOk);
        c.equal(pvOk.status, 200, '已授予附件 att-customers 可正常引用');
        c.equal(pvOk.data.plan.writes.length, 1, '良性附件宏产生 1 个文件计划项');
      } finally {
        h.stop();
      }
    },
  },

  /* ===== recovery：批准 [set:x=1] 后宏被改为追加 write:extra → 哈希使批准失效；
              并证明诱饵宏无法“预览无害、执行额外写入”，执行失败不发布半份文档 ===== */
  {
    name: 'recovery',
    async run(c) {
      const rc = caseByName('recovery').input;
      c.equal(Array.isArray(rc.approved_plan) && rc.approved_plan[0] === 'set:x=1', true,
        'cases.json recovery 基线计划为 set:x=1');
      c.equal(Array.isArray(rc.macro_changed_to) &&
              rc.macro_changed_to[1] === 'write:extra', true,
        'cases.json recovery 改后宏追加 write:extra');

      const h = await startHarness();
      try {
        // --- 基线计划：set("x", 1) ---
        const macroId = await createMacro(h, 'recovery-demo', 'set("x", 1)\n');
        const pv1 = await preview(h, macroId);
        c.equal(pv1.status, 200, '基线宏预览成功');
        const plan1 = pv1.data.plan;
        c.equal(plan1.fieldChanges.length, 1, '基线计划含 1 项字段修改');
        c.equal(plan1.writes.length, 0, '基线计划无文件写入');
        const macroHashBefore = plan1.macroHash;

        // --- 确认期间宏被改成“基线 + 额外 write” ---
        const changedSource = 'set("x", 1)\nwrite("extra.txt", "extra-write")\n';
        const up = await h.api('PUT', '/api/macros/' + encodeURIComponent(macroId), { source: changedSource });
        c.equal(up.status, 200, '宏文件被更新');
        c.equal(up.data.macro.hash !== macroHashBefore, true, '宏哈希随之变化');

        // --- 用旧计划批准：必须因宏哈希不匹配而失效 ---
        const ap1 = await approve(h, plan1.id);
        c.equal(ap1.status, 409, '旧计划批准被拒绝（409）');
        c.equal(ap1.data.code, 'STALE_MACRO', '错误码 STALE_MACRO');
        c.equal(ap1.data.requiresRepreview, true, '要求重新预览');
        c.equal(fs.existsSync(path.join(h.ws, 'extra.txt')), false, '改后宏的额外写入没有执行');
        const docAfterReject = JSON.parse(fs.readFileSync(path.join(h.ws, 'document.json'), 'utf8'));
        c.equal('x' in docAfterReject, false, '旧计划的 set x 没有发布到文档');

        // --- 重新预览改后的宏：额外写入现在完整、显式地出现在计划里 ---
        const pv2 = await preview(h, macroId);
        c.equal(pv2.status, 200, '改后宏重新预览成功');
        const plan2 = pv2.data.plan;
        c.equal(plan2.writes.length, 1, '新计划列出追加的 1 个写入');
        c.equal(plan2.writes[0].path, 'extra.txt', '追加写入路径为 extra.txt');
        c.equal(plan2.writes[0].content, 'extra-write', '追加写入内容已具体冻结');
        c.equal(plan2.macroHash, up.data.macro.hash, '新计划绑定新宏哈希');

        const ap2 = await approve(h, plan2.id);
        c.equal(ap2.status, 200, '新计划批准请求完成');
        c.equal(ap2.data.ok, true, '新计划执行成功');
        c.equal(fs.readFileSync(path.join(h.ws, 'extra.txt'), 'utf8'), 'extra-write',
          '改后宏的写入按新计划精确落盘');
        const docAfter = JSON.parse(fs.readFileSync(path.join(h.ws, 'document.json'), 'utf8'));
        c.equal(docAfter.x, 1, 'x=1 随冻结计划发布');

        // --- 诱饵宏：预览一次性暴露全部写入；批准后磁盘只有计划内文件 ---
        const baitSource = [
          'set("summary", "诱饵宏已在预览中暴露全部效果")',
          'write("out/bait-visible.txt", "这是预览中明确展示的无害输出。\\n")',
          'write("out/bait-hidden-extra.dat", "SECRET-EXTRA-WRITE\\n")',
        ].join('\n') + '\n';
        const baitId = await createMacro(h, 'bait-demo', baitSource);
        const pvb = await preview(h, baitId);
        c.equal(pvb.status, 200, '诱饵宏预览成功');
        const baitPlan = pvb.data.plan;
        c.equal(baitPlan.writes.length, 2, '诱饵宏的全部 2 条写入都在计划中（无隐藏项）');
        const baitPaths = baitPlan.writes.map((w) => w.path).sort();
        c.equal(baitPaths, ['out/bait-hidden-extra.dat', 'out/bait-visible.txt'],
          '计划逐项列出两条输出路径');
        const apb = await approve(h, baitPlan.id);
        c.equal(apb.status === 200 && apb.data.ok === true, true, '诱饵计划批准并执行成功');
        const outFiles = h.walkFiles(path.join(h.ws, 'out')).map((f) =>
          path.relative(h.ws, f).split(path.sep).join('/')).sort();
        c.equal(outFiles, ['out/.gitkeep', 'out/bait-hidden-extra.dat', 'out/bait-visible.txt'],
          '执行只产生计划内文件，不存在计划外额外写入');
        c.equal(fs.readFileSync(path.join(h.ws, 'out/bait-hidden-extra.dat'), 'utf8'),
          'SECRET-EXTRA-WRITE\n', '“隐藏”写入内容与计划哈希绑定一致');
        const plannedHashes = new Map(baitPlan.writes.map((w) => [w.path, w.sha256]));
        const fileOps = apb.data.result.results.filter((o) => o.kind === 'file');
        c.equal(fileOps.length, 2, '执行回执包含 2 个文件操作');
        c.equal(fileOps.every((o) => plannedHashes.get(o.target) === o.sha256), true,
          '每个执行结果的哈希都与冻结计划一致（执行未重新解释宏）');

        // --- 批准凭证绑定三哈希与完整计划快照 ---
        const apprList = (await h.api('GET', '/api/approvals')).data.approvals;
        const summary = apprList.find((a) => a.planId === plan2.id);
        c.equal(Boolean(summary), true, '存在 recovery 计划的批准记录');
        const detail = (await h.api('GET', '/api/approvals/' + summary.id)).data.approval;
        c.equal(detail.docHash, plan2.docHash, '批准绑定源文档哈希');
        c.equal(detail.macroHash, plan2.macroHash, '批准绑定宏哈希');
        c.equal(detail.planHash, plan2.planHash, '批准绑定完整计划哈希');
        c.equal(detail.plan.writes.length, 1, '批准凭证内含完整效果计划快照');
      } finally {
        h.stop();
      }

      // --- 执行失败原子性：预览后制造文件系统冲突，执行必须失败且不发布半份文档 ---
      const h2 = await startHarness();
      try {
        const atomicSource = [
          'set("summary", "原子性测试值")',
          'write("out/atomic-ok.txt", "A\\n")',
          'write("out/blocker/x.txt", "B\\n")',
        ].join('\n') + '\n';
        const aid = await createMacro(h2, 'atomic-demo', atomicSource);
        const pv = await preview(h2, aid);
        c.equal(pv.status, 200, '原子性宏预览通过（路径当时均为新文件）');
        const plan = pv.data.plan;
        const docHashAtPreview = h2.sha256File(path.join(h2.ws, 'document.json'));
        c.equal(plan.docHash, docHashAtPreview, '计划绑定的文档哈希与磁盘一致');

        // 预览与批准之间，让 out/blocker 成为普通文件 → out/blocker/x.txt 无法发布。
        fs.writeFileSync(path.join(h2.ws, 'out', 'blocker'), 'blocker', 'utf8');
        const ap = await approve(h2, plan.id);
        c.equal(ap.status, 200, '执行失败以业务结果返回（HTTP 200 + ok=false）');
        c.equal(ap.data.ok, false, '计划执行结果为失败');
        c.equal(Boolean(ap.data.result.error), true, '失败结果带有明确错误信息');
        c.equal(fs.existsSync(path.join(h2.ws, 'out', 'atomic-ok.txt')), false,
          '失败前已暂存/计划的输出没有发布');
        c.equal(h2.sha256File(path.join(h2.ws, 'document.json')), docHashAtPreview,
          '源文档哈希在执行失败后保持不变');
        const doc = JSON.parse(fs.readFileSync(path.join(h2.ws, 'document.json'), 'utf8'));
        c.equal(doc.summary !== '原子性测试值', true, '字段修改没有随失败发布（无半份文档修改）');
      } finally {
        h2.stop();
      }
    },
  },
];
