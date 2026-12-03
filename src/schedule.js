import date_utils from './date_utils';

export const SCHEDULE_LIMIT_DAYS = 3660;
const DATE_RE = /^(\d{4})-(\d{2})-(\d{2})$/;

export class ScheduleError extends Error {
    constructor(code, message) {
        super(message);
        this.name = 'ScheduleError';
        this.code = code;
    }
}

const input_error = (message) => new ScheduleError('SCHEDULE_INPUT', message);
const cycle_error = (message) => new ScheduleError('SCHEDULE_CYCLE', message);
const calendar_error = (message) =>
    new ScheduleError('SCHEDULE_CALENDAR', message);

/**
 * Parse a strict `YYYY-MM-DD` string into a local civil Date at midnight, or
 * throw SCHEDULE_INPUT. Rejects impossible dates such as 2026-02-31.
 */
export function parse_civil_date(value, label) {
    if (typeof value !== 'string' || !DATE_RE.test(value))
        throw input_error(`${label} must be a valid YYYY-MM-DD date`);
    const [, y, m, d] = value.match(DATE_RE);
    const year = +y;
    const month = +m;
    const day = +d;
    if (month < 1 || month > 12 || day < 1 || day > 31)
        throw input_error(`${label} must be a valid YYYY-MM-DD date`);
    const date = new Date(year, month - 1, day);
    if (
        date.getFullYear() !== year ||
        date.getMonth() !== month - 1 ||
        date.getDate() !== day
    )
        throw input_error(`${label} must be a valid YYYY-MM-DD date`);
    return date;
}

const to_key = (date) => date_utils.format(date, 'YYYY-MM-DD');

/**
 * Advance one civil calendar day. Local midnight to local midnight, so DST
 * transitions never collapse or duplicate a day (no fixed 24-hour math).
 */
function add_civil_day(date) {
    return new Date(
        date.getFullYear(),
        date.getMonth(),
        date.getDate() + 1,
    );
}

/**
 * Number of non-ignored calendar days from `start` through `end`, both
 * inclusive. Both arguments are local midnight Dates.
 */
export function count_workdays(gantt, start, end) {
    let count = 0;
    let cursor = new Date(
        start.getFullYear(),
        start.getMonth(),
        start.getDate(),
    );
    while (cursor.getTime() <= end.getTime()) {
        if (!is_ignored(gantt, cursor)) count++;
        cursor = add_civil_day(cursor);
    }
    return count;
}

function is_ignored(gantt, date) {
    if (
        gantt.config.ignored_dates.some(
            (ignored) => ignored.getTime() === date.getTime(),
        )
    )
        return true;
    return gantt.config.ignored_function
        ? !!gantt.config.ignored_function(date)
        : false;
}

/**
 * First non-ignored day on or after `date`. At most SCHEDULE_LIMIT_DAYS
 * calendar days are inspected; otherwise SCHEDULE_CALENDAR is thrown.
 */
export function next_workday_on_or_after(gantt, date) {
    let cursor = new Date(
        date.getFullYear(),
        date.getMonth(),
        date.getDate(),
    );
    for (let checked = 0; checked < SCHEDULE_LIMIT_DAYS; checked++) {
        if (!is_ignored(gantt, cursor)) return cursor;
        cursor = add_civil_day(cursor);
    }
    throw calendar_error(
        `no working day found within ${SCHEDULE_LIMIT_DAYS} calendar days`,
    );
}

/**
 * Non-ignored day that is strictly after `date`.
 */
function next_workday_after(gantt, date) {
    return next_workday_on_or_after(gantt, add_civil_day(date));
}

/**
 * Ending civil date (inclusive) of a task starting on `start` (a working day)
 * spanning `workload` non-ignored days.
 */
export function end_for_workload(gantt, start, workload) {
    let cursor = new Date(
        start.getFullYear(),
        start.getMonth(),
        start.getDate(),
    );
    let remaining = workload - 1; // the start day itself is the first workday
    while (remaining > 0) {
        cursor = next_workday_after(gantt, cursor);
        remaining--;
    }
    return cursor;
}

/**
 * Validate and merge `edits` against the current tasks.
 *
 * Returns the final dependency lists for every task (edited or current), the
 * per-edit requested start/end dates, and the ids touched by the batch.
 * Nothing on the gantt is mutated here.
 */
