# ReDoS budget regression: retry and subexpression-call exhaustion

This document describes the C regression under `test/redos_budget.c`
(supporting generator/reference in `test/redos_model.c`,
`test/redos_model.h`), the mutation check in `test/redos_mutations.sh`, and
what those tests do and do not prove about Oniguruma's resource limits.

The suite is driven by `checks/budget_driver.c` through
`int redos_budget_case(const char *group, unsigned seed, int case_id)`.
Assertions are recorded with the `BUDGET_CHECK` macro from
`checks/budget_check.h` at the point of comparison.

## Scope

Only the limits the library already exposes are exercised:

* per-match retry limit, `onig_set_retry_limit_in_match_of_match_param`
  (`RETRY_LIMIT_IN_MATCH_OVER`, `-17`);
* per-search retry limit, `onig_set_retry_limit_in_search_of_match_param`
  (`RETRY_LIMIT_IN_SEARCH_OVER`, `-18`);
* global subexpression call limit, `onig_set_subexp_call_limit_in_search`
  (`SUBEXP_CALL_LIMIT_IN_SEARCH_OVER`, `-19`).

No new budget API is added, no literal prefiltering or search accelerator is
implemented, and the library's production behaviour is not changed. The tests
only use the in-tree sources, the local C compiler and CMake.

Ranges: ASCII only, no `ignorecase`, no UTF-8. Nesting depth at most 5 for
the generated families, text at most 32 bytes, and ambiguous-repeat bodies use
non-empty fragments of at most 10 bytes.

## Generation

Two kinds of inputs are used. Both start from a small structured grammar, not
from random strings, and every compiled pattern is checked before it is used.

### Generated families (seed and case select a parameter point)

1. **Ambiguous repeat.** An alternation of ordered branches with a common
   prefix (`a|aa`, `aa|a`, `a|aa|aaa`), wrapped in an ordinary capture and
   repeated with varied bounds (`{1,3}`, `{2,5}`, greedy or lazy), followed by
   a rejecting literal. Text is an `a`-run with an optional `b` prefix and a
   final byte chosen so the rejecting tail can never be satisfied.
2. **Subexpression calls.** The same branch body is named (`(?<g1>...)`) and
   the repeated part is `\g<g1>` calls, so the number of CALL executions
   tracks the number of decomposition attempts.
3. **Finite recursion.** A named group `g1 = a (call)? b` that only recurses
   after consuming a character, followed by a rejecting tail.

Text lengths, branch order, repeat bounds, greediness, and the rejecting
suffix all vary. The candidate start positions are exactly the text positions
whose byte is `a` (the only byte any generated body can begin with); the
text's final byte is never `a`, so every start fails.

### Bound-first filtering

`checks/budget_inputs.tsv` is only a seed list of hand-written inputs; it is
not treated as full coverage. The real coverage comes from the generator
below, whose structures are produced for every case and both directions.

Each generated structure carries a conservative branch-attempt bound computed
by `rm_bound`: alternations sum their branches, concatenations sum their
children, bounded repeats multiply the body by the upper bound, and a
recursive CALL is charged the text length (a generated recursive body always
consumes a character). The bound is saturated at 65537. Structures whose bound
exceeds 65536 are discarded **before** the engine runs them, so the test never
depends on "run it and see if it hangs".

### Reference

The finite reference (`rm_ref_match`, `rm_ref_search`) enumerates the ordered
decompositions of the generated grammar directly:

* alternatives are tried in written order;
* greedy repeats try the longest count first, lazy repeats the shortest;
* a CALL expands the named body;
* ordinary captures are recorded at the point the group closes, with the
  usual backtracking restore.

It uses no Oniguruma region or search result. On success it reports the end
offset and every numbered capture; for CALL patterns it also counts call
executions (including ones later backtracked). The corpus group checks the
reference against the engine at every start offset and in both search
directions, so the model is not taken on faith.

### Hand-computed examples (also asserted)

