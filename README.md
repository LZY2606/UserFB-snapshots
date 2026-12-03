# Extension workbench

This export includes the original Architect production module and the original calculator database plugin. Both use only Node standard modules. The local package metadata removes development commands and dependencies; the production code is unchanged.

Run `node task_support/baseline.cjs`. It resolves plugin metadata through the real synchronous and asynchronous paths, starts a service consumer before its provider in the input configuration, uses the real memory database, loads an additional consuming plugin, and demonstrates that a group node is rejected before setup. It only verifies existing behavior.

The future regression file is `tests/grouped-services.cjs`, exporting asynchronous `run(check)`. Run `node task_support/run-target.cjs`; a completion message and a positive assertion count are required. The requested future example is `node examples/grouped-services.cjs`. Neither file implements new behavior in this initial export.
