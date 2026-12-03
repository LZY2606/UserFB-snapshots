import { createDOM } from '../task_support/dom.mjs';

const rowRenderer = (node) => `<div data-id="${node.id}" data-height="20">${node.name || node.id}</div>`;

const ids = (tree) => tree.nodes.map((node) => node.id).join(',');

// publication: option validation, batched pre-order publishing, remembered
// open state, per-frame render budget, event semantics, simultaneous jobs.
export async function publication(c) {
    const env = createDOM();
    const { default: InfiniteTree } = await import('../src/infinite-tree.js');
    const el = document.querySelector('#tree');

    // --- Invalid option values throw RangeError before any DOM is created ---
    const invalidProgressive = [
        { batchSize: 0, estimatedRowHeight: 20 },
        { batchSize: -3, estimatedRowHeight: 20 },
        { batchSize: 2.5, estimatedRowHeight: 20 },
        { batchSize: '32', estimatedRowHeight: 20 },
        { batchSize: 32, estimatedRowHeight: 0 },
        { batchSize: 32, estimatedRowHeight: -1 },
        { batchSize: 32, estimatedRowHeight: NaN },
        { batchSize: 32, estimatedRowHeight: Infinity },
        { estimatedRowHeight: 20 },
        { batchSize: 32 },
        {}
    ];
    for (const progressive of invalidProgressive) {
        let thrown = null;
        try {
            new InfiniteTree({ el, data: [], progressive });
        } catch (err) {
            thrown = err;
        }
        c.check(thrown instanceof RangeError, `RangeError for progressive=${JSON.stringify(progressive)}`);
        c.check(el.childNodes.length === 0, 'no DOM is created for invalid progressive options');
    }

    // --- Incompatible combinations are explicitly rejected ---
    const incompatible = [
        { layout: 'table' },
        { autoOpen: true },
        { loadNodes: () => {} },
        { shouldLoadNodes: () => false }
    ];
    for (const extra of incompatible) {
        let thrown = null;
        try {
            new InfiniteTree({ el, data: [], progressive: { batchSize: 2, estimatedRowHeight: 20 }, ...extra });
        } catch (err) {
            thrown = err;
        }
        c.check(thrown !== null, `progressive rejects ${Object.keys(extra)[0]}`);
        c.check(el.childNodes.length === 0, 'no DOM is created for rejected combinations');
    }

    // --- Normal mode keeps those usages ---
    const plain = new InfiniteTree({
        el,
        data: [{ id: 'p0', children: [{ id: 'p0c' }] }],
        layout: 'table',
        autoOpen: true
    });
    c.check(plain.nodes.length === 2, 'normal mode keeps table layout and autoOpen');
    plain.destroy();

    // --- Batched pre-order publication ---
    let renders = 0;
    const countedRenderer = (node) => {
        renders++;
        return rowRenderer(node);
    };
    const data = [
        { id: 'root1', children: [
            { id: 'a' },
            { id: 'b', state: { open: true }, children: [{ id: 'b0' }, { id: 'b1' }, { id: 'b2' }] },
            { id: 'c' }, { id: 'd' }, { id: 'e' }, { id: 'f' }, { id: 'g' }
        ] },
        { id: 'root2', children: [{ id: 'h' }, { id: 'i' }] },
        { id: 'tail' }
    ];
    const tree = new InfiniteTree({
        el,
        data,
        rowRenderer: countedRenderer,
        rowsInBlock: 4,
        blocksInCluster: 2,
        progressive: { batchSize: 3, estimatedRowHeight: 20 }
    });
    const openEvents = [];
    tree.on('openNode', (node) => openEvents.push(node.id));

    const root1 = tree.getNodeById('root1');
    const root2 = tree.getNodeById('root2');
    c.check(tree.nodes.length === 3, 'initially closed tree publishes top-level rows only');
    c.check(root1.state.total === 0, 'no published descendants initially');

    c.check(tree.openNode(root1) === true, 'openNode accepts a visible node');
    c.check(root1.state.open === true, 'node is marked open immediately');
    c.check(tree.getOpenNodes().indexOf(root1) >= 0, 'node joins the open nodes immediately');
    c.check(tree.nodes.length === 3, 'openNode returns before publishing any descendant');
    c.check(env.pendingFrames() === 1, 'publishing starts on the next animation frame');

    c.check(tree.openNode(root1) === false, 're-opening an expanding node is rejected');
    c.check(tree.openNode(tree.getNodeById('a')) === false, 'openNode on a hidden node returns false');

    // Frame 1 publishes a contiguous pre-order prefix and enters the
    // remembered-open subdirectory b.
    renders = 0;
    env.flushFrame();
    c.check(renders <= 3 + 2, 'rowRenderer runs at most batchSize+2 times per frame');
    c.check(ids(tree) === 'root1,a,b,b0,root2,tail', 'first batch is a pre-order prefix');
    c.check(root1.state.total === 3, 'state.total counts published descendants');
    c.check(tree.getRootNode().state.total === 6, 'ancestor totals follow the batches');
    c.check(tree.getOpenNodes().indexOf(tree.getNodeById('b')) >= 0, 'remembered-open subdirectory is traversed');
    c.check(tree.nodes.every((node, i) => node === tree.getNodeById(node.id) && tree.rows[i].indexOf(`data-id="${node.id}"`) >= 0), 'node identity and rows stay aligned');
    c.check(tree.contentElement.querySelector('[data-id="c"]') === null, 'unpublished nodes stay out of the DOM');
    c.check(tree.nodes[4].id === 'root2' && tree.nodes[5].id === 'tail', 'siblings after the parent stay in place');

    renders = 0;
    env.flushFrame();
    c.check(renders <= 3 + 2, 'render budget holds on the second frame');
    c.check(ids(tree) === 'root1,a,b,b0,b1,b2,c,root2,tail', 'second batch continues the pre-order sequence');

    env.flushFrame();
    c.check(ids(tree) === 'root1,a,b,b0,b1,b2,c,d,e,f,root2,tail', 'third batch');

    renders = 0;
    env.flushFrame();
    c.check(renders <= 3 + 2, 'render budget holds on the final frame');
    c.check(tree.nodes.length === 13, 'all descendants published');
    c.check(root1.state.total === 10, 'state.total is the published descendant count');
    c.check(openEvents.join(',') === 'root1', 'openNode is emitted exactly once when expansion completes');
    c.check(env.pendingFrames() === 0, 'no frame is scheduled after completion');

    // The DOM only keeps the visible window plus the buffer rows.
    const mounted = tree.contentElement.querySelectorAll('[data-id]').length;
    c.check(mounted === 7, 'DOM keeps viewport rows plus one rowsInBlock of buffer');
    const bottomSpace = tree.contentElement.querySelector('.infinite-tree-bottom-space');
    c.check(bottomSpace && bottomSpace.style.height === '120px', 'bottom placeholder sums the remaining rows');

    // --- Simultaneous expansions commit within the same frame ---
    c.check(tree.closeNode(root1) === true, 'closeNode works after completion');
    c.check(tree.nodes.length === 3, 'closeNode removes published descendants synchronously');

    c.check(tree.openNode(root1) === true, 're-opening starts a new job');
    c.check(tree.openNode(root2, { silent: true }) === true, 'second branch opens simultaneously');
    env.flushFrame();
    c.check(ids(tree) === 'root1,a,b,b0,root2,h,i,tail', 'both jobs publish within their own budget in one frame');
    env.flushFrame();
    env.flushFrame();
    env.flushFrame();
    c.check(tree.nodes.length === 15, 'both expansions complete');
    c.check(openEvents.filter((id) => id === 'root2').length === 0, 'silent suppresses the openNode event');
    c.check(openEvents.filter((id) => id === 'root1').length === 2, 'one openNode event per completed expansion');

    tree.destroy();
}

