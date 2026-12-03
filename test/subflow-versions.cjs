/**
 * Regression suite for subflow versioning.
 *
 * Exported as an array of {group, name, run} as required by
 * task_support/run.cjs. Each run receives the counted Node assert facade and
 * the headless `load` factory (which boots the original editor/events.js,
 * nodes.js, history.js and editor/subflow-versions.js in an isolated VM).
 *
 * NOTE: RED objects live in the loader's VM realm, so deep comparisons go
 * through a JSON round-trip (same convention as task_support/baseline.cjs);
 * identity and primitive checks use assert.equal directly.
 */

function makeHarness(load, options) {
    options = options || {};
    const RED = load();
    // Reopen/import models must start without a pre-existing 'work' tab: the
    // saved file carries its own tab (same convention as task_support/baseline).
    if (options.withWorkspace !== false) {
        RED.nodes.addWorkspace({ id: 'work', type: 'tab', label: 'Form editor', env: [] });
    }
    RED.nodes.setNodeList([{ id: 'forms/step', module: 'forms', name: 'step', version: '1', types: ['form-step'] }]);
    RED.nodes.registerType('form-step', {
        category: 'function',
        defaults: { name: { value: '' }, mode: { value: 'check' } },
        inputs: 1,
        outputs: 1
    });

    function sf(id, name, env, inPorts, outPorts) {
        return { id: id, type: 'subflow', name: name || id, in: inPorts || [], out: outPorts || [], env: env || [] };
    }

    function add(id, z, type, env, extra) {
        const def = RED.nodes.getType(type);
        const node = {
            id: id, z: z, type: type, env: env || [],
            name: '', mode: 'check', x: 10, y: 20,
            _def: def,
            outputs: def ? def.outputs : 0,
            wires: [],
            changed: false
        };
        if (extra) {
            Object.keys(extra).forEach(function (k) { node[k] = extra[k]; });
        }
        return RED.nodes.add(node);
    }

    /** Move an existing instance proxy onto another subflow definition. */
    function bind(node, sfId) {
        const oldId = node.type.slice(8);
        const old = RED.nodes.subflow(oldId);
        if (old && Array.isArray(old.instances)) {
            const i = old.instances.indexOf(node);
            if (i !== -1) { old.instances.splice(i, 1); }
        }
        node.type = 'subflow:' + sfId;
        node._def = RED.nodes.getType(node.type);
        const target = RED.nodes.subflow(sfId);
        if (target && Array.isArray(target.instances) && target.instances.indexOf(node) === -1) {
            target.instances.push(node);
        }
        return node;
    }

    function versionsOf(family) {
        const out = [];
        RED.nodes.eachSubflow(function (s) {
            if (s.revision && s.revision.family === family) { out.push(s); }
        });
        out.sort(function (a, b) { return a.revision.version - b.revision.version; });
        return out;
    }

    function revisionCount() {
        let n = 0;
        RED.nodes.eachSubflow(function (s) { if (s.revision) { n++; } });
        return n;
    }

    function json(value) { return JSON.parse(JSON.stringify(value)); }

    function eq(assert, actual, expected) {
        assert.deepEqual(json(actual), json(expected));
    }

    function childNestedInstance(snapshotId) {
        return RED.nodes.filterNodes({ z: snapshotId }).filter(function (n) {
            return typeof n.type === 'string' && n.type.indexOf('subflow:') === 0;
        });
    }

    return { RED: RED, sf: sf, add: add, bind: bind, versionsOf: versionsOf, revisionCount: revisionCount, json: json, eq: eq, childNestedInstance: childNestedInstance };
}

const cases = [];

// ===========================================================================
// versions
// ===========================================================================