function build_final_graph(gantt, edits) {
    if (!Array.isArray(edits))
        throw input_error('schedule_tasks expects an array of edits');

    const tasks_by_id = new Map(gantt.tasks.map((task) => [task.id, task]));
    const final_deps = new Map(
        gantt.tasks.map((task) => [task.id, [...task.dependencies]]),
    );
    const requests = new Map();
    const touched = [];

    for (const edit of edits) {
        if (edit === null || typeof edit !== 'object' || Array.isArray(edit))
            throw input_error('each edit must be an object with an id');
        const { id, start, end, dependencies } = edit;
        if (typeof id !== 'string' || !tasks_by_id.has(id))
            throw input_error(`edit references unknown task id "${id}"`);

        if (requests.has(id))
            throw input_error(
                `task "${id}" is edited more than once in the same batch`,
            );
        requests.set(id, {});
        touched.push(id);
        const request = requests.get(id);

        if (start !== undefined) request.start = parse_civil_date(start, 'start');
        if (end !== undefined) request.end = parse_civil_date(end, 'end');
        if (
            request.start !== undefined &&
            request.end !== undefined &&
            request.start.getTime() > request.end.getTime()
        )
            throw input_error(`task "${id}" start must not be later than end`);

        if (dependencies !== undefined) {
            if (
                !Array.isArray(dependencies) ||
                dependencies.some((d) => typeof d !== 'string')
            )
                throw input_error(
                    `dependencies of task "${id}" must be an array of task ids`,
                );
            const seen = new Set();
            const merged = [];
            for (const dep of dependencies) {
                if (dep === id)
                    throw input_error(`task "${id}" cannot depend on itself`);
                if (!tasks_by_id.has(dep))
                    throw input_error(
                        `task "${id}" depends on unknown task "${dep}"`,
                    );
                if (seen.has(dep))
                    throw input_error(
                        `duplicate dependency "${dep}" on task "${id}"`,
                    );
                seen.add(dep);
                merged.push(dep);
            }
            final_deps.set(id, merged);
        }
    }

    return { tasks_by_id, final_deps, requests, touched };
}

/**
 * Detect a cycle in the final dependency graph. Throws SCHEDULE_CYCLE naming
 * the tasks participating in the first cycle found.
 */
function assert_acyclic(tasks, final_deps) {
    const state = new Map(); // 0 = unseen, 1 = on stack, 2 = done
    for (const task of tasks) state.set(task.id, 0);

    const visit = (id, trail) => {
        state.set(id, 1);
        for (const dep of final_deps.get(id)) {
            const dep_state = state.get(dep);
            if (dep_state === 1) {
                const cycle_start = trail.indexOf(dep);
                const cycle = trail.slice(cycle_start).concat(dep);
                throw cycle_error(
                    `dependency cycle detected: ${cycle.join(' -> ')}`,
                );
            }
            if (dep_state === 0) visit(dep, trail.concat(dep));
        }
        state.set(id, 2);
    };

    for (const task of tasks) {
        if (state.get(task.id) === 0) visit(task.id, [task.id]);
    }
}

/**
 * All ids reachable from `roots` by following reverse dependency edges
 * (successors in the final graph). Roots are included.
 */
function collect_affected(tasks, final_deps, roots) {
    const reverse = new Map(tasks.map((task) => [task.id, []]));
    for (const task of tasks) {
        for (const dep of final_deps.get(task.id)) {
            reverse.get(dep).push(task.id);
        }
    }
    const affected = new Set(roots);
    const queue = [...roots];
    while (queue.length) {
        const id = queue.shift();
        for (const successor of reverse.get(id)) {
            if (!affected.has(successor)) {
                affected.add(successor);
                queue.push(successor);
            }
        }
    }
    return { affected, reverse };
}

/**
 * Public (inclusive end) string of a task whose internal `_end` is an
 * exclusive midnight boundary.
 */
const public_end = (task) =>
    to_key(date_utils.add(task._end, -1, 'second'));

/**
 * Workload a task already commits to before the batch: the number of
 * non-ignored days across its inclusive current span. A task whose span lies
 * entirely on ignored days (its stored actual_duration is 0) still occupies at
 * least one calendar day, so the inclusive calendar-day count is used to keep
 * every workload strictly positive.
 */
function preserved_workload(gantt, task) {
    const start = date_utils.start_of(task._start, 'day');
    const end = date_utils.start_of(
        date_utils.add(task._end, -1, 'second'),
        'day',
    );
    const workdays = count_workdays(gantt, start, end);
    if (workdays > 0) return workdays;
    return date_utils.diff(end, start, 'day') + 1;
}

/**
 * Apply a validated batch of edits atomically.
 *
 * The final dependency graph is synthesized first, every affected task is
 * recomputed in topological order against that single graph, and only then
 * are the task models, dependency map and SVG updated. Any failure leaves the
 * gantt completely untouched.
 *
 * @returns {string[]} ids (in original task order) whose public dates or
 *   dependencies actually changed.
 */
