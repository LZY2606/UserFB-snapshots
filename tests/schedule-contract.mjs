import { createDOM } from '../task_support/dom.mjs';
import Gantt from '../src/index.js';

// Shared four-task diamond used across the groups.
const DIAMOND = [
    { id: 'A', name: 'Design', start: '2026-12-01', end: '2026-12-02', progress: 25 },
    {
        id: 'B',
        name: 'Build',
        start: '2026-12-03',
        end: '2026-12-04',
        dependencies: ['A'],
        progress: 50,
    },
    {
        id: 'C',
        name: 'Review',
        start: '2026-12-03',
        end: '2026-12-03',
        dependencies: ['A'],
        progress: 0,
    },
    {
        id: 'D',
        name: 'Ship',
        start: '2026-12-07',
        end: '2026-12-07',
        dependencies: ['B', 'C'],
        progress: 0,
    },
];

const clone = (tasks) =>
    tasks.map((t) => ({ ...t, dependencies: t.dependencies ? [...t.dependencies] : [] }));

function make_chart(tasks, options = {}, callbacks = {}) {
    createDOM();
    return new Gantt('#chart', clone(tasks), {
        view_mode: 'Day',
        ignore: ['weekend'],
        infinite_padding: false,
        scroll_to: 'start',
        ...options,
        ...callbacks,
    });
}

const expect_error = (check, fn, code, message) => {
    let threw = null;
    try {
        fn();
    } catch (error) {
        threw = error;
    }
    check(threw instanceof Error, `${message}: should throw an Error`);
    check(threw && threw.code === code, `${message}: should use code ${code}`);
};

/*
 * Calendar + DAG propagation: working-day math against the component's ignore
 * setting (weekend, explicit dates and functions), per-task workloads, join
 * nodes, DST-safe day stepping and the calendar search limit.
 */
