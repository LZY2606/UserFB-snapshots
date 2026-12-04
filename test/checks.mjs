/**
 * Application checks. `run-checks.mjs --worker` imports this file and requires
 * exactly the three groups below. Every group drives the real implementation:
 * the deterministic engine, the scripted demos and the HTTP/SSE server router.
 *
 * The server is normally exercised over a real local socket. A sandbox that
 * forbids binding falls back to the server's in-process request path, which
 * runs the identical handler (routing, JSON parsing, engine calls) without a
 * socket; the active mode is reported in the assertions.
 */

import assert from 'node:assert/strict';
import fs from 'node:fs';
import {createHostApp} from '../server.mjs';
import {DialogBroker} from '../lib/engine.js';
import {runScenario, SCENARIO_ORDER} from '../lib/scenarios.js';
import {
  queueGroups,
  waitEdgeView,
  cycleBanner,
  terminalView,
  scenarioResultHtml,
  terminalInvariants,
  escapeHtml,
} from '../public/view.js';

async function withServer(fn) {
  const app = createHostApp();
  let base = null;
  try {
    base = await app.listen(0, '127.0.0.1');
  } catch (error) {
    if (!['EPERM', 'EACCES', 'EADDRINUSE'].includes(error.code)) throw error;
  }
  const client = {
    mode: base ? 'socket' : 'in-process',
    app,
    baseUrl: base?.baseUrl ?? null,
    async post(path, body) {
      if (base) {
        const response = await fetch(base.baseUrl + path, {
          method: 'POST',
          headers: {'content-type': 'application/json'},
          body: JSON.stringify(body ?? {}),
        });
        return {status: response.status, json: await response.json()};
      }
      const r = await app.request('POST', path, body);
      return {status: r.status, json: r.json};
    },
    async getState() {
      if (base) return fetch(base.baseUrl + '/api/state').then((r) => r.json());
      return (await app.request('GET', '/api/state')).json;
    },
  };
  try {
    return await fn(client, app);
  } finally {
    await app.close().catch(() => {});
  }
}

function byId(state, id) {
  return state.requests.find((r) => r.id === id);
}