| pattern | text | match | capture |
|---|---|---|---|
| `(?{R})(a|aa)+\z` | `aaaa` | 0..4 | group 1 = 3..4 (greedy takes `aa`,`aa`) |
| `(?{R})(a|aa)\z` | `aa` | 0..2 | group 1 = 0..2 (branch `a` fails at `\z`) |
| `(?{R})(?<g>a|aa)\g<g>\z` | `aaa` | 0..3 | group 1 = 1..3 |
| `(?{R})((a|aa)+)\z` | `aaa` | 0..3 | group 1 = 0..3, group 2 = 2..3 |
| `(?{R})(?<g>a(?:\g<g>)?b)\z` | `aabb` | 0..4 | group 1 = 0..4 (nested return) |
| `(?{R})(?<g>a(?:\g<g>)?b)\z` | `ab` | 0..2 | group 1 = 0..2 (call retracted) |

The generated corpus additionally covers ordinary captures inside the
ambiguous body, e.g. `(?{R})(?:((?:a|aa))){1,3}?\!` on `aaaaaaa!`.

## Callout observation

Every generated pattern begins with the observation-only contents callout
`(?{R})`; call families also put `(?{C})` at the head of the called body. The
callout reads `onig_get_start_by_callout_args` (and the contents) and records
the reached match start; it never fails, skips, or consumes any budget. The
engine's actual start sequence is therefore known from the VM, not inferred
from printed success text. The driver also asserts that the head callout is
reached exactly once per `onig_match` attempt, at the requested offset, and
that the body callout is positive whenever the reference executed a call.

The start sequence is fully explained by the generated structure: the driver
computes the candidate list (`a` positions, forward or reverse) and requires
the observed sequence to be that list, or its prefix up to a successful start.

## Budget composition

The central point is that a whole search can exceed a budget even when every
individual start is cheap. For each generated non-matching structure and each
direction the driver:

1. probes each candidate start with `onig_match_with_param`, using a finite
   threshold search, to obtain:
   * `N[i]` — the retry consumption at start `i` (the largest non-zero match
     limit at which the attempt still aborts locally, or equivalently the
     smallest limit at which it completes);
   * `C[i]` — the smallest global CALL limit at which the attempt at start `i`
     completes;
2. composes those per-start costs itself, in start order, to predict the
   abort start and error code of `onig_search_with_param`;
3. runs the search and compares the actual abort start, the actual start
   sequence, and the error code.

The reference never runs a second whole-search to obtain the answer, and the
test does not merely show "limits are faster".

The endpoint rules are asserted directly on the first candidate:

* a retry limit of `N` aborts, `N+1` completes (the non-zero match limit is
  inclusive);
* the remaining search quota acts as the effective match limit, producing
  `-18`; a quota of `N` aborts and `N+1` completes;
* zero match limit with zero search limit is unlimited.

### Cross-start retry exhaustion

With `L = max(N)+1` (so every local match fits) and `S = sum(N)-1`, every
start is locally fine but the cumulative total is not. The search must return
`ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER` at the predicted start. Removing the
search quota (`S = 0`) lets the same match limit finish the search, proving
the quota is what stopped it.

### Cross-start CALL exhaustion

With `K = sum(C)-1`, every start's own CALL count fits under `K`, but the
global counter accumulates across starts. The search must return
`ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER` at the predicted start. Removing
the global limit lets the same search finish.

### Combined limits

When both retry limits are active, the test checks that:

* shrinking the total quota moves the abort earlier or changes the error to
  `-18`;
* when the total quota reaches exactly the local limit at the same step, both
  expire together and the error is attributed to the local limit (`-17`);
* when the total quota is one smaller at that step, the local match could
  have finished but the search quota cannot, so the error is `-18`.

Call retries remain local: the calls group also drives a tight search quota
and requires a retry error (`-18`), never a CALL error.

## Recursion

The corpus group asserts a normal nested return and a call that is retracted
after its enclosing branch fails (`(?{R})(?<g>a(?:\g<g>)?b(?{C}))\z` on
`aabb` and on `ab`), and a call re-entered after backtracking
(`(?{R})(?<g>a(?:\g<g>)?b(?{C}))(?:\g<g>)?` on `aabbb`). The in-body callout
proves the VM reached the called body. The generated recursive family is
additionally checked per start against the reference, so both normal returns
and completely failing attempts are covered. The subexpression nest limit is
never raised.

