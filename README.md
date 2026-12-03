<div align="center" markdown="1">
    <img src=".github/gantt-logo.jpg" width="80">
    <h1>Frappe Gantt</h1>

**A modern, configurable, Gantt library for the web.**

</div>

![Hero Image](.github/hero-image.png)

## Frappe Gantt

Gantt charts are bar charts that visually illustrate a project's tasks, schedule, and dependencies. With Frappe Gantt, you can build beautiful, customizable, Gantt charts with ease.

You can use it anywhere from hobby projects to tracking the goals of your team at the worksplace.

[ERPNext](https://erpnext.com/) uses Frappe Gantt.

### Motivation

We needed a Gantt View for ERPNext. Surprisingly, we couldn't find a visually appealing Gantt library that was open source - so we decided to build it. Initially, the design was heavily inspired by Google Gantt and DHTMLX.

### Key Features

-   **Customizable Views**: customize the timeline based on various time periods - day, hour, or year, you have it. You can also create your own views.
-   **Ignore Periods**: exclude weekends and other holidays from your tasks' progress calculation.
-   **Configure Anything**: spacing, edit access, labels, you can control it all. Change both the style and functionality to meet your needs.
-   **Multi-lingual Support**: suitable for companies with an international base.

## Usage

Install with:

```bash
npm install frappe-gantt
```

Include it in your HTML:

```html
<script src="frappe-gantt.umd.js"></script>
<link rel="stylesheet" href="frappe-gantt.css" />
```

Or from the CDN:

```html
<script src="https://cdn.jsdelivr.net/npm/frappe-gantt/dist/frappe-gantt.umd.js"></script>
<link
    rel="stylesheet"
    href="https://cdn.jsdelivr.net/npm/frappe-gantt/dist/frappe-gantt.css"
/>
```

Start using Gantt:

```js
let tasks = [
  {
    id: '1',
    name: 'Redesign website',
    start: '2016-12-28',
    end: '2016-12-31',
    progress: 20
  },
  ...
]
let gantt = new Gantt("#gantt", tasks);

// Use .refresh to update the chart
gantt.tasks.append(...)
gantt.tasks.refresh()
```

### Configuration

Frappe Gantt offers a wide range of options to customize your chart.

| **Option**               | **Description**                                               | **Possible Values**                                                                                                                                                           | **Default**                                         |
| ------------------------ | ------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------- |
| `arrow_curve`            | Curve radius of arrows connecting dependencies.               | Any positive integer.                                                                                                                                                         | `5`                                                 |
| `auto_move_label`        | Move task labels when user scrolls horizontally.              | `true`, `false`                                                                                                                                                               | `false`                                             |
| `bar_corner_radius`      | Radius of the task bar corners (in pixels).                   | Any positive integer.                                                                                                                                                         | `3`                                                 |
| `bar_height`             | Height of task bars (in pixels).                              | Any positive integer.                                                                                                                                                         | `30`                                                |
| `container_height`       | Height of the container.                                      | `auto` - dynamic container height to fit all tasks - _or_ any positive integer (for pixels).                                                                                  | `auto`                                              |
| `column_width`           | Width of each column in the timeline.                         | Any positive integer.                                                                                                                                                         | 45                                                  |
| `date_format`            | Format for displaying dates.                                  | Any valid JS date format string.                                                                                                                                              | `YYYY-MM-DD`                                        |
| `upper_header_height`    | Height of the upper header in the timeline (in pixels).       | Any positive integer.                                                                                                                                                         | `45`                                                |
| `lower_header_height`    | Height of the lower header in the timeline (in pixels).       | Any positive integer.                                                                                                                                                         | `30`                                                |
| `snap_at`                | Snap tasks at particular intervel while resizing or dragging. | Any _interval_ (see below)                                                                                                                                                    | `1d`                                                |
| `infinite_padding`       | Whether to extend timeline infinitely when user scrolls.      | `true`, `false`                                                                                                                                                               | `true`                                              |
| `holidays`               | Highlighted holidays on the timeline.                         | Object mapping CSS colors to holiday types. Types can either be a) 'weekend', or b) array of _strings_ or _date objects_ or _objects_ in the format `{date: ..., label: ...}` | `{ 'var(--g-weekend-highlight-color)': 'weekend' }` |
| `is_weekend`             | Determines whether a day is a weekend                         | Function                                                                                                                                                                      | `(d) => d.getDay() === 0 \|\| d.getDay() === 6`     |
| `ignore`                 | Ignored areas in the rendering                                | `weekend` _or_ Array of strings or date objects (`weekend` can be present to the array also).                                                                                 | `[]`                                                |
| `language`               | Language for localization.                                    | ISO 639-1 codes like `en`, `fr`, `es`.                                                                                                                                        | `en`                                                |
| `lines`                  | Determines which grid lines to display.                       | `none` for no lines, `vertical` for only vertical lines, `horizontal` for only horizontal lines, `both` for complete grid.                                                    | `both`                                              |
| `move_dependencies`      | Whether moving a task automatically moves its dependencies.   | `true`, `false`                                                                                                                                                               | `true`                                              |
| `padding`                | Padding around task bars (in pixels).                         | Any positive integer.                                                                                                                                                         | `18`                                                |
| `popup_on`               | Event to trigger the popup display.                           | `click` _or_ `hover`                                                                                                                                                          | `click`                                             |
| `readonly_progress`      | Disables editing task progress.                               | `true`, `false`                                                                                                                                                               | `false`                                             |
| `readonly_dates`         | Disables editing task dates.                                  | `true`, `false`                                                                                                                                                               | `false`                                             |
| `readonly`               | Disables all editing features.                                | `true`, `false`                                                                                                                                                               | `false`                                             |
| `scroll_to`              | Determines the starting point when chart is rendered.         | `today`, `start`, `end`, or a date string.                                                                                                                                    | `today`                                             |
| `show_expected_progress` | Shows expected progress for tasks.                            | `true`, `false`                                                                                                                                                               | `false`                                             |
| `today_button`           | Adds a button to navigate to today’s date.                    | `true`, `false`                                                                                                                                                               | `true`                                              |
| `view_mode`              | The initial view mode of the Gantt chart.                     | `Day`, `Week`, `Month`, `Year`.                                                                                                                                               | `Day`                                               |
| `view_mode_select`       | Allows selecting the view mode from a dropdown.               | `true`, `false`                                                                                                                                                               | `false`                                             |

