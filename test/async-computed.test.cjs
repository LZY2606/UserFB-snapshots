'use strict';

// Contract tests for ko.computed({ async: true, initialValue, read }).
//
// The runner (task_support/run.cjs) calls each exported group with
// (check, { ko, browser }); `check` wraps node:assert and every group must
// record at least one assertion. The browser group drives the supplied browser
// helper against examples/async-quote.html.

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function flushMicrotasks(times) {
    let chain = Promise.resolve();
    for (let i = 0; i < (times || 5); i++) {
        chain = chain.then(() => undefined);
    }
    return chain;
}

async function waitFor(predicate, label, timeoutMs) {
    const deadline = Date.now() + (timeoutMs || 3000);
    while (true) {
        let result;
        try {
            result = predicate();
        } catch (e) {
            result = false;
        }
        if (result) return result;
        if (Date.now() > deadline) {
            throw new Error('waitFor timed out' + (label ? ' for ' + label : ''));
        }
        await sleep(2);
    }
}

function deferredGate() {
    let resolve, reject;
    const promise = new Promise((res, rej) => {
        resolve = res;
        reject = rej;
    });
    return { promise, resolve, reject, settled: false };
}

// Collects unhandled rejections for the duration of a Node group so disposal
// and abandoned-round behaviour cannot hide a dangling rejected promise.
async function withRejectionGuard(check, groupName, body) {
    const unhandled = [];
    const onUnhandled = (error) => unhandled.push(error);
    process.on('unhandledRejection', onUnhandled);
    try {
        await body();
        await sleep(30);
        check.equal(unhandled.length, 0,
            groupName + ': no unhandled Promise rejections' +
            (unhandled.length ? ' (' + unhandled.map((e) => e && e.message).join('; ') + ')' : ''));
    } finally {
        process.removeListener('unhandledRejection', onUnhandled);
    }
}

// Diamond fixture: q -> branch A (10*q) and branch B (q+1), total reads both
// branches through read(). Every branch round opens its own manually
// releasable gate, tagged with the q value it captured.
function createDiamond(ko) {
    const q = ko.observable(1);
    const aGates = [];
    const bGates = [];

    const A = ko.computed({
        async: true,
        initialValue: 0,
        read: async (read) => {
            const qv = Number(await read(q));
            const gate = deferredGate();
            aGates.push({ gate, q: qv });
            await gate.promise;
            return 10 * qv;
        }
    });

    const B = ko.computed({
        async: true,
        initialValue: 0,
        read: async (read) => {
            const qv = Number(await read(q));
            const gate = deferredGate();
            bGates.push({ gate, q: qv });
            await gate.promise;
            return qv + 1;
        }
    });

    const T = ko.computed({
        async: true,
        initialValue: 0,
        read: async (read) => {
            const a = await read(A);
            const b = await read(B);
            return a + b;
        }
    });

    const changes = [];
    T.subscribe((value) => changes.push(value));

    return { q, A, B, T, aGates, bGates, changes,
        dispose() { T.dispose(); A.dispose(); B.dispose(); } };
}

