import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Mind } from '../src/jsmind.mind.js';
import { LayoutProvider, RELATION_ROW_HEIGHT } from '../src/jsmind.layout_provider.js';
import { Direction, logger, LogLevel } from '../src/jsmind.common.js';

logger.level(LogLevel.disable);

const NODE_WIDTH = 80;
const ROOT_HEIGHT = 30;
const NODE_HEIGHT = 20;

// input order is scrambled on purpose: get_relations must keep it,
// while group ids must come out sorted by code unit order.
const RELATIONS = [
    { id: 'r2', from: 'a2', to: 'b1' },
    { id: 'r1', from: 'a1', to: 'b1' },
    { id: 'r3', from: 'a1', to: 'a2' },
];

function build(relations) {
    const mind = new Mind();
    const root = mind.set_root('r', 'Root', {});
    const a = mind.add_node(root, 'a', 'A', {}, Direction.right, true);
    const b = mind.add_node(root, 'b', 'B', {}, Direction.right, true);
    mind.add_node(a, 'a1', 'A1', {}, undefined, true);
    mind.add_node(a, 'a2', 'A2', {}, undefined, true);
    mind.add_node(b, 'b1', 'B1', {}, undefined, true);
    for (const n of Object.values(mind.nodes)) {
        n._data.view = { width: NODE_WIDTH, height: n.isroot ? ROOT_HEIGHT : NODE_HEIGHT };
    }
    if (relations) {
        mind.set_relations(relations);
    }
    const events = [];
    const jm = { mind, invoke_event_handle: (type, data) => events.push({ type, ...data }) };
    const layout = new LayoutProvider(jm, {
        mode: 'full',
        hspace: 30,
        vspace: 20,
        pspace: 13,
        cousin_space: 0,
    });
    layout.reset();
    layout.layout();
    return { mind, layout, root, a, b, events };
}

function node_info(relation_layout, id) {
    return relation_layout.nodes.find(n => n.id === id);
}

test('set_relations validates input and keeps the old set on error', () => {
    const { mind, layout } = build([{ id: 'r1', from: 'a1', to: 'b1' }]);
    assert.deepEqual(mind.get_relations(), [{ id: 'r1', from: 'a1', to: 'b1' }]);
    const layout_before = layout.get_relation_layout();

    assert.throws(() => mind.set_relations('nope'), Error);
    assert.throws(() => mind.set_relations([{ id: '', from: 'a1', to: 'b1' }]), Error);
    assert.throws(() => mind.set_relations([{ id: 'x', from: '', to: 'b1' }]), Error);
    assert.throws(() => mind.set_relations([{ id: 'x', from: 'a1' }]), Error);
    assert.throws(() => mind.set_relations([{ id: 'x', from: 1, to: 'b1' }]), Error);
    assert.throws(() => mind.set_relations([null]), Error);
    assert.throws(
        () =>
            mind.set_relations([
                { id: 'x', from: 'a1', to: 'b1' },
                { id: 'x', from: 'a2', to: 'b1' },
            ]),
        Error
    );
    assert.throws(() => mind.set_relations([{ id: 'x', from: 'a1', to: 'a1' }]), Error);
    assert.throws(() => mind.set_relations([{ id: 'x', from: 'a1', to: 'ghost' }]), Error);
    assert.throws(() => mind.set_relations([{ id: 'x', from: 'ghost', to: 'b1' }]), Error);

    // old set and layout are untouched after every failure
    assert.deepEqual(mind.get_relations(), [{ id: 'r1', from: 'a1', to: 'b1' }]);
    assert.deepEqual(layout.get_relation_layout(), layout_before);

    // returned relations are copies and keep the input order
    mind.set_relations(RELATIONS);
    const copy = mind.get_relations();
    assert.deepEqual(copy, RELATIONS);
    copy[0].from = 'hacked';
    copy.push({ id: 'rx', from: 'a', to: 'b' });
    assert.deepEqual(mind.get_relations(), RELATIONS);

    // a fresh mind (as loaded by show) starts without relations
    assert.deepEqual(new Mind().get_relations(), []);
    assert.ok(mind.set_relations([]) === undefined);
    assert.deepEqual(mind.get_relations(), []);
});