cases.push({
    group: 'versions',
    name: 'publish captures root, nested closure and isolated copies once',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, versionsOf, eq } = H;

        RED.nodes.addSubflow(sf('child', 'ChildTpl', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        RED.nodes.addSubflow(sf('parent', 'ParentTpl', [{ name: 'P', type: 'str', value: 'p' }]));

        // Two wired internal nodes in the child template.
        const csA = add('cstep-a', 'child', 'form-step', []);
        const csB = add('cstep-b', 'child', 'form-step', []);
        RED.nodes.addLink({ source: csA, sourcePort: 0, target: csB });
        // Parent references the same child template twice (diamond).
        add('nest-1', 'parent', 'subflow:child');
        add('nest-2', 'parent', 'subflow:child');

        const r = RED.nodes.publishSubflowVersion('parent');
        assert.equal(r.family, 'parent');
        assert.equal(r.version, 1);
        assert.match(r.subflowId, /^[0-9a-f]{16}$/);
        assert.notEqual(r.subflowId, 'parent');

        const rootSnap = RED.nodes.subflow(r.subflowId);
        assert.equal(rootSnap.type, 'subflow');
        eq(assert, rootSnap.revision, { family: 'parent', version: 1 });
        assert.equal(rootSnap.name, 'ParentTpl');

        const childVers = versionsOf('child');
        assert.equal(childVers.length, 1);
        const childSnap = childVers[0];
        eq(assert, childSnap.revision, { family: 'child', version: 1 });

        // Both nested instances inside the parent snapshot are remapped to the
        // single child snapshot copy.
        const nested = H.childNestedInstance(r.subflowId);
        assert.equal(nested.length, 2);
        nested.forEach(function (n) { assert.equal(n.type, 'subflow:' + childSnap.id); });

        // Internal nodes and links are copied with fresh ids and isolated data.
        const copiedChildNodes = RED.nodes.filterNodes({ z: childSnap.id });
        const copiedSteps = copiedChildNodes.filter(function (n) { return n.type === 'form-step'; });
        assert.equal(copiedSteps.length, 2);
        const copiedIds = copiedSteps.map(function (n) { return n.id; });
        eq(assert, copiedIds.indexOf('cstep-a') === -1 && copiedIds.indexOf('cstep-b') === -1, true);
        // Locate the copied source by its reconstructed outgoing link; id
        // ordering does not preserve the original source/target roles.
        const linkedSources = copiedSteps.filter(function (n) {
            return RED.nodes.getNodeLinks(n.id, 0).length === 1;
        });
        assert.equal(linkedSources.length, 1);
        const copiedLink = RED.nodes.getNodeLinks(linkedSources[0].id, 0)[0];
        assert.ok(copiedLink);
        assert.ok(copiedIds.indexOf(copiedLink.target.id) !== -1);
        assert.notEqual(copiedLink.target.id, linkedSources[0].id);
        // Original wiring is untouched.
        assert.equal(RED.nodes.getNodeLinks('cstep-a', 0)[0].target.id, 'cstep-b');

        // Snapshot env/data do not share mutable objects with the source.
        assert.notEqual(childSnap.env, RED.nodes.subflow('child').env);
        assert.notEqual(childSnap.env[0], RED.nodes.subflow('child').env[0]);
        RED.nodes.subflow('child').env[0].value = '99';
        RED.nodes.subflow('child').name = 'Source Renamed';
        RED.nodes.node('cstep-a').mode = 'tampered';
        assert.equal(childSnap.env[0].value, '5');
        assert.equal(childSnap.name, 'ChildTpl');
        eq(assert, copiedSteps.map(function (n) { return n.mode; }).sort(), ['check', 'check']);

        // A published version cannot be published again as a source.
        assert.throws(function () { RED.nodes.publishSubflowVersion(r.subflowId); }, /published version/);

        // Re-publishing the editable source increments each family and keeps
        // the old snapshot bindings exact.
        const r2 = RED.nodes.publishSubflowVersion('parent');
        assert.equal(r2.version, 2);
        assert.notEqual(r2.subflowId, r.subflowId);
        assert.equal(versionsOf('parent').length, 2);
        const childVers2 = versionsOf('child');
        assert.equal(childVers2.length, 2);
        const v1Nested = H.childNestedInstance(r.subflowId)[0];
        assert.equal(v1Nested.type, 'subflow:' + childVers[0].id);
        const v2Nested = H.childNestedInstance(r2.subflowId)[0];
        assert.equal(v2Nested.type, 'subflow:' + childVers2[1].id);
    }
});

cases.push({
    group: 'versions',
    name: 'nested instance already bound to a published version keeps exact binding',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, versionsOf } = H;

        RED.nodes.addSubflow(sf('child', 'Child', [{ name: 'C', type: 'num', value: '1' }]));
        add('cstep', 'child', 'form-step', []);
        const cv = RED.nodes.publishSubflowVersion('child');
        const childSnap = RED.nodes.subflow(cv.subflowId);

        // Parent source references the *published* child id directly.
        RED.nodes.addSubflow(sf('parent2', 'Parent2', []));
        add('nest-pub', 'parent2', 'subflow:' + cv.subflowId);

        const rp = RED.nodes.publishSubflowVersion('parent2');
        assert.equal(rp.version, 1);
        // No new child snapshot is created - the existing published binding is
        // the exact dependency carried by the parent snapshot.
        assert.equal(versionsOf('child').length, 1);
        const nested = H.childNestedInstance(rp.subflowId);
        assert.equal(nested.length, 1);
        assert.equal(nested[0].type, 'subflow:' + cv.subflowId);
        assert.ok(childSnap.instances.some(function (n) { return n.id === nested[0].id; }));
        // The original source-level instance remains indexed too.
        assert.ok(childSnap.instances.some(function (n) { return n.id === 'nest-pub'; }));
    }
});

cases.push({
    group: 'versions',
    name: 'missing dependency and recursive template references fail atomically; node wiring cycles do not',
    run: async function ({ assert, load }) {
        // Missing dependency via a removed subflow definition.
        {
            const H = makeHarness(load);
            const { RED, sf, add, revisionCount } = H;
            RED.nodes.addSubflow(sf('ghost', 'Ghost', []));
            RED.nodes.addSubflow(sf('root', 'Root', []));
            add('g-inst', 'root', 'subflow:ghost');
            RED.nodes.removeSubflow(RED.nodes.subflow('ghost'));
            const before = revisionCount();
            assert.throws(function () { RED.nodes.publishSubflowVersion('root'); }, /missing subflow dependency/);
            assert.equal(revisionCount(), before);
            assert.equal(RED.nodes.subflow('root').revision, undefined);
        }

        // Recursive template reference A -> B -> A.
        {
            const H = makeHarness(load);
            const { RED, sf, add, revisionCount } = H;
            RED.nodes.addSubflow(sf('aa', 'A', []));
            RED.nodes.addSubflow(sf('bb', 'B', []));
            add('ia', 'aa', 'subflow:bb');
            add('ib', 'bb', 'subflow:aa');
            assert.throws(function () { RED.nodes.publishSubflowVersion('aa'); }, /recursive subflow template reference/);
            assert.equal(revisionCount(), 0);
        }

        // A cycle made only of ordinary node links is not a template cycle.
        {
            const H = makeHarness(load);
            const { RED, sf, add } = H;
            RED.nodes.addSubflow(sf('cyc', 'Cycle', []));
            const n1 = add('n1', 'cyc', 'form-step', []);
            const n2 = add('n2', 'cyc', 'form-step', []);
            RED.nodes.addLink({ source: n1, sourcePort: 0, target: n2 });
            RED.nodes.addLink({ source: n2, sourcePort: 0, target: n1 });
            const r = RED.nodes.publishSubflowVersion('cyc');
            assert.match(r.subflowId, /^[0-9a-f]{16}$/);
            assert.equal(RED.nodes.subflow(r.subflowId).revision.family, 'cyc');
        }
    }
});

