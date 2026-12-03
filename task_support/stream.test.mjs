import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import ejs from '../lib/esm/ejs.js';
import {sendReport} from '../app/send.mjs';

const tick = () => new Promise(resolve => setImmediate(resolve));

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return {promise, resolve, reject};
}

async function collect(iterator) {
  const chunks = [];
  for await (const chunk of iterator) chunks.push(chunk);
  return chunks;
}

// Virtual filesystem: loadTemplate receives the resolved filename, mirroring
// the default async file loader without touching disk.
function virtualLoader(map, seen) {
  return async function loadTemplate(filename) {
    if (seen) seen.push(filename);
    if (!Object.prototype.hasOwnProperty.call(map, filename)) {
      throw new Error('virtual template missing: ' + filename);
    }
    return map[filename];
  };
}

function mockResponse({backpressure = false} = {}) {
  const res = new EventEmitter();
  res.statusCode = 200;
  res.writableEnded = false;
  res.destroyed = false;
  res.events = [];
  let writes = 0;
  res.setHeader = (k, v) => res.events.push(['header', k, v]);
  res.write = (chunk) => {
    res.events.push(['write', chunk]);
    writes += 1;
    return backpressure ? writes > 1 : true;
  };
  res.end = (chunk) => {
    res.events.push(['end', chunk]);
    res.writableEnded = true;
  };
  res.destroy = () => {
    res.events.push(['destroy']);
    res.destroyed = true;
    res.emit('close');
  };
  // Mirror a real socket disconnect: the response is destroyed first.
  res.disconnect = () => {
    res.destroyed = true;
    res.emit('close');
  };
  return res;
}