// measurement_anchor: variable row heights, ResizeObserver reports, spacer
// math, scroll anchoring, user scroll takeover, loadData generations.
export async function measurement_anchor(c) {
    const env = createDOM();
    const { default: InfiniteTree } = await import('../src/infinite-tree.js');

    const freshData = () => [
        { id: 'f0', children: [{ id: 'c0' }, { id: 'c1' }, { id: 'c2' }] },
        ...Array.from({ length: 30 }, (_, i) => ({ id: `t${i}` }))
    ];
    const tree = new InfiniteTree({
        el: document.querySelector('#tree'),
        data: freshData(),
        rowRenderer,
        rowsInBlock: 10,
        blocksInCluster: 2,
        progressive: { batchSize: 4, estimatedRowHeight: 20 }
    });
    c.check(tree.nodes.length === 31, 'initial rows');
    c.check(env.resizeObservers.length === 1, 'a ResizeObserver tracks mounted rows');

    // Viewport is 60px, rows are estimated at 20px: scrollTop=105 anchors on
    // row index 5 (t4) with an intra-row offset of 5.
    tree.scrollElement.scrollTop = 105;
    c.check(tree.nodes[5].id === 't4', 'anchor row at index 5');

    c.check(tree.openNode(tree.getNodeById('f0')) === true, 'open the folder');
    env.flushFrame();
    c.check(tree.scrollElement.scrollTop === 165, 'publishing 3 rows before the anchor shifts scrollTop by 60');
    c.check(tree.nodes[8].id === 't4', 'anchor node moved down by 3 rows');

    // Measurement reports: invalid values are ignored, the last valid report
    // of a frame wins, and sizes merge with the expansion commit.
    const observer = env.resizeObservers[0];
    const c0el = tree.contentElement.querySelector('[data-id="c0"]');
    c.check(!!c0el, 'published row is mounted and observed');
    observer.deliver(c0el, NaN);
    observer.deliver(c0el, -5);
    observer.deliver(c0el, 0);
    observer.deliver(c0el, 40);
    observer.deliver(c0el, 50);
    env.flushFrame();
    c.check(tree.scrollElement.scrollTop === 195, 'last valid report wins and grows the row 20 -> 50');

    // The user scrolls between frames; the next commit follows the new
    // viewport instead of the original anchor.
    tree.scrollElement.scrollTop = 400;
    const t4el = tree.contentElement.querySelector('[data-id="t4"]');
    c.check(!!t4el, 't4 is still mounted');
    observer.deliver(t4el, 30);
    env.flushFrame();
    c.check(tree.scrollElement.scrollTop === 410, 'commit anchors on the row visible after the user scroll');

    // Placeholder heights are sums of published row heights, and the DOM only
    // keeps viewport-intersecting rows plus one rowsInBlock of buffer.
    const topSpace = tree.contentElement.querySelector('.infinite-tree-top-space');
    const bottomSpace = tree.contentElement.querySelector('.infinite-tree-bottom-space');
    c.check(topSpace && topSpace.style.height === '190px', 'top placeholder sums heights before the window');
    c.check(bottomSpace && bottomSpace.style.height === '40px', 'bottom placeholder sums heights after the window');
    c.check(tree.contentElement.querySelectorAll('[data-id]').length === 24, 'DOM keeps only the window plus buffers');

    // Heights are cached by node identity and reused after collapse/reopen.
    c.check(tree.closeNode(tree.getNodeById('f0')) === true, 'collapse the folder');
    c.check(tree.nodes.length === 31, 'published descendants removed');
    c.check(tree.scrollElement.scrollTop === 320, 'anchor kept across the collapse');
    c.check(tree.openNode(tree.getNodeById('f0')) === true, 're-open the folder');
    env.flushFrame();
    c.check(tree.scrollElement.scrollTop === 410, 'measured heights are reused after re-expansion');

    // loadData starts a new generation and clears measured heights; late
    // reports from the previous generation are ignored.
    const staleEl = tree.contentElement.querySelector('[data-id="t14"]');
    c.check(!!staleEl, 'row element of the current generation');
    tree.loadData(freshData());
    c.check(tree.clusterize.computeTotalHeight() === 620, 'loadData clears measured heights');
    observer.deliver(staleEl, 99);
    c.check(env.pendingFrames() === 0, 'a stale report schedules no frame');
    env.flushFrame();
    c.check(tree.clusterize.computeTotalHeight() === 620, 'stale reports cannot write current heights');

    tree.destroy();

    // An intra-row offset that exceeds the shortened row height shrinks into it.
    const el3 = document.createElement('div');
    document.body.appendChild(el3);
    const shrink = new InfiniteTree({
        el: el3,
        data: [{ id: 'big' }, ...Array.from({ length: 10 }, (_, i) => ({ id: `u${i}` }))],
        rowRenderer,
        rowsInBlock: 10,
        progressive: { batchSize: 2, estimatedRowHeight: 20 }
    });
    const observer2 = env.resizeObservers[env.resizeObservers.length - 1];
    const bigEl = shrink.contentElement.querySelector('[data-id="big"]');
    observer2.deliver(bigEl, 60);
    env.flushFrame();
    shrink.scrollElement.scrollTop = 50; // anchor: big, offset 50 of 60
    observer2.deliver(bigEl, 20);
    env.flushFrame();
    c.check(shrink.scrollElement.scrollTop === 20, 'intra-row offset shrinks into the shortened row');
    shrink.destroy();

    // Content shorter than one viewport keeps scrollTop at 0.
    const el2 = document.createElement('div');
    document.body.appendChild(el2);
    const small = new InfiniteTree({
        el: el2,
        data: [{ id: 's0', children: [{ id: 's0c' }] }, { id: 's1' }],
        rowRenderer,
        progressive: { batchSize: 2, estimatedRowHeight: 20 }
    });
    small.scrollElement.scrollTop = 30;
    small.openNode(small.getNodeById('s0'));
    env.flushFrame();
    c.check(small.scrollElement.scrollTop === 0, 'content shorter than one viewport keeps scrollTop at 0');
    small.destroy();
}