cases.push({
    group: 'versions',
    name: 'complete/exportable serialization carries revision and closure through save and reopen',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, versionsOf, json, eq } = H;

        RED.nodes.addSubflow(sf('child', 'Child', [{ name: 'C', type: 'num', value: '1' }]));
        RED.nodes.addSubflow(sf('parent', 'Parent', [{ name: 'P', type: 'str', value: 'p' }]));
        add('cstep', 'child', 'form-step', []);
        add('nest', 'parent', 'subflow:child');
        const inst = add('sel', 'work', 'subflow:parent', [{ name: 'P', type: 'str', value: 'over' }]);

        const pub = RED.nodes.publishSubflowVersion('parent');
        const childV1 = versionsOf('child')[0];
        bind(inst, pub.subflowId);

        // The export of a single historical instance carries its exact closure.
        const selection = RED.nodes.createExportableNodeSet([RED.nodes.node('sel')], { credentials: false });
        assert.ok(selection.some(function (n) { return n.type === 'subflow' && n.revision && n.revision.family === 'parent'; }));
        assert.ok(selection.some(function (n) { return n.type === 'subflow' && n.revision && n.revision.family === 'child'; }));
        assert.ok(selection.some(function (n) { return n.type === 'form-step'; }));
        const selectionJson = json(selection);

        // Full flow save.
        const saved = json(RED.nodes.createCompleteNodeSet({ credentials: false }));
        const savedParentRev = saved.find(function (n) { return n.type === 'subflow' && n.revision && n.revision.family === 'parent'; });
        assert.ok(savedParentRev);
        eq(assert, savedParentRev.revision, { family: 'parent', version: 1 });

        // Reopen in a brand-new isolated model (the saved file owns the tab).
        const H2 = makeHarness(load, { withWorkspace: false });
        H2.RED.nodes.import(JSON.stringify(saved), { generateIds: false });
        const reopenedParent = H2.RED.nodes.subflow(pub.subflowId);
        assert.ok(reopenedParent);
        eq(assert, reopenedParent.revision, { family: 'parent', version: 1 });
        const reopenedChildVers = H2.versionsOf('child');
        assert.equal(reopenedChildVers.length, 1);
        assert.equal(reopenedChildVers[0].id, childV1.id);
        const nested = H2.childNestedInstance(pub.subflowId);
        assert.equal(nested[0].type, 'subflow:' + childV1.id);
        assert.equal(H2.RED.nodes.node('sel').type, 'subflow:' + pub.subflowId);
        eq(assert, H2.RED.nodes.node('sel').env, [{ name: 'P', type: 'str', value: 'over' }]);
        assert.ok(reopenedParent.instances.some(function (n) { return n.id === 'sel'; }));

        // Version numbering continues from the max imported family version.
        const pub2 = H2.RED.nodes.publishSubflowVersion('parent');
        assert.equal(pub2.version, 2);
        assert.notEqual(pub2.subflowId, pub.subflowId);
        eq(assert, H2.versionsOf('parent').map(function (s) { return s.revision.version; }), [1, 2]);
        assert.equal(H2.RED.nodes.subflow(pub.subflowId).revision.version, 1);

        // Import the single-instance selection into a third model: exact
        // dependencies travel with it.
        const H3 = makeHarness(load);
        H3.RED.nodes.import(JSON.stringify(selectionJson), { generateIds: false });
        assert.ok(H3.RED.nodes.subflow(pub.subflowId));
        assert.ok(H3.RED.nodes.subflow(childV1.id));
        assert.equal(H3.RED.nodes.node('sel').type, 'subflow:' + pub.subflowId);
        eq(assert, H3.RED.nodes.node('sel').env, [{ name: 'P', type: 'str', value: 'over' }]);
    }
});

cases.push({
    group: 'versions',
    name: 'published snapshot preserves subflow input/output port wiring through copy and reopen',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED } = H;

        // Build a ported template in export shape (ports wired to internal
        // nodes) and materialize it through the real importer.
        RED.nodes.import([
            { id: 'sf1', type: 'subflow', name: 'Ported', env: [],
              in: [{ x: 10, y: 10, wires: [{ id: 'n1' }] }],
              out: [{ x: 10, y: 10, wires: [{ id: 'n2', port: 0 }] }] },
            { id: 'n1', type: 'form-step', z: 'sf1', x: 1, y: 1, mode: 'check', wires: [['n2']] },
            { id: 'n2', type: 'form-step', z: 'sf1', x: 2, y: 2, mode: 'check', wires: [[]] }
        ], { generateIds: false });

        const sf1 = RED.nodes.subflow('sf1');
        assert.equal(sf1.in.length, 1);
        assert.equal(sf1.out.length, 1);
        assert.equal(RED.nodes.getNodeLinks(sf1.in[0].id, 0).length, 1);
        assert.equal(RED.nodes.getNodeLinks(sf1.out[0].id, 1).length, 1);

        const r = RED.nodes.publishSubflowVersion('sf1');
        const snap = RED.nodes.subflow(r.subflowId);
        assert.equal(snap.in.length, 1);
        assert.equal(snap.out.length, 1);
        const copiedIn = RED.nodes.getNodeLinks(snap.in[0].id, 0);
        const copiedOut = RED.nodes.getNodeLinks(snap.out[0].id, 1);
        assert.equal(copiedIn.length, 1);
        assert.equal(copiedOut.length, 1);
        const cN1 = copiedIn[0].target;
        const cN2 = copiedOut[0].source;
        assert.notEqual(cN1.id, 'n1');
        assert.notEqual(cN2.id, 'n2');
        assert.equal(cN1.z, r.subflowId);
        assert.equal(cN2.z, r.subflowId);
        assert.equal(RED.nodes.getNodeLinks(cN1.id, 0)[0].target.id, cN2.id);

        // Save / reopen keeps the copied port chain.
        const saved = H.json(RED.nodes.createCompleteNodeSet({ credentials: false }));
        const H2 = makeHarness(load, { withWorkspace: false });
        H2.RED.nodes.import(JSON.stringify(saved), { generateIds: false });
        const snap2 = H2.RED.nodes.subflow(r.subflowId);
        assert.ok(snap2);
        const lIn = H2.RED.nodes.getNodeLinks(snap2.in[0].id, 0);
        const lOut = H2.RED.nodes.getNodeLinks(snap2.out[0].id, 1);
        assert.equal(lIn.length, 1);
        assert.equal(lOut.length, 1);
        const a = lIn[0].target;
        const b = lOut[0].source;
        assert.equal(H2.RED.nodes.getNodeLinks(a.id, 0)[0].target.id, b.id);
    }
});

