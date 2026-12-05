/**
 * Contract tests for alertify.flow (task_support/run-target.cjs).
 *
 * Five groups (branch, draft, resource, dismiss, errors) drive the REAL source
 * closure loaded by task_support/host.cjs through real dialog buttons, the close
 * path, Escape, the dimmer and alertify.closeAll. Async prepare/cleanup barriers
 * are manually settled deferreds so interleavings are deterministic.
 */

const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// Flow result objects are created in the jsdom window realm, so node:assert/strict
// deepEqual (deepStrict) rejects them for prototype mismatch. Compare their JSON
// shape in the Node realm; reference identity checks are used for error objects.
const plain = (value) => JSON.parse(JSON.stringify(value));

function deferred() {
    let resolve;
    let reject;
    const promise = new Promise((res, rej) => {
        resolve = res;
        reject = rej;
    });
    return { promise, resolve, reject };
}

async function waitFor(predicate, label, timeoutMs = 2500) {
    const started = Date.now();
    // eslint-disable-next-line no-constant-condition
    while (true) {
        if (predicate()) {
            return;
        }
        if (Date.now() - started > timeoutMs) {
            throw new Error('timed out waiting for: ' + label);
        }
        await delay(5);
    }
}

/**
 * Creates a fresh DOM window + loaded production closure and a small driver.
 * Button dispatches through the existing dispatcher are spaced >200ms apart to
 * respect the source's built-in triggerCallback throttle (real users are slower;
 * the flow's own re-entrancy guard is exercised separately with raw clicks).
 */
async function harness(createWindow, load) {
    const w = createWindow();
    const api = load(w);
    const dlg = api.dialog('flowStep');
    const h = {
        w,
        api,
        dlg,
        lastDispatch: Date.now(),
        input() {
            return dlg.elements.content.querySelector('input');
        },
        async open() {
            await waitFor(() => dlg.isOpen(), 'flow dialog open');
        },
        async closed() {
            await waitFor(() => !dlg.isOpen(), 'flow dialog closed');
        },
        async spacedClick(el) {
            const gap = 205 - (Date.now() - h.lastDispatch);
            if (gap > 0) {
                await delay(gap);
            }
            h.lastDispatch = Date.now();
            el.click();
            await delay(15);
        },
        async clickButton(index) {
            await h.spacedClick(dlg.__internal.buttons[index].element);
        },
        clickRaw(index) {
            dlg.__internal.buttons[index].element.click();
        },
        async close() {
            w.close();
        }
    };
    return h;
}

function publishConfig(calls, existing) {
    return {
        start: 'target',
        steps: {
            target: {
                kind: 'prompt',
                title: '发布目标',
                message: '选择发布目标环境',
                initial: 'prod',
                prepare: (ctx) => calls.push('prepare:target:' + ctx.draft),
                next: (value, answers) => {
                    calls.push('next:target:' + value + ':' + JSON.stringify(answers));
                    return 'name';
                }
            },
            name: {
                kind: 'prompt',
                title: '发布名称',
                message: '输入新版本名称；名称已存在时进入覆盖确认',
                initial: '',
                prepare: (ctx) => calls.push('prepare:name:' + ctx.draft),
                next: (value) => {
                    calls.push('next:name:' + value);
                    return existing.indexOf(value) !== -1 ? 'overwrite' : 'publish';
                }
            },
            overwrite: {
                kind: 'confirm',
                title: '覆盖确认',
                message: '该发布名称已存在，是否覆盖已有版本？',
                prepare: () => calls.push('prepare:overwrite'),
                next: () => {
                    calls.push('next:overwrite');
                    return 'publish';
                }
            },
            publish: {
                kind: 'confirm',
                title: '确认发布',
                message: '确认执行发布？',
                prepare: () => calls.push('prepare:publish'),
                next: () => {
                    calls.push('next:publish');
                    return null;
                }
            }
        }
    };
}

