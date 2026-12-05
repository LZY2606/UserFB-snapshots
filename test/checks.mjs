// Real application checks: compile the Java server, start it, and drive the
// public HTTP API exactly as the browser UI does.
// Groups: normal / counterexample / recovery (see materials/cases.json).
import {spawn, spawnSync} from 'node:child_process';
import fs from 'node:fs';

const PORT = 8199;
const BASE = `http://127.0.0.1:${PORT}`;
let server = null;

async function ensureServer() {
  if (server) return;
  fs.rmSync('build/classes', {recursive: true, force: true});
  const compile = spawnSync('javac', ['-encoding', 'utf-8', '-d', 'build/classes',
    'src/server/Json.java', 'src/server/Model.java', 'src/server/ModelServer.java'],
    {encoding: 'utf8'});
  if (compile.status !== 0) throw new Error('javac failed:\n' + compile.stderr);
  server = spawn('java', ['-cp', 'build/classes', 'server.ModelServer'],
    {env: {...process.env, PORT: String(PORT)}, stdio: ['ignore', 'pipe', 'pipe']});
  process.on('exit', () => { try { server.kill(); } catch {} });
  const deadline = Date.now() + 30000;
  for (;;) {
    try {
      const r = await fetch(BASE + '/api/model');
      if (r.ok) return;
    } catch {}
    if (Date.now() > deadline) throw new Error('server did not start');
    await new Promise(r => setTimeout(r, 200));
  }
}