// ===========================================================================
// upgrade
// ===========================================================================

cases.push({
    group: 'upgrade',
    name: 'preview is side-effect free and keeps inherit-vs-override across default change',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, versionsOf, eq } = H;

        RED.nodes.addSubflow(sf('lim', 'Limit', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        const A = add('a', 'work', 'subflow:lim', []);                       // inherits
        const B = add('b', 'work', 'subflow:lim', [{ name: 'LIMIT', type: 'num', value: '5' }]); // explicit
        const C = add('c', 'work', 'subflow:lim', [{ name: 'LIMIT', type: 'num', value: '7' }]); // source-bound

        const v1 = RED.nodes.publishSubflowVersion('lim');
        bind(A, v1.subflowId);
        bind(B, v1.subflowId);
        // C stays bound to the editable source family.

        // Source default changes 5 -> 9 and is published as v2 (same type).
        RED.nodes.subflow('lim').env[0].value = '9';
        const v2 = RED.nodes.publishSubflowVersion('lim');

        const plan = RED.nodes.planSubflowUpgrade(['a', 'b', 'c'], v2.subflowId, {});
        assert.equal(plan.ok, true);
        assert.equal(plan.conflicts.length, 0);
        assert.equal(plan.changes.length, 3);

        const ca = plan.changes.find(function (c) { return c.id === 'a'; });
        const cb = plan.changes.find(function (c) { return c.id === 'b'; });
        const cc = plan.changes.find(function (c) { return c.id === 'c'; });
        assert.equal(ca.oldType, 'subflow:' + v1.subflowId);
        assert.equal(ca.newType, 'subflow:' + v2.subflowId);
        eq(assert, ca.env, []); // inherited: no override written
        assert.equal(cb.oldType, 'subflow:' + v1.subflowId);
        assert.equal(cb.newType, 'subflow:' + v2.subflowId);
        eq(assert, cb.env, [{ name: 'LIMIT', type: 'num', value: '5' }]); // explicit 5 kept
        assert.notEqual(cb.env[0], B.env[0]); // independent value copy
        assert.equal(cc.oldType, 'subflow:lim'); // source template binding allowed
        eq(assert, cc.env, [{ name: 'LIMIT', type: 'num', value: '7' }]);

        // Preview changed nothing: bindings, env, dirty, indexes, history.
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('c').type, 'subflow:lim');
        eq(assert, RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        assert.equal(RED.nodes.dirty(), false);
        assert.equal(RED.history.depth(), 0);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(A) !== -1);
        assert.ok(RED.nodes.subflow('lim').instances.indexOf(C) !== -1);

        // Commit the mixed-binding batch (A/B on v1, C on the editable source)
        // in one operation; undo/redo must route each index back correctly.
        const applied = RED.nodes.applySubflowUpgrade(plan);
        assert.equal(applied.ok, true);
        assert.equal(RED.history.depth(), 1);
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v2.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v2.subflowId);
        assert.equal(RED.nodes.node('c').type, 'subflow:' + v2.subflowId);
        assert.ok(RED.nodes.subflow(v2.subflowId).instances.indexOf(A) !== -1);
        assert.ok(RED.nodes.subflow(v2.subflowId).instances.indexOf(B) !== -1);
        assert.ok(RED.nodes.subflow(v2.subflowId).instances.indexOf(C) !== -1);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(A) === -1);
        assert.ok(RED.nodes.subflow('lim').instances.indexOf(C) === -1);
        RED.history.pop();
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('c').type, 'subflow:lim');
        assert.equal(RED.nodes.node('a').env.length, 0);
        eq(assert, RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        eq(assert, RED.nodes.node('c').env, [{ name: 'LIMIT', type: 'num', value: '7' }]);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(A) !== -1);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(B) !== -1);
        assert.ok(RED.nodes.subflow('lim').instances.indexOf(C) !== -1);
        assert.ok(RED.nodes.subflow(v2.subflowId).instances.indexOf(C) === -1);
        RED.history.redo();
        assert.equal(RED.nodes.node('c').type, 'subflow:' + v2.subflowId);
        assert.ok(RED.nodes.subflow(v2.subflowId).instances.indexOf(C) !== -1);

        // Target must be a published version.
        const bad = RED.nodes.planSubflowUpgrade(['a'], 'lim', {});
        assert.equal(bad.ok, false);
        assert.equal(bad.conflicts[0].id, 'a');
        assert.match(bad.conflicts[0].reason, /published/);
    }
});