export default async function run({ check, createWindow, load }) {
    // ------------------------------------------------------------------ branch
    await check('branch', async (assert) => {
        const h = await harness(createWindow, load);
        try {
            const calls = [];

            // Route 1: brand-new name -> straight to final confirm.
            const first = h.api.flow(publishConfig(calls, ['release-1']));
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '发布目标');
            assert.equal(h.dlg.elements.content.querySelector('p').textContent, '选择发布目标环境');
            assert.equal(h.input().value, 'prod');
            assert.equal(h.dlg.__internal.buttons.length, 3);
            assert.equal(h.dlg.__internal.buttons[0].element.textContent, '确定');
            assert.equal(h.dlg.__internal.buttons[1].element.textContent, '上一步');
            assert.equal(h.dlg.__internal.buttons[2].element.textContent, '取消');

            await h.clickButton(0); // target OK
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '发布名称');
            assert.equal(h.input().value, '');
            h.input().value = 'brand-new';
            await h.clickButton(0); // name OK -> publish (new branch)
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '确认发布');
            assert.equal(h.input().style.display, 'none'); // confirm hides input
            assert.ok(calls.indexOf('prepare:publish') !== -1);
            assert.equal(calls.indexOf('prepare:overwrite'), -1); // overwrite branch not entered

            await h.clickButton(0); // final OK -> completed
            const result1 = await first.done;
            assert.deepEqual(plain(result1), {
                status: 'completed',
                answers: { target: 'prod', name: 'brand-new', publish: true }
            });
            await h.closed();

            // Route 2: existing name -> overwrite confirm -> final publish, then a
            // real Back click returns to the name with the typed value restored.
            await delay(30);
            const second = h.api.flow(publishConfig(calls, ['release-1']));
            await h.open();
            await h.clickButton(0); // target
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '发布名称');
            h.input().value = 'release-1';
            await h.clickButton(0); // name -> overwrite
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '覆盖确认');
            assert.ok(calls.indexOf('prepare:overwrite') !== -1);

            await h.clickButton(1); // real 上一步 button
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '发布名称');
            assert.equal(h.input().value, 'release-1'); // draft restored
            assert.ok(calls.some((c) => c === 'prepare:name:release-1')); // re-prepared with draft

            await h.clickButton(0); // resubmit same name -> same overwrite edge
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '覆盖确认');
            await h.clickButton(0); // overwrite OK -> publish
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, '确认发布');
            await h.clickButton(0); // publish OK
            const result2 = await second.done;
            assert.equal(result2.status, 'completed');
            assert.deepEqual(plain(result2.answers), {
                target: 'prod', name: 'release-1', overwrite: true, publish: true
            });

            // Repeated confirmation clicks must not invoke next more than once
            // (the dispatcher throttle and the flow re-entrancy guard both apply).
            const hd = await harness(createWindow, load);
            try {
                let nextCount = 0;
                const duplicate = hd.api.flow({
                    start: 's',
                    steps: {
                        s: {
                            kind: 'prompt', title: 'S', message: 'm', initial: 's',
                            next: () => { nextCount += 1; return null; }
                        }
                    }
                });
                await hd.open();
                hd.clickRaw(0);
                hd.clickRaw(0);
                hd.clickRaw(0);
                const dupResult = await duplicate.done;
                assert.equal(nextCount, 1);
                assert.equal(dupResult.status, 'completed');
            } finally {
                await hd.close();
            }
        } finally {
            await h.close();
        }
    });

    // ------------------------------------------------------------------- draft
    await check('draft', async (assert) => {
        const h = await harness(createWindow, load);
        try {
            const prepLog = [];
            const nextLog = [];
            const cfg = {
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'A0',
                        prepare: (ctx) => prepLog.push(['a', ctx.draft, JSON.stringify(ctx.answers)]),
                        next: (value, answers) => {
                            nextLog.push(['a', value, JSON.stringify(answers)]);
                            return 'b';
                        }
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm', initial: 'B0',
                        prepare: (ctx) => prepLog.push(['b', ctx.draft, JSON.stringify(ctx.answers)]),
                        next: (value, answers) => {
                            nextLog.push(['b', value, JSON.stringify(answers)]);
                            return value === 'branch-d' ? 'd' : 'c';
                        }
                    },
                    c: {
                        kind: 'prompt', title: 'C', message: 'm', initial: 'C0',
                        prepare: (ctx) => prepLog.push(['c', ctx.draft, JSON.stringify(ctx.answers)]),
                        next: () => 'e'
                    },
                    d: {
                        kind: 'prompt', title: 'D', message: 'm', initial: 'D0',
                        prepare: (ctx) => prepLog.push(['d', ctx.draft, JSON.stringify(ctx.answers)]),
                        next: () => 'e'
                    },
                    e: {
                        kind: 'confirm', title: 'E', message: 'm',
                        prepare: () => prepLog.push(['e', undefined, '{}']),
                        next: () => null
                    }
                }
            };
            const handle = h.api.flow(cfg);
            await h.open();

            // back() at the start returns false and leaves the start window open.
            assert.equal(handle.back(), false);
            assert.equal(h.dlg.isOpen(), true);

            h.input().value = 'A1';
            await h.clickButton(0); // A submit
            await h.open();
            assert.equal(h.input().value, 'B0'); // first entry uses initial
            assert.deepEqual(prepLog[0], ['a', 'A0', '{}']);
            assert.deepEqual(prepLog[1], ['b', 'B0', JSON.stringify({ a: 'A1' })]);

            h.input().value = 'B-text';
            await h.clickButton(0); // B submit -> C
            await h.open();
            assert.equal(h.input().value, 'C0');
            h.input().value = 'C-typed';

            // First valid API back returns true; a repeat while the jump is running
            // returns false.
            assert.equal(handle.back(), true);
            assert.equal(handle.back(), false);
            await h.open(); // B re-prepared and restored

            assert.equal(h.dlg.elements.header.textContent, 'B');
            assert.equal(h.input().value, 'B-text');
            const bRepreps = prepLog.filter((p) => p[0] === 'b');
            assert.equal(bRepreps.length, 2); // every re-entry re-prepares
            assert.equal(bRepreps[1][1], 'B-text'); // draft passed to prepare
            assert.equal(bRepreps[1][2], JSON.stringify({ a: 'A1' })); // revoked B absent

            // Resubmit B along the same edge: C's stashed draft is restored.
            await h.clickButton(0);
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'C');
            assert.equal(h.input().value, 'C-typed');
            const cRepreps = prepLog.filter((p) => p[0] === 'c');
            assert.equal(cRepreps.length, 2);
            assert.equal(cRepreps[1][1], 'C-typed');

            // Real Back button from C returns to B with its draft.
            await h.clickButton(1);
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'B');
            assert.equal(h.input().value, 'B-text');

            // Change branch at B: old successor segment drafts are discarded.
            h.input().value = 'branch-d';
            await h.clickButton(0); // B -> D (different edge)
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'D');
            assert.equal(h.input().value, 'D0'); // fresh initial, no stale C draft

            // Back from D to B, then take the original B->C edge again: C must start
            // from its initial because the old segment draft was purged.
            await h.clickButton(1);
            await h.open();
            assert.equal(h.input().value, 'branch-d');
            h.input().value = 'B-text';
            await h.clickButton(0); // B -> C (same edge as the very first time)
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'C');
            assert.equal(h.input().value, 'C0');

            await h.clickButton(0); // C -> E
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'E');
            await h.clickButton(0); // E confirm -> complete

            const result = await handle.done;
            assert.deepEqual(plain(result), {
                status: 'completed',
                answers: { a: 'A1', b: 'B-text', c: 'C0', e: true }
            });
            assert.equal(handle.back(), false); // settled flow rejects back

            // next() always saw the snapshot containing the current submission.
            const bNext = nextLog.filter((n) => n[0] === 'b');
            assert.equal(bNext.length, 4);
            assert.equal(bNext[1][2], JSON.stringify({ a: 'A1', b: 'B-text' }));
        } finally {
            await h.close();
        }
    });

    // --------------------------------------------------------------- resource
    await check('resource', async (assert) => {
        // Scenario 1+2 share one window: keep-alive, reverse cleanup ordering and
        // back rollback with deferred cleanups / re-prepare.
        const h = await harness(createWindow, load);
        try {
            const events = [];
            const signals = {};
            const shared = {};

            // ---- Scenario 1: forward path keeps resources alive; completion
            // releases in reverse entry order, awaiting async cleanup.
            const da = deferred();
            const db = deferred();
            const cleanB1 = deferred();
            let cleanA1Count = 0;
            let cleanB1Count = 0;
            const flow1 = h.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a0',
                        prepare: (ctx) => {
                            events.push('prepare-a');
                            signals.a1 = ctx.signal;
                            da.promise.then((resource) => { shared.ra = resource; });
                            return da.promise;
                        },
                        next: () => 'b'
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm', initial: 'b0',
                        prepare: (ctx) => {
                            events.push('prepare-b');
                            signals.b1 = ctx.signal;
                            assert.equal(shared.ra && shared.ra.tag, 'RA'); // prior resource usable
                            return db.promise;
                        },
                        next: () => 'c'
                    },
                    c: {
                        kind: 'confirm', title: 'C', message: 'm',
                        next: () => null
                    }
                }
            });

            await delay(20);
            assert.equal(h.dlg.isOpen(), false); // prepare pending -> no window
            assert.equal(signals.a1.aborted, false);

            da.resolve({
                tag: 'RA',
                cleanup: () => { cleanA1Count += 1; events.push('cleanup-a'); }
            });
            await h.open();
            assert.equal(cleanA1Count, 0); // resource kept while path advances
            await h.clickButton(0); // A OK -> B prepare pending
            assert.equal(h.dlg.isOpen(), false); // current window closed immediately
            assert.equal(signals.a1.aborted, false); // its resource/signal stay alive

            db.resolve({
                tag: 'RB',
                cleanup: () => {
                    cleanB1Count += 1;
                    events.push('cleanup-b-start');
                    return cleanB1.promise;
                }
            });
            await h.open();
            await h.clickButton(0); // B OK -> C (sync prepare)
            await h.open();
            await h.clickButton(0); // C OK -> completion teardown
            await delay(30);
            assert.deepEqual(events, ['prepare-a', 'prepare-b', 'cleanup-b-start']);
            assert.equal(cleanA1Count, 0); // reverse order blocked on B's cleanup
            cleanB1.resolve();

            const result1 = await flow1.done;
            assert.equal(result1.status, 'completed');
            assert.deepEqual(events.filter((e) => e.indexOf('cleanup') === 0),
                ['cleanup-b-start', 'cleanup-a']);
            assert.equal(cleanB1Count, 1);
            assert.equal(cleanA1Count, 1);
            assert.equal(signals.a1.aborted, true);
            assert.equal(signals.b1.aborted, true);

            // ---- Scenario 2: back revokes target+current in reverse, waits for
            // deferred cleanups one at a time, then re-prepares the target.
            const cleanC2 = deferred();
            let prepB2 = 0;
            let cleanA2 = 0;
            let cleanB2Old = 0;
            let cleanB2New = 0;
            const dbReprep = deferred();
            const flow2 = h.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a0',
                        prepare: () => ({ cleanup: () => { cleanA2 += 1; events.push('cleanup-a2'); } }),
                        next: () => 'b'
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm', initial: 'b0',
                        prepare: (ctx) => {
                            prepB2 += 1;
                            signals.b2 = ctx.signal;
                            if (prepB2 === 1) {
                                return { cleanup: () => { cleanB2Old += 1; events.push('cleanup-b-old'); } };
                            }
                            events.push('prepare-b-reentry');
                            return dbReprep.promise.then(() => ({
                                cleanup: () => { cleanB2New += 1; events.push('cleanup-b-new'); }
                            }));
                        },
                        next: () => 'c'
                    },
                    c: {
                        kind: 'prompt', title: 'C', message: 'm', initial: 'c0',
                        prepare: (ctx) => {
                            signals.c2 = ctx.signal;
                            return { cleanup: () => { events.push('cleanup-c'); return cleanC2.promise; } };
                        },
                        next: () => null
                    }
                }
            });

            await h.open(); // A
            await h.clickButton(0); // A -> B
            await h.open(); // B (first prepare)
            assert.equal(prepB2, 1);
            await h.clickButton(0); // B -> C
            await h.open(); // C
            h.input().value = 'C-draft';

            assert.equal(flow2.back(), true); // API back C -> B
            await delay(30);
            assert.equal(events.indexOf('cleanup-c') !== -1, true);
            assert.equal(cleanB2Old, 0); // reverse wait: C cleanup pending blocks B
            assert.equal(cleanA2, 0); // earlier prefix resource untouched
            assert.equal(signals.c2.aborted, true);
            assert.equal(signals.b2.aborted, true); // target signal revoked too
            assert.equal(prepB2, 1); // target not re-prepared until cleanup settles

            cleanC2.resolve();
            await delay(30);
            assert.equal(cleanB2Old, 1); // B old resource cleaned after C
            assert.equal(prepB2, 2); // target re-prepared (fresh resource generation)
            assert.equal(h.dlg.isOpen(), false); // re-prepare pending (dbReprep)
            dbReprep.resolve();
            await h.open(); // B restored with draft
            assert.equal(h.dlg.elements.header.textContent, 'B');
            assert.equal(h.input().value, 'b0'); // B's own draft/initial restored
            assert.equal(cleanB2New, 0); // new resource alive

            // Cancel the restored B: all remaining path resources release reverse.
            assert.equal(flow2.cancel('resource-cancel'), true);
            const result2 = await flow2.done;
            assert.deepEqual(plain(result2), {
                status: 'cancelled', reason: 'resource-cancel', answers: { a: 'a0' }
            });
            assert.equal(cleanB2New, 1);
            assert.equal(cleanA2, 1);
            assert.deepEqual(events.filter((e) => e.indexOf('cleanup') === 0).slice(-4),
                ['cleanup-c', 'cleanup-b-old', 'cleanup-b-new', 'cleanup-a2']);
        } finally {
            await h.close();
        }

        // ---- Scenario 3: cancel while start prepare is pending; a late resolved
        // resource must still be cleaned and no window may ever appear.
        const hRace = await harness(createWindow, load);
        try {
            const ds = deferred();
            let lateCleanups = 0;
            const signalsRace = {};
            const race = hRace.api.flow({
                start: 's',
                steps: {
                    s: {
                        kind: 'prompt', title: 'S', message: 'm', initial: 's0',
                        prepare: (ctx) => {
                            signalsRace.s = ctx.signal;
                            return ds.promise.then(() => ({
                                cleanup: () => { lateCleanups += 1; }
                            }));
                        },
                        next: () => null
                    }
                }
            });
            await delay(20);
            assert.equal(hRace.dlg.isOpen(), false);
            assert.equal(signalsRace.s.aborted, false);
            assert.equal(race.cancel('race-reason'), true);
            assert.equal(race.cancel('again'), false);
            assert.equal(signalsRace.s.aborted, true);
            assert.equal(lateCleanups, 0);
            assert.equal(hRace.dlg.isOpen(), false);
            assert.ok(hRace.dlg.elements.root.className.indexOf('ajs-hidden') !== -1);
            assert.equal(hRace.dlg.elements.root.style.display, 'none'); // never shown

            ds.resolve(); // late resource arrives after cancel
            const raceResult = await race.done;
            assert.deepEqual(plain(raceResult), { status: 'cancelled', reason: 'race-reason', answers: {} });
            assert.equal(lateCleanups, 1); // late resource still cleaned exactly once
            assert.equal(hRace.dlg.isOpen(), false);
        } finally {
            await hRace.close();
        }

        // ---- Scenario 4: cancel during back cleanup must finish teardown and must
        // not re-prepare the target afterwards.
        const hBack = await harness(createWindow, load);
        try {
            const cleanC4 = deferred();
            const order4 = [];
            let prepB4 = 0;
            let cleanA4 = 0;
            let cleanB4 = 0;
            let cleanC4Count = 0;
            const backRace = hBack.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a',
                        prepare: () => ({ cleanup: () => { cleanA4 += 1; order4.push('a'); } }),
                        next: () => 'b'
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm', initial: 'b',
                        prepare: () => {
                            prepB4 += 1;
                            return { cleanup: () => { cleanB4 += 1; order4.push('b'); } };
                        },
                        next: () => 'c'
                    },
                    c: {
                        kind: 'prompt', title: 'C', message: 'm', initial: 'c',
                        prepare: () => ({
                            cleanup: () => {
                                cleanC4Count += 1;
                                order4.push('c');
                                return cleanC4.promise;
                            }
                        }),
                        next: () => null
                    }
                }
            });
            await hBack.open();
            await hBack.clickButton(0); // a -> b
            await hBack.open();
            await hBack.clickButton(0); // b -> c
            await hBack.open();
            assert.equal(backRace.back(), true); // back c -> b, c cleanup pending
            await delay(30);
            assert.equal(cleanC4Count, 1);
            assert.equal(cleanB4, 0);
            assert.equal(prepB4, 1);

            assert.equal(backRace.cancel('during-back'), true);
            assert.equal(backRace.cancel('nope'), false);
            cleanC4.resolve(); // let the stuck reverse cleanup settle
            const backResult = await backRace.done;
            assert.deepEqual(plain(backResult), {
                status: 'cancelled', reason: 'during-back', answers: { a: 'a' }
            });
            assert.equal(prepB4, 1); // target never re-prepared after cancel
            assert.equal(cleanC4Count, 1);
            assert.equal(cleanB4, 1);
            assert.equal(cleanA4, 1);
            assert.deepEqual(order4, ['c', 'b', 'a']); // reverse entry order
        } finally {
            await hBack.close();
        }
    });

    // ---------------------------------------------------------------- dismiss
    await check('dismiss', async (assert) => {
        const h = await harness(createWindow, load);
        try {
            // Cancel button (index 2) -> reason 'dismissed', empty prefix answers.
            const d1 = h.api.flow({
                start: 'd0',
                steps: { d0: { kind: 'prompt', title: 'D0', message: 'm', initial: 'keep', next: () => null } }
            });
            await h.open();
            h.input().value = 'typed-unsaved';
            await h.clickButton(2);
            const r1 = await d1.done;
            assert.deepEqual(plain(r1), { status: 'cancelled', reason: 'dismissed', answers: {} });
            assert.equal(h.dlg.isOpen(), false);
            assert.equal(d1.cancel('late'), false);
            assert.equal(d1.back(), false);
            // A later submit on the stale OK button cannot change the settled outcome.
            await h.clickButton(0);
            assert.deepEqual(plain(await d1.done), { status: 'cancelled', reason: 'dismissed', answers: {} });

            // Window close box (X) routes through the same entry.
            const d2 = h.api.flow({
                start: 'x0',
                steps: { x0: { kind: 'confirm', title: 'X0', message: 'm', next: () => null } }
            });
            await h.open();
            await h.spacedClick(h.dlg.elements.commands.close);
            const r2 = await d2.done;
            assert.equal(r2.status, 'cancelled');
            assert.equal(r2.reason, 'dismissed');

            // Dimmer / overlay click routes through the same entry.
            const d3 = h.api.flow({
                start: 'm0',
                steps: { m0: { kind: 'prompt', title: 'M0', message: 'm', initial: 'm', next: () => null } }
            });
            await h.open();
            await h.spacedClick(h.dlg.elements.modal);
            const r3 = await d3.done;
            assert.equal(r3.status, 'cancelled');
            assert.equal(r3.reason, 'dismissed');

            // Escape key on document.body routes through the key dispatcher.
            const d4 = h.api.flow({
                start: 'k0',
                steps: { k0: { kind: 'confirm', title: 'K0', message: 'm', next: () => null } }
            });
            await h.open();
            await delay(1050); // wait out the jsdom transition fallback that gates keyup
            const escapeEvent = new h.w.KeyboardEvent('keyup', { keyCode: 27, bubbles: true });
            h.w.document.body.dispatchEvent(escapeEvent);
            // Escape also passes through the source's shared triggerCallback throttle.
            h.lastDispatch = Date.now();
            await delay(50);
            const r4 = await d4.done;
            assert.equal(r4.status, 'cancelled');
            assert.equal(r4.reason, 'dismissed');

            // alertify.closeAll routes through the native close path and keeps only
            // the still-valid committed prefix in the cancelled payload.
            const d5 = h.api.flow({
                start: 'p0',
                steps: {
                    p0: { kind: 'prompt', title: 'P0', message: 'm', initial: 'p0', next: () => 'p1' },
                    p1: { kind: 'prompt', title: 'P1', message: 'm', initial: 'p1', next: () => null }
                }
            });
            await h.open();
            await h.clickButton(0); // p0 committed
            await h.open();
            assert.equal(h.dlg.elements.header.textContent, 'P1'); // p0 submit really advanced
            assert.equal(h.input().value, 'p1');
            h.input().value = 'unsaved-p1';
            h.api.closeAll();
            await h.closed();
            const r5 = await d5.done;
            assert.deepEqual(plain(r5), { status: 'cancelled', reason: 'dismissed', answers: { p0: 'p0' } });

            // Public cancel(reason) passes the reason through and is idempotent.
            const d6 = h.api.flow({
                start: 'c0',
                steps: { c0: { kind: 'confirm', title: 'C0', message: 'm', next: () => null } }
            });
            await h.open();
            assert.equal(d6.cancel('manual-reason'), true);
            assert.equal(d6.cancel('ignored'), false);
            const r6 = await d6.done;
            assert.deepEqual(plain(r6), { status: 'cancelled', reason: 'manual-reason', answers: {} });

            // The original callback API keeps working in the same window after flows.
            let captured;
            const promptDialog = h.api.prompt('普通提问', '默认值', (_closeEvent, value) => {
                captured = value;
            });
            const promptInput = promptDialog.elements.content.querySelector('input');
            assert.equal(promptInput.value, '默认值');
            promptInput.value = '回调仍然生效';
            await h.spacedClick(promptDialog.__internal.buttons[0].element);
            assert.equal(captured, '回调仍然生效');
            assert.equal(promptDialog.isOpen(), false);
        } finally {
            await h.close();
        }
    });

    // ----------------------------------------------------------------- errors
    await check('errors', async (assert) => {
        // Synchronous config validation: throws before prepare / window creation.
        // Use a raw loaded window (no eager dialog fetch) so the DOM assertion is
        // meaningful: invalid flows must not initialize the flow dialog at all.
        const hvw = createWindow();
        const hvApi = load(hvw);
        try {
            let prepareCalled = 0;
            const spyPrepare = () => { prepareCalled += 1; };
            const badConfigs = [
                null,
                {},
                { start: 'a' },
                { start: 'a', steps: {} },
                { start: 'missing', steps: { a: { kind: 'prompt', title: 't', message: 'm', next: () => null } } },
                { start: 'a', steps: { a: { kind: 'weird', title: 't', message: 'm', next: () => null, prepare: spyPrepare } } },
                { start: 'a', steps: { a: { kind: 'prompt', title: 1, message: 'm', next: () => null } } },
                { start: 'a', steps: { a: { kind: 'prompt', title: 't', message: 2, next: () => null } } },
                { start: 'a', steps: { a: { kind: 'prompt', title: 't', message: 'm', next: undefined } } },
                { start: 'a', steps: { a: null } },
                { start: 'a', steps: [] },
                { start: 'a', steps: { a: { kind: 'prompt', title: 't', message: 'm', next: () => null, prepare: 42 } } }
            ];
            for (const bad of badConfigs) {
                assert.throws(() => hvApi.flow(bad), /alertify\.flow/);
            }
            assert.equal(prepareCalled, 0); // validation rejects before any prepare
            assert.equal(hvw.document.body.querySelectorAll('div.alertify').length, 0); // no dialog DOM
        } finally {
            hvw.close();
        }

        // Concurrent flow in the same document is rejected until the first settles.
        const hc = await harness(createWindow, load);
        try {
            const gate = deferred();
            const c1 = hc.api.flow({
                start: 'a',
                steps: { a: { kind: 'prompt', title: 'A', message: 'm', initial: 'a', prepare: () => gate.promise, next: () => null } }
            });
            await delay(20);
            assert.equal(hc.dlg.isOpen(), false);
            assert.throws(() => hc.api.flow({
                start: 'b',
                steps: { b: { kind: 'confirm', title: 'B', message: 'm', next: () => null } }
            }), /already active/);
            gate.resolve();
            await hc.open();
            await hc.clickButton(0);
            const done1 = await c1.done;
            assert.equal(done1.status, 'completed');
            await delay(30); // release the per-document flow slot

            const c2 = hc.api.flow({
                start: 'z',
                steps: { z: { kind: 'confirm', title: 'Z', message: 'm', next: () => null } }
            });
            await hc.open();
            assert.equal(c2.cancel('after-first'), true);
            await c2.done;
        } finally {
            await hc.close();
        }

        // A prepare rejection rejects done with the original error and still cleans
        // every obtained resource in reverse order.
        const hp = await harness(createWindow, load);
        try {
            const businessError = new Error('prepare-boom');
            let cleanA = 0;
            const fp = hp.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a',
                        prepare: () => ({ cleanup: () => { cleanA += 1; } }),
                        next: () => 'b'
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm',
                        prepare: () => Promise.reject(businessError),
                        next: () => null
                    }
                }
            });
            await hp.open();
            await hp.clickButton(0);
            let caught;
            try {
                await fp.done;
            } catch (e) {
                caught = e;
            }
            assert.equal(caught, businessError); // single business error rejected as-is
            assert.equal(cleanA, 1);
        } finally {
            await hp.close();
        }

        // Business error + cleanup error -> AggregateError, business first.
        const ha = await harness(createWindow, load);
        try {
            const bizB = new Error('biz-b');
            const cleanAError = new Error('clean-a-boom');
            const fa = ha.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a',
                        prepare: () => ({ cleanup: () => { throw cleanAError; } }),
                        next: () => 'b'
                    },
                    b: {
                        kind: 'confirm', title: 'B', message: 'm',
                        prepare: () => Promise.reject(bizB),
                        next: () => null
                    }
                }
            });
            await ha.open();
            await ha.clickButton(0);
            let aggregate;
            try {
                await fa.done;
            } catch (e) {
                aggregate = e;
            }
            assert.equal(aggregate.name, 'AggregateError');
            assert.ok(Array.isArray(aggregate.errors));
            assert.equal(aggregate.errors.length, 2);
            assert.equal(aggregate.errors[0], bizB);
            assert.equal(aggregate.errors[1], cleanAError);
        } finally {
            await ha.close();
        }

        // next() throwing, unknown ids and loops all fail done.
        const hn = await harness(createWindow, load);
        try {
            const nextError = new Error('next-threw');
            const fnThrow = hn.api.flow({
                start: 'n0',
                steps: { n0: { kind: 'prompt', title: 'N', message: 'm', initial: 'n', next: () => { throw nextError; } } }
            });
            await hn.open();
            await hn.clickButton(0);
            let eThrow;
            try { await fnThrow.done; } catch (e) { eThrow = e; }
            assert.equal(eThrow, nextError);

            const fnUnknown = hn.api.flow({
                start: 'u0',
                steps: { u0: { kind: 'prompt', title: 'U', message: 'm', initial: 'u', next: () => 'ghost' } }
            });
            await hn.open();
            await hn.clickButton(0);
            let eUnknown;
            try { await fnUnknown.done; } catch (e) { eUnknown = e; }
            assert.ok(/unknown step id/.test(eUnknown.message));

            const fnLoop = hn.api.flow({
                start: 'a',
                steps: {
                    a: { kind: 'prompt', title: 'A', message: 'm', initial: 'a', next: () => 'b' },
                    b: { kind: 'prompt', title: 'B', message: 'm', initial: 'b', next: () => 'a' }
                }
            });
            await hn.open();
            await hn.clickButton(0);
            await hn.open();
            await hn.clickButton(0);
            let eLoop;
            try { await fnLoop.done; } catch (e) { eLoop = e; }
            assert.ok(/loop|already on the current path/.test(eLoop.message));

            // A single cleanup failure on completion rejects with that object.
            const cleanOnly = new Error('clean-only');
            const fnClean = hn.api.flow({
                start: 'f0',
                steps: {
                    f0: {
                        kind: 'prompt', title: 'F', message: 'm', initial: 'f',
                        prepare: () => ({ cleanup: () => { throw cleanOnly; } }),
                        next: () => null
                    }
                }
            });
            await hn.open();
            await hn.clickButton(0);
            let eClean;
            try { await fnClean.done; } catch (e) { eClean = e; }
            assert.equal(eClean, cleanOnly);
        } finally {
            await hn.close();
        }

        // A cleanup failure during back stops the navigation: the target is not
        // re-prepared and the whole remaining path is still released.
        const hb = await harness(createWindow, load);
        try {
            const backCleanError = new Error('back-clean-boom');
            let prepB = 0;
            let cleanA = 0;
            let cleanB = 0;
            const fb = hb.api.flow({
                start: 'a',
                steps: {
                    a: {
                        kind: 'prompt', title: 'A', message: 'm', initial: 'a',
                        prepare: () => ({ cleanup: () => { cleanA += 1; } }),
                        next: () => 'b'
                    },
                    b: {
                        kind: 'prompt', title: 'B', message: 'm', initial: 'b',
                        prepare: () => {
                            prepB += 1;
                            return { cleanup: () => { cleanB += 1; throw backCleanError; } };
                        },
                        next: () => 'c'
                    },
                    c: { kind: 'confirm', title: 'C', message: 'm', next: () => null }
                }
            });
            await hb.open();
            await hb.clickButton(0); // a -> b
            await hb.open();
            assert.equal(prepB, 1);
            await hb.clickButton(0); // b -> c
            await hb.open();
            assert.equal(fb.back(), true); // back c -> b; b cleanup fails
            await delay(120);
            assert.equal(prepB, 1); // target b never re-prepared
            assert.equal(cleanB, 1);
            let eBack;
            try { await fb.done; } catch (e) { eBack = e; }
            assert.equal(eBack, backCleanError); // single error rejected as-is
            assert.equal(cleanA, 1); // earlier prefix resource cleaned anyway
        } finally {
            await hb.close();
        }
    });
}
