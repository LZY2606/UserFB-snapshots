/*!
 * Date-group end-to-end scenario suite (real Pikaday + real DOM events).
 *
 * Shared by:
 *   - examples/date-group.html   (browser self-test panel)
 *   - scripts/verify-date-group.cjs (jsdom + Node verification)
 *
 * The suite builds its own four-instance fixture with the requested
 * configuration: four ordered boundaries (four stage boundaries), two locked
 * segments (10 and 14 civil days), one fixed endpoint (2024-06-30),
 * group-wide bounds 2024-01-01..2024-12-31.
 *
 * It verifies, item by item, every instance's selected date, input value and
 * rendered selected/disabled styles, plus the complete state seen by group
 * events and the order/contents of onSelect callbacks. No date library.
 *
 * UMD: `DateGroupScenarios.runScenarios(deps)`.
 */

(function (root, factory)
{
    'use strict';

    if (typeof exports === 'object' && typeof module === 'object') {
        module.exports = factory();
    } else {
        root.DateGroupScenarios = factory();
    }
}(this, function ()
{
    'use strict';

    var INITIAL_ISO = ['2024-02-05', '2024-02-15', '2024-02-29', '2024-06-30'];
    var GROUP_MIN = new Date(2024, 0, 1);
    var GROUP_MAX = new Date(2024, 11, 31);
    var FIXED_END = new Date(2024, 5, 30);

    function runScenarios(deps)
    {
        var Pikaday = deps.Pikaday;
        var DateGroup = deps.DateGroup;
        var doc = deps.document;
        var win = deps.window || doc.defaultView || (typeof window !== 'undefined' ? window : null);
        var allResults = [];

        function isoDate(value)
        {
            return DateGroup.formatISO(value);
        }

        function isoDay(day)
        {
            return DateGroup.formatISO(DateGroup.civilFromDays(day));
        }

        /** Diagnostic summary for job results that may embed Pikaday refs. */
        function brief(ret)
        {
            if (ret === null || ret === undefined) {
                return String(ret);
            }
            if (typeof ret !== 'object') {
                return String(ret);
            }
            var parts = ['ok=' + ret.ok];
            if (ret.reason) {
                parts.push('reason=' + ret.reason);
            }
            if (ret.queued) {
                parts.push('queued=true');
            }
            if (ret.action) {
                parts.push('action=' + ret.action);
            }
            if (ret.fallback) {
                parts.push('fallback=' + ret.fallback);
            }
            return '{' + parts.join(',') + '}';
        }

        function makeReporter(name)
        {
            var checks = [];
            return {
                name: name,
                checks: checks,
                ok: function (checkName, condition, detail) {
                    checks.push({ name: checkName, ok: !!condition, detail: detail === undefined || detail === null ? null : String(detail) });
                },
                eq: function (checkName, actual, expected) {
                    var a = JSON.stringify(actual);
                    var e = JSON.stringify(expected);
                    checks.push({ name: checkName, ok: a === e, detail: a + ' !== ' + e });
                },
                finish: function (error) {
                    var failed = checks.filter(function (c) { return !c.ok; });
                    allResults.push({
                        name: name,
                        ok: !error && failed.length === 0,
                        checks: checks,
                        error: error ? (error && error.stack ? error.stack : String(error)) : null
                    });
                }
            };
        }

        /* ---------------- DOM / fixture helpers ---------------- */

        function selectedButton(picker)
        {
            if (!picker.el) {
                return null;
            }
            var td = picker.el.querySelector('td.is-selected');
            return td ? td.querySelector('.pika-day') : null;
        }

        function selectedCellYMD(picker)
        {
            var btn = selectedButton(picker);
            if (!btn) {
                return null;
            }
            return {
                y: parseInt(btn.getAttribute('data-pika-year'), 10),
                m: parseInt(btn.getAttribute('data-pika-month'), 10),
                d: parseInt(btn.getAttribute('data-pika-day'), 10)
            };
        }

        function cellButton(picker, y, m, d)
        {
            return picker.el.querySelector('.pika-button[data-pika-year="' + y + '"][data-pika-month="' + m +
                '"][data-pika-day="' + d + '"]');
        }

        function cellDisabled(picker, y, m, d)
        {
            var btn = cellButton(picker, y, m, d);
            return !!(btn && btn.parentNode && /(^|\s)is-disabled(\s|$)/.test(btn.parentNode.className));
        }

        function dispatchEvent(el, type, CtorName, init)
        {
            var ev;
            if (win && win[CtorName]) {
                ev = new win[CtorName](type, init || { bubbles: true, cancelable: true });
            } else if (doc.createEvent) {
                ev = doc.createEvent('HTMLEvents');
                ev.initEvent(type, true, true);
            }
            if (el.dispatchEvent) {
                el.dispatchEvent(ev);
            }
            return ev;
        }

        /** Build a fresh four-picker group fixture (inline calendars). */
        function buildFixture(label)
        {
            var host = doc.createElement('div');
            host.className = 'dg-scenario-host';
            host.setAttribute('data-scenario', label || 'fixture');
            host.style.position = 'absolute';
            host.style.left = '-20000px';
            host.style.top = '0';
            doc.body.appendChild(host);

            var inputs = [];
            var pickers = [];
            var logs = [];
            var fieldToString = function (date) { return DateGroup.formatISO(date); };
            var fieldParse = function (value) { return DateGroup.parseISO(value); };

            for (var i = 0; i < 4; i++) {
                var card = doc.createElement('div');
                card.className = 'dg-fixture-card';

                var labelEl = doc.createElement('label');
                labelEl.textContent = 'boundary-' + i;
                var input = doc.createElement('input');
                input.type = 'text';
                input.autocomplete = 'off';
                input.value = INITIAL_ISO[i];
                input.setAttribute('data-dg-input', String(i));

                var cal = doc.createElement('div');
                cal.className = 'dg-fixture-cal';
                cal.setAttribute('data-dg-cal', String(i));

                card.appendChild(labelEl);
                card.appendChild(input);
                card.appendChild(cal);
                host.appendChild(card);

                inputs.push(input);

                var picker = new Pikaday({
                    field: input,
                    container: cal,
                    bound: false,
                    firstDay: 1,
                    format: 'YYYY-MM-DD',
                    toString: fieldToString,
                    parse: fieldParse
                });
                pickers.push(picker);
                logs.push([]);
            }

            var changeEvents = [];
            var rejectEvents = [];
            var group = new DateGroup({
                name: 'scenario-' + label,
                instances: pickers,
                minDate: GROUP_MIN,
                maxDate: GROUP_MAX,
                fixedDates: [null, null, null, FIXED_END],
                segments: [{ lock: 10 }, { lock: 14 }, { min: 7 }],
                onChange: function (payload) { changeEvents.push(payload); },
                onReject: function (payload) { rejectEvents.push(payload); }
            });

            // Record every real onSelect with the complete group snapshot.
            pickers.forEach(function (picker, idx) {
                picker._o.onSelect = function (date) {
                    logs[idx].push({
                        index: idx,
                        date: isoDate(date),
                        days: group.getDays().slice(),
                        isoState: group.getDays().map(isoDay).join('|')
                    });
                };
            });

            return {
                host: host,
                inputs: inputs,
                pickers: pickers,
                group: group,
                logs: logs,
                changeEvents: changeEvents,
                rejectEvents: rejectEvents,
                destroy: function () {
                    pickers.forEach(function (p) {
                        try { p.destroy(); } catch (e) { /* already gone */ }
                    });
                    if (host.parentNode) {
                        host.parentNode.removeChild(host);
                    }
                }
            };
        }

        function assertFullState(t, fixture, expectedISO, tag)
        {
            var g = fixture.group;
            t.eq(tag + ' group.getDays()', g.getDays().map(isoDay), expectedISO);
            t.eq(tag + ' group.getDates()', g.getDates().map(isoDate), expectedISO);
            t.eq(tag + ' every picker.getDate()', fixture.pickers.map(function (p) {
                return isoDate(p.getDate());
            }), expectedISO);
            t.eq(tag + ' every input value', fixture.inputs.map(function (i) { return i.value; }), expectedISO);
            fixture.pickers.forEach(function (p, i) {
                var cell = selectedCellYMD(p);
                var expected = DateGroup.parseISO(expectedISO[i]);
                // Pikaday data-pika-month is zero-based.
                t.ok(tag + ' p' + i + ' selected cell', !!cell &&
                    cell.y === expected.getFullYear() && cell.m === expected.getMonth() &&
                    cell.d === expected.getDate(),
                    cell ? JSON.stringify(cell) : 'no selected cell');
            });
        }

        /* ---------------- scenario 1: middle boundary forward ---------- */

        function scenarioForward()
        {
            var t = makeReporter('1. 中间边界向前移动（锁定段联动 + 事件完整状态）');
            var f;
            try {
                f = buildFixture('forward');
                var target = new Date(2024, 1, 20); // 2024-02-20, B1 +5
                var ret = f.pickers[1].setDate(target);

                t.ok('setDate returns committed result', ret && ret.ok === true, brief(ret));
                assertFullState(t, f, ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30'], 'forward');

                t.eq('exactly one group change event', f.changeEvents.length, 1);
                var ev = f.changeEvents[0];
                t.eq('group event seq/reason/source', [ev.seq, ev.reason, ev.sourceIndex], [1, 'select', 1]);
                t.eq('group event carries complete days', ev.days.map(isoDay),
                    ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
                t.eq('group event carries complete Date values', ev.values.map(isoDate),
                    ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
                t.eq('group event changed flags', ev.changed, [true, true, true, false]);
                t.eq('group event changed indexes order', ev.changedIndexes, [0, 1, 2]);
                t.eq('group event moves', ev.moves, [5, 5, 5, 0]);

                // onSelect emitted after the group event, in instance order,
                // only for changed instances, each seeing the full new state.
                var selectOrder = [];
                f.logs.forEach(function (list, i) {
                    list.forEach(function (rec) { selectOrder.push({ i: i, date: rec.date, state: rec.isoState }); });
                });
                t.eq('onSelect order/dates', selectOrder.map(function (r) { return r.i + ':' + r.date; }),
                    ['0:2024-02-10', '1:2024-02-20', '2:2024-03-05']);
                selectOrder.forEach(function (r) {
                    t.ok('onSelect p' + r.i + ' saw complete final state',
                        r.state === '2024-02-10|2024-02-20|2024-03-05|2024-06-30', r.state);
                });

                // Render-path styles: the fixed endpoint calendar disables
                // every day except its pinned 2024-06-30 (it is viewing June).
                t.ok('fixed endpoint Jun30 cell is selected', !cellDisabled(f.pickers[3], 2024, 5, 30) &&
                    /is-selected/.test(cellButton(f.pickers[3], 2024, 5, 30).parentNode.className));
                t.ok('fixed endpoint Jun15 cell is group-disabled', cellDisabled(f.pickers[3], 2024, 5, 15));
                t.ok('fixed endpoint Jun1 cell is group-disabled', cellDisabled(f.pickers[3], 2024, 5, 1));
                t.ok('fixed endpoint Jun30 is the only enabled June day',
                    f.pickers[3].el.querySelectorAll('td.is-disabled').length >= 29);

                // Navigate B1's inline calendar to June: the propagated domain
                // blocks days after 2024-06-09 (locked block vs fixed end + min gap).
                f.pickers[1].gotoMonth(5);
                t.ok('B1 Jun1 enabled by group domain', !cellDisabled(f.pickers[1], 2024, 5, 1));
                t.ok('B1 Jun20 disabled by group domain', cellDisabled(f.pickers[1], 2024, 5, 20));
                t.ok('B1 Jun9 enabled at domain edge', !cellDisabled(f.pickers[1], 2024, 5, 9));
                t.ok('B1 Jun10 disabled just past edge', cellDisabled(f.pickers[1], 2024, 5, 10));

                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 2: backward + leap day + keyboard -- */

        function scenarioLeapKeyboard()
        {
            var t = makeReporter('2. 中间边界后退、跨月底闰日与键盘入口');
            var f;
            try {
                f = buildFixture('leap');

                // Public entry to 2024-02-28, then real keyboard handler
                // (ArrowRight) twice: Feb28 -> Feb29 (leap day) -> Mar1.
                f.pickers[1].setDate(new Date(2024, 1, 28));
                assertFullState(t, f, ['2024-02-18', '2024-02-28', '2024-03-13', '2024-06-30'], 'feb28');

                // Direct invocation of the document key handler (same function
                // the document keydown listener calls), no target guard hit.
                f.pickers[1]._onKeyChange({ keyCode: 39, preventDefault: function () {} });
                t.eq('after ArrowRight #1 B1 is leap day 2024-02-29', isoDate(f.pickers[1].getDate()), '2024-02-29');
                t.eq('lock keeps B2 = B1+14 = 2024-03-14', isoDate(f.pickers[2].getDate()), '2024-03-14');
                t.eq('lock keeps B0 = B1-10 = 2024-02-19', isoDate(f.pickers[0].getDate()), '2024-02-19');

                // A genuine bubbling KeyboardEvent dispatched on the focused
                // input exercises the document listener + focus guard.
                var input = f.inputs[1];
                if (input.focus) {
                    input.focus();
                }
                var keyEv2 = null;
                if (win && win.KeyboardEvent) {
                    keyEv2 = new win.KeyboardEvent('keydown', { bubbles: true, cancelable: true });
                    try {
                        Object.defineProperty(keyEv2, 'keyCode', { value: 39 });
                    } catch (e2) {
                        keyEv2 = null;
                    }
                }
                if (keyEv2) {
                    input.dispatchEvent(keyEv2);
                } else {
                    f.pickers[1]._onKeyChange({ keyCode: 39, target: input, preventDefault: function () {} });
                }
                t.eq('after ArrowRight #2 B1 crosses month-end to 2024-03-01',
                    isoDate(f.pickers[1].getDate()), '2024-03-01');
                assertFullState(t, f, ['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30'], 'mar1');

                // Civil-day assertions around the leap day (not ms/24h).
                t.eq('civil gap Feb28->Mar1 is 2 days',
                    DateGroup.civilDay(2024, 3, 1) - DateGroup.civilDay(2024, 2, 28), 2);
                t.eq('civil gap Feb28->Feb29 is 1 day',
                    DateGroup.civilDay(2024, 2, 29) - DateGroup.civilDay(2024, 2, 28), 1);

                // Mouse selection path: click the Feb 10 day button in B2's
                // calendar via a real bubbling mousedown on the button.
                f.pickers[2].gotoDate(new Date(2024, 1, 1)); // ensure February view
                var btn = cellButton(f.pickers[2], 2024, 1, 10);
                t.ok('B2 Feb10 button exists and is enabled', !!btn &&
                    !/(^|\s)is-disabled(\s|$)/.test(btn.parentNode.className));
                var mouseEv = dispatchEvent(btn, 'mousedown', 'MouseEvent', { bubbles: true, cancelable: true });
                t.ok('mousedown dispatched', !!mouseEv);
                assertFullState(t, f, ['2024-01-17', '2024-01-27', '2024-02-10', '2024-06-30'], 'mouse-b2-feb10');
                // Transactions so far: Feb28 set, ArrowRight x2, mouse click.
                t.eq('mouse click produced the fourth group change', f.changeEvents.length, 4);
                var last = f.changeEvents[f.changeEvents.length - 1];
                t.eq('mouse transaction source is B2', last.sourceIndex, 2);

                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 3: no-solution rollback -------------- */

        function scenarioRollback()
        {
            var t = makeReporter('3. 无解整组拒绝与发起输入框回退');
            var f;
            try {
                f = buildFixture('rollback');
                var initial = INITIAL_ISO.slice();
                var beforeDays = f.group.getDays().slice();
                var onSelectCount = 0;
                f.pickers.forEach(function (p) {
                    var original = p._o.onSelect;
                    p._o.onSelect = function (date) { onSelectCount++; return original.call(this, date); };
                });

                // Type an impossible date into B1's input and fire change,
                // exactly like a user typing and blurring/committing.
                f.inputs[1].value = '2024-06-20';
                dispatchEvent(f.inputs[1], 'change', 'Event', { bubbles: true });

                t.eq('reject event emitted', f.rejectEvents.length, 1);
                t.eq('reject reason is infeasible', f.rejectEvents[0] && f.rejectEvents[0].reason,
                    'infeasible-constraints');
                t.eq('reject payload keeps complete previous state',
                    f.rejectEvents[0] && f.rejectEvents[0].days.map(isoDay), initial);

                assertFullState(t, f, initial, 'rollback');
                t.eq('initiating input restored to committed value', f.inputs[1].value, '2024-02-15');
                t.eq('no group change event on rejection', f.changeEvents.length, 0);
                t.eq('no onSelect fired on rejection', onSelectCount, 0);
                t.eq('group days untouched', f.group.getDays(), beforeDays);

                // The same impossible request through the public setDate entry
                // returns failure and still changes nothing.
                var ret = f.pickers[1].setDate(new Date(2024, 5, 20));
                t.ok('public setDate reports rejection', ret && ret.ok === false, brief(ret));
                assertFullState(t, f, initial, 'rollback-public');
                t.eq('still no change events', f.changeEvents.length, 0);
                t.eq('two reject events total', f.rejectEvents.length, 2);

                // A feasible request afterwards still works (group not stuck).
                f.pickers[1].setDate(new Date(2024, 1, 1)); // 2024-02-01
                assertFullState(t, f, ['2024-01-22', '2024-02-01', '2024-02-15', '2024-06-30'], 'recovery');

                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 4: listener re-entrancy -------------- */

        function scenarioReentrancy()
        {
            var t = makeReporter('4. 监听器重入作为下一笔完整事务');
            var f;
            try {
                f = buildFixture('reentry');
                var group = f.group;
                var trace = [];
                var armed = true;

                // Wrap B1's onSelect: the outer ordered emission reaches B1
                // before B2/B3; mutate B2 there. The group must queue this as
                // the next transaction and not apply it mid-outer-dispatch.
                var b1 = f.pickers[1];
                var prevOnSelect = b1._o.onSelect;
                b1._o.onSelect = function (date) {
                    prevOnSelect.call(this, date);
                    trace.push({ kind: 'outer-onSelect-B1', date: isoDate(date),
                        state: group.getDays().map(isoDay).join('|') });
                    if (armed) {
                        armed = false;
                        var queued = f.pickers[2].setDate(new Date(2024, 2, 10)); // B2 -> Mar 10
                        trace.push({ kind: 'reentrant-call', queued: queued && queued.queued === true,
                            stateAfterCall: group.getDays().map(isoDay).join('|') });
                    }
                };

                var groupListener = function (ev) {
                    trace.push({ kind: 'group-change', seq: ev.seq, reason: ev.reason,
                        state: ev.days.map(isoDay).join('|') });
                };
                group.on('change', groupListener);

                f.pickers[1].setDate(new Date(2024, 1, 20)); // outer B1 -> Feb 20

                t.eq('two complete group transactions', f.changeEvents.length, 2);
                t.eq('outer event state', f.changeEvents[0].days.map(isoDay),
                    ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
                t.eq('inner event state', f.changeEvents[1].days.map(isoDay),
                    ['2024-02-15', '2024-02-25', '2024-03-10', '2024-06-30']);
                assertFullState(t, f, ['2024-02-15', '2024-02-25', '2024-03-10', '2024-06-30'], 'reentry-final');

                // The reentrant call was queued (not executed inline).
                var callTrace = trace.filter(function (x) { return x.kind === 'reentrant-call'; })[0];
                t.ok('reentrant submission was queued behind outer transaction',
                    callTrace && callTrace.queued === true);
                t.eq('state immediately after reentrant call stays outer',
                    callTrace && callTrace.stateAfterCall,
                    '2024-02-10|2024-02-20|2024-03-05|2024-06-30');

                // B2's OUTER onSelect (emitted after B1's trigger) must still
                // observe the outer plan — the inner txn did not overwrite it.
                var outerB2Log = f.logs[2].filter(function (r) { return r.date === '2024-03-05'; })[0];
                t.ok('outer B2 onSelect recorded', !!outerB2Log);
                t.eq('outer B2 onSelect saw outer full state',
                    outerB2Log && outerB2Log.isoState,
                    '2024-02-10|2024-02-20|2024-03-05|2024-06-30');

                // The inner transaction's onSelects ran after the outer ones.
                var innerB0 = f.logs[0].filter(function (r) { return r.date === '2024-02-15'; })[0];
                t.ok('inner B0 onSelect recorded', !!innerB0);
                t.eq('inner B0 onSelect saw inner full state',
                    innerB0 && innerB0.isoState,
                    '2024-02-15|2024-02-25|2024-03-10|2024-06-30');

                // Ordering trace: outer group event before outer onSelects,
                // outer B2 before inner group event.
                var order = trace.map(function (x) { return x.kind + (x.seq ? '#' + x.seq : ''); });
                t.ok('outer group event precedes B1 onSelect trace',
                    order.indexOf('group-change#1') >= 0 &&
                    order.indexOf('group-change#1') < order.indexOf('outer-onSelect-B1'));
                var innerGroupIdx = order.indexOf('group-change#2');
                t.ok('inner group event emitted (seq 2)', innerGroupIdx >= 0);
                t.ok('outer B2 callback happened before inner commit',
                    outerB2Log && innerB0 && f.logs[2].indexOf(outerB2Log) < f.logs[2].indexOf(
                        f.logs[2].filter(function (r) { return r.date === '2024-03-10'; })[0]));

                group.off('change', groupListener);
                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 5: undo ------------------------------- */

        function scenarioUndo()
        {
            var t = makeReporter('5. 整组撤销最近一次成功变更');
            var f;
            try {
                f = buildFixture('undo');
                var undoEvents = [];
                f.group.on('change', function (ev) {
                    if (ev.reason === 'undo') { undoEvents.push(ev); }
                });

                f.pickers[1].setDate(new Date(2024, 1, 20)); // S1
                assertFullState(t, f, ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30'], 'edit1');
                f.pickers[1].setDate(new Date(2024, 2, 1));  // S2
                assertFullState(t, f, ['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30'], 'edit2');
                t.eq('undo depth is 2', f.group.undoCount(), 2);

                var u1 = f.group.undo();
                t.ok('first undo returns ok', u1 && u1.ok === true, brief(u1));
                assertFullState(t, f, ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30'], 'undo1');
                t.eq('one undo group event', undoEvents.length, 1);
                t.eq('undo event changed indexes', undoEvents[0].changedIndexes, [0, 1, 2]);
                t.eq('undo event carries restored state', undoEvents[0].days.map(isoDay),
                    ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
                // Undo re-emits onSelect in order for changed instances.
                var undoSelectDates = f.logs.map(function (list, i) {
                    var last = list[list.length - 1];
                    return last ? i + ':' + last.date : null;
                }).filter(Boolean);
                t.eq('undo onSelect reached changed instances in order', undoSelectDates,
                    ['0:2024-02-10', '1:2024-02-20', '2:2024-03-05']);

                f.group.undo();
                assertFullState(t, f, INITIAL_ISO.slice(), 'undo2');
                t.eq('undo depth exhausted', f.group.canUndo(), false);
                var u3 = f.group.undo();
                t.ok('third undo reports nothing-to-undo', u3 && u3.ok === false &&
                    u3.reason === 'nothing-to-undo', brief(u3));
                assertFullState(t, f, INITIAL_ISO.slice(), 'undo-stable');

                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 6: membership / fixed updates ---------- */

        function scenarioLifecycle()
        {
            var t = makeReporter('6. 加入/移除实例、更新固定点与旧回调隔离');
            var f;
            try {
                f = buildFixture('lifecycle');

                // Remove the fixed endpoint (index 3).
                var removed = f.pickers[3];
                var standaloneSelects = 0;
                removed._o.onSelect = function () { standaloneSelects++; };
                var removal = f.group.removeInstance(removed);
                t.ok('remove returns ok', removal && removal.ok === true, brief(removal));
                t.ok('removed picker detaches group reference', removed._dateGroup === null);
                t.eq('group now has 3 members', f.group.members().length, 3);
                t.eq('group state length 3', f.group.getDates().length, 3);
                t.ok('group no longer owns removed picker', f.group.ownsInstance(removed) === false);

                // Old callback path: the removed calendar's public setDate is
                // plain Pikaday now (its own onSelect fires, group untouched).
                removed.setDate(new Date(2024, 5, 1));
                t.eq('removed picker still updates standalone', isoDate(removed.getDate()), '2024-06-01');
                t.eq('removed picker onSelect fired once', standaloneSelects, 1);
                t.eq('group still tracks 3 boundaries', f.group.getDays().length, 3);
                t.eq('no group change event from standalone edit', f.changeEvents.length, 0);
                t.ok('removed calendar render has no group-disabled cells in June',
                    !cellDisabled(removed, 2024, 5, 15));

                // A stale group entry for the detached picker falls back to raw.
                var stale = f.group.submitFromPikaday(removed, new Date(2024, 5, 2), false);
                t.ok('stale submission falls back standalone', stale && stale.ok === true &&
                    stale.fallback === 'standalone', brief(stale));
                t.eq('removed picker took fallback date', isoDate(removed.getDate()), '2024-06-02');

                // Re-add and re-pin the endpoint; reconcile restores the plan.
                var addRes = f.group.addInstance(removed, 3);
                t.ok('re-add returns ok', addRes && addRes.ok === true, brief(addRes));
                t.ok('re-added picker reattached', removed._dateGroup === f.group);
                t.eq('group has 4 members again', f.group.members().length, 4);
                var fixedRes = f.group.setFixed(3, new Date(2024, 5, 30));
                t.ok('setFixed returns committed', fixedRes && fixedRes.ok === true, brief(fixedRes));
                assertFullState(t, f, INITIAL_ISO.slice(), 'lifecycle-restored');
                t.eq('fixed point updated in state', isoDay(f.group.getState().fixed[3]), '2024-06-30');

                f.destroy();
                t.finish();
            } catch (err) {
                if (f) { f.destroy(); }
                t.finish(err);
            }
        }

        /* ---------------- scenario 7: pure optimizer tie-break --------- */

        function scenarioSolverChecks()
        {
            var t = makeReporter('7. 求解器最小移动与字典序并列（纯函数）');
            try {
                t.eq('civil ordinal epoch', DateGroup.civilDay(1970, 1, 1), 0);
                var tie = DateGroup.solvePlan({
                    n: 3,
                    minDays: [null, null, null],
                    maxDays: [null, null, null],
                    fixed: [null, null, null],
                    segments: [{ min: 10 }, { min: 10 }],
                    current: [0, 100, 11],
                    anchor: { index: 0, day: 0 }
                });
                t.ok('tie case feasible', tie.ok === true, tie.reason);
                t.eq('tie-break picks lexicographic earliest', tie.days, [0, 10, 20]);

                var lockConflict = DateGroup.solvePlan({
                    n: 2,
                    minDays: [DateGroup.civilDay(2024, 1, 1), DateGroup.civilDay(2024, 1, 1)],
                    maxDays: [DateGroup.civilDay(2024, 12, 31), DateGroup.civilDay(2024, 12, 31)],
                    fixed: [DateGroup.civilDay(2024, 6, 1), DateGroup.civilDay(2024, 6, 1)],
                    segments: [{ lock: 10 }],
                    current: [0, 10],
                    anchor: null
                });
                t.ok('contradictory fixed+lock rejected', lockConflict.ok === false, lockConflict.reason);
                t.finish();
            } catch (err) {
                t.finish(err);
            }
        }

        var scenarios = [
            scenarioSolverChecks,
            scenarioForward,
            scenarioLeapKeyboard,
            scenarioRollback,
            scenarioReentrancy,
            scenarioUndo,
            scenarioLifecycle
        ];

        scenarios.forEach(function (run) {
            run();
        });

        var totalChecks = 0;
        var failedChecks = 0;
        allResults.forEach(function (r) {
            totalChecks += r.checks.length;
            failedChecks += r.checks.filter(function (c) { return !c.ok; }).length;
        });

        return {
            results: allResults,
            scenarioCount: allResults.length,
            checkCount: totalChecks,
            failedChecks: failedChecks,
            allPassed: allResults.every(function (r) { return r.ok; }) && failedChecks === 0
        };
    }

    return { runScenarios: runScenarios };
}));
