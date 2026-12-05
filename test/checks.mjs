// Application checks for the offline-export snapshot/cancel boundaries.
//
// Checks call the real application through cmd/driver (same HTTP handler as
// the server). Assertions use the injected `c.equal` / `c.ok` wrappers so the
// receipt counts real assertions.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {spawn, spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';

const ROOT = fileURLToPath(new URL('..', import.meta.url));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// Build the test driver once per process. All checks then go through the real
// HTTP handler and state machine; no listening port is needed.
let driverBinPromise;
function driverBin() {
  if (driverBinPromise) return driverBinPromise;
  driverBinPromise = (async () => {
    if (process.env.DRIVER_BIN && fs.existsSync(process.env.DRIVER_BIN)) return process.env.DRIVER_BIN;
    const bin = path.join(os.tmpdir(), 'offline-export-driver-' + process.pid);
    const build = spawnSync('go', ['build', '-o', bin, './cmd/driver'], {
      cwd: ROOT, encoding: 'utf8', timeout: 180000,
      env: {...process.env, GOTOOLCHAIN: process.env.GOTOOLCHAIN || 'local'},
    });
    if (build.status !== 0) {
      throw new Error('go build ./cmd/driver failed:\n' + (build.stdout || '') + (build.stderr || ''));
    }
    return bin;
  })();
  return driverBinPromise;
}

// ---- driver process -------------------------------------------------------
async function startDriver() {
  const bin = await driverBin();
  const proc = spawn(bin, [], {cwd: ROOT, stdio: ['pipe', 'pipe', 'pipe']});
  let buffer = '';
  const queue = [];
  let stderr = '';
  proc.stderr.on('data', (d) => { stderr += d; });
  proc.stdout.on('data', (d) => {
    buffer += d;
    while (buffer.includes('\n')) {
      const i = buffer.indexOf('\n');
      const line = buffer.slice(0, i);
      buffer = buffer.slice(i + 1);
      const resolve = queue.shift();
      if (resolve) {
        try { resolve(JSON.parse(line)); } catch (e) { resolve({error: 'bad driver json: ' + line}); }
      }
    }
  });
  const closed = new Promise((r) => proc.on('close', r));
  const driver = {
    proc,
    dataDir: '',
    async call(req) {
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error('driver timeout; stderr=' + stderr)), 30000);
        queue.push((v) => { clearTimeout(timer); resolve(v); });
        proc.stdin.write(JSON.stringify(req) + '\n');
      });
    },
    async reset() {
      const res = await this.call({op: 'reset'});
      if (!res.ok) throw new Error('reset failed: ' + res.error);
      this.dataDir = res.dataDir;
      return res;
    },
    async shutdown() {
      try { await this.call({op: 'shutdown'}); } catch {}
      proc.stdin.end();
      await closed;
    },
    p(...parts) { return pathJoin(this.dataDir, ...parts); },
    list(rel) {
      const dir = pathJoin(this.dataDir, rel);
      try { return fs.readdirSync(dir); } catch { return []; }
    },
  };
  return driver;
}

function pathJoin(root, ...parts) { return [root, ...parts].join('/'); }

// The driver booted once at process start; re-create a fresh Server that runs
// startup recovery, exactly as a restarted service would.
async function restart(d) {
  const res = await d.call({op: 'restart'});
  if (!res.ok) throw new Error('restart failed: ' + res.error);
  return res;
}

function bodyOrThrow(res, label) {
  if (!res.ok) throw new Error(label + ' failed: ' + (res.error || res.status));
  return res.body;
}

async function waitTask(d, id, predicate, label = 'task') {
  const deadline = Date.now() + 15000;
  let last = null;
  while (Date.now() < deadline) {
    const res = await d.call({op: 'task', taskId: id});
    if (res.ok) {
      last = res.body;
      if (predicate(last)) return last;
    }
    await sleep(30);
  }
  throw new Error(label + ' did not reach expected state; last=' + JSON.stringify(last));
}

async function waitState(d, id, state, label) {
  return waitTask(d, id, (t) => t.state === state, label || 'task ' + id + '→' + state);
}

function entriesToMap(entries) {
  const m = new Map();
  for (const e of entries) m.set(e.name, e.content);
  return m;
}

function assertTaskShape(c, t, label) {
  c.ok(typeof t.id === 'string' && t.id.length > 0, label + ': task has an id');
  c.ok(typeof t.downloadUrl === 'string' && t.downloadUrl.includes(t.id), label + ': download URL contains task id');
  c.ok(t.phases && t.phases.collect && t.phases.pack && t.phases.publish, label + ': three phases reported');
  c.ok(t.phases.collect.state !== 'done' || t.phases.pack.state !== 'pending', label + ': phases advance in order');
  c.ok(typeof t.name === 'string' && t.name.length > 0, label + ': task keeps its display name');
}