test('expanded layout groups relations and grows port nodes', () => {
    const plain = build(null);
    const { mind, layout, a1, a2, b1 } = (() => {
        const ctx = build(RELATIONS);
        return {
            ...ctx,
            a1: ctx.mind.nodes.a1,
            a2: ctx.mind.nodes.a2,
            b1: ctx.mind.nodes.b1,
        };
    })();

    const relation_layout = layout.get_relation_layout();
    assert.equal(RELATION_ROW_HEIGHT, 12);

    // three visible groups, sorted by (from, to) code unit order
    assert.equal(relation_layout.groups.length, 3);
    assert.deepEqual(
        relation_layout.groups.map(g => [g.from, g.to, g.ids]),
        [
            ['a1', 'a2', ['r3']],
            ['a1', 'b1', ['r1']],
            ['a2', 'b1', ['r2']],
        ]
    );

    // port rows participate in node sizes
    assert.equal(a1.get_size().h, NODE_HEIGHT + 24);
    assert.equal(a2.get_size().h, NODE_HEIGHT + 24);
    assert.equal(b1.get_size().h, NODE_HEIGHT + 24);
    assert.equal(mind.nodes.a.get_size().h, NODE_HEIGHT);
    assert.equal(mind.nodes.r.get_size().h, ROOT_HEIGHT);

    // nodes are sorted by id and carry baseHeight/height/rows
    assert.deepEqual(
        relation_layout.nodes.map(n => n.id),
        ['a', 'a1', 'a2', 'b', 'b1', 'r']
    );
    const a1_info = node_info(relation_layout, 'a1');
    assert.equal(a1_info.baseHeight, NODE_HEIGHT);
    assert.equal(a1_info.height, NODE_HEIGHT + 24);
    assert.deepEqual(a1_info.rows, [
        { from: 'a1', to: 'a2', ids: ['r3'] },
        { from: 'a1', to: 'b1', ids: ['r1'] },
    ]);
    assert.deepEqual(node_info(relation_layout, 'a').rows, []);
    assert.deepEqual(node_info(relation_layout, 'b1').rows, [
        { from: 'a1', to: 'b1', ids: ['r1'] },
        { from: 'a2', to: 'b1', ids: ['r2'] },
    ]);

    // port rows change the tree layout: sibling offsets and canvas range move
    assert.notEqual(layout.get_node_offset(mind.nodes.b).y, plain.layout.get_node_offset(plain.mind.nodes.b).y);
    assert.equal(plain.layout.get_min_size().h, 100);
    assert.equal(layout.get_min_size().h, 172);

    // line endpoints use layout coordinates (same space as get_node_point_in)
    assert.deepEqual(layout.get_node_offset(a1), { x: 193, y: -64 });
    const [g_a1a2, g_a1b1, g_a2b1] = relation_layout.groups;
    // same center x on both ends: start takes the right edge, end the left edge
    assert.deepEqual(g_a1a2.start, { x: 273, y: -60 });
    assert.deepEqual(g_a1a2.end, { x: 193, y: 4 });
    assert.deepEqual(g_a1b1.start, { x: 273, y: -48 });
    assert.deepEqual(g_a1b1.end, { x: 193, y: 68 });
    assert.deepEqual(g_a2b1.start, { x: 273, y: 16 });
    assert.deepEqual(g_a2b1.end, { x: 193, y: 80 });
});