// ---------------------------------------------------------------------------
// tracking: dependency registration through read(), across awaits, dedup,
// branch recollection/unsubscription and form isolation.
// ---------------------------------------------------------------------------
async function tracking(check, api) {
    const ko = api.ko;

    await withRejectionGuard(check, 'tracking', async () => {
        // Basic shape: still a computed, initial value, status accessors.
        const q0 = ko.observable(1);
        const c0 = ko.computed({
            async: true,
            initialValue: 0,
            read: async (read) => (await read(q0)) * 2
        });
        check.ok(ko.isComputed(c0), 'async computed is recognised by ko.isComputed');
        check.equal(c0(), 0, 'first read returns initialValue, not a Promise');
        check.equal(typeof c0.pending, 'function', 'pending() accessor exists');
        check.equal(typeof c0.error, 'function', 'error() accessor exists');
        check.equal(c0.pending(), true, 'pending starts true');
        check.equal(c0.error(), null, 'error starts null');
        check.ok(!(c0() instanceof Promise), 'binding value is never a Promise');
        await waitFor(() => !c0.pending() && c0() === 2, 'c0 first settle');
        check.equal(c0(), 2, 'c0 committed value');
        check.equal(c0.pending(), false, 'pending false after success');
        check.equal(c0.error(), null, 'error null after success');
        c0.dispose();
        check.equal(q0.getSubscriptionsCount(), 0, 'dispose releases the source subscription');

        // Dependencies registered both before and after an await, on real sources.
        const a = ko.observable(1);
        const b = ko.observable(10);
        const c1 = ko.computed({
            async: true,
            initialValue: 0,
            read: async (read) => {
                const aPromise = read(a);          // registered before await
                const av = await aPromise;
                const bv = await read(b);          // registered after await
                return av + bv;
            }
        });
        await waitFor(() => c1() === 11, 'c1 cross-await settle');
        check.equal(c1.getDependenciesCount(), 2, 'two distinct sources counted');
        const deps1 = c1.getDependencies();
        check.equal(deps1.length, 2, 'getDependencies length');
        check.ok(deps1.indexOf(a) !== -1 && deps1.indexOf(b) !== -1,
            'getDependencies returns the actual observables');
        b(20);
        await waitFor(() => c1() === 21, 'c1 recompute after b change');
        check.equal(c1.getDependenciesCount(), 2, 'dependency count stays per-round');
        check.equal(b.getSubscriptionsCount(), 1, 'one subscription per source');
        c1.dispose();
        check.equal(a.getSubscriptionsCount(), 0, 'a subscription released');
        check.equal(b.getSubscriptionsCount(), 0, 'b subscription released');

        // Repeated read of the same source in one round counts once.
        const q2 = ko.observable(3);
        const c2 = ko.computed({
            async: true,
            initialValue: 0,
            read: async (read) => {
                const x = await read(q2);
                const y = await read(q2);
                return x + y;
            }
        });
        await waitFor(() => c2() === 6, 'c2 dedup settle');
        check.equal(c2.getDependenciesCount(), 1, 'same source read twice counted once');
        check.strictEqual(c2.getDependencies()[0], q2, 'dedup dependency is q2');
        check.equal(q2.getSubscriptionsCount(), 1, 'single subscription for repeated read');
        c2.dispose();
        check.equal(q2.getSubscriptionsCount(), 0, 'dedup source released on dispose');

        // Conditional branch: toggling a read branch recollects and unsubscribes.
        const q3 = ko.observable(2);
        const extra = ko.observable(100);
        const useExtra = ko.observable(true);
        const c3 = ko.computed({
            async: true,
            initialValue: 0,
            read: async (read) => {
                const qv = await read(q3);
                const flag = await read(useExtra);
                if (flag) {
                    const e = await read(extra);
                    return qv + e;
                }
                return qv;
            }
        });
        await waitFor(() => c3() === 102, 'c3 with extra branch');
        check.equal(c3.getDependenciesCount(), 3, 'q, flag and extra tracked');
        check.equal(extra.getSubscriptionsCount(), 1, 'extra subscribed while read');
        useExtra(false);
        await waitFor(() => c3() === 2, 'c3 without extra branch');
        check.equal(c3.getDependenciesCount(), 2, 'round recollected without extra');
        check.equal(extra.getSubscriptionsCount(), 0, 'dropped branch subscription disposed');
        useExtra(true);
        await waitFor(() => c3() === 102, 'c3 extra branch restored');
        check.equal(c3.getDependenciesCount(), 3, 'branch re-collected on toggle back');
        check.equal(extra.getSubscriptionsCount(), 1, 'extra re-subscribed');
        c3.dispose();
        check.equal(q3.getSubscriptionsCount(), 0, 'q3 released');
        check.equal(useExtra.getSubscriptionsCount(), 0, 'flag released');
        check.equal(extra.getSubscriptionsCount(), 0, 'extra released');

        // A synchronous computed can be a read source and is tracked as such.
        const base = ko.observable(5);
        const sync = ko.computed(() => base() * 2);
        const c4 = ko.computed({
            async: true,
            initialValue: 0,
            read: async (read) => (await read(sync)) + 1
        });
        await waitFor(() => c4() === 11, 'c4 over sync computed');
        check.equal(c4.getDependenciesCount(), 1, 'sync computed is the single dependency');
        check.strictEqual(c4.getDependencies()[0], sync, 'dependency is the sync computed');
        base(6);
        await waitFor(() => c4() === 13, 'c4 follows sync recomputation');
        check.equal(sync(), 12, 'sync source recomputed');
        c4.dispose();
        sync.dispose();
        check.equal(base.getSubscriptionsCount(), 0, 'base released after both disposals');

        // Two forms interleaved with pending gates never collect each other.
        const qa = ko.observable(1);
        const qb = ko.observable(2);
        const gatesA = [];
        const gatesB = [];
        const formA = ko.computed({
            async: true, initialValue: '',
            read: async (read) => {
                const v = await read(qa);
                const g = deferredGate();
                gatesA.push(g);
                await g.promise;
                return 'A' + v;
            }
        });
        const formB = ko.computed({
            async: true, initialValue: '',
            read: async (read) => {
                const v = await read(qb);
                const g = deferredGate();
                gatesB.push(g);
                await g.promise;
                return 'B' + v;
            }
        });
        await waitFor(() => gatesA.length === 1 && gatesB.length === 1, 'both form rounds started');
        await flushMicrotasks(10);
        check.deepEqual(formA.getDependencies(), [qa], 'form A only collected qa');
        check.deepEqual(formB.getDependencies(), [qb], 'form B only collected qb');
        check.equal(qa.getSubscriptionsCount(), 1, 'qa has only form A');
        check.equal(qb.getSubscriptionsCount(), 1, 'qb has only form B');
        gatesA[0].resolve();
        gatesB[0].resolve();
        await waitFor(() => formA() === 'A1' && formB() === 'B2', 'both forms settle');
        formA.dispose();
        check.equal(qa.getSubscriptionsCount(), 0, 'form A disposal leaves qb untouched');
        check.equal(qb.getSubscriptionsCount(), 1, 'form B still subscribed to qb');
        formB.dispose();
        check.equal(qb.getSubscriptionsCount(), 0, 'form B disposal releases qb');
    });
}

