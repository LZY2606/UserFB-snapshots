/*
 * Tests for the independent PikadayDateGroup coordination module.
 * Pure solver/coordinator tests use duck-typed Pikaday fakes, so they run
 * under plain Node + mocha; real-DOM/Pikaday integration lives in
 * tests/date-group-scenarios.js + scripts/verify-date-group.cjs and the
 * examples/date-group.html page self-test.
 */
'use strict';

var DateGroup = require('../pikaday-group.js');
var expect = require('expect.js');

var cd = DateGroup.civilDay;
var cfd = DateGroup.civilFromDays;
// Test helper: format either a Date or a civil-day ordinal as ISO.
var iso = function (value) {
    return typeof value === 'number' ? DateGroup.formatISO(cfd(value)) : DateGroup.formatISO(value);
};

describe('PikadayDateGroup civil calendar math', function ()
{
    it('uses integer civil ordinals anchored at 1970-01-01', function ()
    {
        expect(cd(1970, 1, 1)).to.be(0);
        expect(cd(2024, 1, 1)).to.be(19723);
        expect(cd(2024, 6, 30)).to.be(19904);
    });

    it('counts month-end and leap day with civil days (not ms/24h)', function ()
    {
        // 2024 is a leap year: Feb 28 -> Feb 29 -> Mar 1.
        expect(cd(2024, 2, 29) - cd(2024, 2, 28)).to.be(1);
        expect(cd(2024, 3, 1) - cd(2024, 2, 28)).to.be(2);
        expect(cd(2024, 3, 1) - cd(2024, 2, 29)).to.be(1);
        // Century rule: 2000 leap, 1900 not.
        expect(cd(2000, 3, 1) - cd(2000, 2, 28)).to.be(2);
        expect(cd(1900, 3, 1) - cd(1900, 2, 28)).to.be(1);
    });

    it('round-trips every day of a leap year', function ()
    {
        for (var m = 1; m <= 12; m++) {
            var dim = [31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][m - 1];
            for (var d = 1; d <= dim; d++) {
                var z = cd(2024, m, d);
                var back = cfd(z);
                expect(back.getFullYear()).to.be(2024);
                expect(back.getMonth() + 1).to.be(m);
                expect(back.getDate()).to.be(d);
            }
        }
    });

    it('addCivilDays is calendar based across DST-style boundaries', function ()
    {
        var leap = new Date(2024, 1, 28);
        expect(iso(DateGroup.addCivilDays(leap, 1))).to.be('2024-02-29');
        expect(iso(DateGroup.addCivilDays(leap, 2))).to.be('2024-03-01');
        expect(iso(DateGroup.addCivilDays(new Date(2024, 2, 31), 0))).to.be('2024-03-31');
    });

    it('parses strict ISO dates and rejects rollover', function ()
    {
        expect(iso(DateGroup.parseISO('2024-02-29'))).to.be('2024-02-29');
        expect(DateGroup.parseISO('2024-02-31')).to.be(null);
        expect(iso(DateGroup.parseISO('2024-3-1'))).to.be('2024-03-01');
    });
});