cases.push({
    group: 'upgrade',
    name: 'type change makes explicit override conflict while inherited instance stays valid; batch apply is atomic',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, eq } = H;

        RED.nodes.addSubflow(sf('lim', 'Limit', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        const A = add('a', 'work', 'subflow:lim', []);
        const B = add('b', 'work', 'subflow:lim', [{ name: 'LIMIT', type: 'num', value: '5' }]);
        const v1 = RED.nodes.publishSubflowVersion('lim');
        bind(A, v1.subflowId);
        bind(B, v1.subflowId);

        // v2 changes LIMIT from num default "5" to str default "auto".
        RED.nodes.subflow('lim').env[0] = { name: 'LIMIT', type: 'str', value: 'auto' };
        const v2 = RED.nodes.publishSubflowVersion('lim');

        const events = [];
        RED.events.on('nodes:change', function (n) { events.push(n.id + ':' + n.type); });

        const plan = RED.nodes.planSubflowUpgrade(['a', 'b'], v2.subflowId, {});
        assert.equal(plan.ok, false);
        assert.equal(plan.conflicts.length, 1);
        assert.equal(plan.conflicts[0].id, 'b');
        assert.match(plan.conflicts[0].reason, /type/);
        assert.equal(plan.changes.length, 1);
        assert.equal(plan.changes[0].id, 'a'); // A would inherit the new str default

        const result = RED.nodes.applySubflowUpgrade(plan);
        eq(assert, result, { ok: false, conflicts: plan.conflicts });
        // Whole batch untouched, including the valid A.
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('a').env.length, 0);
        assert.equal(RED.nodes.node('b').env[0].value, '5');
        assert.equal(RED.history.depth(), 0);
        assert.equal(RED.nodes.dirty(), false);
        assert.equal(events.length, 0);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(A) !== -1);
        assert.ok(RED.nodes.subflow(v1.subflowId).instances.indexOf(B) !== -1);
        assert.equal(RED.nodes.subflow(v2.subflowId).instances.length, 0);
    }
});

cases.push({
    group: 'upgrade',
    name: 'rename moves same-type explicit overrides preserving all fields with independent copies',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, eq } = H;

        RED.nodes.addSubflow(sf('rc', 'CountF', [{ name: 'COUNT', type: 'num', value: '0' }]));
        const C = add('c', 'work', 'subflow:rc', [
            { name: 'COUNT', type: 'num', value: '3', note: 'keep-me', extra: { a: 1 } }
        ]);
        const v1 = RED.nodes.publishSubflowVersion('rc');
        bind(C, v1.subflowId);

        // v2 renames COUNT -> LIMIT, still num.
        RED.nodes.subflow('rc').env[0] = { name: 'LIMIT', type: 'num', value: '0' };
        const v2 = RED.nodes.publishSubflowVersion('rc');

        const plan = RED.nodes.planSubflowUpgrade(['c'], v2.subflowId, { COUNT: 'LIMIT' });
        assert.equal(plan.ok, true);
        assert.equal(plan.conflicts.length, 0);
        const env = plan.changes[0].env;
        assert.equal(env.length, 1);
        assert.equal(env[0].name, 'LIMIT');
        assert.equal(env[0].type, 'num');
        assert.equal(env[0].value, '3');
        assert.equal(env[0].note, 'keep-me');
        eq(assert, env[0].extra, { a: 1 });
        assert.notEqual(env[0], C.env[0]);
        assert.notEqual(env[0].extra, C.env[0].extra);

        const applied = RED.nodes.applySubflowUpgrade(plan);
        assert.equal(applied.ok, true);
        const live = RED.nodes.node('c');
        assert.equal(live.type, 'subflow:' + v2.subflowId);
        eq(assert, live.env, [{ name: 'LIMIT', type: 'num', value: '3', note: 'keep-me', extra: { a: 1 } }]);
    }
});

cases.push({
    group: 'upgrade',
    name: 'rename across types and deletion of a parameter with override are conflicts',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind } = H;

        RED.nodes.addSubflow(sf('rc', 'CountF', [{ name: 'COUNT', type: 'num', value: '0' }]));
        const C = add('c', 'work', 'subflow:rc', [{ name: 'COUNT', type: 'num', value: '3' }]);
        const v1 = RED.nodes.publishSubflowVersion('rc');
        bind(C, v1.subflowId);

        // Target renames COUNT -> LIMIT but changes the type to str.
        RED.nodes.subflow('rc').env[0] = { name: 'LIMIT', type: 'str', value: 'auto' };
        const v2 = RED.nodes.publishSubflowVersion('rc');
        const pType = RED.nodes.planSubflowUpgrade(['c'], v2.subflowId, { COUNT: 'LIMIT' });
        assert.equal(pType.ok, false);
        assert.equal(pType.conflicts[0].id, 'c');
        assert.match(pType.conflicts[0].reason, /type/);
        assert.equal(RED.nodes.node('c').type, 'subflow:' + v1.subflowId);

        // Target drops the parameter entirely while the override survives.
        RED.nodes.subflow('rc').env = [];
        const v3 = RED.nodes.publishSubflowVersion('rc');
        const pDel = RED.nodes.planSubflowUpgrade(['c'], v3.subflowId, { COUNT: 'LIMIT' });
        assert.equal(pDel.ok, false);
        assert.match(pDel.conflicts[0].reason, /not declared|removed/);
        const applied = RED.nodes.applySubflowUpgrade(pDel);
        assert.equal(applied.ok, false);
        assert.equal(RED.nodes.node('c').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('c').env[0].name, 'COUNT');

        // Non-one-to-one renames are rejected at plan time.
        const pBad = RED.nodes.planSubflowUpgrade(['c'], v2.subflowId, { COUNT: 'LIMIT', OTHER: 'LIMIT' });
        assert.equal(pBad.ok, false);
        assert.match(pBad.conflicts[0].reason, /one-to-one/);
    }
});

