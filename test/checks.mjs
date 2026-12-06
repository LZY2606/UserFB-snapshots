// Required application checks. Each group drives the real implementation
// through the exact HTTP API handler used by server.mjs (in-process, so no
// socket is needed) and asserts observable outcomes.

import fs from 'node:fs';
import {Readable} from 'node:stream';
import {DialogHost} from '../src/engine.mjs';
import {createApi} from '../src/app.mjs';
import {runDemo} from '../src/demos.mjs';
import {createServer} from '../server.mjs';

function client() {
  const host = new DialogHost();
  const api = createApi(host);
  // Mimic the browser: POST /api/event with a JSON body string.
  const post = async (event) => {
    const res = await api.handle('POST', '/api/event', JSON.stringify({event}));
    if (res.status !== 200) throw new Error(res.body);
    return JSON.parse(res.body);
  };
  const get = async (path) => {
    const res = await api.handle('GET', path, '');
    return JSON.parse(res.body);
  };
  // Feed events in caller-specified order (the server still assigns the
  // arbitration sequence incrementally, so want/result preserve position).
  const feed = async (events, orders = []) => {
    const res = await api.handle(
      'POST',
      '/api/feed',
      JSON.stringify({events: events.map((e, i) => ({...e, order: orders[i] ?? i + 1}))}),
    );
    if (res.status !== 200) throw new Error(res.body);
    return JSON.parse(res.body);
  };
  return {host, api, post, get, feed};
}