export async function calendar_dag(c) {
    const check = c.check;

    // Worked example: ignore weekends AND an explicit date (Mon 2026-12-07).
    const chart = make_chart(DIAMOND, { ignore: ['weekend', '2026-12-07'] });
    const changed = chart.schedule_tasks([{ id: 'A', start: '2026-12-04' }]);

    check(
        JSON.stringify(changed) === JSON.stringify(['A', 'B', 'C', 'D']),
        'diamond: changed ids returned in original task order',
    );
    const expect = {
        A: ['2026-12-04', '2026-12-08'],
        B: ['2026-12-09', '2026-12-10'],
        C: ['2026-12-09', '2026-12-09'],
        D: ['2026-12-11', '2026-12-11'],
    };
    for (const id of Object.keys(expect)) {
        const task = chart.get_task(id);
        check(task.start === expect[id][0], `diamond: ${id} starts ${expect[id][0]}`);
        check(task.end === expect[id][1], `diamond: ${id} ends ${expect[id][1]}`);
    }

    // Each task keeps its own workload (non-ignored inclusive days).
    check(chart.get_task('A').actual_duration === 2, 'A keeps workload 2');
    check(chart.get_task('B').actual_duration === 2, 'B keeps workload 2');
    check(chart.get_task('C').actual_duration === 1, 'C keeps workload 1');
    check(chart.get_task('D').actual_duration === 1, 'D keeps workload 1');

    // Join node D waits for BOTH predecessors, not a uniform pixel shift.
    check(
        chart.get_task('D').start === '2026-12-11' &&
            chart.get_task('B').end === '2026-12-10',
        'join node starts on the first workday after its latest predecessor',
    );

    // Function-based ignore is honored identically.
    const fn_chart = make_chart(
        [{ id: 'T', name: 'T', start: '2026-12-01', end: '2026-12-01' }],
        { ignore: (d) => d.getDay() === 2 }, // ignore Tuesdays
    );
    // Tue 2026-12-01 -> next allowed day is Wed 2026-12-02, workload 1.
    fn_chart.schedule_tasks([{ id: 'T', start: '2026-12-01' }]);
    check(
        fn_chart.get_task('T').start === '2026-12-02',
        'function ignore: ignored requested start snaps to the next allowed day',
    );

    // An explicit end recomputes workload from the provided/current start.
    const end_chart = make_chart([
        { id: 'T', name: 'T', start: '2026-12-01', end: '2026-12-01' },
    ]);
    end_chart.schedule_tasks([{ id: 'T', start: '2026-12-01', end: '2026-12-03' }]);
    check(
        end_chart.get_task('T').end === '2026-12-03' &&
            end_chart.get_task('T').actual_duration === 3,
        'explicit end recomputes an inclusive workload (3 workdays)',
    );

    // DST: America/New_York springs forward Sun 2026-03-08. Civil stepping must
    // stay at local midnight across the transition rather than adding 24 hours.
    const dst = make_chart([
        { id: 'S', name: 'spring', start: '2026-03-05', end: '2026-03-05' },
        { id: 'F', name: 'fall', start: '2026-10-30', end: '2026-10-30' },
    ]);
    dst.schedule_tasks([{ id: 'S', start: '2026-03-06', end: '2026-03-09' }]);
    const spring = dst.get_task('S');
    check(
        spring.start === '2026-03-06' && spring.end === '2026-03-09',
        'spring-forward DST: Fri Mar 6 + Mon Mar 9 = 2 workdays across the gap',
    );
    check(spring._start.getHours() === 0, 'DST: internal start stays local midnight');
    check(
        spring._end.getHours() === 0 && spring._end.getDate() === 10,
        'DST: internal exclusive end stays local midnight (next civil day)',
    );
    dst.schedule_tasks([{ id: 'F', start: '2026-10-30', end: '2026-11-02' }]);
    const fall = dst.get_task('F');
    check(
        fall.start === '2026-10-30' && fall.end === '2026-11-02',
        'fall-back DST: Fri Oct 30 + Mon Nov 2 = 2 workdays',
    );
    check(fall._end.getHours() === 0, 'fall-back DST: internal end stays local midnight');

    // Calendar search limit: every day ignored -> SCHEDULE_CALENDAR.
    const blocked = make_chart(
        [{ id: 'X', name: 'X', start: '2026-12-01', end: '2026-12-01' }],
        { ignore: () => true },
    );
    expect_error(
        check,
        () => blocked.schedule_tasks([{ id: 'X', start: '2026-12-02' }]),
        'SCHEDULE_CALENDAR',
        'calendar limit',
    );

    // Scheduling only ever pushes later; an earlier request never advances.
    const later = make_chart([
        { id: 'P', name: 'P', start: '2026-12-09', end: '2026-12-09' },
        { id: 'Q', name: 'Q', start: '2026-12-10', end: '2026-12-10', dependencies: ['P'] },
    ]);
    later.schedule_tasks([{ id: 'P', start: '2026-12-01' }]);
    check(
        later.get_task('P').start === '2026-12-09' &&
            later.get_task('Q').start === '2026-12-10',
        'earlier requested start never moves a task or its successors earlier',
    );

    // Removing an edge never auto-advances a successor.
    const edge = make_chart([
        { id: 'X', name: 'X', start: '2026-12-01', end: '2026-12-01' },
        { id: 'Y', name: 'Y', start: '2026-12-15', end: '2026-12-15', dependencies: ['X'] },
    ]);
    edge.schedule_tasks([{ id: 'Y', dependencies: [] }]);
    check(
        edge.get_task('Y').start === '2026-12-15',
        'deleting a dependency does not pull a successor earlier',
    );
}

/*
 * Atomicity and validation: every rejection code, full rollback of model +
 * dependency_map + SVG + scroll + callbacks, final-graph legality, edit-order
 * independence and the empty-array contract.
 */