// ---------------------------------------------------------------------------
// settlement: commit/change semantics, equality, pending/error states,
// diamond mixed-version safety and failure propagation/recovery.
// ---------------------------------------------------------------------------
async function settlement(check, api) {
    const ko = api.ko;

    await withRejectionGuard(check, 'settlement', async () => {
        // The public consumer path: 0 -> 6 -> 12 with polling.
        const source = ko.observable(2);
        const result = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => (await read(source)) * 3
        });
        check.equal(result(), 0, 'consumer initial 0');
        await waitFor(() => !result.pending() && result() === 6, 'consumer first 6');
        check.equal(result.error(), null, 'consumer no error');
        source(4);
        check.equal(result.pending(), true, 'pending flips true immediately on change');
        await waitFor(() => !result.pending() && result() === 12, 'consumer updated 12');
        result.dispose();
        check.equal(source.getSubscriptionsCount(), 0, 'consumer source cleaned');

        // Equality rules still decide change notifications; status clears first.
        const q = ko.observable(1);
        const gate = deferredGate();
        const eq = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => {
                await read(q);
                await gate.promise;
                return 5;
            }
        });
        const eqChanges = [];
        eq.subscribe((v) => eqChanges.push(v));
        check.equal(eq.pending(), true, 'eq pending before release');
        gate.resolve();
        await waitFor(() => eq() === 5, 'eq first commit');
        check.deepEqual(eqChanges, [5], 'initial 0 -> 5 emits one change');
        q(2); // new round; evaluator still returns 5
        check.equal(eq.pending(), true, 'eq pending on recompute');
        await waitFor(() => !eq.pending(), 'eq recompute settles');
        await sleep(20);
        check.deepEqual(eqChanges, [5], 'equal new value suppresses change');
        check.equal(eq.error(), null, 'eq no error');
        eq.dispose();
        check.equal(q.getSubscriptionsCount(), 0, 'eq source released');

        // Failure keeps the last successful value and records the actual error;
        // a later source change recomputes and recovers.
        const qf = ko.observable(1);
        const fgates = [];
        const failed = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => {
                const qv = Number(await read(qf));
                const g = deferredGate();
                fgates.push(g);
                await g.promise;
                return qv * 10;
            }
        });
        const failChanges = [];
        failed.subscribe((v) => failChanges.push(v));
        await waitFor(() => fgates.length === 1, 'failure round gate');
        const boom = new Error('gate-rejected');
        fgates[0].reject(boom);
        await waitFor(() => failed.error() !== null, 'failed round records error');
        check.ok(failed.error() === boom, 'error is the actual rejection');
        check.equal(failed.pending(), false, 'failure clears pending');
        check.equal(failed(), 0, 'last successful (initial) value retained');
        check.deepEqual(failChanges, [], 'failure never emits a change/Promise/error');
        qf(2);
        await waitFor(() => fgates.length === 2, 'recovery round started');
        fgates[1].resolve();
        await waitFor(() => failed() === 20, 'recovery value 20');
        check.equal(failed.error(), null, 'error cleared after recovery success');
        check.equal(failed.pending(), false, 'recovery pending false');
        check.deepEqual(failChanges, [20], 'recovery emits the new committed value');
        failed.dispose();
        check.equal(qf.getSubscriptionsCount(), 0, 'failed-chain source released');

        // Async-source failure propagates the SAME error to readers; the reader
        // keeps the round's dependencies and recovers when the source recomputes.
        const qd = ko.observable(1);
        const bgates = [];
        const branch = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => {
                const qv = Number(await read(qd));
                const g = deferredGate();
                bgates.push(g);
                await g.promise;
                return qv + 1;
            }
        });
        const downstream = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => (await read(branch)) * 2
        });
        await waitFor(() => bgates.length === 1, 'branch round for propagation');
        const upstreamError = new Error('upstream-current-round-failed');
        bgates[0].reject(upstreamError);
        await waitFor(() => branch.error() !== null, 'branch failed');
        await waitFor(() => downstream.error() !== null, 'downstream rejected');
        check.ok(downstream.error() === upstreamError, 'read() rejects with the same error object');
        check.equal(downstream(), 0, 'downstream retains its last value');
        check.equal(downstream.getDependenciesCount(), 1, 'failed round retains the dependency edge');

        // A fresh reader of the failed current round rejects immediately with the
        // same error and does not cause a future round to start.
        const freshReader = ko.computed({
            async: true, initialValue: 9,
            read: async (read) => await read(branch)
        });
        await waitFor(() => freshReader.error() !== null, 'fresh reader sees failure');
        check.ok(freshReader.error() === upstreamError, 'fresh reader gets same error');
        check.equal(bgates.length, 1, 'no new upstream round was started by reading a failed round');
        freshReader.dispose();

        // Upstream recomputes (source change) -> downstream recovers.
        qd(2);
        await waitFor(() => bgates.length === 2, 'upstream recovery round');
        bgates[1].resolve();
        await waitFor(() => branch() === 3 && downstream() === 6, 'chain recovered 3 -> 6');
        check.equal(downstream.error(), null, 'downstream error cleared');
        downstream.dispose();
        branch.dispose();
        check.equal(qd.getSubscriptionsCount(), 0, 'propagation chain sources released');

        // Diamond, clean 12 -> 23 with reversed new-branch completion.
        const d1 = createDiamond(ko);
        await waitFor(() => d1.aGates.length === 1 && d1.bGates.length === 1, 'd1 initial gates');
        d1.aGates[0].gate.resolve();
        await flushMicrotasks(8);
        await sleep(5);
        d1.bGates[0].gate.resolve();
        await waitFor(() => d1.T() === 12, 'd1 old total 12');
        await sleep(20);
        check.deepEqual(d1.changes, [12], 'clean q=1 commits exactly 12');
        d1.q(2);
        await waitFor(() => d1.aGates.length === 2 && d1.bGates.length === 2, 'd1 q=2 gates');
        d1.bGates[1].gate.resolve(); // new B first (reverse order)
        await sleep(15);
        check.equal(d1.T(), 12, 'old total stays while new branches incomplete');
        check.ok(d1.changes.indexOf(13) === -1 && d1.changes.indexOf(22) === -1,
            'reverse completion never mixes 13 or 22');
        d1.aGates[1].gate.resolve(); // new A second
        await waitFor(() => d1.T() === 23, 'd1 new total 23');
        await sleep(20);
        check.deepEqual(d1.changes, [12, 23], 'only coherent commits 12 then 23');
        check.equal(d1.T.pending(), false, 'd1 settled');
        check.equal(d1.T.error(), null, 'd1 no error');
        d1.dispose();
        check.equal(d1.q.getSubscriptionsCount(), 0, 'diamond q released after dispose');

        // Diamond overlap: q changes while q=1 requests are still held; old
        // requests resolve late and q=2 requests complete in reverse order.
        const d2 = createDiamond(ko);
        await waitFor(() => d2.aGates.length === 1 && d2.bGates.length === 1, 'd2 old gates');
        d2.q(2);
        await waitFor(() => d2.aGates.length === 2 && d2.bGates.length === 2, 'd2 new gates');
        await sleep(10);
        // Late arrival of the abandoned q=1 requests.
        d2.aGates[0].gate.resolve();
        d2.bGates[0].gate.resolve();
        await sleep(15);
        check.equal(d2.T(), 0, 'no commit from stale old rounds (initial retained)');
        // New q=2 reversed: B (3) then A (20) -> 23.
        d2.bGates[1].gate.resolve();
        await sleep(15);
        d2.aGates[1].gate.resolve();
        await waitFor(() => d2.T() === 23, 'd2 overlap final 23');
        await sleep(20);
        check.deepEqual(d2.changes, [23], 'overlap commits only the coherent new round');
        check.ok(d2.changes.every((v) => v !== 13 && v !== 22 && v !== 12),
            'no mixed-generation value 13/22/12 committed');
        d2.dispose();
        check.equal(d2.q.getSubscriptionsCount(), 0, 'd2 q released');
    });
}