async function openBase(post) {
  await post({type: 'window-open', id: 'A', label: '应用窗口 A'});
  await post({type: 'window-open', id: 'B', label: '应用窗口 B'});
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const {post, feed} = client();
      await openBase(post);

      // 1) Same-window unrelated requests are serial FIFO.
      let r = await post({type: 'request-create', requestId: 'p1', window: 'A', title: 'p1'});
      c.equal(r.result.ok, true, 'p1 accepted');
      r = await post({type: 'request-create', requestId: 'p2', window: 'A', title: 'p2'});
      let snap = r.state;
      const p1 = snap.requests.find((x) => x.id === 'p1');
      const p2 = snap.requests.find((x) => x.id === 'p2');
      c.equal(p1.state, 'active', 'p1 is the active head');
      c.equal(p2.state, 'queued', 'p2 waits behind p1');
      r = await post({type: 'click', requestId: 'p1', kind: 'confirm'});
      snap = r.state;
      c.equal(snap.requests.find((x) => x.id === 'p1').status, 'confirmed', 'p1 confirmed');
      c.equal(snap.requests.find((x) => x.id === 'p2').state, 'active', 'p2 activates after p1 settles');
      await post({type: 'click', requestId: 'p2', kind: 'confirm'});

      // 2) Explicit child nests inside its parent and returns normally.
      r = await post({
        type: 'request-create',
        requestId: 'p',
        window: 'A',
        title: '父请求',
        value: 'typed-by-user',
      });
      c.equal(r.result.ok, true, 'parent p created');
      await post({type: 'input', requestId: 'p', value: 'typed-by-user'});
      r = await post({
        type: 'request-create',
        requestId: 'h',
        window: 'A',
        parent: 'p',
        title: '帮助子框',
        value: 'child-draft',
      });
      c.equal(r.result.nestedIn, 'p', 'h nests under explicit parent p');
      snap = r.state;
      const child = snap.requests.find((x) => x.id === 'h');
      c.equal(child.state, 'active', 'explicit child runs while parent still open');
      c.equal(child.parent, 'p', 'child records its parent');

      r = await post({type: 'click', requestId: 'h', kind: 'confirm'});
      snap = r.state;
      const parent = snap.requests.find((x) => x.id === 'p');
      c.equal(parent.status, null, 'parent not settled when child closes');
      c.equal(parent.draft, 'typed-by-user', 'parent draft preserved across child');
      c.equal(parent.lastChildResult.status, 'confirmed', 'child result confirmed handed back');
      c.equal(parent.lastChildResult.requestId, 'h', 'child result identifies h');
      const childSettled = snap.requests.find((x) => x.id === 'h');
      c.equal(childSettled.status, 'confirmed', 'child settled confirmed');
      c.equal(childSettled.completed, 1, 'child completed exactly once');

      r = await post({type: 'click', requestId: 'p', kind: 'confirm'});
      c.equal(
        r.state.requests.find((x) => x.id === 'p').value,
        'typed-by-user',
        'parent continues and confirms its preserved draft',
      );

      // 3) materials/cases.json "normal": a->b, b->c, then c->a is a cycle.
      const {post: post2, feed: feed2} = client();
      await openBase(post2);
      const out = await feed2(
        [
          {type: 'request-create', requestId: 'a', window: 'A', value: 'a-draft'},
          {type: 'request-create', requestId: 'b', window: 'B', value: 'b-draft'},
          {type: 'request-create', requestId: 'c', window: 'A', parent: 'a', value: 'c-draft'},
          {type: 'input', requestId: 'c', value: 'c-draft'},
          {type: 'wait', from: 'a', to: 'b'},
          {type: 'wait', from: 'b', to: 'c'},
          {type: 'wait', from: 'c', to: 'a'},
        ],
        [1, 2, 3, 4, 5, 6, 7],
      );
      const waitResult = out.results[6];
      c.equal(waitResult.ok, false, 'cycle-forming wait rejected');
      c.equal(waitResult.outcome, 'rejected-cycle', 'wait rejection is explicit');
      c.equal(waitResult.cycle.join('→'), 'a→b→c→a', 'full cycle a→b→c→a displayed');
      const edgeKeys = out.state.edges.map((e) => `${e.from}->${e.to}`);
      c.ok(edgeKeys.join(',') === 'a->b,b->c', 'only the new c->a edge is rejected');
      c.equal(out.state.requests.find((x) => x.id === 'c').draft, 'c-draft', 'c draft preserved');
      c.ok(out.state.requests.find((x) => x.id === 'c').status === null, 'c remains open');
      c.ok(out.state.requests.find((x) => x.id === 'a').status === null, 'a remains open');
      c.ok(out.state.requests.find((x) => x.id === 'b').status === null, 'b remains open');
      c.equal(out.state.lastCycle.cycle.length, 4, 'cycle closes back to its origin');
      c.equal(out.state.lastCycle.cycle.join('→'), 'a→b→c→a', 'displayed cycle is the full loop');
      c.equal(out.results[6].draftPreserved, 'c-draft', 'rejected wait reports preserved draft');
      c.equal(out.results[6].state, 'active', 'rejected wait leaves the requester active');

      // A same-window wait on a queued sibling is an implicit serial deadlock
      // even though no explicit wait edge exists yet.
      const {post: post3} = client();
      await post3({type: 'window-open', id: 'A'});
      await post3({type: 'request-create', requestId: 'x', window: 'A'});
      await post3({type: 'request-create', requestId: 'y', window: 'A'});
      const dw = await post3({type: 'wait', from: 'x', to: 'y'});
      c.equal(dw.result.outcome, 'rejected-cycle', 'same-window queued wait rejected as deadlock');
      c.equal(dw.result.cycle.join('→'), 'y→x→y', 'implicit serial edge included in cycle');
      c.equal(dw.state.requests.find((r) => r.id === 'x').state, 'active', 'requester x left untouched');
      c.equal(dw.state.edges.length, 0, 'no partial wait edge registered');

      // 4) The UI is wired to two application windows and the same API.
      const indexHtml = fs.readFileSync('public/index.html', 'utf8');
      const uiJs = fs.readFileSync('public/ui.js', 'utf8');
      c.ok(indexHtml.includes('id="windows"'), 'UI renders windows container');
      c.ok(uiJs.includes("id: 'A'") && uiJs.includes("id: 'B'"), 'UI has two application windows A/B');
      c.ok(uiJs.includes('/api/event'), 'UI routes clicks through the server API');
      c.ok(!/\b(alert|confirm|prompt)\s*\(/.test(uiJs), 'UI uses no native dialog APIs');
      const serverSrc = fs.readFileSync('server.mjs', 'utf8');
      c.ok(!/\b(alert|confirm|prompt)\s*\(/.test(serverSrc), 'server uses no native dialog APIs');

      // 5) The real HTTP listener (same one server.mjs starts) serves the
      //    page and the API, proving the browser path end to end.
      const {server} = createServer();
      const httpCall = (method, url, body) =>
        new Promise((resolve) => {
          const req = Readable.from(body ? [Buffer.from(body)] : []);
          req.method = method;
          req.url = url;
          req.headers = {};
          const res = {
            status: 0,
            writeHead(status) {
              this.status = status;
            },
            end(payload) {
              resolve({status: this.status, body: String(payload)});
            },
          };
          server.emit('request', req, res);
        });
      const page = await httpCall('GET', '/');
      c.equal(page.status, 200, 'server serves index.html');
      c.ok(page.body.includes('id="windows"'), 'served page contains the two-window UI');
      const health = await httpCall('GET', '/api/health');
      c.equal(JSON.parse(health.body).ok, true, 'server health endpoint works');
      const opened = await httpCall(
        'POST',
        '/api/event',
        JSON.stringify({event: {type: 'window-open', id: 'A', label: '应用窗口 A'}}),
      );
      c.equal(JSON.parse(opened.body).result.ok, true, 'server applies events over HTTP');

      // The demo the browser buttons replay must reach the same conclusion.
      const demo = runDemo('nested');
      c.equal(
        demo.state.requests.find((x) => x.id === 'p').lastChildResult.status,
        'confirmed',
        'browser demo "嵌套正常返回" returns child result to parent',
      );
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const {post} = client();
      await openBase(post);

      // materials/cases.json "counterexample": child c of parent p, child result cancel.
      let r = await post({type: 'request-create', requestId: 'p', window: 'A', title: '父框'});
      c.equal(r.result.ok, true, 'parent p created');
      await post({type: 'input', requestId: 'p', value: 'original-input'});
      r = await post({
        type: 'request-create',
        requestId: 'c',
        window: 'A',
        parent: 'p',
        title: '子框',
        value: 'child-input',
      });
      c.equal(r.result.nestedIn, 'p', 'child c nests under p');
      r = await post({type: 'click', requestId: 'c', kind: 'cancel'});
      let snap = r.state;
      const parent = snap.requests.find((x) => x.id === 'p');
      const child = snap.requests.find((x) => x.id === 'c');
      c.equal(child.status, 'cancelled', 'child c cancelled, not confirmed');
      c.equal(parent.lastChildResult.status, 'cancelled', 'parent receives a cancellation, not a confirmation');
      c.equal(parent.lastChildResult.reason, 'user-cancel', 'cancellation reason is distinguishable');
      c.equal(parent.status, null, 'cancellation does not confirm the parent');
      c.equal(parent.draft, 'original-input', 'parent original input preserved');
      c.ok(parent.value == null, 'parent has no confirmed value from the child cancel');

      // Parent can then be confirmed on its own preserved draft.
      r = await post({type: 'click', requestId: 'p', kind: 'confirm'});
      c.equal(r.state.requests.find((x) => x.id === 'p').value, 'original-input', 'parent confirms preserved input');

      // Cross-window: closing a window cancels only requests it owns; the
      // waiter gets dependency-cancelled, never confirmed.
      const {post: post2} = client();
      await openBase(post2);
      await post2({type: 'request-create', requestId: 'p', window: 'A'});
      await post2({type: 'input', requestId: 'p', value: 'p-draft'});
      await post2({type: 'request-create', requestId: 'q', window: 'B'});
      await post2({type: 'input', requestId: 'q', value: 'q-draft'});
      await post2({type: 'request-create', requestId: 'r', window: 'B'});
      r = await post2({type: 'wait', from: 'q', to: 'p'});
      c.equal(r.result.ok, true, 'q registers wait edge q->p');
      const close = await post2({type: 'window-close', window: 'A'});
      c.equal(close.result.cancelled.join(','), 'p', 'only window A owned request p is cancelled');
      snap = close.state;
      const q = snap.requests.find((x) => x.id === 'q');
      c.equal(q.status, 'cancelled', 'waiter q cancelled');
      c.equal(q.reason, 'dependency-cancelled', 'waiter gets distinguishable dependency-cancelled reason');
      c.ok(q.status !== 'confirmed', 'cancellation is never treated as confirmation');
      c.equal(q.draft, 'q-draft', 'waiter draft preserved');
      c.equal(snap.requests.find((x) => x.id === 'r').state, 'active', 'unrelated request r is unaffected');
      c.equal(snap.windows.find((w) => w.id === 'B').open, true, 'other window remains open');
      c.equal(snap.edges.length, 0, 'wait edge removed when dependency settles');

      // Closing a window also cancels its own open child without touching the parent's draft semantics.
      const demo = runDemo('close');
      const dp = demo.state.requests.find((x) => x.id === 'p');
      const dpc = demo.state.requests.find((x) => x.id === 'pc');
      c.equal(dp.status, 'cancelled', 'window close cancels owned parent');
      c.equal(dpc.status, 'cancelled', 'window close cancels owned open child');
      c.equal(demo.state.requests.find((x) => x.id === 'q').reason, 'dependency-cancelled', 'close demo waiter cancelled');
      c.equal(demo.state.requests.find((x) => x.id === 'r').reason, null, 'close demo unrelated request not cancelled');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // materials/cases.json "recovery": server sequence 1 timeout, 2 confirm.
      const {feed} = client();
      const out = await feed(
        [
          {type: 'window-open', id: 'A', label: '应用窗口 A'},
          {type: 'request-create', requestId: 'r', window: 'A', value: 'draft-before-timeout'},
          {type: 'input', requestId: 'r', value: 'draft-before-timeout'},
          {type: 'timeout', requestId: 'r'},
          {type: 'click', requestId: 'r', kind: 'confirm'},
        ],
        [1, 2, 3, 4, 5],
      );
      const req = out.state.requests.find((x) => x.id === 'r');
      c.equal(req.status, 'timedout', 'timeout at seq 4 settles r');
      c.equal(req.reason, 'timeout', 'outcome reason is timeout');
      c.equal(req.completed, 1, 'r completes exactly once');
      c.equal(req.resultSeq, 4, 'timeout sequence recorded as the settling event');
      c.equal(req.draft, 'draft-before-timeout', 'draft preserved after timeout');
      c.ok(req.value == null, 'late confirm did not commit a value');
      c.equal(req.ignored.length, 1, 'late click recorded as ignored');
      c.equal(req.ignored[0].reason, 'already-settled', 'late click ignored because already settled');
      c.equal(out.results[4].outcome, 'ignored', 'click result is ignored, no second completion');

      // Ordering is decided by server sequence, not arrival order: a click
      // numbered earlier than a timeout wins.
      const {feed: feed2} = client();
      const out2 = await feed2(
        [
          {type: 'window-open', id: 'A'},
          {type: 'request-create', requestId: 'r', window: 'A', value: 'clicked-draft'},
          {type: 'timeout', requestId: 'r'},
          {type: 'click', requestId: 'r', kind: 'confirm'},
        ],
        [1, 2, 3, 2.5], // click sorts before the timeout
      );
      const req2 = out2.state.requests.find((x) => x.id === 'r');
      c.equal(req2.status, 'confirmed', 'earlier click by server seq wins');
      c.equal(req2.completed, 1, 'still exactly one completion');
      c.equal(req2.resultSeq, 3, 'click seq recorded as settling event');
      c.equal(req2.ignored[0]?.type, 'timeout', 'later timeout ignored');
      c.equal(req2.ignored[0]?.seq, 4, 'later timeout carries the higher server seq');
      c.equal(req2.value, 'clicked-draft', 'confirmed value comes from preserved draft');

      // A settled request ignores every further live event, including cancel.
      const {post} = client();
      await post({type: 'window-open', id: 'A'});
      await post({type: 'request-create', requestId: 'x', window: 'A'});
      await post({type: 'timeout', requestId: 'x'});
      let r = await post({type: 'click', requestId: 'x', kind: 'confirm'});
      c.equal(r.result.outcome, 'ignored', 'live late confirm ignored');
      r = await post({type: 'click', requestId: 'x', kind: 'cancel'});
      c.equal(r.result.outcome, 'ignored', 'live late cancel ignored');
      const x = r.state.requests.find((q) => q.id === 'x');
      c.equal(x.status, 'timedout', 'status remains timedout');
      c.equal(x.completed, 1, 'no duplicate completion from live events');
      c.equal(x.ignored.length, 2, 'both late clicks recorded');

      // Demo replay mirrors the same arbitration.
      const demo = runDemo('late');
      c.equal(demo.state.requests.find((q) => q.id === 'r').status, 'timedout', 'late demo ends timedout');
      c.equal(demo.state.requests.find((q) => q.id === 'r').completed, 1, 'late demo one completion');
      c.ok(demo.state.requests.find((q) => q.id === 'r').ignored.length >= 2, 'late demo logs ignored clicks');
    },
  },
];