export default async function run(caseOf) {
  await caseOf('relative_nested', async ({equal, ok, deepEqual}) => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ejs-stream-'));
    try {
      fs.mkdirSync(path.join(dir, 'sub'));
      fs.writeFileSync(path.join(dir, 'root.ejs'),
        'R<% await includeStream("./sub/child",{k:"v"}) %>E');
      fs.writeFileSync(path.join(dir, 'sub', 'child.ejs'),
        'C<% await includeStream("../deep") %>');
      // No extension on the include: the .ejs rule must be applied relative
      // to the child template's own directory.
      fs.writeFileSync(path.join(dir, 'deep.ejs'), 'D<%= locals.k %>');

      const rootName = path.join(dir, 'root.ejs');
      const iterator = ejs.renderStream(undefined, {}, {filename: rootName});
      const first = await iterator.next();
      equal(first.value, 'R');
      equal(first.done, false);
      const chunks = [first.value].concat(await collect(iterator));
      ok(chunks.every(c => typeof c === 'string' && c.length > 0), 'non-empty strings');
      equal(chunks.join(''), 'RCDvE');

      // Same graph through a virtual loader: assert resolved filenames.
      const seen = [];
      const vRoot = path.join(dir, 'vroot.ejs');
      const vChild = path.join(dir, 'sub', 'child.ejs');
      const vDeep = path.join(dir, 'deep.ejs');
      const sources = {
        [vRoot]: 'R<% await includeStream("./sub/child",{k:"v"}) %>E',
        [vChild]: 'C<% await includeStream("../deep") %>',
        [vDeep]: 'D<%= locals.k %>'
      };
      const vIt = ejs.renderStream(undefined, {}, {
        filename: vRoot,
        loadTemplate: virtualLoader(sources, seen)
      });
      equal((await collect(vIt)).join(''), 'RCDvE');
      deepEqual(seen, [vRoot, vChild, vDeep]);
    } finally {
      fs.rmSync(dir, {recursive: true, force: true});
    }
  });

  await caseOf('frames', async ({equal, ok, notEqual}) => {
    const base = path.join(os.tmpdir(), 'ejs-frames');
    const rootName = path.join(base, 'root.ejs');
    const childName = path.join(base, 'child.ejs');
    const grandName = path.join(base, 'grand.ejs');
    const sibName = path.join(base, 'sib.ejs');
    const sources = {
      [rootName]: "<% locals.title='updated' %>"
        + '<% await includeStream("./child") %>'
        + '[<%= locals.title %>]'
        + '<% await includeStream("./sib") %>',
      [childName]: "(<%= locals.title %><% locals.title='child' %>"
        + '<% await includeStream("./grand") %>)',
      [grandName]: '{<%= locals.title %>}',
      [sibName]: '<<%= locals.title %>>'
    };
    const data = {title: 'root', obj: {n: 1}, fn: () => 7};
    const iterator = ejs.renderStream(undefined, data, {
      filename: rootName,
      loadTemplate: virtualLoader(sources)
    });
    equal((await collect(iterator)).join(''), '(updated{child})[updated]<updated>');
    // The root call never rewrites the caller's top-level binding.
    equal(data.title, 'root');

    // Explicit overrides apply on top of the inherited parent frame.
    const overrideName = path.join(base, 'override.ejs');
    const ovSources = Object.assign({}, sources, {
      [rootName]: '<% await includeStream("./override",{title:"forced"}) %>',
      [overrideName]: '(<%= locals.title %>)'
    });
    const ovIt = ejs.renderStream(undefined, {title: 'root'}, {
      filename: rootName,
      loadTemplate: virtualLoader(ovSources)
    });
    equal((await collect(ovIt)).join(''), '(forced)');

    // Nested objects and functions pass by identity; no deep copy.
    const idName = path.join(base, 'identity.ejs');
    const idSources = {
      [rootName]: '<% await includeStream("./identity") %>',
      [idName]: '<% locals.obj.n=2 %><%= typeof locals.fn %><%= locals.obj === locals.shared ? "same" : "diff" %>'
    };
    const idData = {obj: {n: 1}, fn: () => 7, shared: null};
    idData.shared = idData.obj;
    const idIt = ejs.renderStream(undefined, idData, {
      filename: rootName,
      loadTemplate: virtualLoader(idSources)
    });
    equal((await collect(idIt)).join(''), 'functionsame');
    equal(idData.obj.n, 2);
    ok(idData.fn !== undefined);
    notEqual(idData.title, 'child');
  });

  await caseOf('syntax', async ({equal, ok, throws, rejects}) => {
    const cases = [
      ['<h1><%= await locals.v() %></h1>', {v: async () => '<b>&"'}],
      ['a<%# ignored comment %>b', {}],
      ['line1<%- "" -%>\nline2', {}],
      ['  <%_ locals.x = 1 _%>  tail', {}],
      ['lit <%% percent %%> end', {}],
      ['raw <%- locals.raw %>', {raw: '<r>'}],
      ['mix <%= locals.a %>|<%- locals.b %>|<%# c %>', {a: '<', b: '>'}]
    ];
    for (const [tpl, data] of cases) {
      const buffered = await ejs.render(tpl, data, {
        async: true, _with: false, localsName: 'locals'
      });
      const streamed = (await collect(
        ejs.renderStream(tpl, data, {filename: 'syntax.ejs'})
      )).join('');
      equal(streamed, buffered, 'parity for: ' + tpl);
    }

    const escaped = await collect(ejs.renderStream(
      '<%= await locals.v() %>',
      {v: async () => `<a href="x">&'`},
      {filename: 'esc.ejs'}
    ));
    equal(escaped.join(''), `&lt;a href=&#34;x&#34;&gt;&amp;&#39;`);
    ok(escaped.every(c => c.length > 0), 'empty chunks are skipped');

    // Buffered entry points keep their original behavior.
    equal(ejs.render('a<%# c %>b', {}), 'ab');
    throws(() => ejs.render('<% oops', {}), /Could not find matching close tag/);
    await rejects((async () => {
      const it = ejs.renderStream('<% oops', {}, {filename: 'bad.ejs'});
      await it.next();
    })(), /Could not find matching close tag/);
  });

  await caseOf('pull_order', async ({equal, ok}) => {
    const gate = deferred();
    const log = [];
    const tpl = "A<% locals.log.push('e1') %>B"
      + '<% await locals.gate.promise %>'
      + "<% locals.log.push('e2') %>C";
    const iterator = ejs.renderStream(tpl, {log, gate}, {filename: 'pull.ejs'});

    const first = await iterator.next();
    equal(first.value, 'A');
    deepEqualUnordered(log, []);

    const second = await iterator.next();
    equal(second.value, 'B');
    deepEqualUnordered(log, ['e1']);

    // The template is parked on the gate: nothing runs in the background.
    const parked = iterator.next();
    let parkedState = 'pending';
    parked.then(r => { parkedState = r.done ? 'done' : r.value; });
    await tick();
    equal(parkedState, 'pending');
    deepEqualUnordered(log, ['e1']);

    gate.resolve();
    const third = await parked;
    equal(third.value, 'C');
    deepEqualUnordered(log, ['e1', 'e2']);
    equal((await iterator.next()).done, true);

    // No work (not even template loading) happens before the first next().
    let loaded = false;
    const lazy = ejs.renderStream(undefined, {}, {
      filename: 'lazy.ejs',
      loadTemplate: async () => { loaded = true; 'X'; return 'X'; }
    });
    equal(loaded, false);
    await lazy.next();
    ok(loaded);

    // includeStream handoff: the child's later statement waits for a pull.
    const childGate = deferred();
    const childLog = [];
    const base = path.join(os.tmpdir(), 'ejs-pull');
    const rootName = path.join(base, 'root.ejs');
    const childName = path.join(base, 'child.ejs');
    const sources = {
      [rootName]: 'P<% await includeStream("./child") %>S',
      [childName]: "A<% await locals.childGate.promise %><% locals.childLog.push('z') %>B"
    };
    const incIt = ejs.renderStream(undefined, {childGate, childLog}, {
      filename: rootName,
      loadTemplate: virtualLoader(sources)
    });
    equal((await incIt.next()).value, 'P');
    equal((await incIt.next()).value, 'A');
    const stuck = incIt.next();
    let stuckState = 'pending';
    stuck.then(r => { stuckState = r.done ? 'done' : r.value; });
    await tick();
    equal(stuckState, 'pending');
    childGate.resolve();
    equal((await stuck).value, 'B');
    deepEqualUnordered(childLog, ['z']);
  });

  await caseOf('prefix_error', async ({equal, ok, rejects}) => {
    const boom = new Error('child-after-A');
    const gate = deferred();
    const base = path.join(os.tmpdir(), 'ejs-prefix');
    const rootName = path.join(base, 'root.ejs');
    const childName = path.join(base, 'child.ejs');
    const sibName = path.join(base, 'sib.ejs');
    const recorder = {};
    const sources = {
      [rootName]: 'P<% await includeStream("./child") %>'
        + '<% locals.recorder.suffix = true %>S'
        + '<% await includeStream("./sib") %>',
      [childName]: 'A<% await locals.gate.promise %><% throw locals.boom %>',
      [sibName]: '<% locals.recorder.sibling = true %>'
    };
    const data = {gate, boom, recorder};
    const iterator = ejs.renderStream(undefined, data, {
      filename: rootName,
      loadTemplate: virtualLoader(sources)
    });
    equal((await iterator.next()).value, 'P');
    equal((await iterator.next()).value, 'A');
    const failing = iterator.next();
    gate.resolve();
    await rejects(failing, err => err === boom);
    equal((await iterator.next()).done, true);
    equal((await iterator.return()).done, true);
    equal(recorder.suffix, undefined);
    equal(recorder.sibling, undefined);

    // Asynchronous load failure follows the same rule and is not HTML-ified.
    const loadErr = new Error('load-boom');
    const loadIt = ejs.renderStream(undefined, {}, {
      filename: rootName,
      loadTemplate: async (name) => {
        if (name === rootName) return 'P<% await includeStream("./child") %>';
        throw loadErr;
      }
    });
    equal((await loadIt.next()).value, 'P');
    await rejects(loadIt.next(), err => err === loadErr);
    equal((await loadIt.next()).done, true);

    // Root failure before any body: the first next() rejects with identity.
    const rootErr = new Error('root-boom');
    const rootIt = ejs.renderStream('<% throw locals.rootErr %>', {rootErr},
      {filename: 'r.ejs'});
    await rejects(rootIt.next(), err => err === rootErr);
    equal((await rootIt.next()).done, true);
    ok(true);
  });

  await caseOf('cancel_load', async ({equal, ok}) => {
    let unhandled = null;
    const onUnhandled = (err) => { unhandled = err; };
    process.on('unhandledRejection', onUnhandled);
    try {
      for (const mode of ['resolve', 'reject']) {
        const load = deferred();
        const recorder = {};
        const base = path.join(os.tmpdir(), 'ejs-cancel-' + mode);
        const rootName = path.join(base, 'root.ejs');
        const childName = path.join(base, 'child.ejs');
        const data = {recorder};
        const loadTemplate = async (name) => {
          if (name === rootName) {
            return 'ROOT<% await includeStream("./child") %>TAIL';
          }
          if (name === childName) {
            await load.promise;
            return '<% locals.recorder.childRan = true %>CHILD';
          }
          throw new Error('unexpected ' + name);
        };
        const iterator = ejs.renderStream(undefined, data, {
          filename: rootName, loadTemplate
        });
        equal((await iterator.next()).value, 'ROOT');
        const pending = iterator.next();
        let pendingState = 'pending';
        pending.then(r => { pendingState = r; }, e => { pendingState = e; });
        await tick();
        equal(pendingState, 'pending');

        const returned = await iterator.return();
        equal(returned.done, true);
        const released = await pending;
        equal(released.done, true);

        if (mode === 'resolve') load.resolve();
        else load.reject(new Error('late-load-failure'));
        await tick();
        await tick();

        equal((await iterator.next()).done, true);
        equal((await iterator.return()).done, true);
        equal(recorder.childRan, undefined);
        equal(unhandled, null);
      }

      // return() while user code is awaiting: already-entered finally still
      // runs, but no further chunk ever reaches the consumer.
      const userGate = deferred();
      let finallyRan = false;
      const tpl = 'A<% try { %><% await locals.userGate.promise %>X'
        + '<% } finally { locals.mark(); } %>B';
      const it = ejs.renderStream(tpl, {
        userGate,
        mark: () => { finallyRan = true; }
      }, {filename: 'finally.ejs'});
      equal((await it.next()).value, 'A');
      const stuck = it.next();
      equal((await it.return()).done, true);
      equal((await stuck).done, true);
      userGate.resolve();
      await tick();
      equal(finallyRan, true);
      equal((await it.next()).done, true);
      ok(unhandled === null);
    } finally {
      process.removeListener('unhandledRejection', onUnhandled);
    }
  });

  await caseOf('concurrent', async ({equal, ok, rejects}) => {
    const tpl = '[<%= locals.id %><% await locals.gate.promise %>'
      + '<% locals.id2 = locals.id + "-done" %><%= locals.id2 %>]';
    const gateA = deferred();
    const gateB = deferred();
    const dataA = {id: 'a', gate: gateA};
    const dataB = {id: 'b', gate: gateB};
    const itA = ejs.renderStream(tpl, dataA, {filename: 'c.ejs'});
    const itB = ejs.renderStream(tpl, dataB, {filename: 'c.ejs'});

    const a1 = await itA.next();
    const b1 = await itB.next();
    equal(a1.value, '[');
    equal(b1.value, '[');
    // The next chunk of each stream is its own id, kept separate even though
    // the two renders are interleaved.
    equal((await itA.next()).value, 'a');
    equal((await itB.next()).value, 'b');

    gateA.resolve();
    const aRest = await collect(itA);
    equal(aRest.join(''), 'a-done]');
    equal(dataA.id2, undefined);
    equal(dataB.id2, undefined);

    gateB.resolve();
    equal((await collect(itB)).join(''), 'b-done]');
    equal(dataA.id, 'a');
    equal(dataB.id, 'b');

    // Independent error states between concurrent renders.
    const gateC = deferred();
    const errC = new Error('only-c');
    const itC = ejs.renderStream('C<% await locals.gate.promise %>',
      {gate: gateC}, {filename: 'ce.ejs'});
    const gateD = deferred();
    const itD = ejs.renderStream('D<% await locals.gate.promise %>',
      {gate: gateD}, {filename: 'de.ejs'});
    equal((await itC.next()).value, 'C');
    equal((await itD.next()).value, 'D');
    const cFail = itC.next();
    gateC.reject(errC);
    await rejects(cFail, err => err === errC);
    equal((await itC.next()).done, true);
    // D is unaffected and can still be cancelled/finished on its own terms.
    equal((await itD.return()).done, true);
    gateD.resolve();
    await tick();
    equal((await itD.next()).done, true);
    ok(true);
  });

  await caseOf('http', async ({equal, ok, deepEqual}) => {
    // 1. Backpressure: a false write parks the pump until drain.
    {
      const gate = deferred();
      const res = mockResponse({backpressure: true});
      const tpl = 'HEAD<% await locals.gate.promise %>TAIL';
      const done = sendReport(res, {gate}, {
        loadTemplate: async () => tpl
      });
      await tick();
      deepEqual(res.events.map(e => e[0]), ['header', 'write']);
      equal(res.events.at(-1)[1], 'HEAD');
      equal(res.writableEnded, false);
      res.emit('drain');
      gate.resolve();
      await done;
      const kinds = res.events.map(e => e[0]);
      equal(kinds[0], 'header');
      equal(kinds.filter(k => k === 'write').length, 2);
      equal(res.events.filter(e => e[0] === 'write').at(-1)[1], 'TAIL');
      equal(res.events.at(-1)[0], 'end');
      equal(res.listenerCount('close'), 0);
    }

    // 2. Normal disconnect while pulling: iterator closes, no onError, no end.
    {
      const gate = deferred();
      const res = mockResponse();
      let errors = 0;
      let tailWritten = false;
      const tpl = 'HEAD<% await locals.gate.promise %><% locals.recorder.tailRan = true %>TAIL';
      const recorder = {};
      const data = {gate, recorder};
      const done = sendReport(res, data, {
        onError: () => { errors += 1; },
        loadTemplate: async () => tpl
      });
      await tick();
      res.disconnect();
      await done;
      equal(errors, 0);
      equal(res.writableEnded, false);
      equal(res.listenerCount('close'), 0);
      gate.resolve();
      await tick();
      // Cancellation is honored at the output handoff: the chunk following
      // the resumed await is never produced even though the gate settled.
      tailWritten = res.events.some(e => e[0] === 'write' && String(e[1]).includes('TAIL'));
      equal(tailWritten, false);
    }

    // 3. Failure before any body: 500 + error page, original error reported.
    {
      const res = mockResponse();
      const boom = new Error('before-body');
      let reported;
      await sendReport(res, {boom}, {
        onError: (err) => { reported = err; },
        loadTemplate: async () => '<% throw locals.boom %>'
      });
      equal(reported, boom);
      equal(res.statusCode, 500);
      equal(res.events.at(-1)[0], 'end');
      equal(res.events.at(-1)[1], 'Report failed');
      equal(res.listenerCount('close'), 0);
      ok(res.events.filter(e => e[0] === 'write').length === 0);
    }

    // 4. Failure after body started: keep bytes, destroy, no error page.
    {
      const gate = deferred();
      const boom = new Error('after-body');
      const res = mockResponse();
      let reported;
      const done = sendReport(res, {gate, boom}, {
        onError: (err) => { reported = err; },
        loadTemplate: async () => 'OK<% await locals.gate.promise %><% throw locals.boom %>X'
      });
      await tick();
      gate.resolve();
      await done;
      equal(reported, boom);
      equal(res.destroyed, true);
      const writes = res.events.filter(e => e[0] === 'write').map(e => e[1]);
      deepEqual(writes, ['OK']);
      equal(res.events.some(e => e[0] === 'end'), false);
      equal(res.listenerCount('close'), 0);
    }

    // 5. Close while parked on backpressure releases without hanging.
    {
      const gate = deferred();
      const res = mockResponse({backpressure: true});
      let errors = 0;
      const done = sendReport(res, {gate}, {
        onError: () => { errors += 1; },
        loadTemplate: async () => 'HEAD<% await locals.gate.promise %>TAIL'
      });
      await tick();
      res.disconnect();
      await done;
      equal(errors, 0);
      equal(res.writableEnded, false);
      equal(res.listenerCount('close'), 0);
      gate.resolve();
      await tick();
      ok(!res.events.some(e => e[0] === 'write' && e[1] === 'TAIL'));
    }
  });
}

// assert.deepEqual helper kept local so case signatures stay explicit.
function deepEqualUnordered(actual, expected) {
  assert.deepEqual(actual.slice().sort(), expected.slice().sort());
}
