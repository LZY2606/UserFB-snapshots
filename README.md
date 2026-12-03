# HyperFormula 3.5.0 source workspace

The original src production tree and tsconfig.json are retained. The GPLv3 option in LICENSE.txt is selected; COPYING contains the full GNU GPLv3 text. This workspace uses the public gpl-v3 license setting and does not require a commercial key.

The fixed five-package runtime/build closure is included in node_modules. Use Node.js 18 or later; no npm installation or online service is needed. Run node task_support/build.cjs, then node task_support/baseline.cjs to exercise the original default-cycle and acyclic editing behavior. Source strict checks remain enabled; dependency declaration checking is skipped by tsconfig.task.json.

## Iterative calculation

Circular references can optionally be resolved with fixed-point iteration instead of
`#CYCLE!`. The feature is opt-in and shares the existing dependency graph, evaluator and
interpreter — no separate formula calculator is involved.

### Configuration

Three `ConfigParams` are accepted by `buildFromArray`, `buildFromSheets`, `buildEmpty` and
`updateConfig`, and are validated with the standard Config parameter checks:

| Option | Default | Validation | Meaning |
| --- | --- | --- | --- |
| `iterativeCalculation` | `false` | boolean | Enables iterative resolution of cyclic strongly connected components. When `false`, every cyclic formula keeps the original `#CYCLE!` behavior. |
| `iterationLimit` | `1000` | positive integer | Maximum number of rounds performed for one cyclic component. |
| `iterationTolerance` | `1e-9` | finite positive number | Convergence threshold for the maximum absolute change between two consecutive rounds. |

Invalid values throw the usual Config errors (for example
`Expected value of type: positive integer for config parameter: iterationLimit`).

### How a cyclic component is evaluated

The dependency graph is still split into strongly connected components (SCCs) with Tarjan's
algorithm. Acyclic formulas keep the ordinary single-pass evaluation; every cyclic SCC is
processed on its own, in dependency order, and downstream formulas only see a component after it
has finished.

For each cyclic SCC:

1. The component starts from an all-zero vector, even after `setCellContents` edits — previously
   stored values are never reused as the first round.
2. In every round all component formulas are evaluated against one immutable snapshot of the
   previous round. Ordinary cell references, `SUM` ranges and the condition/sum ranges of
   `SUMIF`/`SUMIFS` therefore read the same previous-round values regardless of vertex traversal
   order; range and criterion caches are cleared before each round.
3. The round succeeds when the maximum absolute difference between the new and the previous
   values of every member is not greater than `iterationTolerance`. Otherwise another round is
   run, up to `iterationLimit` rounds.

`INDIRECT`/`OFFSET` keep their original behavior: dynamic-reference dependency iteration is not
added (OFFSET is expanded to static references while parsing).

### Failure behavior

The whole component is set to `#CYCLE!` when:

- the component does not converge within `iterationLimit` rounds;
- any member produces a non-numeric or non-finite value, or a formula error;
- the component contains an array formula or a volatile function (such as `RAND`).

The error then propagates to dependent formulas through the existing error propagation rules,
while unrelated components continue to converge normally. Final values are exposed through the
usual cell reads, the exported change list and the column lookup index (for example `MATCH`).

### Regression suite and example

- `test/iterative-calculation.cjs` registers the `rounds`, `ranges`, `edits` and `failure`
  case groups consumed by `task_support/run-cases.cjs`.
- `examples/iterative-calculation.cjs <output-dir>` builds the `A1 = SUM(B1:B2)/2`,
  `B1 = A1/2 + 1` feedback loop, reads the initial values, changes `B2` from `1` to `2` and
  writes `{before:[A1,B1], after:[A1,B1]}` to `iteration.json`, then prints `EXAMPLE_DONE`.
- `node task_support/run-target.cjs` rebuilds the engine, reruns the compatibility baseline,
  the new regression groups and the example routine.