// ---------------------------------------------------------------------------
// lifecycle: abort fencing, stale late reads/rejections, dispose() and
// disposeWhenNodeIsRemoved cleanup with subscription counts.
// ---------------------------------------------------------------------------
async function lifecycle(check, api) {
    const ko = api.ko;

    await withRejectionGuard(check, 'lifecycle', async () => {
        // Abort signal is per round; a stale evaluator's post-await read rejects
        // with AbortError and cannot touch the current round.
        const src = ko.observable(1);
        const roundGates = [];
        const signals = [];
        let staleLateReadSawAbort = false;
        const guarded = ko.computed({
            async: true, initialValue: 7,
            read: async (read, signal) => {
                signals.push(signal);
                const first = await read(src);
                const g = deferredGate();
                roundGates.push(g);
                await g.promise;
                try {
                    await read(src); // post-await read on a possibly superseded round
                } catch (e) {
                    if (e && e.name === 'AbortError') staleLateReadSawAbort = true;
                    throw e;
                }
                return first;
            }
        });
        await waitFor(() => roundGates.length === 1, 'guarded round 1 gate');
        check.equal(signals[0].aborted, false, 'first signal starts active');
        src(2);
        await waitFor(() => roundGates.length === 2, 'guarded round 2 gate');
        check.equal(signals[0].aborted, true, 'old signal aborted on replacement');
        check.equal(signals[1].aborted, false, 'new signal active');
        await flushMicrotasks(5);
        roundGates[0].resolve(); // stale round resumes and performs its late read
        await sleep(20);
        check.ok(staleLateReadSawAbort, 'abandoned round late read rejects with AbortError');
        check.equal(guarded.pending(), true, 'current round still pending');
        check.equal(guarded.error(), null, 'stale AbortError does not become current error');
        check.equal(guarded(), 7, 'current published value untouched');
        roundGates[1].resolve();
        await waitFor(() => guarded() === 2, 'current round commits its captured value');
        check.equal(guarded.error(), null, 'current round succeeds');
        guarded.dispose();
        check.equal(src.getSubscriptionsCount(), 0, 'guarded source released');

        // A stale round whose request rejects late must not change state either.
        const src2 = ko.observable(1);
        const lateGates = [];
        const lateReject = ko.computed({
            async: true, initialValue: 3,
            read: async (read) => {
                const v = await read(src2);
                const g = deferredGate();
                lateGates.push(g);
                await g.promise;
                return v;
            }
        });
        await waitFor(() => lateGates.length === 1, 'late-reject round 1');
        src2(2);
        await waitFor(() => lateGates.length === 2, 'late-reject round 2');
        const staleError = new Error('old request rejected very late');
        lateGates[0].reject(staleError);
        await sleep(20);
        check.equal(lateReject.pending(), true, 'current round still pending after stale rejection');
        check.equal(lateReject.error(), null, 'stale late rejection ignored');
        check.equal(lateReject(), 3, 'value retained');
        lateGates[1].resolve();
        await waitFor(() => lateReject() === 2, 'current round still commits');
        lateReject.dispose();
        check.equal(src2.getSubscriptionsCount(), 0, 'late-reject source released');

        // Direct dispose while pending: subscriptions and wait relationships go,
        // the last value stays readable, and a late receipt notifies nobody.
        const ql = ko.observable(1);
        const liveGates = [];
        const disposable = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => {
                const v = await read(ql);
                const g = deferredGate();
                liveGates.push(g);
                await g.promise;
                return v * 3;
            }
        });
        let spyCalls = 0;
        const spy = disposable.subscribe(() => { spyCalls++; });
        await waitFor(() => liveGates.length === 1, 'disposable pending gate');
        check.equal(ql.getSubscriptionsCount(), 1, 'one source subscription while live');
        disposable.dispose();
        check.equal(ql.getSubscriptionsCount(), 0, 'direct dispose releases source subscription');
        check.equal(disposable(), 0, 'last readable value retained after dispose');
        liveGates[0].resolve();
        await sleep(20);
        check.equal(disposable(), 0, 'late receipt does not change disposed value');
        check.equal(spyCalls, 0, 'disposed computed emits no late notifications');
        spy.dispose();

        // Disposing a round that is only scheduled (microtask not yet run) is safe.
        const qz = ko.observable(1);
        const quick = ko.computed({
            async: true, initialValue: 5,
            read: async (read) => (await read(qz)) + 1
        });
        quick.dispose();
        await sleep(10);
        check.equal(qz.getSubscriptionsCount(), 0, 'scheduled-only round leaves no subscription');
        check.equal(quick(), 5, 'initial value retained after immediate dispose');

        // Two synchronous changes before the initial microtask starts merge into
        // one round reading the latest source value.
        const qc = ko.observable(1);
        let coalesceCalls = 0;
        const coalesced = ko.computed({
            async: true, initialValue: 0,
            read: async (read) => {
                coalesceCalls++;
                return (await read(qc)) * 10;
            }
        });
        qc(2);
        qc(3);
        await waitFor(() => coalesced() === 30, 'coalesced latest value');
        await sleep(20);
        check.equal(coalesceCalls, 1, 'not-yet-started evaluations are merged into one round');
        check.equal(coalesced(), 30, 'merged round reads the latest value');
        coalesced.dispose();
        check.equal(qc.getSubscriptionsCount(), 0, 'coalesced source released');

        // disposeWhenNodeIsRemoved integrates with the existing node cleanup path.
        // A plain node-like object works because domData stores callbacks on it.
        const fakeNode = {
            nodeType: 1,
            childNodes: [],
            getElementsByTagName: () => []
        };
        const qn = ko.observable(4);
        const nodeBound = ko.computed({
            async: true,
            initialValue: 0,
            disposeWhenNodeIsRemoved: fakeNode,
            read: async (read) => (await read(qn)) + 1
        });
        await waitFor(() => nodeBound() === 5, 'node-bound async computed settles');
        check.equal(qn.getSubscriptionsCount(), 1, 'node-bound source subscribed');
        check.equal(nodeBound.getDependenciesCount(), 1, 'node-bound dependency count');
        ko.cleanNode(fakeNode);
        check.equal(qn.getSubscriptionsCount(), 0, 'ko.cleanNode releases source subscriptions');
        check.equal(nodeBound(), 5, 'value retained after node cleanup');
        // Cleaning again must be harmless.
        ko.cleanNode(fakeNode);
        check.equal(qn.getSubscriptionsCount(), 0, 'second cleanNode stays clean');
    });
}

