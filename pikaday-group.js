/*!
 * Pikaday Date Group coordination module
 *
 * Coordinates several Pikaday instances as ordered stage boundaries:
 *  - adjacent boundaries have minimum civil-day gaps and/or locked lengths,
 *  - individual boundaries may be pinned to fixed civil dates,
 *  - group-wide minDate/maxDate and per-instance bounds are honoured,
 *  - one submitted boundary value is a required constraint; the remaining
 *    boundaries move by the smallest total number of civil days,
 *  - ties are resolved lexicographically in boundary order (earlier wins),
 *  - an infeasible request rejects the whole transaction and restores the
 *    initiating field,
 *  - every successful transaction applies all calendars atomically, emits a
 *    single group change event and then the changed onSelect callbacks in
 *    instance order,
 *  - re-entrant submissions from listeners are serialized as the next complete
 *    transaction,
 *  - undo restores the state before the most recent successful transaction.
 *
 * Dates are handled as integer civil-day ordinals (Howard Hinnant's
 * daysFromCivil / civilFromDays algorithms). No millisecond division and no
 * date library is used, so DST transitions and month/leap-day boundaries are
 * exact.
 *
 * UMD: browser global `PikadayDateGroup`, CommonJS `require('./pikaday-group')`.
 * The module is duck-typed against Pikaday instances; pikaday.js routes its
 * public setDate and its render-day disabled predicate through this object.
 */