async function api(method, path, body) {
  const res = await fetch(BASE + path, {
    method,
    headers: {'content-type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body)
  });
  return {status: res.status, body: await res.json()};
}

async function model() {
  return (await api('GET', '/api/model')).body;
}

function obj(m, id) {
  return m.objects.find(o => o.id === id);
}

function refTarget(m, id, slot) {
  const o = obj(m, id);
  const r = o && o.refs.find(r => r.slot === slot);
  return r ? r.target : undefined;
}

export const checks = [
  {
    // materials "normal": owns p->a, refs b->a, delete p
    // => closure {p,a}; b survives and its reference must be resolved.
    name: 'normal',
    async run(c) {
      await ensureServer();
      c.equal((await api('POST', '/api/create', {id: 'n-p', type: 'page', name: 'P'})).status, 200, 'create n-p');
      c.equal((await api('POST', '/api/create', {id: 'n-a', type: 'style', name: 'A', parent: 'n-p'})).status, 200, 'create n-a owned by n-p');
      c.equal((await api('POST', '/api/create', {id: 'n-b', type: 'control', name: 'B', refs: [{slot: 'style', target: 'n-a'}]})).status, 200, 'create n-b referencing n-a');

      const prev = await api('POST', '/api/delete/preview', {id: 'n-p'});
      c.equal(prev.status, 200, 'preview ok');
      c.equal([...prev.body.closure].sort(), ['n-a', 'n-p'], 'closure is p plus owned descendant a');
      c.equal(prev.body.dangling.length, 1, 'one dangling reference');
      c.equal(prev.body.dangling[0].from, 'n-b', 'survivor n-b still points into the closure');
      c.equal(prev.body.dangling[0].target, 'n-a', 'dangling target is n-a');

      const early = await api('POST', '/api/delete/commit', {planId: prev.body.planId, resolutions: []});
      c.equal(early.status, 409, 'commit rejected while a dangling reference is unresolved');
      c.ok(obj(await model(), 'n-p'), 'failed commit left the model untouched');

      const commit = await api('POST', '/api/delete/commit', {
        planId: prev.body.planId,
        resolutions: [{from: 'n-b', slot: 'style', action: 'disconnect'}]
      });
      c.equal(commit.status, 200, 'commit succeeds once all dangling references are resolved');
      c.equal([...commit.body.deleted].sort(), ['n-a', 'n-p'], 'commit reports the deleted closure');
      c.equal(commit.body.refUpdates.length, 1, 'commit reports the reference update');

      let m = await model();
      c.ok(!obj(m, 'n-p') && !obj(m, 'n-a'), 'closure objects are gone');
      c.ok(obj(m, 'n-b'), 'referencing survivor n-b is alive');
      c.equal(refTarget(m, 'n-b', 'style'), null, 'survivor reference was disconnected');

      const undo = await api('POST', '/api/undo', {});
      c.equal(undo.status, 200, 'undo succeeds');
      m = await model();
      c.ok(obj(m, 'n-p') && obj(m, 'n-a'), 'undo restored original identities');
      c.equal(obj(m, 'n-a').parent, 'n-p', 'undo restored the ownership edge');
      c.equal(refTarget(m, 'n-b', 'style'), 'n-a', 'undo restored the survivor reference');
    }
  },
  {
    // materials "counterexample": redirect_type [style, page]
    // => a style slot cannot be redirected to a page; commit must fail and
    //    leave the model unchanged.
    name: 'counterexample',
    async run(c) {
      await ensureServer();
      await api('POST', '/api/create', {id: 'cx-q', type: 'page', name: 'Q'});
      await api('POST', '/api/create', {id: 'cx-d', type: 'style', name: 'D', parent: 'cx-q'});
      await api('POST', '/api/create', {id: 'cx-c', type: 'control', name: 'C', refs: [{slot: 'style', target: 'cx-d'}]});
      await api('POST', '/api/create', {id: 'cx-page', type: 'page', name: 'OtherPage'});

      const prev = await api('POST', '/api/delete/preview', {id: 'cx-q'});
      c.equal(prev.status, 200, 'preview ok');
      c.equal(prev.body.dangling.length, 1, 'cx-c.style dangles');
      c.ok(!prev.body.dangling[0].candidates.includes('cx-page'),
        'a page is not offered as a compatible redirect target for a style slot');

      const bad = await api('POST', '/api/delete/commit', {
        planId: prev.body.planId,
        resolutions: [{from: 'cx-c', slot: 'style', action: 'redirect', target: 'cx-page'}]
      });
      c.equal(bad.status, 409, 'redirecting a style slot to a page is rejected');
      c.equal(bad.body.error, 'INCOMPATIBLE_TYPE', 'rejection is a type incompatibility');

      const m = await model();
      c.ok(obj(m, 'cx-q') && obj(m, 'cx-d'), 'rejected commit deleted nothing');
      c.equal(refTarget(m, 'cx-c', 'style'), 'cx-d', 'rejected commit left references untouched');

      const ghost = await api('POST', '/api/delete/commit', {
        planId: prev.body.planId,
        resolutions: [{from: 'cx-c', slot: 'style', action: 'redirect', target: 'no-such'}]
      });
      c.equal(ghost.status, 409, 'redirecting to a missing object is rejected too');
    }
  },
  {
    // materials "recovery": preview_revision 1 vs model_revision 2
    // => a stale plan is rejected and the closure recomputed; undo refuses to
    //    overwrite an id that a later create has taken.
    name: 'recovery',
    async run(c) {
      await ensureServer();
      await api('POST', '/api/create', {id: 'r-root', type: 'page', name: 'R'});
      await api('POST', '/api/create', {id: 'r-x', type: 'control', name: 'X', parent: 'r-root'});

      const prev1 = await api('POST', '/api/delete/preview', {id: 'r-root'});
      c.equal(prev1.status, 200, 'first preview ok');
      const revAtPreview = prev1.body.revision;
      c.equal([...prev1.body.closure].sort(), ['r-root', 'r-x'], 'initial closure has two nodes');

      // model changes while the user is still deciding
      await api('POST', '/api/create', {id: 'r-y', type: 'control', name: 'Y', parent: 'r-root'});
      const m2 = await model();
      c.ok(m2.revision > revAtPreview, 'model revision advanced after the preview');

      const stale = await api('POST', '/api/delete/commit', {planId: prev1.body.planId, resolutions: []});
      c.equal(stale.status, 409, 'stale plan is rejected');
      c.equal(stale.body.error, 'STALE_PLAN', 'rejection is reported as a stale plan');
      c.ok(obj(await model(), 'r-root'), 'stale commit deleted nothing');

      const prev2 = await api('POST', '/api/delete/preview', {id: 'r-root'});
      c.equal(prev2.body.revision, m2.revision, 'recomputed plan binds the current revision');
      c.equal([...prev2.body.closure].sort(), ['r-root', 'r-x', 'r-y'],
        'recomputed closure includes the node attached after the first preview');

      const commit = await api('POST', '/api/delete/commit', {planId: prev2.body.planId, resolutions: []});
      c.equal(commit.status, 200, 'fresh plan commits');
      let m = await model();
      c.ok(!obj(m, 'r-root') && !obj(m, 'r-x') && !obj(m, 'r-y'), 'whole recomputed closure deleted');

      // a later create takes an id that undo would restore
      await api('POST', '/api/create', {id: 'r-x', type: 'control', name: 'X-reborn'});
      const undo = await api('POST', '/api/undo', {});
      c.equal(undo.status, 409, 'undo refused because an id is occupied again');
      c.equal(undo.body.error, 'UNDO_CONFLICT', 'refusal is reported as an undo conflict');
      m = await model();
      c.equal(obj(m, 'r-x').name, 'X-reborn', 'the occupying object was not overwritten');
      c.ok(!obj(m, 'r-root'), 'undo did not partially restore the deleted set');
    }
  }
];