test('collapse aggregates relations onto the visible ancestor', () => {
    const { mind, layout } = build(RELATIONS);
    const expanded_b_y = layout.get_node_offset(mind.nodes.b).y;

    layout.collapse_node(mind.nodes.a);
    const relation_layout = layout.get_relation_layout();

    // a1->b1 and a2->b1 merge into one (a, b1) group with sorted ids;
    // a1->a2 becomes internal to the collapsed branch and is hidden
    assert.equal(relation_layout.groups.length, 1);
    const group = relation_layout.groups[0];
    assert.equal(group.from, 'a');
    assert.equal(group.to, 'b1');
    assert.deepEqual(group.ids, ['r1', 'r2']);

    // hidden nodes have no port rows and are not listed
    assert.deepEqual(
        relation_layout.nodes.map(n => n.id),
        ['a', 'b', 'b1', 'r']
    );
    const a_info = node_info(relation_layout, 'a');
    assert.equal(a_info.baseHeight, NODE_HEIGHT);
    assert.equal(a_info.height, NODE_HEIGHT + 12);
    assert.deepEqual(a_info.rows, [{ from: 'a', to: 'b1', ids: ['r1', 'r2'] }]);
    assert.equal(mind.nodes.a.get_size().h, NODE_HEIGHT + 12);
    assert.equal(mind.nodes.b1.get_size().h, NODE_HEIGHT + 12);

    // sibling layout and canvas range follow the collapsed state
    assert.notEqual(layout.get_node_offset(mind.nodes.b).y, expanded_b_y);
    assert.equal(layout.get_min_size().h, 84);

    // different center x: start on the right edge of a, end on the left edge of b1
    assert.deepEqual(group.start, { x: 150, y: -16 });
    assert.deepEqual(group.end, { x: 193, y: 36 });

    // original relations are untouched by the collapse
    assert.deepEqual(mind.get_relations(), RELATIONS);

    // expanding again splits the aggregated group back into single relations
    layout.expand_node(mind.nodes.a);
    const restored = layout.get_relation_layout();
    assert.equal(restored.groups.length, 3);
    assert.deepEqual(
        restored.groups.map(g => g.ids),
        [['r3'], ['r1'], ['r2']]
    );
    assert.equal(mind.nodes.a1.get_size().h, NODE_HEIGHT + 24);
});

test('collapse_all, expand_all and expand_to_depth reroute relations', () => {
    const { mind, layout } = build(RELATIONS);

    layout.collapse_all();
    let relation_layout = layout.get_relation_layout();
    assert.equal(relation_layout.groups.length, 1);
    assert.deepEqual(relation_layout.groups[0].from, 'a');
    assert.deepEqual(relation_layout.groups[0].to, 'b');
    assert.deepEqual(relation_layout.groups[0].ids, ['r1', 'r2']);

    layout.expand_all();
    relation_layout = layout.get_relation_layout();
    assert.equal(relation_layout.groups.length, 3);

    layout.expand_to_depth(1);
    relation_layout = layout.get_relation_layout();
    assert.equal(relation_layout.groups.length, 1);
    assert.deepEqual(relation_layout.groups[0].ids, ['r1', 'r2']);

    layout.expand_all();
    assert.equal(layout.get_relation_layout().groups.length, 3);
    assert.deepEqual(mind.get_relations(), RELATIONS);
});

test('nested collapse keeps per-level expanded state and proxies', () => {
    const { mind, layout } = build(RELATIONS);
    mind.add_node(mind.nodes.a1, 'a1x', 'A1x', {}, undefined, true);
    mind.nodes.a1x._data.view = { width: NODE_WIDTH, height: NODE_HEIGHT };
    mind.set_relations([...RELATIONS, { id: 'r4', from: 'a1x', to: 'b1' }]);
    layout.layout();
    assert.equal(layout.get_relation_layout().groups.length, 4);

    // collapse the inner branch first: a1x relations move to a1
    layout.collapse_node(mind.nodes.a1);
    let groups = layout.get_relation_layout().groups;
    assert.equal(layout.is_visible(mind.nodes.a1x), false);
    assert.deepEqual(
        groups.map(g => [g.from, g.to, g.ids]),
        [
            ['a1', 'a2', ['r3']],
            ['a1', 'b1', ['r1', 'r4']],
            ['a2', 'b1', ['r2']],
        ]
    );

    // collapse the outer branch: everything routes to a
    layout.collapse_node(mind.nodes.a);
    groups = layout.get_relation_layout().groups;
    assert.deepEqual(
        groups.map(g => [g.from, g.to, g.ids]),
        [['a', 'b1', ['r1', 'r2', 'r4']]]
    );

    // expanding layer by layer restores each level's own expanded state
    layout.expand_node(mind.nodes.a);
    assert.equal(mind.nodes.a1.expanded, false);
    assert.equal(layout.is_visible(mind.nodes.a1x), false);
    groups = layout.get_relation_layout().groups;
    assert.deepEqual(
        groups.map(g => [g.from, g.to, g.ids]),
        [
            ['a1', 'a2', ['r3']],
            ['a1', 'b1', ['r1', 'r4']],
            ['a2', 'b1', ['r2']],
        ]
    );

    layout.expand_node(mind.nodes.a1);
    groups = layout.get_relation_layout().groups;
    assert.equal(groups.length, 4);
    assert.deepEqual(
        groups.map(g => [g.from, g.to, g.ids]),
        [
            ['a1', 'a2', ['r3']],
            ['a1', 'b1', ['r1']],
            ['a1x', 'b1', ['r4']],
            ['a2', 'b1', ['r2']],
        ]
    );
    assert.deepEqual(mind.get_relations().map(r => r.id), ['r2', 'r1', 'r3', 'r4']);
});