(function (root, factory)
{
    'use strict';

    if (typeof exports === 'object' && typeof module === 'object') {
        module.exports = factory();
    } else if (typeof define === 'function' && define.amd) {
        define(factory);
    } else {
        var DateGroupModule = factory();
        root.PikadayDateGroup = DateGroupModule;
        // Convenience alias when Pikaday itself is loaded as a global.
        if (root.Pikaday && typeof root.Pikaday === 'function') {
            root.Pikaday.DateGroup = DateGroupModule;
        }
    }
}(this, function ()
{
    'use strict';

    /* ------------------------------------------------------------------ */
    /* Civil calendar arithmetic (integer day ordinals, timezone free)   */
    /* ------------------------------------------------------------------ */

    var NEG_INF = -1000000000000;
    var POS_INF = 1000000000000;

    /** Floor division (the civil algorithms need true floor for negatives). */
    function floorDiv(a, b)
    {
        return Math.floor(a / b);
    }

    /** Truncate a numeric config value to an integer (towards zero). */
    function toInt(value, fallback)
    {
        var n = Number(value);
        if (!isFinite(n)) {
            return fallback || 0;
        }
        return n > 0 ? Math.floor(n) : Math.ceil(n);
    }

    function hasValue(value)
    {
        return value !== null && value !== undefined;
    }

    function isDate(value)
    {
        return Object.prototype.toString.call(value) === '[object Date]' && !isNaN(value.getTime());
    }

    /**
     * Civil-day ordinal for a proleptic Gregorian (year, month 1-12, day).
     * The ordinal 0 is 1970-01-01. Pure integer arithmetic.
     */
    function civilDay(year, month, day)
    {
        var y = year - (month <= 2 ? 1 : 0);
        var era = floorDiv(y >= 0 ? y : y - 399, 400);
        var yoe = y - era * 400;
        var doy = floorDiv(153 * (month + (month > 2 ? -3 : 9)) + 2, 5) + day - 1;
        var doe = yoe * 365 + floorDiv(yoe, 4) - floorDiv(yoe, 100) + doy;
        return era * 146097 + doe - 719468;
    }

    /** Inverse of civilDay: ordinal -> local midnight Date. */
    function civilFromDays(z)
    {
        var zz = z + 719468;
        var era = floorDiv(zz >= 0 ? zz : zz - 146096, 146097);
        var doe = zz - era * 146097;
        var yoe = floorDiv(doe - floorDiv(doe, 1460) + floorDiv(doe, 36524) - floorDiv(doe, 146096), 365);
        var y = yoe + era * 400;
        var doy = doe - (365 * yoe + floorDiv(yoe, 4) - floorDiv(yoe, 100));
        var mp = floorDiv(5 * doy + 2, 153);
        var d = doy - floorDiv(153 * mp + 2, 5) + 1;
        var m = mp + (mp < 10 ? 3 : -9);
        y += (m <= 2 ? 1 : 0);
        return new Date(y, m - 1, d, 0, 0, 0, 0);
    }

    /** Local Date (any time) -> civil ordinal of its local calendar day. */
    function dateToCivil(date)
    {
        if (typeof date === 'number') {
            return date; // already an ordinal
        }
        if (!isDate(date)) {
            return null;
        }
        return civilDay(date.getFullYear(), date.getMonth() + 1, date.getDate());
    }

    /** Add n civil days to a Date using calendar normalization (DST safe). */
    function addCivilDays(date, n)
    {
        if (!isDate(date)) {
            return null;
        }
        return new Date(date.getFullYear(), date.getMonth(), date.getDate() + toInt(n), 0, 0, 0, 0);
    }

    function formatISO(date)
    {
        if (!isDate(date)) {
            return '';
        }
        var m = date.getMonth() + 1;
        var d = date.getDate();
        return date.getFullYear() + '-' + (m < 10 ? '0' + m : m) + '-' + (d < 10 ? '0' + d : d);
    }

    function parseISO(value)
    {
        if (isDate(value)) {
            return new Date(value.getFullYear(), value.getMonth(), value.getDate());
        }
        if (typeof value !== 'string') {
            return null;
        }
        var match = /^\s*(\d{4})-(\d{1,2})-(\d{1,2})\s*$/.exec(value);
        if (!match) {
            var parsed = new Date(Date.parse(value));
            return isDate(parsed) ? new Date(parsed.getFullYear(), parsed.getMonth(), parsed.getDate()) : null;
        }
        var y = parseInt(match[1], 10);
        var m = parseInt(match[2], 10);
        var d = parseInt(match[3], 10);
        var result = new Date(y, m - 1, d);
        // reject overflow/rollover such as 2024-02-31
        if (result.getFullYear() !== y || result.getMonth() !== m - 1 || result.getDate() !== d) {
            return null;
        }
        return result;
    }

    /* ------------------------------------------------------------------ */
    /* Convex piecewise-linear integer functions                           */
    /*                                                                     */
    /* slopeAt(t) = F(t+1) - F(t) for integer t. Events {p, d} mean the   */
    /* slope increases by d for every interval starting at t >= p.        */
    /* ------------------------------------------------------------------ */

    function plAbs(center)
    {
        return { v0: Math.abs(center), base: -1, events: [{ p: center, d: 2 }] };
    }

    function plAdd(a, b)
    {
        var events = a.events.concat(b.events).sort(function (x, y) { return x.p - y.p; });
        var merged = [];
        for (var i = 0; i < events.length; i++) {
            var last = merged[merged.length - 1];
            if (last && last.p === events[i].p) {
                last.d += events[i].d;
            } else {
                merged.push({ p: events[i].p, d: events[i].d });
            }
        }
        return { v0: a.v0 + b.v0, base: a.base + b.base, events: merged };
    }

    function slopeAt(pl, t)
    {
        var slope = pl.base;
        for (var i = 0; i < pl.events.length; i++) {
            if (pl.events[i].p <= t) {
                slope += pl.events[i].d;
            } else {
                break;
            }
        }
        return slope;
    }

    /** Sum of slopeAt(t) for t in [from, to) where from < to. */
    function integrateSlopes(pl, from, to)
    {
        var total = pl.base * (to - from);
        for (var i = 0; i < pl.events.length; i++) {
            var e = pl.events[i];
            var count = to - Math.max(from, e.p);
            if (count > 0) {
                total += e.d * count;
            }
        }
        return total;
    }

    function evalPL(pl, x)
    {
        if (x === 0) {
            return pl.v0;
        }
        if (x > 0) {
            return pl.v0 + integrateSlopes(pl, 0, x);
        }
        return pl.v0 - integrateSlopes(pl, x, 0);
    }

    /**
     * First integer t with slopeAt(t) >= 0 (the left edge of the minimum
     * plateau), walking the slope events. Returns null when the function is
     * already non-decreasing on its far left tail.
     */
    function crossingPoint(pl)
    {
        var slope = pl.base;
        if (slope >= 0) {
            return null;
        }
        for (var i = 0; i < pl.events.length; i++) {
            slope += pl.events[i].d;
            if (slope >= 0) {
                return pl.events[i].p;
            }
        }
        return POS_INF; // still decreasing on the far right tail
    }

    /** Leftmost integer minimizer of pl over the inclusive domain [lo, hi]. */
    function leftmostMin(pl, lo, hi)
    {
        var c = crossingPoint(pl);
        var a = (c === null) ? lo : c;
        if (a < lo) {
            a = lo;
        }
        if (a > hi) {
            a = hi;
        }
        return a;
    }

    /* ------------------------------------------------------------------ */
    /* Group constraint solver                                             */
    /* ------------------------------------------------------------------ */

    /**
     * Normalize raw segment configuration into {min, lock} integer pairs.
     * A plain number is treated as the minimum gap.
     */
    function normalizeSegments(segments, n)
    {
        var result = [];
        var i, raw, seg;
        for (i = 0; i < n - 1; i++) {
            raw = segments ? segments[i] : null;
            if (raw === null || raw === undefined) {
                seg = { min: 0, lock: null };
            } else if (typeof raw === 'number') {
                seg = { min: toInt(raw), lock: null };
            } else {
                seg = {
                    min: hasValue(raw.min) ? toInt(raw.min) : 0,
                    lock: hasValue(raw.lock) ? toInt(raw.lock) : null
                };
            }
            if (seg.min < 0) {
                seg.min = 0;
            }
            if (seg.lock !== null) {
                if (seg.lock < 0) {
                    seg.lock = 0;
                }
                if (seg.lock < seg.min) {
                    throw new Error('PikadayDateGroup: locked length (' + seg.lock +
                        ') must be at least the minimum gap (' + seg.min + ') at segment ' + i);
                }
            }
            result.push(seg);
        }
        return result;
    }

    /**
     * Interval propagation over the lock-collapsed block chain. Returns the
     * tight block domains {lo:[], hi:[]} or null when the constraints are
     * contradictory. All coordinates are civil-day ordinals.
     */
    function propagateBlocks(blocks, links, lo, hi)
    {
        var m = blocks.length;
        var changed = true;
        var passes = 0;
        var maxPasses = m * 2 + 4;

        while (changed && passes < maxPasses) {
            changed = false;
            passes++;
            // forward: t[j+1] >= t[j] + C[j]
            for (var j = 0; j < m - 1; j++) {
                var nl = lo[j] + links[j].c;
                if (nl > lo[j + 1]) {
                    lo[j + 1] = nl;
                    changed = true;
                }
            }
            // backward: t[j] <= t[j+1] - C[j]
            for (j = m - 2; j >= 0; j--) {
                var uh = hi[j + 1] - links[j].c;
                if (uh < hi[j]) {
                    hi[j] = uh;
                    changed = true;
                }
            }
        }

        for (var k = 0; k < m; k++) {
            if (lo[k] > hi[k]) {
                return null;
            }
        }
        return { lo: lo, hi: hi };
    }

    /** Validate an assignment against every hard constraint. */
    function verifyPlan(spec, days)
    {
        var n = spec.n;
        var segments = normalizeSegments(spec.segments, n);
        var minDays = spec.minDays || [];
        var maxDays = spec.maxDays || [];
        var fixed = spec.fixed || [];
        var i;

        for (i = 0; i < n; i++) {
            if (hasValue(minDays[i]) && days[i] < minDays[i]) {
                return { ok: false, reason: 'min-date' };
            }
            if (hasValue(maxDays[i]) && days[i] > maxDays[i]) {
                return { ok: false, reason: 'max-date' };
            }
            if (hasValue(fixed[i]) && days[i] !== fixed[i]) {
                return { ok: false, reason: 'fixed' };
            }
        }
        for (i = 0; i < n - 1; i++) {
            var gap = days[i + 1] - days[i];
            if (gap < segments[i].min) {
                return { ok: false, reason: 'min-gap' };
            }
            if (segments[i].lock !== null && gap !== segments[i].lock) {
                return { ok: false, reason: 'locked-length' };
            }
        }
        if (spec.anchor && hasValue(spec.anchor.day)) {
            if (days[spec.anchor.index] !== spec.anchor.day) {
                return { ok: false, reason: 'anchor' };
            }
        }
        return { ok: true };
    }

    /**
     * Solve one group transaction.
     *
     * spec:
     *   n        number of boundaries
     *   minDays  [n] group/instance lower ordinals (null = unbounded)
     *   maxDays  [n] upper ordinals
     *   fixed    [n] fixed ordinals (null = free)
     *   segments [n-1] {min, lock}
     *   current  [n] committed ordinals (L1 cost centres)
     *   anchor   {index, day} | null  the requested required value
     *
     * Returns { ok:true, days:[n], cost } or { ok:false, reason }.
     */
    function solveGroupPlan(spec)
    {
        var n = spec.n;
        if (!n || n < 1) {
            return { ok: false, reason: 'empty-group' };
        }
        var segments = normalizeSegments(spec.segments, n);
        var minDays = spec.minDays || [];
        var maxDays = spec.maxDays || [];
        var fixed = spec.fixed || [];
        var current = spec.current || [];
        var anchor = spec.anchor || null;

        var i, j;

        // Collapse lock-connected segments into rigid blocks. Within a block
        // every boundary is t + offset, where t is the first boundary ordinal.
        var blocks = [];
        var blockOf = new Array(n);
        var off = new Array(n);
        for (i = 0; i < n; i++) {
            if (i === 0 || segments[i - 1].lock === null) {
                blocks.push({ start: i, end: i, members: [i] });
                blockOf[i] = blocks.length - 1;
                off[i] = 0;
            } else {
                var b = blocks[blocks.length - 1];
                var lock = segments[i - 1].lock;
                off[i] = off[i - 1] + lock;
                b.end = i;
                b.members.push(i);
                blockOf[i] = blocks.length - 1;
            }
        }

        var m = blocks.length;
        var lo = [];
        var hi = [];

        for (j = 0; j < m; j++) {
            var block = blocks[j];
            var l = NEG_INF;
            var h = POS_INF;
            for (var mi = 0; mi < block.members.length; mi++) {
                i = block.members[mi];
                var o = off[i];
                if (minDays[i] !== null && minDays[i] !== undefined) {
                    l = Math.max(l, minDays[i] - o);
                }
                if (maxDays[i] !== null && maxDays[i] !== undefined) {
                    h = Math.min(h, maxDays[i] - o);
                }
                if (fixed[i] !== null && fixed[i] !== undefined) {
                    var pin = fixed[i] - o;
                    // Intersect the block domain with the singleton pin.
                    if (pin > l) { l = pin; }
                    if (pin < h) { h = pin; }
                    if (l > h) {
                        return { ok: false, reason: 'fixed-point-conflict' };
                    }
                }
                if (anchor && anchor.index === i) {
                    var ap = anchor.day - o;
                    // The requested value is a required singleton constraint.
                    if (ap > l) { l = ap; }
                    if (ap < h) { h = ap; }
                    if (l > h) {
                        return { ok: false, reason: 'anchor-outside-domain' };
                    }
                }
            }
            lo.push(l);
            hi.push(h);
        }

        // Links between consecutive blocks: the connecting segment is a
        // minimum-gap constraint x[next.start] - x[block.end] >= min.
        var links = [];
        for (j = 0; j < m - 1; j++) {
            var endIndex = blocks[j].end;
            var seg = segments[endIndex]; // segment between endIndex and endIndex+1
            var c = seg.min + off[endIndex];
            links.push({ c: c });
        }

        var domains = propagateBlocks(blocks, links, lo, hi);
        if (!domains) {
            return { ok: false, reason: 'infeasible-constraints' };
        }
        lo = domains.lo;
        hi = domains.hi;

        // Convex separable costs f_j(t) = sum |t - (current[i] - off[i])|.
        var funcs = [];
        for (j = 0; j < m; j++) {
            var f = null;
            var members = blocks[j].members;
            for (var k = 0; k < members.length; k++) {
                i = members[k];
                var center = current[i] - off[i];
                var term = plAbs(center);
                f = f ? plAdd(f, term) : term;
            }
            funcs.push(f);
        }

        // Suffix value functions H_j(t): minimum cost of blocks j..m-1 given
        // block j anchor t. Built backwards with the one-sided coupling.
        var H = new Array(m);
        var mins = new Array(m);
        H[m - 1] = funcs[m - 1];
        mins[m - 1] = leftmostMin(H[m - 1], lo[m - 1], hi[m - 1]);

        for (j = m - 2; j >= 0; j--) {
            var nextH = H[j + 1];
            var aNext = mins[j + 1];
            var cLink = links[j].c;
            var t0 = aNext - cLink;                 // kink in t coordinates
            var rightSlope = slopeAt(nextH, aNext); // slope on [aNext, aNext+1)

            var transformEvents = [{ p: t0, d: rightSlope }];
            for (var e = 0; e < nextH.events.length; e++) {
                var ev = nextH.events[e];
                if (ev.p > aNext) {
                    transformEvents.push({ p: ev.p - cLink, d: ev.d });
                }
            }
            transformEvents.sort(function (x, y) { return x.p - y.p; });
            var mergedEvents = [];
            for (var me = 0; me < transformEvents.length; me++) {
                var lastEv = mergedEvents[mergedEvents.length - 1];
                if (lastEv && lastEv.p === transformEvents[me].p) {
                    lastEv.d += transformEvents[me].d;
                } else {
                    mergedEvents.push({ p: transformEvents[me].p, d: transformEvents[me].d });
                }
            }

            // G(t) = min_{u >= t + C, u in D_{j+1}} H_{j+1}(u)
            var gAtZero = evalPL(nextH, Math.max(cLink, aNext));
            var G = { v0: gAtZero, base: 0, events: mergedEvents };
            H[j] = plAdd(funcs[j], G);
            mins[j] = leftmostMin(H[j], lo[j], hi[j]);
        }

        // Lexicographic-minimum reconstruction: at each block pick the
        // smallest anchor that still attains the conditional optimum.
        var anchors = new Array(m);
        var previousT = null;
        for (j = 0; j < m; j++) {
            var lower = lo[j];
            if (previousT !== null) {
                var threshold = previousT + links[j - 1].c;
                if (threshold > lower) {
                    lower = threshold;
                }
            }
            var t = mins[j];
            if (t < lower) {
                t = lower;
            }
            if (t > hi[j]) {
                return { ok: false, reason: 'reconstruction-out-of-domain' };
            }
            anchors[j] = t;
            previousT = t;
        }

        var days = new Array(n);
        var cost = 0;
        for (j = 0; j < m; j++) {
            for (var mm = 0; mm < blocks[j].members.length; mm++) {
                i = blocks[j].members[mm];
                days[i] = anchors[j] + off[i];
                cost += Math.abs(days[i] - current[i]);
            }
        }

        // Hard verification of the produced assignment (guards the solver).
        var check = verifyPlan(spec, days);
        if (!check.ok) {
            return { ok: false, reason: 'internal-' + check.reason };
        }

        return { ok: true, days: days, cost: cost, anchors: anchors, blocks: blocks };
    }

    /** Quick feasibility test with one boundary pinned to a civil day. */
    function feasibleWith(spec, index, day)
    {
        var probe = {
            n: spec.n,
            minDays: spec.minDays,
            maxDays: spec.maxDays,
            fixed: spec.fixed,
            segments: spec.segments,
            current: spec.current || spec.fixed.map(function () { return null; }),
            anchor: { index: index, day: day }
        };
        // Current centres are only used by the cost function; propagation
        // decides feasibility, so dummy finite centres are safe.
        for (var i = 0; i < probe.n; i++) {
            if (probe.current[i] === null || probe.current[i] === undefined) {
                probe.current[i] = day;
            }
        }
        var result = solveGroupPlan(probe);
        return result.ok;
    }

    /* ------------------------------------------------------------------ */
    /* Event emitter                                                       */
    /* ------------------------------------------------------------------ */

    function Emitter()
    {
        this._listeners = {};
    }

    Emitter.prototype.on = function (type, fn)
    {
        if (typeof fn !== 'function') {
            return this;
        }
        if (!this._listeners[type]) {
            this._listeners[type] = [];
        }
        this._listeners[type].push(fn);
        return this;
    };

    Emitter.prototype.off = function (type, fn)
    {
        var list = this._listeners[type];
        if (!list) {
            return this;
        }
        for (var i = list.length - 1; i >= 0; i--) {
            if (list[i] === fn) {
                list.splice(i, 1);
            }
        }
        return this;
    };

    Emitter.prototype.emit = function (type, payload)
    {
        var list = this._listeners[type];
        if (!list || !list.length) {
            return;
        }
        // Snapshot so listeners adding/removing subscribers cannot disturb
        // the in-flight dispatch.
        var snapshot = list.slice(0);
        for (var i = 0; i < snapshot.length; i++) {
            snapshot[i](payload);
        }
    };

    /* ------------------------------------------------------------------ */
    /* PikadayDateGroup coordinator                                        */
    /* ------------------------------------------------------------------ */

    function PikadayDateGroup(options)
    {
        options = options || {};
        Emitter.call(this);

        this.name = options.name || 'pikaday-date-group';
        this._nextId = 1;
        this._members = [];      // {id, picker} in boundary order
        this._days = [];        // civil ordinals parallel to _members
        this._segments = [];    // normalized, length n-1
        this._fixed = [];        // ordinals or null, length n
        this._minDay = dateToCivil(options.minDate) || null;
        this._maxDay = dateToCivil(options.maxDate) || null;
        if (this._minDay !== null && this._maxDay !== null && this._maxDay < this._minDay) {
            this._minDay = this._maxDay = null;
        }

        this._history = [];      // snapshots {ids:[], days:[]} before transactions
        this._queue = [];        // re-entrant jobs serialized as next transactions
        this._running = false;
        this._seq = 0;
        this._lastPayload = null;

        if (typeof options.onChange === 'function') {
            this.on('change', options.onChange);
        }
        if (typeof options.onReject === 'function') {
            this.on('reject', options.onReject);
        }

        var instances = options.instances || options.pickers || [];
        var segments = options.segments;
        var lockedLengths = options.lockedLengths;
        if (!segments && options.minGaps) {
            segments = options.minGaps.map(function (min, i)
            {
                var lockValue = (lockedLengths && hasValue(lockedLengths[i])) ? lockedLengths[i] : null;
                return { min: min, lock: lockValue };
            });
        } else if (segments && lockedLengths) {
            segments = segments.map(function (seg, i)
            {
                if (typeof seg === 'number') {
                    return { min: seg, lock: hasValue(lockedLengths[i]) ? lockedLengths[i] : null };
                }
                return { min: seg.min, lock: hasValue(seg.lock) ? seg.lock
                    : (hasValue(lockedLengths[i]) ? lockedLengths[i] : null) };
            });
        }

        var fixedDates = options.fixedDates || options.fixed || [];
        this._fixed = fixedDates.map(function (d) { return dateToCivil(d); });

        for (var i = 0; i < instances.length; i++) {
            this._attach(instances[i], i);
        }
        this._segments = normalizeSegments(segments || [], this._members.length);
        // Align fixed array length with member count.
        while (this._fixed.length < this._members.length) {
            this._fixed.push(null);
        }
        if (this._fixed.length > this._members.length) {
            this._fixed.length = this._members.length;
        }

        this.refresh();
    }

    PikadayDateGroup.prototype = Object.create(Emitter.prototype);
    PikadayDateGroup.prototype.constructor = PikadayDateGroup;

    /* ---------------- membership ---------------- */

    PikadayDateGroup.prototype._attach = function (picker, index)
    {
        if (!picker || typeof picker !== 'object') {
            throw new Error('PikadayDateGroup: each instance must be a Pikaday object');
        }
        if (this.ownsInstance(picker)) {
            return this._memberOf(picker);
        }
        var member = { id: this._nextId++, picker: picker };
        if (index === undefined || index === null || index < 0 || index > this._members.length) {
            this._members.push(member);
            this._days.push(this._pickerDay(picker));
        } else {
            this._members.splice(index, 0, member);
            this._days.splice(index, 0, this._pickerDay(picker));
        }
        picker._dateGroup = this;
        return member;
    };

    /** Add a Pikaday instance at `index` (default: append at the end). */
    PikadayDateGroup.prototype.addInstance = function (picker, index)
    {
        return this._enqueue({ type: 'add', picker: picker, index: index });
    };

    /** Remove a Pikaday instance (by instance or current index). */
    PikadayDateGroup.prototype.removeInstance = function (target)
    {
        return this._enqueue({ type: 'remove', target: target });
    };

    PikadayDateGroup.prototype._runAdd = function (job)
    {
        var index = (job.index === undefined || job.index === null) ? this._members.length : job.index;
        this._attach(job.picker, index);
        // A new boundary splits the segment crossed by the insertion point.
        if (index < this._segments.length) {
            this._segments.splice(index, 0, { min: 0, lock: null });
            if (index > 0) {
                this._segments.splice(index - 1, 1, { min: 0, lock: null });
            }
        } else {
            this._segments.push({ min: 0, lock: null });
        }
        this._fixed.splice(index, 0, null);
        this.refresh();
        return { ok: true, action: 'add' };
    };

    PikadayDateGroup.prototype._runRemove = function (job)
    {
        var index = this._indexOfTarget(job.target);
        if (index < 0) {
            return { ok: false, reason: 'not-member' };
        }
        var member = this._members[index];
        var picker = member.picker;

        // Detach first: any later callback from this picker can no longer
        // reach the group through the Pikaday selection/render hooks.
        if (picker) {
            picker._dateGroup = null;
        }
        this._members.splice(index, 1);
        this._days.splice(index, 1);
        this._fixed.splice(index, 1);
        if (this._segments.length) {
            if (index < this._segments.length) {
                this._segments.splice(index, 1);
            } else {
                this._segments.pop();
            }
            // Merge the two segments adjacent to the removed boundary into a
            // single unrestricted minimum-gap segment.
            if (index > 0 && index <= this._segments.length) {
                this._segments.splice(index - 1, 1, { min: 0, lock: null });
            }
        }
        this._history = this._history.filter(function () { return true; });
        this.refresh();
        if (picker && typeof picker.isVisible === 'function' && picker.isVisible() &&
            typeof picker.draw === 'function') {
            picker.draw();
        }
        return { ok: true, action: 'remove', index: index };
    };

    PikadayDateGroup.prototype._indexOfTarget = function (target)
    {
        if (typeof target === 'number') {
            return target >= 0 && target < this._members.length ? target : -1;
        }
        for (var i = 0; i < this._members.length; i++) {
            if (this._members[i].picker === target) {
                return i;
            }
        }
        return -1;
    };

    PikadayDateGroup.prototype._memberOf = function (picker)
    {
        for (var i = 0; i < this._members.length; i++) {
            if (this._members[i].picker === picker) {
                return this._members[i];
            }
        }
        return null;
    };

    /** Hook used by the patched Pikaday#setDate. */
    PikadayDateGroup.prototype.ownsInstance = function (picker)
    {
        return !!picker && this._memberOf(picker) !== null;
    };

    PikadayDateGroup.prototype._pickerDay = function (picker)
    {
        var date = null;
        if (picker && typeof picker.getDate === 'function') {
            date = picker.getDate();
        }
        var day = dateToCivil(date);
        if (day === null) {
            throw new Error('PikadayDateGroup: every boundary instance must have a selected date');
        }
        return day;
    };

    /* ---------------- configuration updates ---------------- */

    /** Pin (or unpin with null) the boundary at index to a Date/ordinal. */
    PikadayDateGroup.prototype.setFixed = function (index, date)
    {
        return this._enqueue({ type: 'config-fixed', index: index, day: dateToCivil(date) });
    };

    /** Update one segment: {min?:number, lock?:number|null}. */
    PikadayDateGroup.prototype.setSegment = function (index, segment)
    {
        return this._enqueue({ type: 'config-segment', index: index, segment: segment });
    };

    PikadayDateGroup.prototype.setMinDate = function (date)
    {
        return this._enqueue({ type: 'config-bounds', minDay: dateToCivil(date) });
    };

    PikadayDateGroup.prototype.setMaxDate = function (date)
    {
        return this._enqueue({ type: 'config-bounds', maxDay: dateToCivil(date) });
    };

    PikadayDateGroup.prototype._runConfig = function (job)
    {
        var candidateFixed = this._fixed.slice();
        var candidateSegments = this._segments.map(function (s) { return { min: s.min, lock: s.lock }; });
        var candidateMin = this._minDay;
        var candidateMax = this._maxDay;

        if (job.type === 'config-fixed') {
            if (job.index < 0 || job.index >= candidateFixed.length) {
                return { ok: false, reason: 'bad-index' };
            }
            candidateFixed[job.index] = job.day;
        } else if (job.type === 'config-segment') {
            if (job.index < 0 || job.index >= candidateSegments.length) {
                return { ok: false, reason: 'bad-index' };
            }
            var raw = job.segment || {};
            candidateSegments[job.index] = {
                min: raw.min !== undefined ? toInt(raw.min) : candidateSegments[job.index].min,
                lock: raw.lock === undefined ? candidateSegments[job.index].lock
                    : (raw.lock === null ? null : toInt(raw.lock))
            };
            if (candidateSegments[job.index].lock !== null &&
                candidateSegments[job.index].lock < candidateSegments[job.index].min) {
                return { ok: false, reason: 'lock-shorter-than-min' };
            }
        } else if (job.type === 'config-bounds') {
            if (job.minDay !== undefined) {
                candidateMin = job.minDay === null ? null : job.minDay;
            }
            if (job.maxDay !== undefined) {
                candidateMax = job.maxDay === null ? null : job.maxDay;
            }
            if (candidateMin !== null && candidateMax !== null && candidateMax < candidateMin) {
                return { ok: false, reason: 'bounds-reversed' };
            }
        }

        var spec = this._buildSpec(candidateFixed, candidateSegments, candidateMin, candidateMax, null);
        var result = solveGroupPlan(spec);
        if (!result.ok) {
            this._emitReject({
                reason: result.reason,
                phase: 'config',
                job: job.type,
                previous: this._snapshotState()
            });
            return { ok: false, reason: result.reason };
        }

        this._fixed = candidateFixed;
        this._segments = normalizeSegments(candidateSegments, this._members.length);
        this._minDay = candidateMin;
        this._maxDay = candidateMax;

        return this._commit(result.days, {
            reason: 'config',
            sourceIndex: null,
            source: null,
            suppressOnSelect: false
        });
    };

    /* ---------------- selection entry ---------------- */

    /**
     * Entry called by the patched Pikaday#setDate for a member instance.
     * `rawDate` may be a Date, an ISO string, an ordinal number or null.
     */
    PikadayDateGroup.prototype.submitFromPikaday = function (picker, rawDate, preventOnSelect)
    {
        var member = this._memberOf(picker);
        var day;
        if (rawDate === null || rawDate === undefined || rawDate === '') {
            day = null;
        } else if (typeof rawDate === 'string') {
            var parsed = parseISO(rawDate);
            day = parsed ? dateToCivil(parsed) : dateToCivil(new Date(Date.parse(rawDate)));
        } else {
            day = dateToCivil(rawDate);
        }
        return this._enqueue({
            type: 'submit',
            picker: picker,
            memberId: member ? member.id : null,
            day: day,
            preventOnSelect: !!preventOnSelect
        });
    };

    /** Programmatic group submission by boundary index (public convenience). */
    PikadayDateGroup.prototype.submit = function (index, date, preventOnSelect)
    {
        var member = this._members[index];
        if (!member) {
            return { ok: false, reason: 'bad-index' };
        }
        return this._enqueue({
            type: 'submit',
            picker: member.picker,
            memberId: member.id,
            day: dateToCivil(date),
            preventOnSelect: !!preventOnSelect
        });
    };

    PikadayDateGroup.prototype._runSubmit = function (job)
    {
        // The instance may have been removed while the job was queued; fall
        // back to ordinary standalone Pikaday behaviour for that call.
        var member = this._findMemberById(job.memberId) || this._memberOf(job.picker);
        if (!member || !this.ownsInstance(job.picker)) {
            if (job.picker && typeof job.picker._setDateRaw === 'function') {
                var fallbackDate = job.day === null ? null : civilFromDays(job.day);
                job.picker._setDateRaw(fallbackDate, job.preventOnSelect);
                return { ok: true, fallback: 'standalone' };
            }
            return { ok: false, reason: 'not-member' };
        }

        var index = this._members.indexOf(member);
        var previousDays = this._days.slice();

        if (job.day === null) {
            // Boundaries are required civil dates; a clear request cannot be
            // satisfied as a boundary and is rejected atomically.
            this._restoreSource(member, index);
            this._emitReject({
                reason: 'empty-date',
                phase: 'select',
                sourceIndex: index,
                source: member.picker,
                requested: null,
                previous: this._snapshotState()
            });
            return { ok: false, reason: 'empty-date' };
        }

        var spec = this._buildSpec(this._fixed, this._segments, this._minDay, this._maxDay, {
            index: index,
            day: job.day
        });
        spec.current = previousDays.slice();

        var result = solveGroupPlan(spec);
        if (!result.ok) {
            // Nothing was mutated: restore the initiating field/value to the
            // committed one so a typed-but-rejected value is rolled back.
            this._restoreSource(member, index);
            this._emitReject({
                reason: result.reason,
                phase: 'select',
                sourceIndex: index,
                source: member.picker,
                requestedDay: job.day,
                requested: civilFromDays(job.day),
                previous: this._snapshotState()
            });
            return { ok: false, reason: result.reason };
        }

        return this._commit(result.days, {
            reason: 'select',
            sourceIndex: index,
            source: member.picker,
            suppressOnSelect: job.preventOnSelect
        });
    };

    /* ---------------- undo ---------------- */

    PikadayDateGroup.prototype.undo = function ()
    {
        return this._enqueue({ type: 'undo' });
    };

    PikadayDateGroup.prototype.canUndo = function ()
    {
        return this._history.length > 0;
    };

    PikadayDateGroup.prototype.undoCount = function ()
    {
        return this._history.length;
    };

    PikadayDateGroup.prototype._runUndo = function ()
    {
        var snapshot = this._history.pop();
        if (!snapshot) {
            return { ok: false, reason: 'nothing-to-undo' };
        }
        var byId = {};
        for (var s = 0; s < snapshot.ids.length; s++) {
            byId[snapshot.ids[s]] = snapshot.days[s];
        }
        var nextDays = this._days.map(function (day, idx)
        {
            var member = this._members[idx];
            return Object.prototype.hasOwnProperty.call(byId, member.id) ? byId[member.id] : day;
        }, this);

        return this._commit(nextDays, {
            reason: 'undo',
            sourceIndex: null,
            source: null,
            suppressOnSelect: false,
            recordHistory: false
        });
    };

    /* ---------------- commit / event protocol ---------------- */

    PikadayDateGroup.prototype._buildSpec = function (fixed, segments, minDay, maxDay, anchor)
    {
        var n = this._members.length;
        var minDays = new Array(n);
        var maxDays = new Array(n);
        for (var i = 0; i < n; i++) {
            // Group-wide bounds plus the individual Pikaday's own min/max
            // options (kept as outer constraints).
            var pMin = null;
            var pMax = null;
            var picker = this._members[i].picker;
            if (picker && picker._o) {
                pMin = dateToCivil(picker._o.minDate);
                pMax = dateToCivil(picker._o.maxDate);
            }
            minDays[i] = this._intersectLower(minDay, pMin);
            maxDays[i] = this._intersectUpper(maxDay, pMax);
        }
        return {
            n: n,
            minDays: minDays,
            maxDays: maxDays,
            fixed: fixed,
            segments: segments,
            current: this._days.slice(),
            anchor: anchor
        };
    };

    PikadayDateGroup.prototype._intersectLower = function (a, b)
    {
        if (a === null || a === undefined) { return b === undefined ? null : b; }
        if (b === null || b === undefined) { return a; }
        return Math.max(a, b);
    };

    PikadayDateGroup.prototype._intersectUpper = function (a, b)
    {
        if (a === null || a === undefined) { return b === undefined ? null : b; }
        if (b === null || b === undefined) { return a; }
        return Math.min(a, b);
    };

    /**
     * Apply a resolved full-group plan and run the event protocol:
     * one 'change' event with the complete new state, then onSelect for the
     * actually changed instances in instance order.
     */
    PikadayDateGroup.prototype._commit = function (nextDays, meta)
    {
        meta = meta || {};
        var previousDays = this._days.slice();
        var n = this._members.length;

        if (meta.recordHistory !== false) {
            this._history.push({
                ids: this._members.map(function (m) { return m.id; }),
                days: previousDays.slice()
            });
        }

        // 1) Atomically write every calendar (value, input, view, styles).
        for (var i = 0; i < n; i++) {
            var member = this._members[i];
            this._applyRaw(member, nextDays[i]);
        }
        this._days = nextDays.slice();

        var changed = [];
        var changedIndexes = [];
        var moves = [];
        var totalMoved = 0;
        var otherMoved = 0;
        for (i = 0; i < n; i++) {
            var delta = Math.abs(nextDays[i] - previousDays[i]);
            moves.push(delta);
            totalMoved += delta;
            if (meta.sourceIndex !== null && meta.sourceIndex !== undefined && i === meta.sourceIndex) {
                // movement of the initiating boundary is the required value
            } else {
                otherMoved += delta;
            }
            if (nextDays[i] !== previousDays[i]) {
                changed.push(true);
                changedIndexes.push(i);
            } else {
                changed.push(false);
            }
        }

        this._seq++;
        var payload = {
            type: 'change',
            seq: this._seq,
            reason: meta.reason || 'select',
            source: meta.source || null,
            sourceIndex: (meta.sourceIndex === undefined ? null : meta.sourceIndex),
            name: this.name,
            days: nextDays.slice(),
            values: nextDays.map(civilFromDays),
            previousDays: previousDays.slice(),
            previousValues: previousDays.map(civilFromDays),
            changed: changed,
            changedIndexes: changedIndexes,
            moves: moves,
            totalMoved: totalMoved,
            otherMoved: otherMoved,
            historyDepth: this._history.length
        };
        this._lastPayload = payload;

        // 2) One group change event with the complete post-commit state.
        this.emit('change', payload);

        // 3) Actual changed onSelect callbacks, strictly in instance order.
        if (!meta.suppressOnSelect) {
            for (i = 0; i < n; i++) {
                if (!changed[i]) {
                    continue;
                }
                var m = this._members[i];
                if (!m || !this.ownsInstance(m.picker)) {
                    continue; // removed during dispatch: stale callback cannot write
                }
                var onSelect = null;
                if (m.picker._o && typeof m.picker._o.onSelect === 'function') {
                    onSelect = m.picker._o.onSelect;
                }
                if (onSelect) {
                    onSelect.call(m.picker, m.picker.getDate());
                }
            }
        }

        return { ok: true, payload: payload, changedIndexes: changedIndexes };
    };

    PikadayDateGroup.prototype._applyRaw = function (member, day)
    {
        var date = civilFromDays(day);
        var picker = member.picker;
        if (picker && typeof picker._setDateRaw === 'function') {
            // Raw Pikaday application: updates _d, field, fires the internal
            // firedBy change and draws, but does not recurse into the group
            // and does not invoke onSelect (group emits it later).
            picker._setDateRaw(date, true);
        } else if (picker && typeof picker.setDate === 'function') {
            picker.setDate(date, true);
        }
    };

    PikadayDateGroup.prototype._restoreSource = function (member, index)
    {
        var day = this._days[index];
        if (day === null || day === undefined) {
            return;
        }
        // Rewrite the initiating input back to the committed formatted value
        // and refresh its selected styles; nothing else was touched.
        this._applyRaw(member, day);
        if (member.picker && typeof member.picker.draw === 'function' &&
            (!member.picker.isVisible || member.picker.isVisible())) {
            member.picker.draw();
        }
    };

    PikadayDateGroup.prototype._emitReject = function (info)
    {
        var payload = {
            type: 'reject',
            seq: this._seq,
            name: this.name,
            reason: info.reason,
            phase: info.phase || 'select',
            source: info.source || null,
            sourceIndex: (info.sourceIndex === undefined ? null : info.sourceIndex),
            requested: info.requested || null,
            requestedDay: (info.requestedDay === undefined ? null : info.requestedDay),
            previous: info.previous || this._snapshotState(),
            values: this._days.map(civilFromDays),
            days: this._days.slice()
        };
        this.emit('reject', payload);
        return payload;
    };

    /* ---------------- queries / rendering hook ---------------- */

    /** Full current group state (dates are fresh Date copies). */
    PikadayDateGroup.prototype.getDates = function ()
    {
        return this._days.map(civilFromDays);
    };

    PikadayDateGroup.prototype.getDays = function ()
    {
        return this._days.slice();
    };

    /** Immutable-ish snapshot of the committed state (used by reject events). */
    PikadayDateGroup.prototype._snapshotState = function ()
    {
        return {
            days: this._days.slice(),
            values: this.getDates()
        };
    };

    PikadayDateGroup.prototype.getState = function ()
    {
        return {
            name: this.name,
            seq: this._seq,
            days: this._days.slice(),
            values: this.getDates(),
            fixed: this._fixed.slice(),
            segments: this._segments.map(function (s) { return { min: s.min, lock: s.lock }; }),
            minDate: this._minDay === null ? null : civilFromDays(this._minDay),
            maxDate: this._maxDay === null ? null : civilFromDays(this._maxDay),
            memberCount: this._members.length,
            historyDepth: this._history.length,
            lastChange: this._lastPayload
        };
    };

    PikadayDateGroup.prototype.members = function ()
    {
        return this._members.map(function (m) { return m.picker; });
    };

    PikadayDateGroup.prototype.refresh = function ()
    {
        for (var i = 0; i < this._members.length; i++) {
            var picker = this._members[i].picker;
            if (picker && typeof picker.draw === 'function' &&
                (!picker.isVisible || picker.isVisible())) {
                picker.draw();
            }
        }
        return this;
    };

    /**
     * Render-path hook used by Pikaday#render: a calendar day cell is disabled
     * for a member when pinning that civil day for this boundary makes the
     * whole constrained group infeasible.
     */
    PikadayDateGroup.prototype.isDayDisabled = function (picker, date)
    {
        var index = this._indexOfTarget(picker);
        if (index < 0) {
            return false;
        }
        var day = dateToCivil(date);
        if (day === null) {
            return false;
        }
        var spec = this._buildSpec(this._fixed, this._segments, this._minDay, this._maxDay, null);
        return !feasibleWith(spec, index, day);
    };

    /* ---------------- serialized job queue ---------------- */

    PikadayDateGroup.prototype._findMemberById = function (id)
    {
        for (var i = 0; i < this._members.length; i++) {
            if (this._members[i].id === id) {
                return this._members[i];
            }
        }
        return null;
    };

    PikadayDateGroup.prototype._enqueue = function (job)
    {
        if (this._running) {
            this._queue.push(job);
            return { queued: true };
        }
        this._running = true;
        var result = null;
        try {
            var current = job;
            while (current) {
                result = this._runJob(current);
                current = this._queue.length ? this._queue.shift() : null;
            }
        } finally {
            this._running = false;
        }
        return result;
    };

    PikadayDateGroup.prototype._runJob = function (job)
    {
        switch (job.type) {
            case 'submit':
                return this._runSubmit(job);
            case 'undo':
                return this._runUndo(job);
            case 'add':
                return this._runAdd(job);
            case 'remove':
                return this._runRemove(job);
            case 'config-fixed':
            case 'config-segment':
            case 'config-bounds':
                return this._runConfig(job);
            default:
                return { ok: false, reason: 'unknown-job' };
        }
    };

    /* ---------------- exports / statics ---------------- */

    PikadayDateGroup.solvePlan = solveGroupPlan;
    PikadayDateGroup.verifyPlan = verifyPlan;
    PikadayDateGroup.civilDay = civilDay;
    PikadayDateGroup.civilFromDays = civilFromDays;
    PikadayDateGroup.dateToCivil = dateToCivil;
    PikadayDateGroup.addCivilDays = addCivilDays;
    PikadayDateGroup.formatISO = formatISO;
    PikadayDateGroup.parseISO = parseISO;

    return PikadayDateGroup;
}));