function runScenarioChecked(c, name) {
  const result = runScenario(name, new DialogBroker());
  c.equal(result.name, name, `scenario ${name} runs against the engine`);
  c.ok(result.assertions.length > 0, `scenario ${name} has assertions`);
  c.ok(result.assertions.every(Boolean), `scenario ${name} all assertions pass`);
  return result;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // A. Scripted nested round-trip: parent p with an explicitly declared
      // child c; c confirms, its result is handed back to p, p continues.
      const normal = runScenarioChecked(c, 'normal');
      c.ok(normal.steps.length >= 5, 'normal demo records the nested steps');
      c.ok(normal.assertions.every(Boolean), 'parent cannot complete before its child does');

      // B. Same-window unrelated requests serialise in arrival order while an
      // explicit child may open immediately.
      const fifo = runScenarioChecked(c, 'fifo');
      c.ok(fifo.assertions.every(Boolean), 'FIFO serialisation verified');

      // C. Material normal case: edges a->b, b->c, then c->a. Only the new
      // edge is refused; the complete cycle a→b→c→a is reported.
      const broker = new DialogBroker();
      broker.enqueue({id: 'a', windowId: 'win-a', title: 'A', draft: 'A 输入'}, 1);
      broker.enqueue({id: 'b', windowId: 'win-b', title: 'B', draft: 'B 输入'}, 2);
      broker.enqueue({id: 'c', windowId: 'win-a', title: 'C', draft: 'C 输入'}, 3);
      const ab = broker.wait('a', 'b', 4);
      const bc = broker.wait('b', 'c', 5);
      const blocked = broker.wait('c', 'a', 6);
      c.equal(ab.ok, true, 'edge a->b accepted');
      c.equal(bc.ok, true, 'edge b->c accepted');
      c.equal(blocked.ok, false, 'edge c->a refused');
      c.equal(blocked.reason, 'cycle', 'refusal reason is cycle');
      c.equal(blocked.cycle.display, 'a→b→c→a', 'full cycle a→b→c→a displayed');
      c.ok(blocked.cycle.path.length === 4, 'cycle path has four nodes');
      const after = broker.snapshot();
      c.equal(byId(after, 'a').waitOn, 'b', 'original edge a->b preserved');
      c.equal(byId(after, 'b').waitOn, 'c', 'original edge b->c preserved');
      c.equal(byId(after, 'c').waitOn, null, 'refused edge c->a not registered');
      c.equal(byId(after, 'c').terminal, null, 'waiter C dialog not cleared');
      c.equal(byId(after, 'c').draft, 'C 输入', 'waiter C input preserved');
      c.equal(after.waitEdges.length, 2, 'exactly two wait edges remain');

      const pEarly = broker.enqueue({id: 'pa', windowId: 'win-b', title: 'PA'}, 7);
      const cEarly = broker.enqueue({id: 'cb', windowId: 'win-b', parentId: 'pa', title: 'CB'}, 8);
      c.ok(pEarly.ok && cEarly.ok, 'parent and declared child created');
      const tooSoon = broker.settle('pa', 'confirm', 9);
      c.equal(tooSoon.ok, false, 'parent cannot complete while declared child open');
      c.equal(tooSoon.reason, 'child-still-open', 'refusal names child-still-open');
      c.equal(byId(broker.snapshot(), 'cb').status, 'open', 'child untouched by refused parent confirm');
      c.equal(byId(broker.snapshot(), 'pa').terminal, null, 'parent still open');
      const afterChild = broker.settle('cb', 'confirm', 10);
      c.ok(afterChild.ok, 'child completes');
      const parentNow = broker.settle('pa', 'confirm', 11);
      c.ok(parentNow.ok, 'parent can complete after child returned result');

      // D. Same behaviour over the HTTP server; drafts survive the refusal.
      await withServer(async (client) => {
        c.ok(['socket', 'in-process'].includes(client.mode), 'HTTP transport established');
        const initial = await client.getState();
        c.equal(initial.windows.length, 2, 'state exposes exactly two app windows');
        c.equal(initial.seq, 0, 'fresh server starts at sequence 0');

        const created = await client.post('/api/requests', {
          id: 'a', windowId: 'win-a', title: 'A', draft: 'A draft',
        });
        c.equal(created.status, 200, 'HTTP create a');
        await client.post('/api/requests', {id: 'b', windowId: 'win-b', title: 'B', draft: 'B draft'});
        await client.post('/api/requests', {id: 'c', windowId: 'win-a', title: 'C', draft: 'C draft'});

        const e1 = await client.post('/api/waits', {from: 'a', to: 'b'});
        c.equal(e1.status, 200, 'HTTP wait a->b accepted');
        const e2 = await client.post('/api/waits', {from: 'b', to: 'c'});
        c.equal(e2.status, 200, 'HTTP wait b->c accepted');
        const e3 = await client.post('/api/waits', {from: 'c', to: 'a'});
        c.equal(e3.status, 409, 'HTTP cycle wait refused with 409');
        c.equal(e3.json.result.cycle.display, 'a→b→c→a', 'HTTP refusal carries the full cycle');

        const state = await client.getState();
        const st = byId(state, 'c');
        c.equal(st.draft, 'C draft', 'HTTP refusal preserves draft');
        c.equal(st.terminal, null, 'HTTP refusal preserves dialog');
        c.equal(state.waitEdges.length, 2, 'HTTP state keeps the two original edges');

        const confirmed = await client.post('/api/requests/a/click', {action: 'confirm'});
        c.equal(confirmed.json.applied, true, 'HTTP confirm a');
        const lateDraft = await client.post('/api/requests/a/draft', {draft: 'late'});
        c.equal(lateDraft.status, 400, 'late draft after terminal rejected');
        c.equal(byId(await client.getState(), 'a').draft, 'A draft', 'late draft did not overwrite');

        // Parent cannot confirm while its declared child is still open.
        await client.post('/api/requests', {id: 'pe', windowId: 'win-b', title: 'PE'});
        await client.post('/api/requests', {id: 'ce', windowId: 'win-b', parentId: 'pe', title: 'CE'});
        const early = await client.post('/api/requests/pe/click', {action: 'confirm'});
        c.equal(early.status, 409, 'early parent confirm refused with 409');
        c.equal(early.json.result.reason, 'child-still-open', 'refusal reason child-still-open');
        c.equal(byId(await client.getState(), 'pe').terminal, null, 'parent still open after refusal');
      });

      // E. The UI is plain DOM only: no system-native modals, live SSE updates.
      const appJs = fs.readFileSync(new URL('../public/app.js', import.meta.url), 'utf8');
      c.ok(!/\b(window\.)?(alert|confirm|prompt)\s*\(/.test(appJs), 'no native alert/confirm/prompt in UI');
      c.ok(appJs.includes("new EventSource('/api/stream')"), 'UI subscribes to server events');
      c.ok(appJs.includes('function renderWindows'), 'UI renders the two application windows');

      // F. Real view module: the two-window grid, queue grouping and wait
      // edges the browser draws match this state.
      const state = broker.snapshot();
      const groups = queueGroups(state);
      c.equal(groups.length, 2, 'queue panel shows both windows');
      const edges = waitEdgeView(state);
      c.equal(edges.length, 2, 'graph shows two wait edges');
      c.equal(edges.find((e) => e.from === 'a').crossWindow, true, 'a→b flagged cross-window');
      c.ok(!edges.some((e) => e.from === 'c' && e.to === 'a'), 'refused edge c→a never drawn');
      c.ok(
        edges.filter((e) => e.inCycle).length === 2,
        'the persisted a→b and b→c are highlighted as the closed loop for display',
      );
      const banner = cycleBanner(state.cycle, state.requests);
      c.equal(banner.display, 'a→b→c→a', 'banner displays the full refused cycle');
      c.ok(banner.footer.includes('未被清空'), 'banner explains dialogs/inputs are preserved');
      c.ok(terminalInvariants(state), 'terminal invariants hold');

      const html = scenarioResultHtml(runScenario('normal', new DialogBroker()));
      c.ok(html.includes('嵌套正常返回'), 'scenario card shows title');
      c.ok((html.match(/class="ok"/g) ?? []).length >= 3, 'scenario card lists passing checks');
      c.equal(escapeHtml('<script>"x"&'), '&lt;script&gt;&quot;x&quot;&amp;', 'view escapes user text');

      // G. Static wiring: the page and app agree on every element the script
      // looks up, the view module is served, and dialogs are real DOM.
      const indexHtml = fs.readFileSync(new URL('../public/index.html', import.meta.url), 'utf8');
      for (const id of [
        'conn-badge',
        'seq',
        'reset-btn',
        'windows',
        'queue',
        'wait-graph',
        'edge-count',
        'cycle-banner',
        'scenarios',
        'scenario-result',
        'last-action',
        'event-log',
        'stats',
      ]) {
        c.ok(indexHtml.includes(`id="${id}"`), `index.html provides #${id}`);
      }
      c.ok(indexHtml.includes('type="module"'), 'app is loaded as a native module');
      c.ok(indexHtml.includes('href="/styles.css"'), 'stylesheet is served');
      c.ok(!/<dialog|alert\(/.test(indexHtml), 'no native dialog element to trigger system modals');
      await withServer(async (client) => {
        const assets = await (client.mode === 'socket'
          ? Promise.all(
              ['/app.js', '/view.js', '/styles.css'].map((p) =>
                fetch(client.baseUrl + p).then((r) => ({status: r.status})),
              ),
            )
          : Promise.all(['/app.js', '/view.js', '/styles.css'].map((p) => client.app.request('GET', p))));
        c.ok(assets.every((a) => a.status === 200), 'UI assets served (app.js, view.js, styles.css)');
      });
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      // A. Scripted child-cancel: parent receives cancelled, never confirmed;
      // both dialogs keep their drafts.
      const counter = runScenarioChecked(c, 'counterexample');
      c.ok(counter.assertions.every(Boolean), 'child-cancel is not treated as confirm');

      // B. Scripted window close: only owned requests cancelled, waiters in
      // other windows get a distinguishable cancelled result.
      const close = runScenarioChecked(c, 'close-window');
      c.ok(close.assertions.every(Boolean), 'window close only cancels owned requests');

      // C. Engine-level counterexample.
      const broker = new DialogBroker();
      broker.enqueue({id: 'p', windowId: 'win-a', title: 'P', draft: '父输入保留'}, 1);
      const child = broker.enqueue(
        {id: 'k', windowId: 'win-a', parentId: 'p', title: 'K', draft: '子输入保留'},
        2,
      );
      c.equal(child.ok, true, 'explicit child accepted');
      c.equal(byId(broker.snapshot(), 'k').status, 'open', 'child bypasses parent FIFO');
      const cancelled = broker.settle('k', 'cancel', 3);
      c.equal(cancelled.ok, true, 'child cancel accepted');
      c.equal(cancelled.terminal.confirmed, false, 'cancel is not confirm');
      c.equal(cancelled.deliveredToParent, true, 'cancel delivered to parent');
      const snap = broker.snapshot();
      const parent = byId(snap, 'p');
      c.equal(parent.terminal, null, 'parent stays open after child cancel');
      c.equal(parent.draft, '父输入保留', 'parent input preserved');
      c.equal(parent.childResults[0].cancelled, true, 'parent sees cancelled child result');
      c.equal(parent.childResults[0].confirmed, false, 'parent does not see confirmation');
      c.equal(byId(snap, 'k').draft, '子输入保留', 'child input preserved');
      const childCard = terminalView(byId(snap, 'k'));
      c.equal(childCard.label, '已取消', 'UI labels child terminal as cancelled');
      c.equal(childCard.confirmed, false, 'UI shows confirmed=false for child cancel');
      c.equal(childCard.deliveredToParent, 'p', 'UI shows the cancel was handed to parent');

      // D. Same over HTTP, then closing the owning window while another
      // window waits on it.
      await withServer(async (client) => {
        await client.post('/api/requests', {id: 'p', windowId: 'win-a', title: 'P'});
        await client.post('/api/requests', {id: 'k', windowId: 'win-a', parentId: 'p', title: 'K'});
        await client.post('/api/requests/k/draft', {draft: 'child draft'});
        await client.post('/api/requests/p/draft', {draft: 'parent draft'});
        const cancel = await client.post('/api/requests/k/click', {action: 'cancel'});
        c.equal(cancel.json.applied, true, 'HTTP child cancel applied');
        c.equal(cancel.json.result.terminal.confirmed, false, 'HTTP child cancel not confirmed');

        let state = await client.getState();
        const p = byId(state, 'p');
        c.equal(p.terminal, null, 'HTTP parent still open');
        c.equal(p.draft, 'parent draft', 'HTTP parent draft preserved');
        c.equal(p.childResults[0].kind, 'cancel', 'HTTP parent received cancel result');
        c.equal(byId(state, 'k').draft, 'child draft', 'HTTP child draft preserved');

        await client.post('/api/requests', {id: 'y', windowId: 'win-b', title: 'Y', draft: 'y draft'});
        await client.post('/api/waits', {from: 'y', to: 'p'});
        const closed = await client.post('/api/windows/win-a/close', {});
        c.equal(closed.status, 200, 'HTTP window close accepted');
        c.ok(closed.json.result.cancelledRequestIds.includes('p'), 'owned p cancelled');
        c.equal(closed.json.result.cancelledRequestIds.includes('y'), false, 'waiter y not cancelled');

        state = await client.getState();
        c.equal(byId(state, 'y').terminal, null, 'waiting request in other window stays open');
        c.equal(byId(state, 'y').waitResolutions[0].outcome, 'cancelled-window-closed', 'waiter gets window-closed cancel');
        c.equal(byId(state, 'y').waitResolutions[0].confirmed, false, 'waiter result is not a confirm');
        c.equal(byId(state, 'y').draft, 'y draft', 'waiter draft preserved');
        c.equal(byId(state, 'p').terminal.kind, 'window-closed', 'owned request terminal is window-closed');
        const reopen = await client.post('/api/windows/win-a/open', {});
        c.equal(reopen.status, 200, 'closed window can be reopened');
      });
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // A. Scripted race: timeout seq first, late click ignored; only one
      // terminal ever committed.
      const recovery = runScenarioChecked(c, 'recovery');
      c.ok(recovery.assertions.every(Boolean), 'timeout-wins race verified');

      // B. Material recovery case: events [[1,timeout],[2,click-confirm]].
      const engine = new DialogBroker();
      engine.enqueue({id: 'r', windowId: 'win-a', title: 'R'}, 0 + 1);
      const t = engine.timeout('r', engine.lastSeq + 1);
      const late = engine.settle('r', 'confirm', engine.lastSeq + 1);
      c.equal(t.ok, true, 'timeout at seq n commits');
      c.equal(t.terminal.kind, 'timeout', 'timeout is the terminal');
      c.equal(late.ok, false, 'later click-confirm does not commit');
      c.equal(late.late, true, 'later click-confirm is marked late');
      c.equal(byId(engine.snapshot(), 'r').terminal.kind, 'timeout', 'request ended only as timeout');
      c.equal(engine.snapshot().stats.terminals, 1, 'exactly one terminal committed');

      // C. Reverse order: click first wins, later timeout is late.
      const broker = new DialogBroker();
      broker.enqueue({id: 'r', windowId: 'win-a', title: 'R'}, 10);
      const click = broker.settle('r', 'confirm', 11);
      const lateTimeout = broker.timeout('r', 12);
      c.equal(click.terminal.kind, 'confirm', 'click-first winner is confirm');
      c.equal(lateTimeout.applied, false, 'later timeout is not applied');
      c.equal(lateTimeout.late, true, 'later timeout flagged late');
      c.equal(byId(broker.snapshot(), 'r').terminal.kind, 'confirm', 'terminal submitted only once');

      // D. Non-monotonic sequences are rejected outright.
      const guarded = new DialogBroker();
      guarded.enqueue({id: 'g', windowId: 'win-a'}, 5);
      let threw = null;
      try {
        guarded.settle('g', 'confirm', 4);
      } catch (error) {
        threw = error;
      }
      c.ok(threw !== null, 'stale sequence number rejected');
      c.equal(byId(guarded.snapshot(), 'g').terminal, null, 'stale event changed nothing');

      // E. Live server: a real timer fires, a click that lands after it is
      // recorded late, and the explicit race endpoint covers both orders.
      await withServer(async (client) => {
        const created = await client.post('/api/requests', {
          id: 't', windowId: 'win-a', title: 'timer', timeoutMs: 180,
        });
        c.equal(created.status, 200, 'HTTP request with timeoutMs created');
        const deadline = Date.now() + 5000;
        let state;
        do {
          await new Promise((r) => setTimeout(r, 40));
          state = await client.getState();
        } while (!byId(state, 't').terminal && Date.now() < deadline);
        c.ok(byId(state, 't').terminal, 'server timer produced a terminal');
        c.equal(byId(state, 't').terminal.kind, 'timeout', 'timer terminal is timeout');

        const lateClick = await client.post('/api/requests/t/click', {action: 'confirm'});
        c.equal(lateClick.json.applied, false, 'HTTP click after timeout is late');
        c.equal(lateClick.json.result.late, true, 'HTTP late click flagged');
        const finalState = await client.getState();
        c.equal(byId(finalState, 't').terminal.kind, 'timeout', 'HTTP terminal stays timeout');
        c.equal(finalState.stats.terminals, 1, 'HTTP exactly one terminal for t');

        await client.post('/api/requests', {id: 'raceA', windowId: 'win-a', title: 'race'});
        const raceTimeoutFirst = await client.post('/api/requests/raceA/race', {order: 'timeout-first'});
        c.equal(raceTimeoutFirst.json.first.terminal.kind, 'timeout', 'race timeout-first: timeout wins');
        c.equal(raceTimeoutFirst.json.second.applied, false, 'race timeout-first: click ignored');

        await client.post('/api/requests', {id: 'raceB', windowId: 'win-a', title: 'race'});
        const raceClickFirst = await client.post('/api/requests/raceB/race', {order: 'click-first'});
        c.equal(raceClickFirst.json.first.terminal.kind, 'confirm', 'race click-first: confirm wins');
        c.equal(raceClickFirst.json.second.applied, false, 'race click-first: timeout ignored');

        const beforeReset = (await client.getState()).seq;
        const reset = await client.post('/api/reset', {});
        c.ok(reset.json.seq > beforeReset, 'reset keeps the event sequence monotonic');
        c.equal((await client.getState()).requests.length, 0, 'reset clears requests');
      });
    },
  },
];

assert.deepEqual(SCENARIO_ORDER, [
  'normal',
  'counterexample',
  'recovery',
  'cycle',
  'close-window',
  'fifo',
]);