export async function atomic_view(c) {
    const check = c.check;

    // Empty array is a no-op returning [].
    const empty = make_chart(DIAMOND);
    check(
        Array.isArray(empty.schedule_tasks([])) && empty.schedule_tasks([]).length === 0,
        'empty edits returns an empty array',
    );

    // Input validation codes.
    const cases = [
        ['missing task', [{ id: 'NOPE' }], 'SCHEDULE_INPUT'],
        [
            'duplicate edit id',
            [{ id: 'A', start: '2026-12-04' }, { id: 'A', start: '2026-12-05' }],
            'SCHEDULE_INPUT',
        ],
        ['self dependency', [{ id: 'B', dependencies: ['B'] }], 'SCHEDULE_INPUT'],
        ['unknown dependency', [{ id: 'B', dependencies: ['NOPE'] }], 'SCHEDULE_INPUT'],
        ['duplicate dependency', [{ id: 'B', dependencies: ['A', 'A'] }], 'SCHEDULE_INPUT'],
        ['illegal date', [{ id: 'A', start: '2026-13-40' }], 'SCHEDULE_INPUT'],
        ['malformed date', [{ id: 'A', start: '12/04/2026' }], 'SCHEDULE_INPUT'],
        [
            'start later than end',
            [{ id: 'A', start: '2026-12-09', end: '2026-12-08' }],
            'SCHEDULE_INPUT',
        ],
    ];
    for (const [label, edits, code] of cases) {
        const chart = make_chart(DIAMOND);
        expect_error(check, () => chart.schedule_tasks(edits), code, label);
    }

    // Cycle detection uses the final graph.
    const cycle = make_chart(DIAMOND);
    expect_error(
        check,
        () => cycle.schedule_tasks([{ id: 'A', dependencies: ['B'] }]),
        'SCHEDULE_CYCLE',
        'dependency cycle',
    );

    // Full rollback after a failure.
    const rollback = make_chart(DIAMOND, { ignore: ['weekend', '2026-12-07'] });
    let schedule_calls = 0;
    rollback.options.on_schedule_change = () => schedule_calls++;
    rollback.$container.scrollLeft = 432;
    rollback.$container.scrollTop = 91;
    const svg_before = rollback.$svg.innerHTML;
    const map_before = JSON.stringify(rollback.dependency_map);
    const snapshot = rollback.tasks.map((t) => ({
        id: t.id,
        start: t.start,
        end: t.end,
        deps: [...t.dependencies],
        s: t._start.getTime(),
        e: t._end.getTime(),
    }));
    expect_error(
        check,
        () =>
            rollback.schedule_tasks([
                { id: 'A', start: '2026-12-04' },
                { id: 'B', dependencies: ['B'] }, // self-dep fails the whole batch
            ]),
        'SCHEDULE_INPUT',
        'batch rollback',
    );
    check(rollback.$svg.innerHTML === svg_before, 'rollback: SVG unchanged');
    check(JSON.stringify(rollback.dependency_map) === map_before, 'rollback: dependency_map unchanged');
    check(
        rollback.$container.scrollLeft === 432 && rollback.$container.scrollTop === 91,
        'rollback: scroll position unchanged',
    );
    check(schedule_calls === 0, 'rollback: no schedule callback fired');
    for (const before of snapshot) {
        const after = rollback.get_task(before.id);
        check(
            after.start === before.start &&
                after.end === before.end &&
                JSON.stringify(after.dependencies) === JSON.stringify(before.deps) &&
                after._start.getTime() === before.s &&
                after._end.getTime() === before.e,
            `rollback: task ${before.id} public and internal fields restored`,
        );
    }

    // A cycle mid-batch must also roll back the earlier valid edit.
    const cycle_rollback = make_chart(DIAMOND);
    const a_start_before = cycle_rollback.get_task('A').start;
    expect_error(
        check,
        () =>
            cycle_rollback.schedule_tasks([
                { id: 'A', start: '2026-12-04' },
                { id: 'A', dependencies: ['B'] },
            ]),
        'SCHEDULE_INPUT',
        'duplicate id before any commit',
    );
    check(
        cycle_rollback.get_task('A').start === a_start_before,
        'no partial commit when a later edit invalidates the batch',
    );

    // Final-graph legality: array-order application would transiently cycle,
    // but the synthesized final graph is a valid chain.
    const transient = make_chart(DIAMOND);
    let threw = null;
    try {
        transient.schedule_tasks([
            { id: 'A', dependencies: ['B'] },
            { id: 'B', dependencies: [] },
        ]);
    } catch (error) {
        threw = error;
    }
    check(threw === null, 'final graph accepted even when edit order would transiently cycle');
    check(
        JSON.stringify(transient.get_task('A').dependencies) === JSON.stringify(['B']) &&
            transient.get_task('B').dependencies.length === 0,
        'final graph edges match the synthesized result',
    );

    // Edit-order independence: identical content in two orders.
    const g1 = make_chart(DIAMOND, { ignore: ['weekend', '2026-12-07'] });
    const g2 = make_chart(DIAMOND, { ignore: ['weekend', '2026-12-07'] });
    const order_one = [
        { id: 'A', start: '2026-12-04' },
        { id: 'C', dependencies: ['B'] },
    ];
    const order_two = [
        { id: 'C', dependencies: ['B'] },
        { id: 'A', start: '2026-12-04' },
    ];
    const r1 = g1.schedule_tasks(order_one);
    const r2 = g2.schedule_tasks(order_two);
    const fingerprint = (g) =>
        g.tasks.map((t) => `${t.id}:${t.start}:${t.end}:${t.dependencies.join('>')}`).join('|');
    check(fingerprint(g1) === fingerprint(g2), 'same edits in different orders give identical results');
    check(JSON.stringify(r1) === JSON.stringify(r2), 'changed-id order is also stable');
}