describe('PikadayDateGroup solver', function ()
{
    function demoSpec(over)
    {
        var spec = {
            n: 4,
            minDays: [cd(2024, 1, 1), cd(2024, 1, 1), cd(2024, 1, 1), cd(2024, 1, 1)],
            maxDays: [cd(2024, 12, 31), cd(2024, 12, 31), cd(2024, 12, 31), cd(2024, 12, 31)],
            fixed: [null, null, null, cd(2024, 6, 30)],
            segments: [
                { min: 0, lock: 10 },
                { min: 0, lock: 14 },
                { min: 7, lock: null }
            ],
            current: [cd(2024, 2, 5), cd(2024, 2, 15), cd(2024, 2, 29), cd(2024, 6, 30)],
            anchor: null
        };
        if (over) {
            for (var k in over) {
                spec[k] = over[k];
            }
        }
        return spec;
    }

    it('moves a locked block together around a middle boundary request', function ()
    {
        var r = DateGroup.solvePlan(demoSpec({ anchor: { index: 1, day: cd(2024, 3, 1) } }));
        expect(r.ok).to.be(true);
        expect(r.days.map(iso)).to.eql(['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        // Lock lengths stay exact in civil days.
        expect(r.days[1] - r.days[0]).to.be(10);
        expect(r.days[2] - r.days[1]).to.be(14);
        expect(r.days[3] - r.days[2]).to.be(107); // Jun 30 minus Mar 15
        expect(r.cost).to.be(45);
    });

    it('moves the middle boundary backwards across the leap month', function ()
    {
        var r = DateGroup.solvePlan(demoSpec({ anchor: { index: 1, day: cd(2024, 2, 1) } }));
        expect(r.ok).to.be(true);
        expect(r.days.map(iso)).to.eql(['2024-01-22', '2024-02-01', '2024-02-15', '2024-06-30']);
        expect(r.days[2] - r.days[1]).to.be(14);
    });

    it('rejects a request that the fixed endpoint and minimum gap block', function ()
    {
        var r = DateGroup.solvePlan(demoSpec({ anchor: { index: 1, day: cd(2024, 6, 20) } }));
        expect(r.ok).to.be(false);
        expect(r.reason).to.be('infeasible-constraints');
    });

    it('finds the lexicographically earliest plan among equal-cost solutions', function ()
    {
        // Chain with two 10-day minimum gaps; anchor x0=0; currents make a
        // whole interval of optimal assignments (total 99). The tie-break
        // must pick the tight, lexicographically earliest vector.
        var r = DateGroup.solvePlan({
            n: 3,
            minDays: [null, null, null],
            maxDays: [null, null, null],
            fixed: [null, null, null],
            segments: [{ min: 10 }, { min: 10 }],
            current: [0, 100, 11],
            anchor: { index: 0, day: 0 }
        });
        expect(r.ok).to.be(true);
        expect(r.days).to.eql([0, 10, 20]);
    });

    it('reconciles a new earlier fixed endpoint with minimal block movement', function ()
    {
        var r = DateGroup.solvePlan(demoSpec({
            fixed: [null, null, null, cd(2024, 3, 1)],
            anchor: null
        }));
        expect(r.ok).to.be(true);
        expect(r.days.map(iso)).to.eql(['2024-01-30', '2024-02-09', '2024-02-23', '2024-03-01']);
        expect(r.days[3] - r.days[2]).to.be(7);
    });

    /* ---------------- randomized brute-force cross check ---------------- */

    function lcg(seed)
    {
        var s = seed;
        return function () {
            s = (s * 1664525 + 1013904223) % 4294967296;
            return s / 4294967296;
        };
    }

    function lexEarlier(a, b)
    {
        for (var li = 0; li < a.length; li++) {
            if (a[li] !== b[li]) {
                return a[li] < b[li];
            }
        }
        return false;
    }

    function bruteSolve(spec, boxLo, boxHi)
    {
        var n = spec.n;
        var ranges = [];
        for (var i = 0; i < n; i++) {
            var lo = boxLo;
            var hi = boxHi;
            if (spec.minDays[i] !== null && spec.minDays[i] !== undefined) {
                lo = Math.max(lo, spec.minDays[i]);
            }
            if (spec.maxDays[i] !== null && spec.maxDays[i] !== undefined) {
                hi = Math.min(hi, spec.maxDays[i]);
            }
            if (spec.fixed[i] !== null && spec.fixed[i] !== undefined) {
                lo = hi = spec.fixed[i];
            }
            if (spec.anchor && spec.anchor.index === i) {
                lo = hi = spec.anchor.day;
            }
            ranges.push([]);
            for (var v = lo; v <= hi; v++) {
                ranges[i].push(v);
            }
        }

        var best = null;
        var bestCost = null;
        var combo = new Array(n);
        function walk(idx) {
            if (idx === n) {
                var candidate = combo.slice();
                var check = DateGroup.verifyPlan(spec, candidate);
                if (!check.ok) {
                    return;
                }
                var cost = 0;
                for (var i = 0; i < n; i++) {
                    cost += Math.abs(candidate[i] - spec.current[i]);
                }
                if (best === null || cost < bestCost ||
                    (cost === bestCost && lexEarlier(candidate, best))) {
                    best = candidate;
                    bestCost = cost;
                }
                return;
            }
            for (var k = 0; k < ranges[idx].length; k++) {
                combo[idx] = ranges[idx][k];
                walk(idx + 1);
            }
        }
        walk(0);
        return best ? { ok: true, days: best, cost: bestCost } : { ok: false };
    }

    it('matches exhaustive enumeration for thousands of random small groups', function ()
    {
        var rand = lcg(20240229);
        var cases = 0;
        for (var trial = 0; trial < 4000; trial++) {
            var n = 2 + Math.floor(rand() * 3); // 2..4
            var boxLo = -6;
            var boxHi = 14;
            var minDays = [];
            var maxDays = [];
            var fixed = [];
            var current = [];
            var segments = [];
            for (var i = 0; i < n; i++) {
                // Keep generated bounds inside the brute-force enumeration box
                // so both solvers reason over exactly the same domain.
                minDays.push(boxLo + Math.floor(rand() * 4));
                maxDays.push(boxHi - Math.floor(rand() * 4));
                if (rand() < 0.25) {
                    fixed.push(boxLo + Math.floor(rand() * (boxHi - boxLo + 1)));
                } else {
                    fixed.push(null);
                }
                current.push(boxLo + Math.floor(rand() * (boxHi - boxLo + 1)));
            }
            for (var s = 0; s < n - 1; s++) {
                var seg = { min: Math.floor(rand() * 4), lock: null };
                if (rand() < 0.4) {
                    seg.lock = seg.min + Math.floor(rand() * 5);
                }
                segments.push(seg);
            }
            var anchor = null;
            if (rand() < 0.7) {
                anchor = {
                    index: Math.floor(rand() * n),
                    day: boxLo + Math.floor(rand() * (boxHi - boxLo + 1))
                };
            }
            var spec = {
                n: n, minDays: minDays, maxDays: maxDays, fixed: fixed,
                segments: segments, current: current, anchor: anchor
            };
            var expected = bruteSolve(spec, boxLo, boxHi);
            var actual = DateGroup.solvePlan(spec);
            cases++;
            if (expected.ok) {
                expect(actual.ok).to.be(true, 'trial ' + trial + ' should be feasible: ' + JSON.stringify(spec));
                expect(actual.days).to.eql(expected.days,
                    'trial ' + trial + ' plan mismatch\n' + JSON.stringify(spec) +
                    '\nexpected ' + expected.days + '\nactual   ' + actual.days);
                expect(actual.cost).to.be(expected.cost);
            } else {
                expect(actual.ok).to.be(false, 'trial ' + trial + ' should be infeasible');
            }
        }
        expect(cases).to.be(4000);
    });
});

/* ---------------- coordinator with duck-typed Pikaday fakes ---------------- */

function makeFakePicker(day, onSelect)
{
    var picker = {
        _o: { onSelect: onSelect || null, minDate: null, maxDate: null },
        _d: cfd(day),
        field: { value: iso(cfd(day)) },
        drawCount: 0,
        rawCount: 0,
        visible: true,
        getDate: function () { return new Date(this._d.getTime()); },
        isVisible: function () { return this.visible; },
        draw: function () { this.drawCount++; },
        _setDateRaw: function (date, preventOnSelect) {
            this.rawCount++;
            if (!date) {
                this._d = null;
                this.field.value = '';
                return;
            }
            this._d = new Date(date.getFullYear(), date.getMonth(), date.getDate());
            this.field.value = iso(this._d);
            if (!preventOnSelect && typeof this._o.onSelect === 'function') {
                this._o.onSelect.call(this, this.getDate());
            }
        }
    };
    // Mirror the hook installed by patched Pikaday#setDate.
    picker.setDate = function (date, preventOnSelect) {
        if (this._dateGroup && this._dateGroup.ownsInstance(this)) {
            return this._dateGroup.submitFromPikaday(this, date, preventOnSelect);
        }
        return this._setDateRaw(date, preventOnSelect);
    };
    return picker;
}

function demoGroup(handlers)
{
    var days = [cd(2024, 2, 5), cd(2024, 2, 15), cd(2024, 2, 29), cd(2024, 6, 30)];
    var pickers = days.map(function (d, i) {
        return makeFakePicker(d, handlers && handlers.onSelects && handlers.onSelects[i]);
    });
    var events = [];
    var rejects = [];
    var group = new DateGroup({
        name: 'test-group',
        instances: pickers,
        minDate: new Date(2024, 0, 1),
        maxDate: new Date(2024, 11, 31),
        fixedDates: [null, null, null, new Date(2024, 5, 30)],
        segments: [{ lock: 10 }, { lock: 14 }, { min: 7 }],
        onChange: function (payload) { events.push(payload); },
        onReject: function (payload) { rejects.push(payload); }
    });
    return { group: group, pickers: pickers, events: events, rejects: rejects };
}

describe('PikadayDateGroup coordinator protocol', function ()
{
    it('applies a successful transaction atomically and emits one complete event', function ()
    {
        var env = demoGroup();
        var group = env.group;
        var selectCalls = [];
        env.pickers.forEach(function (p, i) {
            p._o.onSelect = function (date) {
                selectCalls.push({ index: i, date: iso(date), snapshot: group.getDays().slice() });
            };
        });

        var result = env.pickers[1].setDate(new Date(2024, 2, 1)); // B1 -> Mar 1

        expect(result.ok).to.be(true);
        expect(group.getDays().map(iso)).to.eql(['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        expect(env.pickers.map(function (p) { return p.field.value; })).to.eql(
            ['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);

        expect(env.events).to.have.length(1);
        var ev = env.events[0];
        expect(ev.type).to.be('change');
        expect(ev.seq).to.be(1);
        expect(ev.reason).to.be('select');
        expect(ev.sourceIndex).to.be(1);
        expect(ev.days.map(iso)).to.eql(['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        expect(ev.values.map(iso)).to.eql(['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        expect(ev.changedIndexes).to.eql([0, 1, 2]);
        expect(ev.changed).to.eql([true, true, true, false]);
        expect(ev.moves).to.eql([15, 15, 15, 0]);
        expect(ev.totalMoved).to.be(45);
        expect(ev.otherMoved).to.be(30); // excludes the initiating boundary

        // onSelect fires only for changed instances, in order, with the full
        // group state already visible in every snapshot.
        expect(selectCalls.map(function (c) { return c.index; })).to.eql([0, 1, 2]);
        expect(selectCalls.map(function (c) { return c.date; })).to.eql(
            ['2024-02-20', '2024-03-01', '2024-03-15']);
        selectCalls.forEach(function (c) {
            expect(c.snapshot.map(iso)).to.eql(
                ['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        });
        // The fixed endpoint's onSelect must not fire (it did not change).
    });

    it('rejects an infeasible request and restores the initiating field', function ()
    {
        var env = demoGroup();
        var before = env.group.getDays().slice();
        var selectCalls = 0;
        env.pickers[1]._o.onSelect = function () { selectCalls++; };

        // Simulate typed input reaching the public setDate entry.
        env.pickers[1].field.value = '2024-06-20';
        var result = env.pickers[1].setDate('2024-06-20');

        expect(result.ok).to.be(false);
        expect(result.reason).to.be('infeasible-constraints');
        expect(env.group.getDays()).to.eql(before);
        expect(env.pickers.map(function (p) { return p.field.value; })).to.eql(
            ['2024-02-05', '2024-02-15', '2024-02-29', '2024-06-30']);
        expect(env.events).to.have.length(0);
        expect(env.rejects).to.have.length(1);
        expect(env.rejects[0].reason).to.be('infeasible-constraints');
        expect(env.rejects[0].days).to.eql(before);
        expect(selectCalls).to.be(0);
        // No raw writes happened at all: rawCount stays 0 for every member
        // (the restore path writes the source once with the same value).
        expect(env.pickers[0].rawCount).to.be(0);
        expect(env.pickers[2].rawCount).to.be(0);
        expect(env.pickers[3].rawCount).to.be(0);
        expect(env.pickers[1].rawCount).to.be(1); // restore rewrite
    });

    it('serializes listener re-entry as the next complete transaction', function ()
    {
        var env = demoGroup();
        var group = env.group;
        var log = [];
        var armed = true;

        env.pickers.forEach(function (p, i) {
            p._o.onSelect = function (date) {
                log.push({ phase: 'onSelect', index: i, date: iso(date),
                    state: group.getDays().map(iso).join(',') });
                // Re-entrant modification from inside the outer ordered
                // onSelect emission (B1 fires before B2/B3).
                if (armed && i === 1) {
                    armed = false;
                    env.pickers[2].setDate(new Date(2024, 2, 10)); // B2 -> Mar 10
                    log.push({ phase: 'reentrant-call-returned',
                        state: group.getDays().map(iso).join(',') });
                }
            };
        });
        group.on('change', function (ev) {
            log.push({ phase: 'group-change', seq: ev.seq,
                state: ev.days.map(iso).join(',') });
        });

        env.pickers[1].setDate(new Date(2024, 1, 20)); // outer B1 -> Feb 20

        // Two complete transactions.
        expect(env.events).to.have.length(2);
        expect(env.events[0].seq).to.be(1);
        expect(env.events[0].days.map(iso)).to.eql(
            ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
        expect(env.events[1].seq).to.be(2);
        expect(env.events[1].days.map(iso)).to.eql(
            ['2024-02-15', '2024-02-25', '2024-03-10', '2024-06-30']);
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-15', '2024-02-25', '2024-03-10', '2024-06-30']);

        // Outer onSelect snapshots (including B2's outer callback emitted
        // after the reentrant call) must still show the outer plan.
        var outerB2 = log.filter(function (l) {
            return l.phase === 'onSelect' && l.index === 2 && l.date === '2024-03-05';
        })[0];
        expect(outerB2).to.not.be(undefined);
        expect(outerB2.state).to.be('2024-02-10,2024-02-20,2024-03-05,2024-06-30');

        // The queued inner transaction runs only after all outer callbacks.
        var innerB0 = log.filter(function (l) {
            return l.phase === 'onSelect' && l.index === 0 && l.date === '2024-02-15';
        })[0];
        expect(innerB0).to.not.be(undefined);
        expect(innerB0.state).to.be('2024-02-15,2024-02-25,2024-03-10,2024-06-30');

        // Ordering of the whole log: outer group event, outer onSelects
        // 0,1,(reentrant queued),2, then inner group event + inner onSelects.
        var phases = log.map(function (l) { return l.phase + (l.index !== undefined ? ':' + l.index : '') +
            (l.seq !== undefined ? '#' + l.seq : ''); });
        expect(phases.indexOf('group-change#1')).to.be.lessThan(phases.indexOf('onSelect:0'));
        expect(phases.indexOf('onSelect:1')).to.be.lessThan(phases.indexOf('onSelect:2'));
        expect(phases.indexOf('onSelect:2')).to.be.lessThan(phases.indexOf('group-change#2'));
    });

    it('undoes the most recent successful transaction step by step', function ()
    {
        var env = demoGroup();
        var group = env.group;
        var undoEvents = [];
        group.on('change', function (ev) {
            if (ev.reason === 'undo') {
                undoEvents.push(ev);
            }
        });

        env.pickers[1].setDate(new Date(2024, 1, 20)); // S1
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
        env.pickers[1].setDate(new Date(2024, 2, 1));  // S2
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-20', '2024-03-01', '2024-03-15', '2024-06-30']);
        expect(group.canUndo()).to.be(true);
        expect(group.undoCount()).to.be(2);

        var u1 = group.undo();
        expect(u1.ok).to.be(true);
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-10', '2024-02-20', '2024-03-05', '2024-06-30']);
        expect(undoEvents).to.have.length(1);
        expect(undoEvents[0].reason).to.be('undo');
        expect(undoEvents[0].changedIndexes).to.eql([0, 1, 2]);

        group.undo();
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-05', '2024-02-15', '2024-02-29', '2024-06-30']);
        expect(group.canUndo()).to.be(false);

        var u3 = group.undo();
        expect(u3.ok).to.be(false);
        expect(u3.reason).to.be('nothing-to-undo');
        expect(group.getDays().map(iso)).to.eql(
            ['2024-02-05', '2024-02-15', '2024-02-29', '2024-06-30']);
    });

    it('removes an instance and guarantees its old callback cannot write via group', function ()
    {
        var env = demoGroup();
        var group = env.group;
        var removed = env.pickers[3];
        var standaloneSelects = 0;
        removed._o.onSelect = function () { standaloneSelects++; };

        var removal = group.removeInstance(removed);
        expect(removal.ok).to.be(true);
        expect(removed._dateGroup).to.be(null);
        expect(group.members()).to.have.length(3);
        expect(group.getDates()).to.have.length(3);
        expect(group.ownsInstance(removed)).to.be(false);

        // The removed calendar keeps working standalone through its own
        // public setDate hook (raw Pikaday behaviour + its own onSelect).
        removed.setDate(new Date(2024, 5, 1));
        expect(iso(removed.getDate())).to.be('2024-06-01');
        expect(standaloneSelects).to.be(1);
        expect(group.getDays()).to.have.length(3);
        expect(env.events).to.have.length(0); // standalone change is not a group txn

        // A stale group submission for the removed picker falls back safely.
        var stale = group.submitFromPikaday(removed, new Date(2024, 5, 2), false);
        expect(stale.ok).to.be(true);
        expect(stale.fallback).to.be('standalone');
        expect(iso(removed.getDate())).to.be('2024-06-02');
    });

    it('updates a fixed point and reconciles the group', function ()
    {
        var env = demoGroup();
        var result = env.group.setFixed(3, new Date(2024, 2, 1)); // fixed endpoint -> Mar 1
        expect(result.ok).to.be(true);
        expect(env.group.getDays().map(iso)).to.eql(
            ['2024-01-30', '2024-02-09', '2024-02-23', '2024-03-01']);
        expect(env.events.length).to.be(1);
        expect(env.events[0].reason).to.be('config');

        // An infeasible fixed update is rejected and the old fixed point kept.
        var bad = env.group.setFixed(3, new Date(2024, 0, 1));
        expect(bad.ok).to.be(false);
        expect(env.group.getState().fixed[3]).to.be(cd(2024, 3, 1));
        expect(env.rejects.length).to.be(1);
    });

    it('adds an instance and routes it through the group', function ()
    {
        var env = demoGroup();
        var extra = makeFakePicker(cd(2024, 7, 1));
        var res = env.group.addInstance(extra);
        expect(res.ok).to.be(true);
        expect(extra._dateGroup).to.be(env.group);
        expect(env.group.members()).to.have.length(5);
        expect(env.group.getDays()).to.have.length(5);
        // New trailing boundary has an unrestricted segment to the old end;
        // submitting the old fixed endpoint still works.
        var r = env.pickers[3].setDate(new Date(2024, 5, 30)); // unchanged fixed value
        expect(r.ok).to.be(true);
    });
});