export function apply_schedule(gantt, edits) {
    if (!Array.isArray(edits))
        throw input_error('schedule_tasks expects an array of edits');
    if (edits.length === 0) return [];

    const { tasks_by_id, final_deps, requests, touched } = build_final_graph(
        gantt,
        edits,
    );
    assert_acyclic(gantt.tasks, final_deps);

    const { affected, reverse } = collect_affected(
        gantt.tasks,
        final_deps,
        touched,
    );

    // Snapshot everything that a failure must restore.
    const snapshot = gantt.tasks.map((task) => ({
        task,
        start: task.start,
        end: task.end,
        dependencies: [...task.dependencies],
        _start: task._start,
        _end: task._end,
        actual_duration: task.actual_duration,
        ignored_duration: task.ignored_duration,
    }));
    const dependency_map_snapshot = JSON.parse(
        JSON.stringify(gantt.dependency_map),
    );
    const svg_snapshot = gantt.$svg.innerHTML;
    const scroll_left = gantt.$container.scrollLeft;
    const scroll_top = gantt.$container.scrollTop;

    const rollback = () => {
        for (const item of snapshot) {
            item.task.start = item.start;
            item.task.end = item.end;
            item.task.dependencies = item.dependencies;
            item.task._start = item._start;
            item.task._end = item._end;
            item.task.actual_duration = item.actual_duration;
            item.task.ignored_duration = item.ignored_duration;
        }
        gantt.dependency_map = dependency_map_snapshot;
        gantt.$svg.innerHTML = svg_snapshot;
        gantt.$container.scrollLeft = scroll_left;
        gantt.$container.scrollTop = scroll_top;
    };

    try {
        // Topological order of the whole final graph; every predecessor is
        // scheduled before its successors, so join nodes wait naturally.
        const indegree = new Map(
            gantt.tasks.map((task) => [
                task.id,
                final_deps.get(task.id).length,
            ]),
        );
        const queue = gantt.tasks
            .filter((task) => indegree.get(task.id) === 0)
            .map((task) => task.id);
        const ordered = [];
        while (queue.length) {
            const id = queue.shift();
            ordered.push(id);
            for (const successor of reverse.get(id)) {
                indegree.set(successor, indegree.get(successor) - 1);
                if (indegree.get(successor) === 0) queue.push(successor);
            }
        }

        // Result bookkeeping keyed by id.
        const results = new Map();
        for (const id of ordered) {
            const task = tasks_by_id.get(id);
            const request = requests.get(id);
            const is_edited = request !== undefined;

            let workload;
            let anchor_start;
            if (is_edited && request.end !== undefined) {
                anchor_start =
                    request.start !== undefined
                        ? request.start
                        : date_utils.start_of(task._start, 'day');
                workload = count_workdays(
                    gantt,
                    anchor_start,
                    request.end,
                );
                if (workload <= 0)
                    throw input_error(
                        `task "${id}" must span at least one working day`,
                    );
            } else {
                // Preserve the workload committed before this batch.
                workload = preserved_workload(gantt, task);
                if (!(workload > 0))
                    throw input_error(
                        `task "${id}" must span at least one working day`,
                    );
            }

            const requested_start =
                is_edited && request.start !== undefined
                    ? request.start
                    : date_utils.start_of(task._start, 'day');

            // Earliest legal start: the requested (or current) start snapped
            // forward to a working day, then after every predecessor's end.
            let start = next_workday_on_or_after(gantt, requested_start);
            for (const dep of final_deps.get(id)) {
                const predecessor_end = results.get(dep).end;
                const candidate = next_workday_after(gantt, predecessor_end);
                if (candidate.getTime() > start.getTime()) start = candidate;
            }

            // Scheduling only ever pushes tasks later than their current dates.
            const current_start = date_utils.start_of(task._start, 'day');
            if (start.getTime() < current_start.getTime()) start = current_start;

            const end = end_for_workload(gantt, start, workload);
            results.set(id, { start, end, workload });
        }

        // Commit public + internal model fields for affected tasks only.
        const changed_ids = [];
        for (const task of gantt.tasks) {
            const deps_changed =
                final_deps.get(task.id).join('|') !==
                task.dependencies.join('|');
            if (!affected.has(task.id) && !deps_changed) continue;

            const result = results.get(task.id);
            const next_start = to_key(result.start);
            const next_end = to_key(result.end);
            const dates_changed =
                task.start !== next_start || task.end !== next_end;

            if (dates_changed) {
                task.start = next_start;
                task.end = next_end;
                task._start = new Date(
                    result.start.getFullYear(),
                    result.start.getMonth(),
                    result.start.getDate(),
                );
                // exclusive midnight boundary, matching setup_tasks
                task._end = date_utils.add(
                    new Date(
                        result.end.getFullYear(),
                        result.end.getMonth(),
                        result.end.getDate(),
                    ),
                    24,
                    'hour',
                );
            }
            if (deps_changed) task.dependencies = final_deps.get(task.id);

            if (dates_changed || deps_changed) changed_ids.push(task.id);
        }

        if (changed_ids.length === 0) {
            // Nothing observable changed: keep the existing SVG and scroll.
            gantt.$container.scrollLeft = scroll_left;
            gantt.$container.scrollTop = scroll_top;
            return [];
        }

        gantt.setup_dependencies();
        gantt.rerender_preserving_scroll();
        return gantt.tasks
            .map((task) => task.id)
            .filter((id) => changed_ids.includes(id));
    } catch (error) {
        rollback();
        throw error;
    }
}

/**
 * Build the ordered change records handed to on_schedule_change.
 */
export function build_changes(gantt, changed_ids) {
    return changed_ids.map((id) => {
        const task = gantt.get_task(id);
        return {
            id,
            start: task.start,
            end: public_end(task),
            dependencies: [...task.dependencies],
        };
    });
}