## Full range and direction

Both forward searches (`onig_search_with_param(reg, s, e, s, e, ...)`) and
backward searches (`(reg, s, e, e, s, ...)`) are exercised. The candidate
list is reversed for backward searches. Structures are chosen so that the
search optimiser does not skip candidate starts: the body begins with an
alternation, not a literal prefix, so all candidate `a` positions are visited.
The test asserts the observed start sequence equals the candidate list (or its
prefix up to success), which would fail if starts were skipped.

## Reuse after a budget error

After a budget error the reuse group takes the **same** `OnigRegex`,
`OnigMatchParam` and `OnigRegion` and runs a known-good text that the
independent reference accepts. The resulting match position and all captures
must equal a fresh-object run's. It also alternates two parameter objects with
different limits and runs the success/error sequence in both orders,
requiring identical outcomes. New parameter objects must carry clean defaults
after a tiny global CALL setting was installed and restored. The global CALL
setting is always restored after each sequence. No assertion requires the
region to hold valid captures after an error; the check is that the next
successful call is correct.

## Reduction and replay

For the cross-start retry and CALL samples, the suite reduces the structure
(drop `a` bytes from the text, lower repeat bounds, drop a branch) while
preserving the error category, the first difference, and at least two visited
starts. Limits are re-derived from each reduced structure, and the attempt
count is bounded (16). Both the original sample and the reduced runnable
sample are printed, and the reduced sample is re-run: the abort code,
first-difference index and cross-start nature must recur.

The reduced sample can also be written to `$REDOS_WITNESS_FILE`. Setting
`$REDOS_WITNESS_REPLAY` runs the saved pattern/text through the same entry
point (`redos_budget_case`), re-derives limits, and asserts that the recorded
first difference recurs. This is used by the mutation check, so a witness is
replayed on the *mutated* build independently.

On a mismatch the driver prints the group, seed, case, generated structure,
explicit-length pattern and text, direction, limits, per-start consumption,
actual start sequence, prediction, actual code, and first difference.

## Mutation check

`test/redos_mutations.sh` builds isolated source copies and reuses the same
test entry point. It checks two plausible real regressions:

1. **Search-retry accumulation dropped.** In `match_at`
   (`src/regexec.c`), `msa->retry_limit_in_search_counter +=
   retry_in_match_counter;` is removed. The `search` group then sees the
   search finish with `-1` (or a later start) where `-18` at a specific start
   was predicted, and rejects it.
2. **CALL counter reset per match attempt.** At the top of `match_at`,
   `msa->subexp_call_in_search_counter = 0;` is inserted, so the global CALL
   counter becomes per-start. The `calls` group then sees `-1` where `-19` at
   a cross-start boundary was predicted, and rejects it.

For each variant the script records the patch, configure/build/link logs,
stdout, stderr and exit codes, and verifies that the unmodified library passes
all four groups and that the baseline witness still succeeds. A compile
failure, missing file, zero-assertion run, skip, early exit, signal or timeout
is never treated as a detection. Each detected variant is also reduced and its
saved witness replayed. Outputs are under `.budget-mutations/`.

Run:

```sh
bash checks/run.sh baseline
bash checks/run.sh target
bash test/redos_mutations.sh
```

## Actual coverage and limits of the conclusion

Covered: bounded ambiguous repeats over `a`/`aa`/`aaa`, their named-call
versions, finite right recursion that consumes before recurring, forward and
backward searches, per-start retry and CALL costs, cross-start composition,
combined retry limits and tie error attribution, parameter/region reuse, and
two real mutation detections.

Not covered: unbounded recursion that can loop without consuming input,
UTF-8 or case-insensitive classes, lookaround-heavy grammars, POSIX API
paths, the time limit, `onig_regset`, and multi-threaded sharing of a match
parameter. The retry numbers are specific to the pinned build
(`Oniguruma 6.9.10`, ASCII, default syntax); the reference recomputes them from
the generated structure rather than hard-coding a build's constants, but a
different engine version may legitimately consume a different number of
retries. The conclusion is conditional on those limits being present and
enforced as the suite observes; the mutation check exists to show the suite
would notice two concrete ways they could silently stop working.