// ---------------------------------------------------------------------------
// browser: drive the supplied browser helper against the real example page and
// assert the diagnostic payload produced by the page's real DOM self-test.
// ---------------------------------------------------------------------------
async function browserGroup(check, api) {
    const text = await api.browser('examples/async-quote.html', 'ASYNC_QUOTE_BROWSER_OK');

    check.ok(typeof text === 'string' && text.indexOf('ASYNC_QUOTE_BROWSER_OK ') === 0,
        'browser page finished its real assertions with the marker');
    check.match(text, /SCENARIO_OK/, 'page scenario completed');
    check.match(text, /finalTotal=67(?:\s|$)/, 'final committed total is 67');
    check.match(text, /domTotal=67(?:\s|$)/, 'real DOM #total binding shows 67');
    check.match(text, /domInput=6(?:\s|$)/, 'real quantity input was driven to 6');
    check.match(text, /changes=12,23,45,40,45,67(?:\s|$)/,
        'DOM scenario change sequence: 12 -> 23 -> race 45 -> toggle 40/45 -> recovery 67');
    check.match(text, /depsOff=2(?:\s|$)/, 'toggling branch B off recollects 2 sources');
    check.match(text, /depsOn=3(?:\s|$)/, 'toggling branch B on recollects 3 sources');
    check.match(text, /subsQuantityAfterDestroy=0(?:\s|$)/,
        'destroy form + cleanNode released quantity subscriptions in the real page');
    check.match(text, /forbidden=none(?:\s|$)/, 'no mixed-version values in the browser scenario');
    const assertionsMatch = text.match(/assertions=(\d+)/);
    check.ok(!!assertionsMatch && Number(assertionsMatch[1]) >= 20,
        'page executed a substantial real assertion set (' + (assertionsMatch && assertionsMatch[1]) + ')');

    // The helper returns the full <pre id="result"> payload; make sure no failure
    // marker or stack leaked into the successful diagnostic line.
    check.equal(text.indexOf('ASYNC_QUOTE_BROWSER_FAIL'), -1, 'page did not record a failure');
}

module.exports = {
    tracking,
    settlement,
    lifecycle,
    browser: browserGroup
};
