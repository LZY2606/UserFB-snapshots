'use strict';

/**
 * Regression tests for constraint-aware docking.
 *
 * Everything runs against the real dock-spawn DockManager and the
 * deterministic DOM fixture (splitter bars 5px, tab strip + separator 20px).
 * The module exports async run(check) where check(condition, message) performs
 * an actual assertion.
 */

const path = require('node:path');
const {load} = require(path.resolve(__dirname, '../task_support/load.cjs'));

function createHarness(rootWidth, rootHeight)
{
    const env = load();
    const {dockspawn, document} = env;
    const root = document.createElement('div');
    root.style.width = rootWidth + 'px';
    root.style.height = rootHeight + 'px';
    document.body.appendChild(root);
    const manager = new dockspawn.DockManager(root);
    manager.initialize();

    function panel(id, width, height)
    {
        const element = document.createElement('div');
        element.id = id;
        document.body.appendChild(element);
        const container = new dockspawn.PanelContainer(element, manager, id);
        container.resize(width || 200, height || 200);
        return container;
    }

    return {env, dockspawn, document, root, manager, panel};
}

/** Walk a solved tree and validate every geometric invariant. */
function validateGeometry(manager, node, check, label)
{
    const engine = manager._constraintEngine;
    const bar = engine.splitterSize();
    const strip = engine.tabStripSize();
    const type = node.container.containerType;
    const rect = manager.getNodeBounds(node);

    check(rect.width >= 0 && rect.height >= 0, label + ': no negative sizes');

    if (type === 'panel')
    {
        check(rect.width === node.container.width && rect.height === node.container.height,
            label + ': panel outer frame matches its container size');
        const bounds = engine.panelBounds(node.container.elementContent.id);
        check(rect.width >= bounds.minWidth && rect.height >= bounds.minHeight,
            label + ': panel respects minimums');
        check(bounds.maxWidth === null || rect.width <= bounds.maxWidth, label + ': panel respects max width');
        check(bounds.maxHeight === null || rect.height <= bounds.maxHeight, label + ': panel respects max height');
        return;
    }

    if (type === 'horizontal' || type === 'vertical')
    {
        const horizontal = type === 'horizontal';
        const childRects = node.children.map(child => manager.getNodeBounds(child));
        const mainSum = childRects.reduce((sum, r) => sum + (horizontal ? r.width : r.height), 0);
        const bars = (node.children.length - 1) * bar;
        check(mainSum + bars === (horizontal ? rect.width : rect.height),
            label + ': ' + type + ' children plus bars fill the split axis');
        childRects.forEach((r, i) =>
        {
            check(horizontal ? r.height === rect.height : r.width === rect.width,
                label + ': child ' + i + ' fills the cross axis');
        });
        // Offsets are consecutive along the split axis.
        let offset = 0;
        childRects.forEach((r, i) =>
        {
            check(horizontal ? r.x === rect.x + offset : r.y === rect.y + offset,
                label + ': child ' + i + ' offset is consecutive');
            offset += (horizontal ? r.width : r.height) + bar;
        });
        node.children.forEach(child => validateGeometry(manager, child, check, label + '/' + child.container.containerType));
        return;
    }

    if (type === 'fill')
    {
        const visibleStrip = node.children.length > 0 ? strip : 0;
        check(rect.height >= visibleStrip, label + ': fill reserves the tab strip height');
        node.children.forEach(child =>
        {
            const r = manager.getNodeBounds(child);
            check(r.width === rect.width && r.height === rect.height - visibleStrip,
                label + ': every tab (hidden included) fits the shared content area');
            check(r.y === rect.y + visibleStrip, label + ': tab content starts below the strip');
            validateGeometry(manager, child, check, label + '/tab');
        });
    }
}

function findNode(node, predicate)
{
    if (predicate(node)) return node;
    for (const child of node.children)
    {
        const found = findNode(child, predicate);
        if (found) return found;
    }
    return null;
}