Apart from these ones, two options - `popup` and `view_modes` (plural, not singular) - are available. They have "sub"-APIs, and thus are listed separately.

#### View Mode Configuration

The `view_modes` option determines all the available view modes for the chart. It should be an array of objects.

Each object can have the following properties:

-   `name` (string) - the name of view mode.
-   `padding` (interval) - the time above.
-   `step` - the interval of each column
-   `lower_text` (date format string _or_ function) - the format for text in lower header. Blank string for none. The function takes in `currentDate`, `previousDate`, and `lang`, and should return a string.
-   `upper_text` (date format string _or_ function) - the format for text in upper header. Blank string for none. The function takes in `currentDate`, `previousDate`, and `lang`, and should return a string.
-   `upper_text_frequency` (number) - how often the upper text has a value. Utilized in internal calculation to improve performance.
-   `thick_line` (function) - takes in `currentDate`, returns Boolean determining whether the line for that date should be thicker than the others.

Three other options allow you to override general configuration for this view mode alone:

-   `date_format`
-   `column_width`
-   `snap_at`
    For details, see the above table.

#### Popup Configuration

`popup` is a function. If it returns

-   `false`, there will be no popup.
-   `undefined`, the popup will be rendered based on manipulation within the function
-   a HTML string, the popup will be that string.

The function receives one object as an argument, containing:

-   `task` - the task as an object
-   `chart` - the entire Gantt chart
-   `get_title`, `get_subtitle`, `get_details` (functions) - get the relevant section as a HTML node.
-   `set_title`, `set_subtitle`, `set_details` (functions) - take in the HTML of the relevant section
-   `add_action` (function) - accepts two parameters, `html` and `func` - respectively determining the HTML of the action and the callback when the action is pressed.

### API

Frappe Gantt exposes a few helpful methods for you to interact with the chart:

| **Name**            | **Description**                                       | **Parameters**                                                                                                                                                               |
| ------------------- | ----------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `.update_options`   | Re-renders the chart after updating specific options. | `new_options` - object containing new options.                                                                                                                               |
| `.change_view_mode` | Updates the view mode.                                | `view_mode` - Name of view mode _or_ view mode object (see above) and `maintain_pos` - whether to go back to current scroll position after rerendering, defaults to `false`. |
| `.scroll_current`   | Scrolls to the current date                           | No parameters.                                                                                                                                                               |
| `.update_task`      | Re-renders a specific task bar alone                  | `task_id` - id of task and `new_details` - object containing the task properties to be updated.                                                                              |
| `.schedule_tasks`   | Atomically reschedules several tasks and their successors. | `edits` - array of `{ id, start?, end?, dependencies? }` objects (see below).                                                                                  |