cases.push({
    group: 'upgrade',
    name: 'instance-owned variables are preserved and collision/type conflicts are reported',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, eq } = H;

        RED.nodes.addSubflow(sf('ov', 'Own', [{ name: 'LIMIT', type: 'num', value: '1' }]));
        const D = add('d', 'work', 'subflow:ov', [
            { name: 'MYVAR', type: 'str', value: 'keep' },
            { name: 'LIMIT', type: 'num', value: '2' }
        ]);
        const v1 = RED.nodes.publishSubflowVersion('ov');
        bind(D, v1.subflowId);

        // Target unchanged declarations: own variable rides along untouched.
        const planSame = RED.nodes.planSubflowUpgrade(['d'], v1.subflowId, {});
        assert.equal(planSame.ok, true);
        eq(assert, planSame.changes[0].env, [
            { name: 'MYVAR', type: 'str', value: 'keep' },
            { name: 'LIMIT', type: 'num', value: '2' }
        ]);

        // Target adds MYVAR as num while the instance owns a str MYVAR.
        RED.nodes.subflow('ov').env.push({ name: 'MYVAR', type: 'num', value: '0' });
        const v2 = RED.nodes.publishSubflowVersion('ov');
        const planConflict = RED.nodes.planSubflowUpgrade(['d'], v2.subflowId, {});
        assert.equal(planConflict.ok, false);
        assert.equal(planConflict.conflicts[0].id, 'd');
        assert.match(planConflict.conflicts[0].reason, /MYVAR/);

        // Rename colliding with an existing own variable name.
        RED.nodes.subflow('ov').env = [{ name: 'LIMIT', type: 'num', value: '1' }];
        const v3 = RED.nodes.publishSubflowVersion('ov');
        const planCollide = RED.nodes.planSubflowUpgrade(['d'], v3.subflowId, { LIMIT: 'MYVAR' });
        assert.equal(planCollide.ok, false);
        assert.match(planCollide.conflicts[0].reason, /duplicate|MYVAR/);
    }
});

cases.push({
    group: 'upgrade',
    name: 'port count mismatch rejects the plan and never touches wires',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind } = H;

        RED.nodes.addSubflow(sf('pm', 'Ports', [{ name: 'X', type: 'num', value: '1' }], [{ x: 1, y: 1 }], []));
        const E = add('e', 'work', 'subflow:pm', []);
        E.inputs = 1;
        const F = add('f', 'work', 'form-step', []);
        RED.nodes.addLink({ source: E, sourcePort: 0, target: F });

        const pm1 = RED.nodes.publishSubflowVersion('pm');
        bind(E, pm1.subflowId);

        // Source grows a second input port; publish the new target.
        RED.nodes.subflow('pm').in.push({ x: 2, y: 2 });
        const pm2 = RED.nodes.publishSubflowVersion('pm');

        const plan = RED.nodes.planSubflowUpgrade(['e'], pm2.subflowId, {});
        assert.equal(plan.ok, false);
        assert.match(plan.conflicts[0].reason, /port/);
        const outBefore = RED.nodes.getNodeLinks('e', 0).length;
        const applyResult = RED.nodes.applySubflowUpgrade(plan);
        assert.equal(applyResult.ok, false);
        assert.equal(RED.nodes.getNodeLinks('e', 0).length, outBefore);
        assert.equal(RED.nodes.node('e').type, 'subflow:' + pm1.subflowId);
        assert.equal(RED.history.depth(), 0);

        // Unrelated node move does not invalidate a valid plan.
        const movePlan = RED.nodes.planSubflowUpgrade(['e'], pm1.subflowId, {});
        assert.equal(movePlan.ok, true);
        E.x = 999;
        RED.nodes.dirty(true);
        const applied = RED.nodes.applySubflowUpgrade(movePlan);
        assert.equal(applied.ok, true);
        assert.equal(RED.nodes.node('e').x, 999); // position preserved
    }
});

cases.push({
    group: 'upgrade',
    name: 'preview-then-edit makes the old plan stale; applied plans cannot be reused',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind } = H;

        RED.nodes.addSubflow(sf('f2', 'L', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        const A = add('a2', 'work', 'subflow:f2', []);
        const B = add('b2', 'work', 'subflow:f2', [{ name: 'LIMIT', type: 'num', value: '5' }]);
        const w1 = RED.nodes.publishSubflowVersion('f2');
        bind(A, w1.subflowId);
        bind(B, w1.subflowId);
        RED.nodes.subflow('f2').env[0].value = '9';
        const w2 = RED.nodes.publishSubflowVersion('f2');

        const plan = RED.nodes.planSubflowUpgrade(['a2', 'b2'], w2.subflowId, {});
        assert.equal(plan.ok, true);

        // User edits the explicit override after the preview.
        B.env[0].value = '7';
        const stale = RED.nodes.applySubflowUpgrade(plan);
        assert.equal(stale.ok, false);
        assert.ok(stale.conflicts.some(function (c) { return c.id === 'b2'; }));
        // The still-matching instance must not be upgraded ahead of the batch.
        assert.equal(RED.nodes.node('a2').type, 'subflow:' + w1.subflowId);
        assert.equal(RED.nodes.node('b2').env[0].value, '7');
        assert.equal(RED.history.depth(), 0);

        // A fresh preview against the edited state applies cleanly.
        const fresh = RED.nodes.planSubflowUpgrade(['a2', 'b2'], w2.subflowId, {});
        assert.equal(fresh.ok, true);
        const ok = RED.nodes.applySubflowUpgrade(fresh);
        assert.equal(ok.ok, true);
        assert.equal(RED.nodes.node('a2').type, 'subflow:' + w2.subflowId);
        assert.equal(RED.nodes.node('b2').env[0].value, '7');

        // The consumed plan is rejected on reuse (and the stale preview plan
        // was never consumed).
        const reuse = RED.nodes.applySubflowUpgrade(fresh);
        assert.equal(reuse.ok, false);
        assert.ok(reuse.conflicts.every(function (c) { return /already been applied/.test(c.reason); }));

        // Deleting an instance after preview is detected.
        const plan2 = RED.nodes.planSubflowUpgrade(['a2'], w1.subflowId, {});
        RED.nodes.remove('a2');
        const gone = RED.nodes.applySubflowUpgrade(plan2);
        assert.equal(gone.ok, false);
        assert.ok(gone.conflicts.some(function (c) { return c.id === 'a2' && /does not exist|no longer exists/.test(c.reason); }));
    }
});