// Build a document with two mutually-referencing pages and an attachment.
async function buildDoc(d, c, name) {
  const created = bodyOrThrow(await d.call({op: 'create_document', name}), 'create document');
  const docId = created.id;
  c.ok(maybeUUID(docId), 'document id allocated');
  c.equal(created.revision, 1, 'new document starts at revision 1');
  // buildDoc performs a page edit (rev 2), an add_page (rev 3) and an
  // attachment upload (rev 4).
  // Add a second page and cross-reference it from page 1.
  const second = bodyOrThrow(await d.call({
    op: 'update_page', docId, pageId: 'page-1', title: '第一篇',
    body: '第一篇内容，引用 [[page-2]]',
  }), 'update page');
  c.equal(second.revision, 2, 'editing bumps the document revision');
  const plus = bodyOrThrow(await d.call({
    op: 'add_page', docId, title: '第二篇，引用 [[page-1]]', body: 'SECOND PAGE CONTENT',
  }), 'add cross-referenced page');
  c.equal(plus.revision, 3, 'adding a page bumps the revision');
  bodyOrThrow(await d.call({op: 'add_attachment', docId, name: 'attachment-a.txt', content: 'ATTACHMENT v1 contents'}), 'add attachment');
  c.equal((await d.call({op: 'get_document', docId})).body.revision, 4, 'fixture document ends at revision 4');
  return docId;
}

function maybeUUID(id) { return typeof id === 'string' && id.length > 3; }