exports.run = async function run(check)
{
    // -------------------------------------------------------------------
    // 1. Constraint map validation and defaults
    // -------------------------------------------------------------------
    {
        const h = createHarness(610, 400);
        const {manager, panel} = h;
        const p = panel('p');
        manager.dockFill(manager.context.model.rootNode, p);

        check(manager.setConstraints(null) === false, 'null constraint map rejected');
        check(manager.setConstraints({p: {minWidth: -1}}) === false, 'negative minimum rejected');
        check(manager.setConstraints({p: {minWidth: 1.5}}) === false, 'non-integer minimum rejected');
        check(manager.setConstraints({p: {minWidth: '10'}}) === false, 'string minimum rejected');
        check(manager.setConstraints({p: {minWidth: 200, maxWidth: 100}}) === false, 'min greater than max rejected');
        check(manager.setConstraints({p: {maxWidth: -2}}) === false, 'negative maximum rejected');
        check(manager.setConstraints({p: {maxWidth: NaN}}) === false, 'NaN maximum rejected');
        check(manager.setConstraints({p: {minWidth: 10, maxWidth: null}}) === true, 'null maximum accepted as unbounded');
        const normalized = manager.getConstraints().p;
        check(normalized.minWidth === 10 && normalized.maxWidth === null &&
              normalized.minHeight === 0 && normalized.maxHeight === null,
            'defaults are min 0 and unbounded max');
    }

    // -------------------------------------------------------------------
    // 2. Headline constrained scaling round trip (1:3 weights)
    // -------------------------------------------------------------------
    {
        const h = createHarness(610, 400);
        const {manager, panel} = h;
        const left = panel('left');
        manager.dockFill(manager.context.model.rootNode, left);
        const right = panel('right');
        manager.dockRight(manager.context.model.rootNode, right);
        const root = manager.context.model.rootNode;

        check(manager.setConstraints({
            left: {minWidth: 240, maxWidth: 400},
            right: {minWidth: 100, maxWidth: 760}
        }) === true, 'constraints applied');
        check(manager.setSplitWeights(root, [1, 3]) === true, 'split weights 1:3 accepted');

        const widths = () => root.children.map(n => n.container.width);
        manager.resize(610, 400);
        check(JSON.stringify(widths()) === JSON.stringify([240, 365]), '610px -> 240, 365');
        manager.resize(1010, 400);
        check(JSON.stringify(widths()) === JSON.stringify([251, 754]), '1010px -> 251, 754');
        manager.resize(610, 400);
        check(JSON.stringify(widths()) === JSON.stringify([240, 365]), 'back to 610px -> 240, 365');
        check(JSON.stringify(manager.getNodeWeights(root)) === JSON.stringify([1, 3]),
            'clamping never rewrites the stored preferences');

        // Infeasible root size is rejected and leaves size and layout intact.
        const before = widths();
        check(manager.resize(300, 400) === false, 'infeasible resize returns false');
        check(h.root.clientWidth === 610, 'root width preserved after rejected resize');
        check(JSON.stringify(widths()) === JSON.stringify(before), 'layout preserved after rejected resize');

        // An infeasible constraint map rolls back without partial DOM changes.
        check(manager.setConstraints({left: {minWidth: 5000}}) === false,
            'infeasible setConstraints returns false');
        check(manager.getConstraints().left === undefined ||
              manager.getConstraints().left.minWidth === 240,
            'rejected constraint map is rolled back');
        check(JSON.stringify(widths()) === JSON.stringify(before), 'layout unchanged after rejected constraints');
    }

    // -------------------------------------------------------------------
    // 3. Deep (>=3 level) mixed horizontal/vertical tree, identity + geometry
    // -------------------------------------------------------------------
    {
        const h = createHarness(1000, 700);
        const {manager, panel} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const c = panel('c'); manager.dockDown(manager._findNodeFromContainer(b), c);
        const d = panel('d'); manager.dockLeft(manager._findNodeFromContainer(c), d);
        const root = manager.context.model.rootNode;

        // root(horizontal) -> vertical -> horizontal -> panels: three split levels.
        const vertical = root.children[1];
        check(vertical.container.containerType === 'vertical', 'second level is a vertical split');
        const innerHorizontal = vertical.children[1];
        check(innerHorizontal.container.containerType === 'horizontal', 'third level is a horizontal split');
        const allNodes = [];
        (function collect(n) { allNodes.push(n); n.children.forEach(collect); })(root);
        check(allNodes.every(n => !n.parent || n.parent.children.indexOf(n) >= 0),
            'every child is registered with its parent');
        check(root.children.every(ch => ch.parent === root) &&
              vertical.children.every(ch => ch.parent === vertical) &&
              innerHorizontal.children.every(ch => ch.parent === innerHorizontal),
            'parent identities are correct at every level');

        manager.setConstraints({
            a: {minWidth: 120, maxWidth: 900, minHeight: 200},
            b: {minWidth: 80, minHeight: 100},
            c: {minWidth: 80, minHeight: 120},
            d: {minWidth: 80, minHeight: 120}
        });
        check(manager.resize(1000, 700) === true, 'deep tree solves at 1000x700');
        validateGeometry(manager, root, check, 'deep tree');
        check(manager.getNodeBounds(root).width === 1000 &&
              manager.getNodeBounds(root).height === 700, 'root frame fills the manager element');

        // Shrink and grow: geometry stays valid and sums remain exact.
        check(manager.resize(640, 480) === true, 'deep tree solves after shrink');
        validateGeometry(manager, root, check, 'shrunk deep tree');
        check(manager.resize(1400, 900) === true, 'deep tree solves after grow');
        validateGeometry(manager, root, check, 'grown deep tree');
    }

    // -------------------------------------------------------------------
    // 4. Hidden (unselected) tab tightens the cross axis
    // -------------------------------------------------------------------
    {
        const h = createHarness(600, 500);
        const {manager, panel} = h;
        const first = panel('first'); manager.dockFill(manager.context.model.rootNode, first);
        const fillNode = manager.context.model.rootNode;
        const hidden = panel('hidden'); manager.dockFill(fillNode, hidden);
        check(fillNode.children.length === 2, 'two tabs share one fill group');
        check(fillNode.container.tabHost.activeTab.container === hidden, 'newly docked tab is active');

        // The hidden first tab still demands a tall content area.
        check(manager.setConstraints({first: {minHeight: 400}}) === true, 'hidden tab constraint accepted');
        const range = manager._constraintEngine.measureNode(fillNode);
        check(range.minHeight === 420, 'tab strip (20px) is added on top of the content minimum');
        check(manager.resize(600, 500) === true, 'feasible height accepted');
        check(manager.resize(600, 419) === false, 'height below hidden-tab minimum rejected');
        check(h.root.clientHeight === 500, 'root height preserved after rejected resize');

        // Switching tabs keeps the shared content rectangle and the constraint.
        fillNode.container.setActiveChild(first);
        check(fillNode.container.tabHost.activeTab.container === first, 'tab switching still works');
        check(manager.resize(600, 500) === true, 'layout still solves after switching tabs');
        validateGeometry(manager, fillNode, check, 'tab group');
    }

    // -------------------------------------------------------------------
    // 5. Integer leftover distribution
    // -------------------------------------------------------------------
    {
        const h = createHarness(500, 400);
        const engine = h.manager._constraintEngine;
        check(JSON.stringify(engine.allocateAxis(997, [1, 1], [0, 0], [null, null])) ===
              JSON.stringify([499, 498]), 'two equal weights split an odd total');
        check(engine.allocateAxis(10, [1, 1, 1], [0, 0, 0], [null, null, null])
              .reduce((a, b) => a + b, 0) === 10, 'three-way allocation fills exactly');
        check(engine.allocateAxis(100, [1, 1], [0, 0], [40, 40]) === null,
            'over-constrained allocation is impossible');
        check(JSON.stringify(engine.allocateAxis(30, [1, 1], [10, 20], [null, null])) ===
              JSON.stringify([10, 20]), 'pinned minimums are honoured');

        // Through a real resize the children plus the 5px bar fill the root.
        const {manager, panel} = h;
        const x = panel('x'); manager.dockFill(manager.context.model.rootNode, x);
        const y = panel('y'); manager.dockRight(manager.context.model.rootNode, y);
        const root = manager.context.model.rootNode;
        manager.setSplitWeights(root, [1, 1]);
        check(manager.resize(501, 400) === true, 'odd-width resize succeeds');
        const childWidths = root.children.map(n => n.container.width);
        check(childWidths[0] + childWidths[1] + 5 === 501, 'real split fills the odd root width exactly');
    }

    // -------------------------------------------------------------------
    // 6. Splitter bar stops at the whole-tree feasible boundary
    // -------------------------------------------------------------------
    {
        const h = createHarness(900, 600);
        const {manager, panel} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const c = panel('c'); manager.dockDown(manager._findNodeFromContainer(b), c);
        const root = manager.context.model.rootNode;
        const vertical = root.children[1];
        manager.setConstraints({
            a: {minWidth: 300},
            b: {minWidth: 120},
            c: {minWidth: 120, minHeight: 100}
        });
        manager.resize(900, 600);
        const hbar = root.container.splitterPanel.spiltterBars[0];

        // Dragging far left shrinks the left subtree to its propagated minimum.
        manager.dragSplitter(hbar, -5000, 0);
        check(root.children[0].container.width === 300, 'drag left clamps at left subtree minimum');
        // Dragging far right shrinks the right subtree to its cross-derived minimum.
        manager.dragSplitter(hbar, 5000, 0);
        check(root.children[1].container.width === 120, 'drag right clamps at right subtree minimum');
        validateGeometry(manager, root, check, 'splitter boundary');

        // Commit only updates this pair; the nested vertical weights are untouched.
        const verticalWeightsBefore = manager.getNodeWeights(vertical).slice();
        check(manager.commitSplitterDrag(hbar) === true, 'splitter drag commits');
        const rootWeights = manager.getNodeWeights(root);
        check(rootWeights[1] === 120, 'committed preference records the dragged size');
        check(JSON.stringify(manager.getNodeWeights(vertical)) === JSON.stringify(verticalWeightsBefore),
            'other split nodes keep their relative preferences');
    }

    // -------------------------------------------------------------------
    // 7. Dock wheel: preview purity, save-during-preview, infeasible drop, cancel
    // -------------------------------------------------------------------
    {
        const h = createHarness(1000, 700);
        const {manager, panel, dockspawn} = h;
        let docks = 0;
        manager.addLayoutListener({onDock: () => docks++});
        const host = panel('host'); manager.dockFill(manager.context.model.rootNode, host);
        const fillNode = manager.context.model.rootNode;
        const baselineDocks = docks; // the initial dockFill already fired once

        const floater = panel('floater');
        const dialog = new dockspawn.Dialog(floater, manager);
        manager.onDialogDragStarted(dialog, {pageX: 0, pageY: 0, clientX: 0, clientY: 0});
        const wheel = manager.dockWheel;
        wheel.activeNode = fillNode;
        const rightItem = wheel.wheelItems['right'];

        check(rightItem.onMouseMoved({}) === undefined, 'hovering a feasible candidate highlights it');
        check(rightItem.active === true, 'feasible wheel item is active');
        check(wheel.elementPanelPreview.parentNode === manager.element, 'preview rectangle is shown');
        const savedDuringPreview = manager.saveState();
        check(savedDuringPreview.indexOf('"floater"') < 0,
            'saveState during preview never includes the candidate tree');
        check(manager.context.model.rootNode === fillNode, 'preview does not change the committed root');

        // Shrink feasibility away: the floating panel now cannot fit beside host.
        check(manager.setConstraints({floater: {minWidth: 9000}}) === true,
            'constraint on floating panel does not disturb the current tree');
        check(manager.previewDock(fillNode, floater, 'horizontal', false) === null,
            'infeasible candidate has no preview bounds');
        check(wheel.onDialogDropped(dialog) === false, 'drop on an infeasible candidate returns false');
        check(!!floater.floatingDialog && !!dialog.elementDialog.parentNode,
            'floating dialog and its panel are untouched after a failed drop');
        check(docks === baselineDocks, 'failed drop does not fire onDock');
        wheel.hideWheel();
        check(wheel.elementPanelPreview.parentNode === null, 'cancelling removes the preview');

        // Make it feasible again and dock successfully after the cancellation.
        manager.setConstraints({floater: {minWidth: 0}});
        check(manager.dockDialogRight(fillNode, dialog) === true, 'dock succeeds after cancellation');
        check(!floater.floatingDialog, 'successful dock consumes the floating dialog');
        check(docks === baselineDocks + 1, 'successful dock fires onDock exactly once');
        const newRoot = manager.context.model.rootNode;
        check(newRoot.container.containerType === 'horizontal' && newRoot.children.length === 2,
            'successful dock builds the split tree');
        validateGeometry(manager, newRoot, check, 'committed wheel dock');
    }

    // -------------------------------------------------------------------
    // 8. getDockBounds stays side-effect free and returns null when infeasible
    // -------------------------------------------------------------------
    {
        const h = createHarness(900, 600);
        const {manager, panel} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const root = manager.context.model.rootNode;
        const probe = panel('probe');

        const saved = manager.saveState();
        const refs = root.children.map(n => n);
        const bounds = manager.layoutEngine.getDockBounds(root.children[1], probe, 'horizontal', false);
        check(!!bounds && bounds.width > 0, 'getDockBounds returns a rectangle for a feasible candidate');
        check(root.children.every((n, i) => n === refs[i]), 'getDockBounds does not move tree nodes');
        check(manager.saveState() === saved, 'getDockBounds does not change saveState');
        check(!!probe.elementPanel.parentNode, 'getDockBounds leaves the candidate panel in place');

        manager.setConstraints({probe: {minWidth: 99999}});
        check(manager.layoutEngine.getDockBounds(root.children[1], probe, 'horizontal', false) === null,
            'getDockBounds returns null for an infeasible candidate');
    }

    // -------------------------------------------------------------------
    // 9. saveState format and loadState across different root sizes
    // -------------------------------------------------------------------
    {
        const h = createHarness(1000, 700);
        const {manager, panel} = h;
        const doc = panel('doc'); manager.dockFill(manager.context.model.rootNode, doc);
        const top = panel('top'); manager.dockRight(manager.context.model.rootNode, top);
        const bottom = panel('bottom'); manager.dockDown(manager._findNodeFromContainer(top), bottom);
        const root = manager.context.model.rootNode;
        const vertical = root.children[1];
        manager.setSplitWeights(root, [3, 2]);
        manager.setSplitWeights(vertical, [4, 1]);
        manager.setConstraints({doc: {minWidth: 200}, top: {minHeight: 80}, bottom: {minHeight: 80}});

        const json = JSON.parse(manager.saveState());
        check(json.version === 1 && json.tree.containerType === 'horizontal',
            'serialized envelope uses version 1 and the root container type');
        check(Array.isArray(json.tree.state.weights) &&
              JSON.stringify(json.tree.state.weights) === JSON.stringify([3, 2]),
            'split node stores preference weights, not clamped pixels');
        const fillInfo = json.tree.children[0];
        check(fillInfo.containerType === 'fill' &&
              fillInfo.state.documentManager === true &&
              fillInfo.state.activeIndex === 0,
            'document manager flag and active index are serialized');
        const verticalInfo = json.tree.children[1];
        check(JSON.stringify(verticalInfo.state.weights) === JSON.stringify([4, 1]),
            'nested vertical weights are serialized');
        check(JSON.stringify(json).indexOf('width') < 0 && JSON.stringify(json).indexOf('height') < 0,
            'no temporary pixel rectangles are serialized');

        // Restore at a different root size; it must re-solve, not reuse pixels.
        check(manager.resize(1280, 820) === true, 'grow before restoring');
        check(manager.loadState(manager.saveState()) === true, 'loadState succeeds');
        const restored = manager.context.model.rootNode;
        check(h.root.clientWidth === 1280 && h.root.clientHeight === 820, 'restore keeps the current root size');
        check(JSON.stringify(manager.getNodeWeights(restored)) === JSON.stringify([3, 2]),
            'restored root preferences match the saved weights');
        validateGeometry(manager, restored, check, 'restored tree');

        // Repeated save/restore does not drift.
        const stateA = manager.saveState();
        check(manager.loadState(stateA) === true, 'second restore succeeds');
        check(manager.saveState() === stateA, 'repeated save/restore does not drift');

        // Empty document manager round trip.
        const h2 = createHarness(400, 300);
        const emptyJson = JSON.parse(h2.manager.saveState());
        check(emptyJson.tree.state.documentManager === true &&
              emptyJson.tree.state.activeIndex === -1, 'empty document manager uses activeIndex -1');
        check(h2.manager.loadState(h2.manager.saveState()) === true, 'empty document manager restores');
        check(h2.manager.context.model.rootNode.children.length === 0, 'restored document manager stays empty');
    }

    // -------------------------------------------------------------------
    // 10. loadState rejects malformed / infeasible documents atomically
    // -------------------------------------------------------------------
    {
        const h = createHarness(1000, 700);
        const {manager, panel, dockspawn} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const goodRoot = manager.context.model.rootNode;
        const goodState = manager.saveState();

        const reject = (json, message) =>
        {
            check(manager.loadState(json) === false, message + ': returns false');
            check(manager.context.model.rootNode === goodRoot, message + ': tree is untouched');
        };
        reject('{not json', 'malformed JSON');
        reject(JSON.stringify({version: 2, tree: {}}), 'unknown version');
        reject(JSON.stringify({version: 1}), 'missing tree');
        reject(JSON.stringify({version: 1, tree: {containerType: 'panel', state: {element: 'ghost'}, children: []}}),
            'unknown panel id');
        const duplicate = {version: 1, tree: {containerType: 'horizontal', state: {weights: [1, 1]}, children: [
            {containerType: 'panel', state: {element: 'a'}, children: []},
            {containerType: 'panel', state: {element: 'a'}, children: []}]}};
        reject(JSON.stringify(duplicate), 'duplicate panel id');
        const badWeights = {version: 1, tree: {containerType: 'vertical', state: {weights: [1]}, children: [
            {containerType: 'panel', state: {element: 'a'}, children: []},
            {containerType: 'panel', state: {element: 'b'}, children: []}]}};
        reject(JSON.stringify(badWeights), 'weight length mismatch');
        const negativeWeight = {version: 1, tree: {containerType: 'vertical', state: {weights: [1, -2]}, children: [
            {containerType: 'panel', state: {element: 'a'}, children: []},
            {containerType: 'panel', state: {element: 'b'}, children: []}]}};
        reject(JSON.stringify(negativeWeight), 'negative weight');
        reject(JSON.stringify({version: 1, tree: {containerType: 'mystery', state: {}, children: []}}),
            'unknown container type');

        // Infeasible layout: a floating panel with a huge minimum gets docked.
        const z = panel('z');
        const dialog = new dockspawn.Dialog(z, manager);
        manager.setConstraints({z: {minWidth: 9000}});
        const infeasible = JSON.parse(goodState);
        infeasible.tree.children.push({containerType: 'panel', state: {element: 'z'}, children: []});
        infeasible.tree.state.weights = [1, 1, 1];
        check(manager.loadState(JSON.stringify(infeasible)) === false, 'infeasible layout returns false');
        check(!!z.floatingDialog, 'floating panel survives an infeasible restore');
        check(manager.context.model.rootNode === goodRoot, 'committed tree survives an infeasible restore');

        // Normal operation still works after all rejections.
        check(manager.resize(1000, 700) === true, 'resize works after rejected loads');
        check(manager.loadState(goodState) === true, 'valid load works after rejected loads');
        check(manager.saveState() === goodState, 'state is still intact after rejected loads');
    }

    // -------------------------------------------------------------------
    // 11. Event counts and undock keep working
    // -------------------------------------------------------------------
    {
        const h = createHarness(900, 600);
        const {manager, panel} = h;
        const events = {dock: 0, undock: 0};
        manager.addLayoutListener({onDock: () => events.dock++, onUndock: () => events.undock++});
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const c = panel('c'); manager.dockDown(manager._findNodeFromContainer(b), c);
        check(events.dock === 3, 'each successful dock fires onDock once');

        // An infeasible dock leaves the onDock count stable.
        const big = panel('big');
        manager.setConstraints({big: {minWidth: 99999}});
        const countNow = events.dock;
        check(manager.dockRight(manager.context.model.rootNode, big) === false,
            'over-constrained dock is rejected');
        check(events.dock === countNow, 'rejected dock fires no onDock');
        check(big.elementPanel.parentNode !== null, 'rejected dock leaves the panel in place');

        const dialog = manager.requestUndockToDialog(c,
            {clientX: 5, clientY: 5, pageX: 5, pageY: 5}, {x: 0, y: 0});
        check(!!dialog, 'undock creates a floating dialog');
        check(events.undock === 1, 'undock fires onUndock exactly once');
        validateGeometry(manager, manager.context.model.rootNode, check, 'tree after undock');
    }

    // -------------------------------------------------------------------
    // 12. setSplitWeights validation and preference independence on resize
    // -------------------------------------------------------------------
    {
        const h = createHarness(800, 600);
        const {manager, panel} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const root = manager.context.model.rootNode;

        check(manager.setSplitWeights(root, [1]) === false, 'wrong weight count rejected');
        check(manager.setSplitWeights(root, [1, 0]) === false, 'zero weight rejected');
        check(manager.setSplitWeights(root, [1, Infinity]) === false, 'infinite weight rejected');
        check(manager.setSplitWeights(root, [2, 5]) === true, 'valid weights accepted');
        manager.resize(800, 600);
        const at800 = root.children.map(n => n.container.width);
        manager.resize(420, 600);
        const at420 = root.children.map(n => n.container.width);
        check(at800.some((v, i) => v !== at420[i]), 'clamping changes pixel sizes when the root shrinks');
        check(JSON.stringify(manager.getNodeWeights(root)) === JSON.stringify([2, 5]),
            'the stored preferences are independent of pixel clamping');
        manager.resize(800, 600);
        check(JSON.stringify(root.children.map(n => n.container.width)) === JSON.stringify(at800),
            'growing back reproduces the same solved pixels');
    }

    // -------------------------------------------------------------------
    // 13. Three-child split: middle splitter only touches its own pair
    // -------------------------------------------------------------------
    {
        const h = createHarness(1000, 600);
        const {manager, panel} = h;
        const a = panel('a'); manager.dockFill(manager.context.model.rootNode, a);
        const b = panel('b'); manager.dockRight(manager.context.model.rootNode, b);
        const c = panel('c'); manager.dockRight(manager._findNodeFromContainer(b), c);
        const root = manager.context.model.rootNode;

        check(root.container.containerType === 'horizontal' && root.children.length === 3,
            'a same-orientation dock produces a three-child split');
        check(root.container.splitterPanel.spiltterBars.length === 2, 'two splitter bars are created');
        check(manager.setSplitWeights(root, [1, 1, 1]) === true, 'three weights accepted');
        manager.resize(1000, 600);
        const widths = () => root.children.map(n => n.container.width);
        check(widths().reduce((s, v) => s + v, 0) + 10 === 1000, 'three children and two 5px bars fill the root');

        const middleBar = root.container.splitterPanel.spiltterBars[1];
        check(middleBar.previousContainer === b && middleBar.nextContainer === c,
            'the middle bar joins the middle and right children');
        const before = widths();
        check(manager.dragSplitter(middleBar, 40, 0) === true, 'middle splitter drag is applied');
        const after = widths();
        check(after[0] === before[0], 'dragging the middle bar does not resize the first child');
        check(after[1] === before[1] + 40 && after[2] === before[2] - 40,
            'the middle bar moves size only between its own pair');
        check(manager.commitSplitterDrag(middleBar) === true, 'middle drag commits');
        const weights = manager.getNodeWeights(root);
        check(weights[0] === 1 && weights[1] === after[1] && weights[2] === after[2],
            'committing updates the dragged pair and preserves the untouched child preference');
        validateGeometry(manager, root, check, 'three-child split');
    }

    // -------------------------------------------------------------------
    // 14. Preview keeps committed layout and saveState stable across a resize
    // -------------------------------------------------------------------
    {
        const h = createHarness(900, 600);
        const {manager, panel, dockspawn} = h;
        const host = panel('host'); manager.dockFill(manager.context.model.rootNode, host);
        const fillNode = manager.context.model.rootNode;
        const guest = panel('guest');
        const dialog = new dockspawn.Dialog(guest, manager);

        manager.onDialogDragStarted(dialog, {pageX: 0, pageY: 0, clientX: 0, clientY: 0});
        const wheel = manager.dockWheel;
        wheel.activeNode = fillNode;
        wheel.wheelItems['left'].onMouseMoved({});
        const stateWhilePreviewing = manager.saveState();

        // A normal resize while the preview is open updates the committed tree only.
        check(manager.resize(760, 520) === true, 'resize during an open preview still works');
        check(manager.saveState() === stateWhilePreviewing,
            'the candidate tree never leaks into saveState across the preview resize');
        check(manager.context.model.rootNode === fillNode, 'committed root is unchanged during preview');
        wheel.hideWheel();
        check(wheel.elementPanelPreview.parentNode === null, 'moving out clears the preview');
        check(manager.saveState() === stateWhilePreviewing, 'saveState is identical after cancelling');
        dialog.destroy();
    }
};