#### Batch scheduling with `schedule_tasks`

`schedule_tasks(edits)` applies several task changes in one atomic,
dependency-aware submission. Each edit targets an existing task by `id` and may
contain any of:

-   `start` / `end`: `YYYY-MM-DD` strings. `end` is **inclusive** of that day.
-   `dependencies`: an array of predecessor task ids (the full replacement list
    for that task).

The whole batch is validated against the **final** synthesized dependency graph
before anything is recomputed, so the order of the edits never affects the
result and intermediate states can never be observed. All edited tasks and
every successor reachable from them in the final graph are recalculated; every
other task is left untouched.

```js
// Move A and rewire C in one transaction; B, C and D move through the graph.
const changed = gantt.schedule_tasks([
    { id: 'A', start: '2026-12-04' },
    { id: 'C', dependencies: ['B'] },
]);
// -> ['A', 'B', 'C', 'D'] in original task order
```

Scheduling rules:

-   The component's `ignore` setting is used as the working-day calendar,
    whether it is `'weekend'`, an array of explicit dates, or a function.
-   A task's **workload** is the count of non-ignored days from its start
    through its inclusive end. Without an `end` in the edit, the task keeps the
    workload it had before the batch; with an `end`, the workload is recomputed
    from the provided (or current) `start` to that `end`. Workload is always
    greater than zero.
-   A task's start is the first working day on or after its requested (or
    current) start that is also after every predecessor's end. Each task keeps
    its own workload, so a join node waits for all of its predecessors instead
    of the whole successor set shifting by the same distance.
-   Tasks only ever move **later**: removing an edge never pulls a successor
    earlier, and requesting an earlier start does not move a task backwards.
-   Day stepping uses local civil dates (not fixed 24-hour intervals), so
    daylight-saving transitions are handled correctly.

On success it returns the ids (in original task order) whose dates or
dependencies actually changed, and fires `on_schedule_change(changes)` exactly
once. `changes` is the same id order, each entry being the final
`{ id, start, end, dependencies }`. An empty edit list, or a batch that changes
nothing, returns `[]` and does not call the callback. Per-task
`on_date_change` is not emitted by scheduling.

```js
const gantt = new Gantt('#gantt', tasks, {
    on_schedule_change: (changes) => {
        // the chart, its bars/arrows and dependency_map are already updated
        persist(changes);
    },
});
```

Validation failures throw an `Error` whose `code` is one of:

| `code`               | Cause                                                                                |
| -------------------- | ------------------------------------------------------------------------------------ |
| `SCHEDULE_INPUT`     | Unknown/duplicate task id, unknown/duplicate/self dependency, illegal date, or start later than end. |
| `SCHEDULE_CYCLE`     | The final dependency graph contains a cycle.                                         |
| `SCHEDULE_CALENDAR`  | No working day could be found within 3660 calendar days of a search start.           |

A failed batch is fully atomic: every public and internal task field,
`dependency_map`, the rendered SVG, the scroll position and the callback count
are exactly as they were before the call.

`update_task(id, details)` shares this submission path whenever `details`
contains a `start`, `end` or `dependencies` key (so a single-task edit gets the
same calendar and dependency handling). Plain fields such as `name` or
`progress` keep the original behavior of updating and refreshing just that one
bar:

```js
gantt.update_task('A', { start: '2026-12-04' }); // scheduled + propagated
gantt.update_task('A', { progress: 60 });        // local bar update, unchanged
```


## Development Setup

If you want to contribute enhancements or fixes:

1. Clone this repo.
2. `cd` into project directory.
3. Run `pnpm i` to install dependencies.
4. `pnpm run build` to build files - or `pnpm run build-dev` to build and watch for changes.
5. Open `index.html` in your browser.
6. Make your code changes and test them.

<br />
<br />
<div align="center" style="padding-top: 0.75rem;">
	<a href="https://frappe.io" target="_blank">
		<picture>
			<source media="(prefers-color-scheme: dark)" srcset="https://frappe.io/files/Frappe-white.png">
			<img src="https://frappe.io/files/Frappe-black.png" alt="Frappe Technologies" height="28"/>
		</picture>
	</a>
</div>