// ===========================================================================
// history
// ===========================================================================

cases.push({
    group: 'history',
    name: 'apply creates one history op; pop/redo restore binding, override presence, indexes, dirty and identity',
    run: async function ({ assert, load }) {
        const H = makeHarness(load);
        const { RED, sf, add, bind, eq } = H;

        RED.nodes.addSubflow(sf('lim', 'Limit', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        const A = add('a', 'work', 'subflow:lim', []);
        const B = add('b', 'work', 'subflow:lim', [{ name: 'LIMIT', type: 'num', value: '5' }]);
        const v1 = RED.nodes.publishSubflowVersion('lim');
        bind(A, v1.subflowId);
        bind(B, v1.subflowId);
        RED.nodes.subflow('lim').env[0].value = '9';
        const v2 = RED.nodes.publishSubflowVersion('lim');

        const aRef = RED.nodes.node('a');
        const bRef = RED.nodes.node('b');
        const changeEvents = [];
        RED.events.on('nodes:change', function (n) { changeEvents.push({ id: n.id, type: n.type }); });

        const plan = RED.nodes.planSubflowUpgrade(['a', 'b'], v2.subflowId, {});
        assert.equal(plan.ok, true);
        assert.equal(RED.history.depth(), 0);

        const applied = RED.nodes.applySubflowUpgrade(plan);
        assert.equal(applied.ok, true);
        assert.equal(RED.history.depth(), 1); // exactly one operation
        assert.equal(RED.nodes.dirty(), true);

        // Original object identity and _def binding.
        assert.equal(RED.nodes.node('a'), aRef);
        assert.equal(RED.nodes.node('b'), bRef);
        assert.equal(RED.nodes.node('a')._def, RED.nodes.getType('subflow:' + v2.subflowId));
        assert.equal(RED.nodes.node('b')._def, RED.nodes.getType('subflow:' + v2.subflowId));
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v2.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v2.subflowId);
        // Override presence/absence semantics after commit.
        assert.equal(RED.nodes.node('a').env.length, 0);
        eq(assert, RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        // New/old instances indexes.
        const v2sf = RED.nodes.subflow(v2.subflowId);
        const v1sf = RED.nodes.subflow(v1.subflowId);
        assert.ok(v2sf.instances.indexOf(aRef) !== -1);
        assert.ok(v2sf.instances.indexOf(bRef) !== -1);
        assert.ok(v1sf.instances.indexOf(aRef) === -1);
        assert.ok(v1sf.instances.indexOf(bRef) === -1);
        // Listeners saw the batch with the new consistent state.
        const evA = changeEvents.filter(function (e) { return e.id === 'a'; });
        const evB = changeEvents.filter(function (e) { return e.id === 'b'; });
        assert.equal(evA.length >= 1, true);
        assert.equal(evB.length >= 1, true);
        assert.equal(evA[evA.length - 1].type, 'subflow:' + v2.subflowId);
        assert.equal(evB[evB.length - 1].type, 'subflow:' + v2.subflowId);

        // Undo: binding, env presence/absence, indexes and dirty restore.
        RED.history.pop();
        assert.equal(RED.nodes.node('a'), aRef);
        assert.equal(RED.nodes.node('b'), bRef);
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v1.subflowId);
        assert.equal(RED.nodes.node('a')._def, RED.nodes.getType('subflow:' + v1.subflowId));
        assert.equal(RED.nodes.node('a').env.length, 0); // inherited absence restored
        eq(assert, RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]); // explicit restored
        assert.ok(v1sf.instances.indexOf(aRef) !== -1);
        assert.ok(v1sf.instances.indexOf(bRef) !== -1);
        assert.ok(v2sf.instances.indexOf(aRef) === -1);
        assert.ok(v2sf.instances.indexOf(bRef) === -1);
        assert.equal(RED.nodes.dirty(), false);
        assert.equal(RED.history.listRedo().length, 1);
        const undoEvA = changeEvents.filter(function (e) { return e.id === 'a'; });
        assert.equal(undoEvA[undoEvA.length - 1].type, 'subflow:' + v1.subflowId);

        // Redo re-applies the whole batch.
        RED.history.redo();
        assert.equal(RED.nodes.node('a'), aRef);
        assert.equal(RED.nodes.node('b'), bRef);
        assert.equal(RED.nodes.node('a').type, 'subflow:' + v2.subflowId);
        assert.equal(RED.nodes.node('b').type, 'subflow:' + v2.subflowId);
        assert.equal(RED.nodes.node('a').env.length, 0);
        eq(assert, RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        assert.ok(v2sf.instances.indexOf(aRef) !== -1);
        assert.ok(v2sf.instances.indexOf(bRef) !== -1);
        assert.ok(v1sf.instances.indexOf(aRef) === -1);
        assert.equal(RED.nodes.dirty(), true);
        assert.equal(RED.history.list().length, 1);
    }
});

cases.push({
    group: 'history',
    name: 'nested published closure survives save/reopen and upgrade undo/redo in the reopened model',
    run: async function ({ assert, load }) {
        // ---- Model 1: publish parent+child, edit only sources, save ----
        const H = makeHarness(load);
        const { RED, sf, add, bind, versionsOf, json, eq } = H;

        RED.nodes.addSubflow(sf('child', 'ChildTpl', [{ name: 'CHILD_PARAM', type: 'num', value: '1' }]));
        RED.nodes.addSubflow(sf('parent', 'ParentTpl', [{ name: 'LIMIT', type: 'num', value: '5' }]));
        const cc1 = add('child-step-1', 'child', 'form-step', []);
        const cc2 = add('child-step-2', 'child', 'form-step', []);
        RED.nodes.addLink({ source: cc1, sourcePort: 0, target: cc2 });
        add('parent-nest', 'parent', 'subflow:child');

        const A = add('a', 'work', 'subflow:parent', []);
        const B = add('b', 'work', 'subflow:parent', [{ name: 'LIMIT', type: 'num', value: '5' }]);

        const pub1 = RED.nodes.publishSubflowVersion('parent');
        const childV1 = versionsOf('child')[0];
        bind(A, pub1.subflowId);
        bind(B, pub1.subflowId);

        // Supported plain source edits after publishing must not touch snapshots.
        RED.nodes.subflow('parent').env[0].value = '9';
        RED.nodes.subflow('child').env[0].value = '42';
        assert.equal(RED.nodes.subflow(childV1.id).env[0].value, '1');
        assert.equal(RED.nodes.subflow(pub1.subflowId).env[0].value, '5');

        const pub2 = RED.nodes.publishSubflowVersion('parent');
        const childV2 = versionsOf('child')[1];
        assert.equal(pub2.version, 2);

        const saved = json(RED.nodes.createCompleteNodeSet({ credentials: false }));

        // ---- Model 2: reopen and upgrade with undo/redo ----
        const H2 = makeHarness(load, { withWorkspace: false });
        H2.RED.nodes.import(JSON.stringify(saved), { generateIds: false });

        const p1 = H2.RED.nodes.subflow(pub1.subflowId);
        const p2 = H2.RED.nodes.subflow(pub2.subflowId);
        const c1 = H2.RED.nodes.subflow(childV1.id);
        const c2 = H2.RED.nodes.subflow(childV2.id);
        assert.ok(p1 && p2 && c1 && c2);
        eq(assert, p1.revision, { family: 'parent', version: 1 });
        eq(assert, p2.revision, { family: 'parent', version: 2 });

        // Exact nested bindings per published version after reopen.
        const n1 = H2.childNestedInstance(pub1.subflowId)[0];
        const n2 = H2.childNestedInstance(pub2.subflowId)[0];
        assert.equal(n1.type, 'subflow:' + childV1.id);
        assert.equal(n2.type, 'subflow:' + childV2.id);

        // The copied internal link inside the v1 child closure survived.
        const c1Nodes = H2.RED.nodes.filterNodes({ z: childV1.id }).filter(function (n) { return n.type === 'form-step'; });
        let linkFound = false;
        c1Nodes.forEach(function (n) {
            H2.RED.nodes.getNodeLinks(n.id, 0).forEach(function (l) {
                if (l.target && c1Nodes.some(function (t) { return t.id === l.target.id; })) { linkFound = true; }
            });
        });
        assert.equal(linkFound, true);

        const aRef2 = H2.RED.nodes.node('a');
        const bRef2 = H2.RED.nodes.node('b');
        assert.equal(aRef2.type, 'subflow:' + pub1.subflowId);
        eq(assert, bRef2.env, [{ name: 'LIMIT', type: 'num', value: '5' }]);

        const plan = H2.RED.nodes.planSubflowUpgrade(['a', 'b'], pub2.subflowId, {});
        assert.equal(plan.ok, true);
        const applied = H2.RED.nodes.applySubflowUpgrade(plan);
        assert.equal(applied.ok, true);
        assert.equal(H2.RED.history.depth(), 1);
        assert.equal(H2.RED.nodes.node('a'), aRef2);
        assert.equal(H2.RED.nodes.node('b'), bRef2);
        assert.equal(H2.RED.nodes.node('a').type, 'subflow:' + pub2.subflowId);
        assert.equal(H2.RED.nodes.node('a').env.length, 0);
        eq(assert, H2.RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        assert.ok(H2.RED.nodes.subflow(pub2.subflowId).instances.indexOf(aRef2) !== -1);
        assert.ok(H2.RED.nodes.subflow(pub1.subflowId).instances.indexOf(aRef2) === -1);

        H2.RED.history.pop();
        assert.equal(H2.RED.nodes.node('a').type, 'subflow:' + pub1.subflowId);
        assert.equal(H2.RED.nodes.node('b').type, 'subflow:' + pub1.subflowId);
        assert.equal(H2.RED.nodes.node('a').env.length, 0);
        eq(assert, H2.RED.nodes.node('b').env, [{ name: 'LIMIT', type: 'num', value: '5' }]);
        assert.ok(H2.RED.nodes.subflow(pub1.subflowId).instances.indexOf(aRef2) !== -1);
        assert.equal(H2.RED.nodes.dirty(), false);

        H2.RED.history.redo();
        assert.equal(H2.RED.nodes.node('a').type, 'subflow:' + pub2.subflowId);
        assert.equal(H2.RED.nodes.node('b').type, 'subflow:' + pub2.subflowId);
        assert.ok(H2.RED.nodes.subflow(pub2.subflowId).instances.indexOf(bRef2) !== -1);
        assert.equal(H2.RED.nodes.dirty(), true);
    }
});

module.exports = cases;
