// checks.mjs — required check entry point. Three groups (normal,
// counterexample, recovery) drive the real Go implementation through its
// stdio JSON-RPC API and also exercise the browser's hand-written
// virtualization logic (web/assets/vtree.js). No third-party tree component.
import { buildBinary, Backend, readAsset } from './lib.mjs';
import { flatten, visibleRange, rangeBetween, nextVisible, prevVisible } from '../web/assets/vtree.js';

const leaf = (id, name) => ({ id, name, kind: 'component', hasChildren: false });

// Shared browser-logic fixture: a plain-node mirror of the Go hierarchy.
function browserNodes(entries, roots) {
  const nodes = new Map();
  for (const [id, parentId, hasChildren = false, children = []] of entries) {
    nodes.set(id, { id, parentId, hasChildren, children });
  }
  return { nodes, roots };
}

export const checks = [
  // ---------------------------------------------------------------- normal
  {
    name: 'normal',
    async run(c) {
      const bin = buildBinary();
      const b = new Backend(bin);
      try {
        await b.call('seed');
        await b.call('setIntent', { nodeId: 'p', intent: 'include' });

        // Expanding p parks the child reply; nothing is enumerated yet.
        const held = await b.call('expand', { nodeId: 'p' });
        c.ok(held.token && Number.isInteger(held.relVersion), 'expand returns a version-stamped held token');

        let s = await b.state();
        c.equal(s.nodes.p.state, 'unknown',
          'included parent with unloaded descendants shows unknown, never full selection');
        c.equal(s.export.knownComplete, false, 'export must not claim an unloaded subtree is complete');
        c.equal(s.export.unknownScopes.map((u) => u.nodeId), ['p'], 'p is reported as an unknown scope');
        c.equal(s.export.included.map((m) => m.id).sort(), ['p', 'x'],
          'only already-known members are enumerated; unloaded a/b never appear');
        c.equal(s.pending[0].status, 'pending', 'child reply stays held until explicitly released');

        // Release the reply: children now inherit p's include intent.
        await b.call('resolve', { token: held.token, specs: [leaf('a', 'PaymentApi'), leaf('b', 'LedgerWriter')] });
        const rel = await b.call('release', { token: held.token });
        c.equal(rel.attached, true, 'current-version reply attaches');
        s = await b.state();
        c.equal(s.nodes.a.effectiveIntent, 'include', 'a inherits include after arrival');
        c.equal(s.nodes.b.effectiveIntent, 'include', 'b inherits include after arrival');
        c.equal(s.nodes.a.state, 'all', 'loaded included leaf is all');
        c.equal(s.nodes.p.state, 'all', 'fully loaded included subtree is all');
        c.equal(s.export.knownComplete, true, 'no unknown branches remain');
      } finally {
        b.stop();
      }

      // Browser virtualization over the same flattened hierarchy.
      const { nodes, roots } = browserNodes([
        ['p', '', true, ['a', 'b']],
        ['a', 'p'], ['b', 'p'],
      ], ['p']);
      const rows = flatten(nodes, roots, new Set(['p']));
      c.equal(rows.map((r) => r.id), ['p', 'a', 'b'], 'flatten honors expanded set with stable ids');
      const win = visibleRange(1000, 0, 56, 28, 4);
      c.ok(win.end - win.start < 1000 && win.start === 0, 'visibleRange windows instead of rendering all rows');
      c.equal(rangeBetween(rows, 'a', 'b').join(','), 'a,b', 'shift-range selection spans visible rows');
    },
  },

  // -------------------------------------------------------- counterexample
  {
    name: 'counterexample',
    async run(c) {
      const bin = buildBinary();
      const b = new Backend(bin);
      try {
        await b.call('addRoot', { id: 'p', name: 'PaymentModule', kind: 'module', hasChildren: true });
        await b.call('addChild', { parentId: 'p', ...leaf('a', 'PaymentApi') });
        await b.call('addChild', { parentId: 'p', ...leaf('b', 'LedgerWriter') });
        await b.call('markLoaded', { nodeId: 'p' });
        await b.call('setIntent', { nodeId: 'p', intent: 'include' });
        await b.call('setIntent', { nodeId: 'a', intent: 'exclude' });

        let s = await b.state();
        c.equal(s.nodes.a.state, 'none', 'explicitly excluded descendant a is none');
        c.equal(s.nodes.b.state, 'all', 'included descendant b is all');
        c.equal(s.nodes.p.state, 'partial', 'parent with mixed descendants is partial');

        // A future child must follow the ancestor include, not the sibling's
        // exclusion.
        await b.call('addChild', { parentId: 'p', ...leaf('b2', 'FutureComponent') });
        s = await b.state();
        c.equal(s.nodes.b2.effectiveIntent, 'include', 'future child inherits the parent include');
        c.equal(s.nodes.p.state, 'partial', 'p stays partial with the exclusion present');

        const ex = s.export;
        c.equal(ex.intents, [
          { nodeId: 'a', intent: 'exclude' },
          { nodeId: 'p', intent: 'include' },
        ], 'export carries the underlying intents');
        c.ok(ex.included.some((m) => m.id === 'b2') && !ex.included.some((m) => m.id === 'a'),
          'export enumerates known included members and keeps a excluded');
        c.equal(ex.knownComplete, true, 'fully loaded tree has no unknown scope');
      } finally {
        b.stop();
      }

      // Browser keyboard/range logic mirrors the same mixed subtree.
      const { nodes, roots } = browserNodes([
        ['p', '', true, ['a', 'b', 'b2']],
        ['a', 'p'], ['b', 'p'], ['b2', 'p'],
      ], ['p']);
      const rows = flatten(nodes, roots, new Set(['p']));
      c.equal(nextVisible(rows, 'a'), 'b', 'ArrowDown moves visible focus');
      c.equal(prevVisible(rows, 'b2'), 'b', 'ArrowUp moves visible focus');
      c.equal(rangeBetween(rows, 'p', 'b2').map((r) => r), ['p', 'a', 'b', 'b2'], 'range select from parent covers descendants');
    },
  },

  // ------------------------------------------------------------- recovery
  {
    name: 'recovery',
    async run(c) {
      const bin = buildBinary();
      const b = new Backend(bin);
      try {
        await b.call('seed'); // roots p, q; x starts under p
        await b.call('addChild', { parentId: 'p', ...leaf('y', 'InvoiceService') });
        await b.call('setIntent', { nodeId: 'p', intent: 'include' });
        await b.call('setIntent', { nodeId: 'q', intent: 'include' });
        await b.call('setIntent', { nodeId: 'x', intent: 'exclude' }); // explicit, must survive the move

        // A reply is requested under the old relationship p@old, then x moves.
        const held = await b.call('expand', { nodeId: 'p' });
        await b.call('move', { nodeId: 'x', newParentId: 'q' });
        let s = await b.state();
        c.equal(s.nodes.x.parentId, 'q', 'x now lives under q with the same stable id');
        c.equal(s.nodes.x.effectiveIntent, 'exclude', 'x keeps its own explicit exclusion under the new ancestor');

        // Late old-parent reply carrying x must not re-hang it.
        await b.call('resolve', { token: held.token, specs: [leaf('x', 'CheckoutService')] });
        const rel = await b.call('release', { token: held.token });
        c.equal(rel.attached, false, 'stale reply bound to the old relationship version is rejected');
        c.equal(rel.status, 'invalidated', 'rejected reply is marked invalidated');
        s = await b.state();
        c.equal(s.nodes.x.parentId, 'q', 'stale reply did not move x back under p');
        c.ok(!s.nodes.p.children.includes('x'), 'old parent p does not regain the moved node');
        c.equal(s.nodes.p.children, ['y'], 'p keeps its other known child y');

        // A node without an explicit intent inherits the new ancestor's intent.
        await b.call('move', { nodeId: 'y', newParentId: 'q' });
        s = await b.state();
        c.equal(s.nodes.y.effectiveIntent, 'include', 'y inherits q include after reparenting');
        c.equal(s.nodes.y.parentId, 'q', 'y stable id follows the move');

        // Reopen: persistence only stores intents + known structure; states
        // are recomputed from the original intents.
        const snap = await b.call('snapshot');
        const b2 = new Backend(bin);
        try {
          await b2.call('restore', snap);
          const reopened = await b2.state();
          c.equal(reopened.nodes.x.parentId, 'q', 'reopen restores x under q');
          c.equal(reopened.nodes.x.effectiveIntent, 'exclude', 'reopen recomputes x explicit exclusion');
          c.equal(reopened.nodes.y.effectiveIntent, 'include', 'reopen recomputes y inherited include');
          c.equal(reopened.nodes.p.state, 'unknown',
            'reopen recomputes display state: p still has an unloaded included branch, so unknown not all');
        } finally {
          b2.stop();
        }
      } finally {
        b.stop();
      }

      // Browser side: after the move flatten renders x under q while the
      // expanded set (keyed by stable id) preserves expansion positions.
      const { nodes, roots } = browserNodes([
        ['p', '', true, []],
        ['q', '', true, ['x']],
        ['x', 'q'],
      ], ['p', 'q']);
      const rows = flatten(nodes, roots, new Set(['q']));
      c.equal(rows.map((r) => r.id), ['p', 'q', 'x'], 'moved node renders under its new parent at the same stable id');
      c.ok(readAsset('app.js').includes('import') && !readAsset('app.js').match(/react|vue|d3|jstree/i),
        'browser app is hand-written with no third-party tree component');
    },
  },
];