test('re-measured theme size becomes the new baseHeight', () => {
    const { mind, layout } = build(RELATIONS);
    let a1_info = node_info(layout.get_relation_layout(), 'a1');
    assert.equal(a1_info.baseHeight, NODE_HEIGHT);
    assert.equal(a1_info.height, NODE_HEIGHT + 24);

    // simulate a theme change: the view re-measures the node element
    mind.nodes.a1._data.view.height = 40;
    layout.layout();
    a1_info = node_info(layout.get_relation_layout(), 'a1');
    assert.equal(a1_info.baseHeight, 40);
    assert.equal(a1_info.height, 40 + 24);
    assert.equal(mind.nodes.a1._data.view.width, NODE_WIDTH);

    // repeated layouts must not accumulate the port height
    layout.layout();
    a1_info = node_info(layout.get_relation_layout(), 'a1');
    assert.equal(a1_info.baseHeight, 40);
    assert.equal(a1_info.height, 64);
    assert.equal(mind.nodes.a1.get_size().h, 64);

    // removing relations gives the measured height back
    mind.set_relations([]);
    layout.layout();
    assert.equal(mind.nodes.a1.get_size().h, 40);
    assert.equal(node_info(layout.get_relation_layout(), 'a1').rows.length, 0);
});

test('moving endpoints while collapsed keeps relation identity', () => {
    const { mind, layout } = build(RELATIONS);
    layout.collapse_node(mind.nodes.a);
    assert.equal(layout.get_relation_layout().groups.length, 1);

    // move b1 under the collapsed branch: every relation becomes internal
    mind.move_node(mind.nodes.b1, '_last_', 'a');
    layout.layout();
    assert.equal(layout.get_relation_layout().groups.length, 0);
    assert.deepEqual(mind.get_relations(), RELATIONS);

    // move it back: the aggregated group reappears unchanged
    mind.move_node(mind.nodes.b1, '_last_', 'b');
    layout.layout();
    const groups = layout.get_relation_layout().groups;
    assert.equal(groups.length, 1);
    assert.deepEqual(groups[0].from, 'a');
    assert.deepEqual(groups[0].to, 'b1');
    assert.deepEqual(groups[0].ids, ['r1', 'r2']);
});

test('removing a subtree drops relations anchored inside it', () => {
    const { mind, layout } = build(RELATIONS);
    assert.equal(mind.remove_node(mind.nodes.b), true);
    assert.deepEqual(mind.get_relations(), [{ id: 'r3', from: 'a1', to: 'a2' }]);

    layout.layout();
    const groups = layout.get_relation_layout().groups;
    assert.equal(groups.length, 1);
    assert.deepEqual(groups[0].from, 'a1');
    assert.deepEqual(groups[0].to, 'a2');
    assert.deepEqual(groups[0].ids, ['r3']);
});

test('repeated refresh produces identical geometry', () => {
    const { mind, layout } = build(RELATIONS);
    layout.layout();
    const first = layout.get_relation_layout();
    layout.layout();
    const second = layout.get_relation_layout();
    assert.deepEqual(second, first);

    // a collapse/expand round trip returns to the same geometry
    layout.collapse_node(mind.nodes.a);
    layout.expand_node(mind.nodes.a);
    assert.deepEqual(layout.get_relation_layout(), first);

    // relations themselves are display-independent
    assert.deepEqual(mind.get_relations(), RELATIONS);
});