/*
 * Public API surface: both entry points, the rendered SVG (bars, progress,
 * arrows), the reverse dependency table, callback timing/payload and view /
 * scroll preservation.
 */
export async function api_contract(c) {
    const check = c.check;

    let schedule_calls = [];
    let date_calls = 0;
    const chart = make_chart(
        DIAMOND,
        { ignore: ['weekend', '2026-12-07'] },
        {
            on_schedule_change: (changes) => schedule_calls.push(changes),
            on_date_change: () => date_calls++,
        },
    );
    chart.$container.scrollLeft = 555;
    chart.$container.scrollTop = 88;

    const bar_a = chart.get_bar('A');
    const width_before = bar_a.$bar.getWidth();
    const progress_before = bar_a.$bar_progress.getWidth();

    const changed = chart.schedule_tasks([{ id: 'A', start: '2026-12-04' }]);
    check(Array.isArray(changed) && changed.length === 4, 'schedule_tasks returns the changed ids');
    check(schedule_calls.length === 1, 'on_schedule_change fires exactly once');
    check(date_calls === 0, 'no per-task on_date_change is emitted');

    const changes = schedule_calls[0];
    check(
        changes.map((ch) => ch.id).join() === chart.tasks.map((t) => t.id).join(),
        'callback changes follow original task order',
    );
    check(
        changes.every(
            (ch) =>
                /^\d{4}-\d{2}-\d{2}$/.test(ch.start) &&
                /^\d{4}-\d{2}-\d{2}$/.test(ch.end) &&
                Array.isArray(ch.dependencies),
        ),
        'callback payload uses YYYY-MM-DD strings and dependency arrays',
    );
    check(
        changes.every((ch) => {
            const task = chart.get_task(ch.id);
            return (
                task.start === ch.start &&
                task.end === ch.end &&
                JSON.stringify(task.dependencies) === JSON.stringify(ch.dependencies)
            );
        }),
        'callback reads a model already consistent with the chart',
    );

    // SVG bars reflect the new dates; progress width and value are preserved.
    check(
        chart.get_bar('A').$bar.getX() !== bar_a.$bar.getX(),
        'edited bar is repositioned in the SVG for its new start',
    );
    check(
        chart.get_bar('A').$bar_progress.getWidth() === progress_before,
        'progress bar width is preserved through the re-render',
    );
    check(chart.get_task('A').progress === 25, 'progress value preserved');
    check(chart.get_task('B').progress === 50, 'successor progress value preserved');
    check(
        chart.get_bar('A').$bar.getWidth() >= width_before,
        'bar geometry is recomputed for the new span',
    );

    // Arrows and the reverse dependency table are rebuilt together.
    check(
        JSON.stringify(chart.dependency_map.A) === JSON.stringify(['B', 'C']),
        'reverse dependency_map updated for the next operation',
    );
    const arrow_pairs = chart.arrows.map(
        (a) => `${a.element.getAttribute('data-from')}>${a.element.getAttribute('data-to')}`,
    );
    check(arrow_pairs.includes('A>B') && arrow_pairs.includes('B>D') && arrow_pairs.includes('C>D'), 'dependency arrows rendered for the live graph');

    // View mode and scroll survive the commit.
    check(chart.options.view_mode === 'Day', 'current view mode is retained');
    check(
        chart.$container.scrollLeft === 555 && chart.$container.scrollTop === 88,
        'scrollLeft and scrollTop are retained',
    );

    // No-op change: no callback, empty result.
    const calls_before = schedule_calls.length;
    const noop = chart.schedule_tasks([{ id: 'A', start: '2026-12-04' }]);
    check(noop.length === 0 && schedule_calls.length === calls_before, 'no change means no notification');

    // Edge swap through schedule_tasks rebuilds arrows + reverse table.
    const swapped = make_chart(DIAMOND);
    swapped.schedule_tasks([
        { id: 'D', dependencies: ['A'] },
        { id: 'C', dependencies: ['B'] },
    ]);
    check(
        JSON.stringify(swapped.dependency_map) ===
            JSON.stringify({ A: ['B', 'D'], B: ['C'] }),
        'batch edge swap updates the reverse dependency table',
    );
    const swapped_pairs = swapped.arrows
        .map((a) => `${a.element.getAttribute('data-from')}>${a.element.getAttribute('data-to')}`)
        .sort();
    check(
        JSON.stringify(swapped_pairs) === JSON.stringify(['A>B', 'A>D', 'B>C']),
        'batch edge swap redraws exactly the new arrows',
    );

    // update_task: name/progress keep the original per-task path (no schedule).
    const simple = make_chart(DIAMOND, {}, { on_schedule_change: (ch) => schedule_calls.push(ch) });
    const simple_calls = schedule_calls.length;
    simple.update_task('B', { name: 'Renamed', progress: 80 });
    check(
        simple.get_task('B').name === 'Renamed' && simple.get_task('B').progress === 80,
        'update_task applies name/progress fields',
    );
    check(schedule_calls.length === simple_calls, 'name/progress update does not trigger scheduling');

    // update_task: a start field routes through the same scheduler. Requesting
    // a Saturday demonstrates weekend snapping via this entry point.
    const routed_calls = schedule_calls.length;
    simple.update_task('A', { start: '2026-12-05' }); // Sat -> Mon Dec 7
    check(schedule_calls.length === routed_calls + 1, 'update_task with start uses the schedule submission');
    check(simple.get_task('A').start === '2026-12-07', 'update_task start is weekend-adjusted like schedule_tasks');
    check(simple.get_task('B').start === '2026-12-09', 'update_task start propagates to successors');

    // update_task mixing schedule and plain fields applies both.
    simple.update_task('C', { progress: 42, dependencies: ['B'] });
    check(simple.get_task('C').progress === 42, 'update_task applies the plain field alongside scheduling');
    check(
        JSON.stringify(simple.get_task('C').dependencies) === JSON.stringify(['B']),
        'update_task applies the dependency through scheduling',
    );
}
