# HyperFormula 3.5.0 source workspace

The original src production tree and tsconfig.json are retained. The GPLv3 option in LICENSE.txt is selected; COPYING contains the full GNU GPLv3 text. This workspace uses the public gpl-v3 license setting and does not require a commercial key.

The fixed five-package runtime/build closure is included in node_modules. Use Node.js 18 or later; no npm installation or online service is needed. Run node task_support/build.cjs, then node task_support/baseline.cjs to exercise the original default-cycle and acyclic editing behavior. Source strict checks remain enabled; dependency declaration checking is skipped by tsconfig.task.json.

The requested opt-in iterative calculation is not present. Implement it in the existing graph/evaluator/interpreter paths, add the cases/example described in task_support/README.md, then run node task_support/run-target.cjs. The default mode must retain the original cycle errors.
