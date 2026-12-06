'use strict';

// Deep tests for async ko.computed.  Each exported group is an async function
// of the form (check, { ko, browser }) and only uses the supplied assertion
// methods.  The browser group drives examples/async-quote.html through the
// provided browser helper and checks real DOM-derived diagnostics.

const tick = function (ms) {
    return new Promise(function (resolve) { setTimeout(resolve, ms || 0); });
};

// Wait until the computed leaves the pending state (or the deadline passes).
async function settle(computed, ms) {
    const deadline = Date.now() + (ms || 1000);
    while (computed.pending && computed.pending() && Date.now() < deadline) {
        await tick(1);
    }
}

function gate() {
    var handles = {};
    handles.promise = new Promise(function (resolve, reject) {
        handles.resolve = resolve;
        handles.reject = reject;
    });
    return handles;
}

// Track unhandled rejections for the lifetime of one check.
function watchUnhandledRejections() {
    var events = [];
    function onUnhandled(reason) { events.push(reason); }
    process.on('unhandledRejection', onUnhandled);
    return {
        events: events,
        stop: function () { process.removeListener('unhandledRejection', onUnhandled); }
    };
}

module.exports = {
    // Dependency collection: cross-await reads, dedup, branch re-collection,
    // sync sources, internal state isolation.
    tracking: async function (check, env) {
        const ko = env.ko;

        {
            const a = ko.observable(1), b = ko.observable(2);
            let runs = 0;
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    runs++;
                    const x = await read(a);
                    await tick();
                    const y = await read(b);   // dependency registered after await
                    return x + y;
                }
            });
            await settle(c);
            check.equal(c(), 3, 'cross-await first evaluation');
            check.equal(runs, 1);
            a(10);
            await settle(c);
            check.equal(c(), 12, 'change to source read before await');
            b(20);
            await settle(c);
            check.equal(c(), 30, 'change to source read after await');
            check.equal(runs, 3);
            check.equal(c.getDependenciesCount(), 2, 'both sources counted once each');
            check.deepEqual(c.getDependencies().slice().sort(), [a, b]);
            c.dispose();
            check.equal(a.getSubscriptionsCount(), 0, 'a released on dispose');
            check.equal(b.getSubscriptionsCount(), 0, 'b released on dispose');
        }

        {
            // Repeated reads of one source keep a single subscription.
            const a = ko.observable(1);
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const x = await read(a);
                    await read(a);
                    await read(a);
                    return x;
                }
            });
            await settle(c);
            check.equal(c.getDependenciesCount(), 1, 'repeated read deduped');
            check.deepEqual(c.getDependencies(), [a]);
            check.equal(a.getSubscriptionsCount(), 1, 'one underlying subscription');
            c.dispose();
            check.equal(a.getSubscriptionsCount(), 0);
        }

        {
            // Each round re-collects its branches; a dropped branch is
            // unsubscribed even while another round is still settling.
            const a = ko.observable(1), b = ko.observable(2), d = ko.observable(7);
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const x = await read(a);
                    if (x > 5) {
                        return x + await read(d);
                    }
                    return x + await read(b);
                }
            });
            await settle(c);
            check.deepEqual(c.getDependencies().slice().sort(), [a, b]);
            check.equal(b.getSubscriptionsCount(), 1);
            a(6);
            await settle(c);
            check.equal(c(), 13);
            check.deepEqual(c.getDependencies().slice().sort(), [a, d], 'branch switched');
            check.equal(b.getSubscriptionsCount(), 0, 'old branch unsubscribed');
            check.equal(d.getSubscriptionsCount(), 1);
            c.dispose();
            check.equal(a.getSubscriptionsCount(), 0);
            check.equal(d.getSubscriptionsCount(), 0);
        }

        {
            // A synchronous computed is a valid read() source.
            const base = ko.observable(3);
            const sync = ko.computed(function () { return base() * 2; });
            const asyncC = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) { return (await read(sync)) + 1; }
            });
            await settle(asyncC);
            check.equal(asyncC(), 7);
            base(4);
            await settle(asyncC);
            check.equal(asyncC(), 9, 'sync source change propagates');
            check.deepEqual(asyncC.getDependencies(), [sync]);
            asyncC.dispose();
            check.equal(sync.getSubscriptionsCount(), 0);
        }

        {
            // Two forms must never collect each other's sources.
            const q1 = ko.observable(1), q2 = ko.observable(2);
            const f1 = ko.computed({ async: true, initialValue: 0, read: async function (read) { return (await read(q1)) * 10; } });
            const f2 = ko.computed({ async: true, initialValue: 0, read: async function (read) { return (await read(q2)) * 100; } });
            await settle(f1);
            await settle(f2);
            check.deepEqual(f1.getDependencies(), [q1]);
            check.deepEqual(f2.getDependencies(), [q2]);
            check.equal(f1(), 10);
            check.equal(f2(), 200);
            f1.dispose(); f2.dispose();
        }

        {
            // read() only accepts subscribable sources.
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    await read({});
                    return 1;
                }
            });
            await settle(c);
            check.ok(c.error() instanceof Error, 'non-subscribable read fails the round');
            check.equal(c(), 0, 'initial value retained after bad read');
            c.dispose();
        }

        {
            // Every round gets its own fresh, initially-clean signal.
            const s = ko.observable(1);
            const signals = [];
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read, signal) {
                    signals.push(signal);
                    return await read(s);
                }
            });
            await settle(c);
            check.equal(signals[0].aborted, false);
            s(2);
            await settle(c);
            check.equal(signals.length, 2);
            check.equal(signals[0].aborted, true, 'old round signal aborted');
            check.equal(signals[1].aborted, false, 'new round signal is fresh');
            check.notEqual(signals[0], signals[1]);
            c.dispose();
        }
    },

    // Settlement semantics: diamond mixed versions, stale rounds, failures and
    // recovery, equal-value restarts, coalescing, subscriber contract.
    settlement: async function (check, env) {
        const ko = env.ko;

        // The quote-form diamond, run twice with different completion orders.
        for (const mode of ['old-late-then-new-reversed', 'new-reversed-then-old-late']) {
            const q = ko.observable(1);
            const gatesA = [], gatesB = [];
            function makeBranch(multiplier, add, gates) {
                return ko.computed({
                    async: true, initialValue: 0,
                    read: async function (read) {
                        const g = gate();
                        gates.push(g);
                        const quantity = await read(q);
                        await g.promise;          // deliberately ignores the signal
                        return multiplier * quantity + add;
                    }
                });
            }
            const subtotal = makeBranch(10, 0, gatesA);
            const freight = makeBranch(1, 1, gatesB);
            const commits = [];
            const total = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    return (await read(subtotal)) + (await read(freight));
                }
            });
            total.subscribe(function (v) {
                check.equal(typeof v, 'number', 'subscribers never get a Promise');
                commits.push(v);
            });

            await tick();   // let the first-round evaluators register their gates
            check.equal(gatesA.length, 1);
            check.equal(gatesB.length, 1);
            gatesA[0].resolve();
            gatesB[0].resolve();
            await settle(total);
            check.equal(total(), 12, mode + ': initial committed total is 12');

            q(2);
            await tick();
            check.equal(total(), 12, mode + ': last value held while recomputing');
            check.equal(total.pending(), true, mode + ': pending flips immediately');
            check.equal(total.error(), null);

            if (mode === 'old-late-then-new-reversed') {
                // The abandoned round-1 evaluators resolve late; their branch
                // results would combine into the forbidden 13/22 mixes.
                gatesA[0].resolve();
                gatesB[0].resolve();
                await tick();
                gatesB[1].resolve();           // new requests finish reversed
                gatesA[1].resolve();
            } else {
                gatesB[1].resolve();
                gatesA[1].resolve();
                await tick();
                gatesA[0].resolve();           // old requests arrive last
                gatesB[0].resolve();
            }
            await settle(total);

            check.equal(total(), 23, mode + ': only the 23 total can commit');
            check.equal(total.pending(), false);
            check.ok(!commits.some(v => v === 13 || v === 22), mode + ': no mixed versions committed: ' + commits.join(','));
            check.deepEqual(commits.filter(v => v !== 12 && v !== 23), []);
            total.dispose(); subtotal.dispose(); freight.dispose();
            check.equal(q.getSubscriptionsCount(), 0, mode + ': all branch subscriptions released');
        }

        {
            // A stale evaluator that reads again after abort gets AbortError
            // and cannot create subscriptions or mutate current state.
            const x = ko.observable(1);
            const heldGates = [];
            let lateError = null;
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const g = gate();
                    heldGates.push(g);
                    const v = await read(x);
                    await g.promise;
                    try {
                        await read(x);   // stale round reaches this after abort
                    } catch (e) {
                        lateError = e;
                    }
                    return v;
                }
            });
            await tick();   // round 1 starts and subscribes, but stays gated
            check.equal(x.getSubscriptionsCount(), 1);
            x(2);
            await tick();   // round 1 aborted; round 2 is the live one
            check.equal(x.getSubscriptionsCount(), 1, 'only the live round subscribes');
            heldGates[0].resolve();       // abandoned round 1 resumes late
            await tick();
            check.ok(lateError && lateError.name === 'AbortError', 'late read rejects with AbortError');
            check.equal(x.getSubscriptionsCount(), 1, 'stale read resubscribed nothing');
            heldGates[1].resolve();       // live round 2 completes
            await settle(c);
            check.equal(c(), 2, 'stale evaluator could not change state');
            c.dispose();
        }

        {
            // A stale evaluator whose awaited work rejects late is swallowed.
            const x = ko.observable(1);
            const heldGates = [];
            const watch = watchUnhandledRejections();
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const g = gate();
                    heldGates.push(g);
                    const value = await read(x);
                    await g.promise;
                    return value;
                }
            });
            await tick();
            x(2);
            await tick();
            heldGates[0].reject(new Error('late failure'));  // abandoned round rejects late
            await tick();
            check.equal(c.error(), null, 'late rejection does not set error');
            heldGates[1].resolve();
            await settle(c);
            check.equal(c(), 2);
            check.equal(watch.events.length, 0, 'no unhandled rejection from stale round');
            watch.stop();
            c.dispose();
        }

        {
            // Failed round: keep last value, expose error, no change event,
            // then recover when a retained dependency changes.
            const s = ko.observable(1);
            let rejectRound;
            const boom = new Error('boom');
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const v = await read(s);
                    if (v === 2) {
                        await new Promise(function (_, reject) { rejectRound = reject; });
                    }
                    return v * 10;
                }
            });
            const changes = [];
            c.subscribe(function (v) { changes.push(v); });
            await settle(c);
            check.equal(c(), 10);
            s(2);
            await tick();
            rejectRound(boom);
            await settle(c);
            check.equal(c(), 10, 'last successful value retained');
            check.equal(c.pending(), false);
            check.equal(c.error(), boom, 'actual error exposed');
            check.deepEqual(changes, [10], 'errors are never pushed to change subscribers');
            check.equal(c.getDependenciesCount(), 1, 'dependency retained for recovery');
            s(3);
            await settle(c);
            check.equal(c(), 30, 'recomputation recovers');
            check.equal(c.error(), null);
            check.equal(c.pending(), false);
            c.dispose();
        }

        {
            // A failed async source rejects its readers with that exact error
            // instead of waiting for a future successful round; the dependency
            // stays in place and recovery flows through it.
            const s = ko.observable(1);
            let rejectSource;
            const sourceError = new Error('source down');
            const upstream = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const v = await read(s);
                    if (v === 2) {
                        await new Promise(function (_, reject) { rejectSource = reject; });
                    }
                    return v * 100;
                }
            });
            const downstream = ko.computed({
                async: true, initialValue: -1,
                read: async function (read) {
                    try {
                        return (await read(upstream)) + 1;
                    } catch (e) {
                        return 'err:' + e.message;
                    }
                }
            });
            await settle(upstream);
            await settle(downstream);
            check.equal(downstream(), 101);
            s(2);
            await tick();
            rejectSource(sourceError);
            await settle(upstream);
            await settle(downstream);
            check.equal(upstream.error(), sourceError);
            check.equal(downstream(), 'err:source down');
            check.deepEqual(downstream.getDependencies(), [upstream], 'failed source still a dependency');

            let seenError = null;
            const probe = ko.computed({
                async: true, initialValue: 'p',
                read: async function (read) {
                    try {
                        return await read(upstream);
                    } catch (e) {
                        seenError = e;
                        return 'caught';
                    }
                }
            });
            await settle(probe);
            check.equal(seenError, sourceError, 'new reader gets the same failed-round error');
            check.equal(probe(), 'caught');
            probe.dispose();

            s(3);
            await settle(upstream);
            await settle(downstream);
            check.equal(upstream(), 300);
            check.equal(downstream(), 301, 'downstream recovers through retained dependency');
            check.equal(downstream.error(), null);
            downstream.dispose(); upstream.dispose();
        }

        {
            // Upstream recomputation invalidates downstream even when the new
            // value equals the old one and downstream was already pending.
            const q = ko.observable(1);
            let upstreamRuns = 0;
            let releaseFirst;
            const firstGate = new Promise(function (resolve) { releaseFirst = resolve; });
            const upstream = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    upstreamRuns++;
                    await read(q);
                    if (upstreamRuns === 1) {
                        await firstGate;
                    }
                    return 42;
                }
            });
            let downstreamRuns = 0;
            const downstream = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    downstreamRuns++;
                    return (await read(upstream)) + 1;
                }
            });
            releaseFirst();
            await settle(upstream);
            await settle(downstream);
            check.equal(upstream(), 42);
            check.equal(downstream(), 43);
            const runsBefore = downstreamRuns;
            q(2);
            // Both must flip pending synchronously inside the write cycle,
            // before any replacement round has produced a value.
            check.equal(upstream.pending(), true);
            check.equal(downstream.pending(), true, 'downstream invalidated at once');
            await tick();   // replacement evaluators start in microtasks
            check.ok(downstreamRuns > runsBefore, 'downstream evaluation restarted');
            check.equal(upstream(), 42, 'source value equal to the old one');
            check.equal(downstream(), 43);
            check.equal(upstream.pending(), false);
            check.equal(downstream.pending(), false);
            downstream.dispose(); upstream.dispose();
        }

        {
            // Repeated inputs before the first microtask collapse into one
            // evaluation, whose signal/dependencies are never borrowed later.
            const s = ko.observable(1);
            let runs = 0;
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    runs++;
                    return await read(s);
                }
            });
            s(2); s(3); s(4);
            await settle(c);
            check.equal(c(), 4);
            check.equal(runs, 1, 'coalesced into a single round');
            c.dispose();
            check.equal(s.getSubscriptionsCount(), 0);
        }

        {
            // A synchronously throwing evaluator becomes the round error with
            // no unhandled rejection, and never hands out a Promise value.
            const watch = watchUnhandledRejections();
            const boom = new Error('sync throw');
            const c = ko.computed({
                async: true, initialValue: 'init',
                read: function () { throw boom; }
            });
            check.equal(c(), 'init', 'value accessor never returns a Promise');
            await settle(c);
            check.equal(c.error(), boom);
            check.equal(c.pending(), false);
            check.equal(c(), 'init');
            check.equal(watch.events.length, 0);
            watch.stop();
            c.dispose();
        }

        {
            // Equal results do not emit change, but the round still commits.
            const s = ko.observable(1);
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    await read(s);
                    return 'same';
                }
            });
            const changes = [];
            c.subscribe(function (v) { changes.push(v); });
            await settle(c);
            check.equal(changes.length, 1, 'first success notifies');
            s(2);
            await settle(c);
            check.equal(changes.length, 1, 'equal value does not notify again');
            check.equal(c(), 'same');
            check.equal(c.pending(), false);
            c.dispose();
        }
    },

    // Lifecycle: disposal, node cleanup, waiting relations, status transitions
    // and absence of leaked subscriptions or unhandled rejections.
    lifecycle: async function (check, env) {
        const ko = env.ko;

        {
            // Direct dispose aborts the pending round, releases sources and
            // silences every later callback.
            const s = ko.observable(1);
            const heldGates = [];
            const events = [];
            const watch = watchUnhandledRejections();
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    const g = gate();
                    heldGates.push(g);
                    await read(s);
                    await g.promise;
                    return 5;
                }
            });
            c.subscribe(function (v) { events.push(v); });
            await tick();
            heldGates[0].resolve();
            await settle(c);
            check.equal(c(), 5);
            const downstream = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) { return (await read(c)) + 1; }
            });
            await settle(downstream);
            check.equal(downstream(), 6);

            s(2);                 // round 2 starts and stays gated
            await tick();
            check.equal(c.pending(), true);
            c.dispose();          // dispose while a round is in flight
            downstream.dispose();
            check.equal(s.getSubscriptionsCount(), 0, 'source subscriptions released');
            check.equal(c.getDependenciesCount(), 0);
            heldGates[1].resolve();
            await tick(5);
            check.deepEqual(events, [5], 'disposed computed stays silent');
            check.equal(c(), 5, 'last readable value preserved after dispose');
            check.equal(watch.events.length, 0, 'no unhandled rejection after dispose');
            watch.stop();
        }

        {
            // disposeWhenNodeIsRemoved plugs into the standard DOM cleanup.
            const node = {
                nodeType: 1,
                ownerDocument: { documentElement: {} },
                childNodes: [],
                getElementsByTagName: function () { return []; }
            };
            const s = ko.observable(1);
            const c = ko.computed({
                async: true, initialValue: 0,
                disposeWhenNodeIsRemoved: node,
                read: async function (read) { return (await read(s)) + 1; }
            });
            await settle(c);
            check.equal(c(), 2);
            check.equal(s.getSubscriptionsCount(), 1);
            ko.cleanNode(node);
            check.equal(s.getSubscriptionsCount(), 0, 'node cleanup released the source');
            check.equal(c(), 2, 'value remains readable');
        }

        {
            // Nested chain disposal releases every waiting relation.
            const root = ko.observable(1);
            const a = ko.computed({ async: true, initialValue: 0, read: async function (read) { return (await read(root)) + 1; } });
            const b = ko.computed({ async: true, initialValue: 0, read: async function (read) { return (await read(a)) + 1; } });
            await settle(a);
            await settle(b);
            check.equal(b(), 3);
            check.equal(root.getSubscriptionsCount(), 1);
            check.equal(a.getSubscriptionsCount(), 1);
            b.dispose();
            check.equal(a.getSubscriptionsCount(), 0, 'downstream wait released');
            a.dispose();
            check.equal(root.getSubscriptionsCount(), 0);
        }

        {
            // Status transition sequence, including the immediate pending
            // flip when a source changes.
            const s = ko.observable(1);
            const pendingLog = [];
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    await tick();
                    return (await read(s)) * 4;
                }
            });
            check.equal(c.pending(), true, 'pending starts true');
            check.equal(c.error(), null);
            check.equal(c(), 0, 'initial value before first success');
            await settle(c);
            check.equal(c(), 4);
            check.equal(c.pending(), false);
            pendingLog.push(c.pending());
            s(2);
            check.equal(c.pending(), true, 'pending true synchronously on recompute');
            check.equal(c.error(), null);
            pendingLog.push(c.pending());
            await settle(c);
            check.equal(c(), 8);
            check.equal(c.pending(), false);
            pendingLog.push(c.pending());
            check.deepEqual(pendingLog, [false, true, false]);
            c.dispose();
        }

        {
            // An evaluator that ignores a rejected read still cannot trigger
            // an unhandled rejection, and its subscriptions are cleaned up.
            const watch = watchUnhandledRejections();
            const s = ko.observable(1);
            let rejectUp;
            const up = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    await read(s);
                    await new Promise(function (_, reject) { rejectUp = reject; });
                    return 1;
                }
            });
            const c = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    read(up);                 // intentionally not awaited
                    return 7;
                }
            });
            await settle(c);
            s(2);
            await tick();
            rejectUp(new Error('ignored'));
            await settle(up);
            await tick();
            check.equal(c(), 7);
            check.equal(watch.events.length, 0, 'ignored rejected read is safe');
            watch.stop();
            c.dispose(); up.dispose();
            check.equal(s.getSubscriptionsCount(), 0);
        }

        {
            // Re-creation after disposal leaves no lingering subscriptions.
            const s = ko.observable(1);
            for (let i = 0; i < 3; i++) {
                const c = ko.computed({
                    async: true, initialValue: 0,
                    read: async function (read) { return await read(s); }
                });
                await settle(c);
                check.equal(c(), 1);
                c.dispose();
                check.equal(s.getSubscriptionsCount(), 0);
            }
        }

        {
            // Reading an already-disposed async source rejects promptly
            // instead of hanging on a round that can never commit.
            const up = ko.computed({
                async: true, initialValue: 0,
                read: async function () { return 11; }
            });
            await settle(up);
            check.equal(up(), 11);
            up.dispose();
            const watch = watchUnhandledRejections();
            let got = null;
            const down = ko.computed({
                async: true, initialValue: 0,
                read: async function (read) {
                    try { return await read(up); }
                    catch (e) { got = e; return 'gone'; }
                }
            });
            await settle(down);
            check.ok(got && got.name === 'AbortError', 'disposed source rejects with AbortError');
            check.equal(down(), 'gone');
            check.equal(down.pending(), false);
            check.equal(watch.events.length, 0);
            watch.stop();
            down.dispose();
        }
    },

    // Real browser: drive the quote page and assert the DOM-derived payload
    // reports the actual 12 -> 23 workflow, branch switch and disposal.
    browser: async function (check, env) {
        const payload = await env.browser('examples/async-quote.html', 'ASYNC_QUOTE_OK');
        check.match(payload, /initial=12/, 'page committed the initial total 12');
        check.match(payload, /heldWhilePending=12/, 'old value stayed visible while pending');
        check.match(payload, /final=23/, 'page committed total 23 after controlled releases');
        check.match(payload, /forbiddenMix=none/, 'no 13/22 mixed version ever rendered');
        check.match(payload, /stressFinal=23/, 'stale-late + reversed branch stress scenario');
        check.match(payload, /branchOff=20 branchOn=23/, 'conditional branch changes the read set');
        check.match(payload, /subscriptions=0/, 'form disposal released every subscription');
        check.match(payload, /assertions=[1-9][0-9]*/, 'page ran real assertions');
    }
};