// collapse_lifecycle: interleaved collapse/reopen, job termination, cursor
// truncation, late reports from unobserved rows, destroy.
export async function collapse_lifecycle(c) {
    const env = createDOM();
    const { default: InfiniteTree } = await import('../src/infinite-tree.js');

    const tree = new InfiniteTree({
        el: document.querySelector('#tree'),
        data: [
            { id: 'P', children: [
                { id: 'x0' },
                { id: 'x1', children: [{ id: 'y0' }, { id: 'y1' }, { id: 'y2' }, { id: 'y3' }] },
                { id: 'x2', state: { open: true }, children: [{ id: 'z0' }, { id: 'z1' }] },
                { id: 'x3' }, { id: 'x4' }, { id: 'x5' }, { id: 'x6' }, { id: 'x7' }
            ] },
            { id: 'Q', children: [{ id: 'q0' }, { id: 'q1' }] },
            { id: 'tail' }
        ],
        rowRenderer,
        rowsInBlock: 4,
        blocksInCluster: 2,
        progressive: { batchSize: 2, estimatedRowHeight: 20 }
    });
    const openEvents = [];
    tree.on('openNode', (node) => openEvents.push(node.id));
    const P = tree.getNodeById('P');

    // Collapsing mid-expansion invalidates the remaining work immediately.
    tree.openNode(P);
    env.flushFrame();
    c.check(ids(tree) === 'P,x0,x1,Q,tail', 'first batch published');
    c.check(tree.closeNode(P) === true, 'collapse while the expansion is running');
    c.check(tree.nodes.length === 3, 'published descendants are removed synchronously');
    c.check(P.state.open === false && P.state.total === 0, 'node is closed with no published descendants');
    env.flushFrame();
    c.check(tree.nodes.length === 3, 'late frames do not resurrect rows');
    c.check(openEvents.length === 0, 'a cancelled job emits no openNode');
    c.check(env.pendingFrames() === 0, 'no frame remains scheduled');

    // Re-opening starts a new job; remembered open intent is preserved.
    tree.openNode(P);
    for (let i = 0; i < 5; ++i) {
        env.flushFrame();
    }
    c.check(tree.nodes.length === 13, 're-expansion publishes in batches again');
    c.check(ids(tree) === 'P,x0,x1,x2,z0,z1,x3,x4,x5,x6,x7,Q,tail', 'remembered-open subdirectory is traversed, closed ones are not');
    c.check(openEvents.join(',') === 'P', 'openNode fired once for the completed expansion');

    // A child expansion job is terminated when its ancestor collapses.
    openEvents.length = 0;
    tree.closeNode(P);
    tree.openNode(P);
    env.flushFrame(); // publishes x0, x1
    const x1 = tree.getNodeById('x1');
    c.check(tree.openNode(x1) === true, 'a published child can expand while its parent is expanding');
    env.flushFrame(); // P publishes x2, z0; x1 publishes y0, y1
    c.check(ids(tree) === 'P,x0,x1,y0,y1,x2,z0,Q,tail', 'nested job publishes right after its own root');
    tree.closeNode(P);
    c.check(tree.nodes.length === 3, 'collapsing the parent removes all published descendants');
    env.flushFrame();
    env.flushFrame();
    c.check(tree.nodes.length === 3, 'the child job is terminated with its ancestor');
    c.check(openEvents.length === 0, 'terminated jobs emit no openNode');

    // The child kept its open intent: re-expanding the parent traverses it.
    tree.openNode(P);
    for (let i = 0; i < 7; ++i) {
        env.flushFrame();
    }
    c.check(tree.nodes.length === 17, 'remembered open intent of the child is honored by the new job');
    c.check(ids(tree) === 'P,x0,x1,y0,y1,y2,y3,x2,z0,z1,x3,x4,x5,x6,x7,Q,tail', 'child subtree publishes as part of the parent job');
    c.check(openEvents.join(',') === 'P', 'one openNode for the completed expansion');

    // Selection behavior is preserved: selecting a node inside a collapsed
    // range moves the selection to the collapsed parent.
    c.check(tree.selectNode(tree.getNodeById('y1')) === true, 'select a visible descendant');
    tree.closeNode(P);
    c.check(tree.getSelectedNode() === P, 'selection moves to the collapsed parent');

    // destroy cancels pending frames and disconnects observers.
    const observer = env.resizeObservers[0];
    c.check(observer.targets.size > 0, 'mounted rows are observed');
    const oldEl = tree.contentElement.querySelector('[data-id]');
    c.check(tree.openNode(tree.getNodeById('Q')) === true, 'schedule one more expansion');
    c.check(env.pendingFrames() === 1, 'a frame is pending');
    tree.destroy();
    c.check(env.pendingFrames() === 0, 'destroy cancels the pending frame');
    c.check(env.flushFrame() === 0, 'no frame runs after destroy');
    c.check(observer.targets.size === 0, 'destroy disconnects the observer');
    observer.deliver(oldEl, 50); // must be ignored without throwing
    c.check(env.pendingFrames() === 0, 'reports after destroy are ignored');

    // Collapsing a remembered-open child mid-traversal truncates the parent
    // job, which then continues with the child's next sibling.
    const el2 = document.createElement('div');
    document.body.appendChild(el2);
    const tree2 = new InfiniteTree({
        el: el2,
        data: [
            { id: 'R', children: [
                { id: 'm0' },
                { id: 'M', state: { open: true }, children: [{ id: 'n0' }, { id: 'n1' }, { id: 'n2' }, { id: 'n3' }] },
                { id: 'm1' }, { id: 'm2' }
            ] },
            { id: 'tail' }
        ],
        rowRenderer,
        rowsInBlock: 4,
        progressive: { batchSize: 2, estimatedRowHeight: 20 }
    });
    const openEvents2 = [];
    tree2.on('openNode', (node) => openEvents2.push(node.id));
    tree2.openNode(tree2.getNodeById('R'));
    env.flushFrame(); // m0, M
    env.flushFrame(); // n0, n1 (R's job is traversing into M)
    c.check(ids(tree2) === 'R,m0,M,n0,n1,tail', 'parent job traverses the remembered-open child');
    const M = tree2.getNodeById('M');
    c.check(tree2.closeNode(M) === true, 'close the remembered-open child mid-traversal');
    c.check(ids(tree2) === 'R,m0,M,tail', 'published descendants of the child are removed');
    env.flushFrame();
    c.check(ids(tree2) === 'R,m0,M,m1,m2,tail', 'the parent job continues with the next sibling');
    c.check(openEvents2.join(',') === 'R', 'the parent job completes once');
    c.check(tree2.nodes.some((node) => node.id === 'n2') === false, 'unpublished grandchildren never appear');
    c.check(env.pendingFrames() === 0, 'no frame remains scheduled');
    tree2.destroy();

    // Rows leaving the window stop being observed; late reports from old DOM
    // elements cannot write current heights.
    const el3 = document.createElement('div');
    document.body.appendChild(el3);
    const tree3 = new InfiniteTree({
        el: el3,
        data: Array.from({ length: 30 }, (_, i) => ({ id: `r${i}` })),
        rowRenderer,
        rowsInBlock: 4,
        progressive: { batchSize: 2, estimatedRowHeight: 20 }
    });
    const observer3 = env.resizeObservers[env.resizeObservers.length - 1];
    const firstEl = tree3.contentElement.querySelector('[data-id="r0"]');
    c.check(!!firstEl, 'first row is mounted');
    tree3.scrollElement.scrollTop = 400;
    tree3.update(); // re-window at the new scroll position
    c.check(tree3.contentElement.querySelector('[data-id="r0"]') === null, 'the row left the window');
    observer3.deliver(firstEl, 55);
    c.check(env.pendingFrames() === 0, 'late reports from unobserved rows schedule no frame');
    env.flushFrame();
    c.check(tree3.clusterize.computeTotalHeight() === 600, 'late reports cannot write current heights');
    tree3.destroy();

    // If a collapse hides the anchor, the nearest still visible ancestor is
    // used with an intra-row offset of 0.
    const el4 = document.createElement('div');
    document.body.appendChild(el4);
    const tree4 = new InfiniteTree({
        el: el4,
        data: [
            { id: 'lead' },
            { id: 'fold', children: [{ id: 'k0' }, { id: 'k1' }, { id: 'k2' }] },
            ...Array.from({ length: 20 }, (_, i) => ({ id: `w${i}` }))
        ],
        rowRenderer,
        rowsInBlock: 10,
        progressive: { batchSize: 4, estimatedRowHeight: 20 }
    });
    tree4.openNode(tree4.getNodeById('fold'));
    env.flushFrame(); // publishes k0..k2 and completes
    // rows: lead(0..20), fold(20..40), k0(40..60), k1(60..80), ...
    tree4.scrollElement.scrollTop = 65; // anchor: k1, offset 5
    tree4.closeNode(tree4.getNodeById('fold'));
    c.check(tree4.scrollElement.scrollTop === 20, 'a hidden anchor falls back to the collapsed node with offset 0');
    tree4.destroy();
}