// ---- groups -------------------------------------------------------------

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // Real browser demo (manual): start `go run ./cmd/server`, open the page,
      // create/select a document, edit the body, submit an export; while the
      // task is still collecting, edit the body again and wait for completion;
      // download the ZIP and confirm pages/page-1.txt has the pre-submit text.
      const d = await startDriver();
      try {
        await d.reset();
        const docId = await buildDoc(d, c, '释放说明 v1');
        const task = bodyOrThrow(await d.call({op: 'submit', docId, name: '发布 v1'}), 'submit');
        assertTaskShape(c, task, 'submitted task');
        c.equal(task.state, 'collecting', 'task starts collecting');
        c.equal(task.committed, false, 'fresh task is not committed');
        c.equal(task.downloadAvailable, false, 'no download before publish');
        c.equal(task.documentRevision, 4, 'task pinned the revision at submit time');

        // The user keeps editing after submitting: title, body and a new attachment.
        const edited = bodyOrThrow(await d.call({
          op: 'update_page', docId, pageId: 'page-1', title: 'v2 title', body: 'SECOND VERSION BODY',
        }), 'edit after submit');
        c.equal(edited.revision, 5, 'post-submit edit is accepted by the editor');
        bodyOrThrow(await d.call({op: 'add_attachment', docId, name: 'attachment-b.txt', content: 'LATE ATTACHMENT v2'}), 'late attachment');

        const done = await waitState(d, task.id, 'completed', 'task to complete');
        c.equal(done.committed, true, 'completed task is committed');
        c.equal(done.downloadAvailable, true, 'completed task exposes a download');
        c.equal(done.phases.collect.state, 'done', 'collect phase done');
        c.equal(done.phases.pack.state, 'done', 'pack phase done');
        c.equal(done.phases.publish.state, 'done', 'publish phase done');
        c.equal(done.documentRevision, 4, 'published manifest keeps the captured revision');

        const dl = await d.call({op: 'download', taskId: task.id});
        c.equal(dl.status, 200, 'committed download is served');
        const entries = entriesToMap(dl.entries);
        const manifest = JSON.parse(entries.get('manifest.json'));
        c.equal(manifest.documentRevision, 4, 'ZIP manifest reports snapshot revision, not live revision');
        c.equal(entries.get('pages/page-1.txt'), '第一篇内容，引用 [[page-2]]', 'ZIP body is the v1 snapshot text');
        c.ok(entries.has('attachments/attachment-a.txt'), 'ZIP contains the v1 attachment');
        c.equal(entries.get('attachments/attachment-a.txt'), 'ATTACHMENT v1 contents', 'ZIP attachment bytes are the snapshot bytes');
        c.ok(!dl.entries.some((e) => e.name.includes('attachment-b')), 'late attachment is absent from the ZIP');
        c.ok(!dl.entries.some((e) => e.content.includes('SECOND VERSION BODY')), 'post-submit edit is absent from the ZIP');
        c.equal(manifest.pages.length, 2, 'ZIP manifest lists both snapshot pages (cross references resolved by id)');
        c.ok(manifest.pages[0].refs.includes('page-2'), 'cross reference recorded in manifest');

        // Downloading twice must return the same committed bytes.
        const again = await d.call({op: 'download', taskId: task.id});
        c.equal(again.status, 200, 'repeat download still served');
        c.equal(entriesToMap(again.entries).get('pages/page-1.txt'), '第一篇内容，引用 [[page-2]]', 'committed bytes are immutable');

        // Two tasks with the same display name must keep distinct identities and
        // download addresses, and a late-finishing older task must not overwrite
        // the newer one.
        const older = bodyOrThrow(await d.call({op: 'submit', docId, name: '同名'} ), 'submit older');
        const newer = bodyOrThrow(await d.call({op: 'submit', docId, name: '同名'}), 'submit newer');
        c.ok(older.id !== newer.id, 'same-name tasks receive different ids');
        c.ok(older.downloadUrl !== newer.downloadUrl, 'same-name tasks receive different download URLs');
        const newerDone = await waitState(d, newer.id, 'completed', 'newer completed');
        const olderDone = await waitState(d, older.id, 'completed', 'older completed');
        c.equal(newerDone.downloadAvailable, true, 'newer task download available');
        c.equal(olderDone.downloadAvailable, true, 'older task download stays available');
        const olderDl = await d.call({op: 'download', taskId: older.id});
        const newerDl = await d.call({op: 'download', taskId: newer.id});
        c.equal(JSON.parse(entriesToMap(olderDl.entries).get('manifest.json')).taskId, older.id, 'older download holds the older task');
        c.equal(JSON.parse(entriesToMap(newerDl.entries).get('manifest.json')).taskId, newer.id, 'newer download holds the newer task');

        // Page routes and the editor shell are reachable through the same handler.
        const page = await d.call({op: 'http', method: 'GET', path: '/'});
        c.equal(page.status, 200, 'editor page served');
        c.ok(page.body.includes('离线发布包'), 'editor page contains the task UI');
        const apiList = await d.call({op: 'http', method: 'GET', path: '/api/documents'});
        c.equal(JSON.parse(apiList.body).documents.length, 1, 'document list is visible for refresh');
      } finally {
        await d.shutdown();
      }
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      // Manual browser steps: submit with the "打包完成后暂停" / "原子改名之前暂停"
      // checkbox, watch the publishing phase freeze in the paused badge, click
      // 取消 in the task card, and confirm the task shows 已取消 and the
      // download link was never present.
      const d = await startDriver();
      try {
        await d.reset();
        const docId = await buildDoc(d, c, '取消演示');

        // (1) Before the rename: cancelling the paused task succeeds and all
        // temporary artifacts disappear.
        const paused = bodyOrThrow(await d.call({
          op: 'submit', docId, name: '取消演示', pauseAt: ['before-rename'],
        }), 'submit paused task');
        assertTaskShape(c, paused, 'paused task');
        const atPause = await waitState(d, paused.id, 'paused', 'task paused before rename');
        c.equal(atPause.pausedAt, 'before-rename', 'deterministic checkpoint reached');
        c.equal(atPause.phases.pack.state, 'done', 'pack finished before the pause');
        c.equal(atPause.phases.publish.state, 'paused', 'publish phase is genuinely paused');
        c.equal(atPause.downloadAvailable, false, 'nothing is downloadable while paused pre-rename');
        c.equal(d.list('staging').filter((n) => n.startsWith(paused.id)).length, 1, 'a private staged zip exists while paused pre-rename');
        c.equal(d.list('downloads').filter((n) => n === paused.id + '.zip').length, 0, 'the staged zip is not yet under downloads');

        const canceled = bodyOrThrow(await d.call({op: 'cancel', taskId: paused.id}), 'cancel paused task');
        c.equal(canceled.state, 'canceled', 'cancel before rename succeeds');
        c.equal(canceled.committed, false, 'cancelled task never committed');
        c.equal(canceled.downloadAvailable, false, 'cancelled task exposes no download');
        c.equal(canceled.phases.publish.state, 'canceled', 'publish phase reported canceled');
        const noDl = await d.call({op: 'download', taskId: paused.id});
        c.equal(noDl.status, 404, 'temporary package is not downloadable');
        c.ok(!fs.existsSync(d.p('downloads', paused.id + '.zip')), 'no published file exists for the canceled task');
        c.ok(d.list('snapshots').filter((n) => n === paused.id).length === 0, 'snapshot artifacts were cleaned');
        c.equal(d.list('staging').filter((n) => n.startsWith(paused.id)).length, 0, 'staging temp file was cleaned');

        // (2) Cancel during collect, using an actual pause at the first checkpoint.
        const early = bodyOrThrow(await d.call({
          op: 'submit', docId, name: '早取消', pauseAt: ['after-collect'],
        }), 'submit early task');
        const earlyPaused = await waitState(d, early.id, 'paused', 'early pause');
        c.equal(earlyPaused.phases.collect.state, 'done', 'collect completed at the early checkpoint');
        const earlyCanceled = bodyOrThrow(await d.call({op: 'cancel', taskId: early.id}), 'cancel early task');
        c.equal(earlyCanceled.state, 'canceled', 'cancel after collect succeeds');
        c.equal(earlyCanceled.phases.pack.state, 'pending', 'pack never ran');
        const earlyDl = await d.call({op: 'download', taskId: early.id});
        c.equal(earlyDl.status, 404, 'early-canceled package not downloadable');

        // (3) Snapshot vs later edits: rename, edit and delete after submit must
        // not change the task payload; the snapshot is captured at creation.
        // Pause before the rename so aggressive mutations land mid-pipeline too.
        const snapshotDoc = bodyOrThrow(await d.call({op: 'create_document', name: '快照文档'}), 'snapshot doc');
        const att = bodyOrThrow(await d.call({op: 'add_attachment', docId: snapshotDoc.id, name: 'keep.txt', content: 'SNAPSHOT ATTACHMENT'}), 'snapshot attachment');
        bodyOrThrow(await d.call({op: 'update_page', docId: snapshotDoc.id, pageId: 'page-1', body: 'SNAPSHOT BODY'}), 'snapshot body');
        const snapTask = bodyOrThrow(await d.call({op: 'submit', docId: snapshotDoc.id, name: '快照任务', pauseAt: ['before-rename']}), 'submit snapshot task');
        bodyOrThrow(await d.call({op: 'rename_document', docId: snapshotDoc.id, name: '改名后的文档'}), 'rename after submit');
        bodyOrThrow(await d.call({op: 'update_page', docId: snapshotDoc.id, pageId: 'page-1', body: 'LIVE EDIT AFTER SUBMIT'}), 'edit after submit');
        bodyOrThrow(await d.call({op: 'delete_attachment', docId: snapshotDoc.id, attachmentId: att.id}), 'delete attachment after submit');
        bodyOrThrow(await d.call({op: 'delete_page', docId: snapshotDoc.id, pageId: 'page-1'}), 'delete page after submit');
        bodyOrThrow(await d.call({op: 'delete_document', docId: snapshotDoc.id}), 'delete live document after submit');
        const snapPaused = await waitState(d, snapTask.id, 'paused', 'snapshot task paused before rename');
        c.equal(snapPaused.documentName, '快照文档', 'paused task still reports the submit-time document name');
        const snapCancel = bodyOrThrow(await d.call({op: 'cancel', taskId: snapTask.id}), 'cancel snapshot task');
        c.equal(snapCancel.state, 'canceled', 'cancel before rename works even after the live document was deleted');
        const noSnapDl = await d.call({op: 'download', taskId: snapTask.id});
        c.equal(noSnapDl.status, 404, 'cancelled snapshot task has no package');
        const docsAfter = JSON.parse((await d.call({op: 'http', method: 'GET', path: '/api/documents'})).body).documents;
        c.ok(!docsAfter.some((x) => x.id === snapshotDoc.id), 'live document really was deleted');
      } finally {
        await d.shutdown();
      }
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // Manual browser steps: submit an export, wait until the card shows
      // 已完成 + a download link; stop the Go server (Ctrl-C) and start it again
      // with the same -data directory, reopen the page: the completed task is
      // still listed and its download still works. Separately, interrupt a task
      // paused at 打包后, restart, and see it marked 已中断 with its artifacts
      // gone and no download.
      const d = await startDriver();
      try {
        await d.reset();
        const docId = await buildDoc(d, c, '重启演示');

        // Publish one task and make sure it survives a restart with its bytes.
        const published = bodyOrThrow(await d.call({op: 'submit', docId, name: '已发布'}), 'submit published');
        const pubDone = await waitState(d, published.id, 'completed', 'published task');
        c.equal(pubDone.committed, true, 'precondition: task is committed');
        const firstEntries = entriesToMap((await d.call({op: 'download', taskId: published.id})).entries);

        // Pause another task before the commit, then restart while it is paused.
        const pending = bodyOrThrow(await d.call({
          op: 'submit', docId, name: '未发布', pauseAt: ['after-pack'],
        }), 'submit pending');
        const pendingPaused = await waitState(d, pending.id, 'paused', 'pending paused');
        c.equal(pendingPaused.pausedAt, 'after-pack', 'pending task is paused after packing');
        c.ok(d.list('snapshots').includes(pending.id), 'pending task owns a snapshot before restart');
        c.ok(d.list('staging').some((n) => n.startsWith(pending.id)), 'pending task owns a staged zip before restart');

        const restarted = await restart(d);
        c.ok(restarted.ok, 'service restarted on the same data directory');

        const interrupted = await waitTask(d, pending.id, (t) => t.state === 'interrupted', 'pending task marked interrupted');
        c.equal(interrupted.state, 'interrupted', 'unpublished task is marked interrupted on restart');
        c.ok(interrupted.committed !== true, 'interrupted task is not committed');
        c.equal(interrupted.downloadAvailable, false, 'interrupted task has no download');
        c.ok(!d.list('snapshots').includes(pending.id), 'interrupted snapshot was cleaned on restart');
        c.equal(d.list('staging').filter((n) => n.startsWith(pending.id)).length, 0, 'interrupted staging zip was cleaned on restart');
        const interruptedDl = await d.call({op: 'download', taskId: pending.id});
        c.equal(interruptedDl.status, 404, 'interrupted package is not downloadable');

        // The committed task survives untouched.
        const pubAfter = await d.call({op: 'task', taskId: published.id});
        c.equal(pubAfter.body.state, 'completed', 'published task stays completed after restart');
        c.equal(pubAfter.body.downloadAvailable, true, 'published download still available after restart');
        const afterDl = await d.call({op: 'download', taskId: published.id});
        c.equal(afterDl.status, 200, 'published ZIP still served after restart');
        const afterEntries = entriesToMap(afterDl.entries);
        c.equal(afterEntries.get('pages/page-1.txt'), firstEntries.get('pages/page-1.txt'), 'published bytes unchanged after restart');

        // Cancel racing the commit point once the service is running again:
        // resume the paused task and immediately cancel it from another HTTP
        // call. The result must be exactly one of the two legal outcomes, and
        // whatever is reported must match the files on disk.
        const racing = bodyOrThrow(await d.call({
          op: 'submit', docId, name: '恢复后竞态', pauseAt: ['before-rename'],
        }), 'submit racing task');
        const racingPaused = await waitState(d, racing.id, 'paused', 'racing paused before rename');
        c.equal(racingPaused.committed, false, 'racing task is not committed while paused');
        const [resumeRes, cancelRes] = await Promise.all([
          d.call({op: 'resume', taskId: racing.id}),
          d.call({op: 'cancel', taskId: racing.id}),
        ]);
        const finalRacing = await waitTask(d, racing.id,
          (t) => t.state === 'completed' || t.state === 'canceled' || t.state === 'failed',
          'racing task settled');
        c.ok(['completed', 'canceled'].includes(finalRacing.state), 'race settles in committed or canceled state');
        const racingDl = await d.call({op: 'download', taskId: racing.id});
        if (finalRacing.state === 'completed') {
          c.equal(racingDl.status, 200, 'completed after race means the download exists');
          c.equal(entriesToMap(racingDl.entries).get('pages/page-1.txt'), '第一篇内容，引用 [[page-2]]', 'committed ZIP after race has snapshot bytes');
        } else {
          c.equal(racingDl.status, 404, 'canceled after race means no download exists');
        }
        const noFile = d.list('downloads').some((n) => n === racing.id + '.zip');
        c.equal(noFile, finalRacing.state === 'completed', 'on-disk download agrees with the reported state');

        // Cancelling an already-interrupted task still reports interrupted.
        const lateCancel = await d.call({op: 'cancel', taskId: pending.id});
        c.equal(lateCancel.body.state, 'interrupted', 'cancel on interrupted task does not resurrect it');

        // The service can accept new work after recovery.
        const fresh = bodyOrThrow(await d.call({op: 'submit', docId, name: '重启后新任务'}), 'submit after recovery');
        const freshDone = await waitState(d, fresh.id, 'completed', 'post-recovery task');
        c.equal(freshDone.state, 'completed', 'service works normally after recovery');
        c.ok(freshDone.downloadAvailable, 'post-recovery download available');
      } finally {
        await d.shutdown();
      }
    },
  },
];
