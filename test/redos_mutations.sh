#!/usr/bin/env bash
#
# redos_mutations.sh - prove that the budget regression rejects two plausible
# regressions in the resource-exhaustion guards, using isolated source copies.
#
#   variant 1 (search-retry-forgotten): the per-match retry counter is no
#     longer added to the running search counter when a match attempt ends.
#     A search can then burn an unbounded total of retries while every local
#     match still respects the match limit.  The "search" group must reject
#     this with ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER (or a later abort start).
#
#   variant 2 (call-counter-reset): the subexpression CALL counter is reset at
#     the start of every match attempt, so it becomes per-start instead of
#     per-search.  The "calls" group must reject this with
#     ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER (or a later abort start).
#
# Every copy is built from scratch, reuses the same test entry point, and must
# still complete ordinary successful matches (the baseline witness and the
# corpus success checks).  Compile failures, missing files, zero assertions,
# skips, early exits, signals and timeouts do not count as detections.

set -euo pipefail

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

seed=${BUDGET_MUTATION_SEED:-2677}
deadline=${BUDGET_MUTATION_TIMEOUT:-900}
log_root=${BUDGET_MUTATION_LOG_DIR:-$repo_root/.budget-mutations}
work_root=$(mktemp -d "${TMPDIR:-/tmp}/onig-mut.XXXXXX")
rm -rf "$log_root"
mkdir -p "$log_root"
log_root=$(cd "$log_root" && pwd)
trap 'rm -rf "$work_root"' EXIT

pass=0
fail=0

say() { printf '%s\n' "$*"; }
note() { printf '%s\n' "$*" >>"$1"; }

record() {
  local dir=$1 label=$2 rc=$3
  printf '%s\n' "$rc" >"$dir/$label.exit"
}

# Build and run the shared entry point in a source tree.  $1 = tree root,
# $2 = log dir, $3 = label prefix.  Sets the globals build_ok / target_ok.
build_and_run() {
  local tree=$1 dir=$2 label=$3
  local b="$dir/build"
  local rc=0
  rm -rf "$b"
  ( cd "$tree" && cmake -S . -B "$b" -DBUILD_SHARED_LIBS=OFF -DBUILD_TEST=ON \
        -DINSTALL_DOCUMENTATION=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5 ) \
      >"$dir/configure.stdout" 2>"$dir/configure.stderr" || rc=$?
  record "$dir" configure "$rc"
  if [[ $rc -ne 0 ]]; then build_ok=0; return 0; fi
  rc=0
  ( cd "$tree" && cmake --build "$b" --target onig -j 4 ) \
      >"$dir/build.stdout" 2>"$dir/build.stderr" || rc=$?
  record "$dir" build "$rc"
  if [[ $rc -ne 0 ]]; then build_ok=0; return 0; fi
  rc=0
  ( cd "$tree" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$b" \
        checks/budget_driver.c test/redos_budget.c test/redos_model.c \
        "$b/libonig.a" -o "$dir/$label" ) \
      >"$dir/link.stdout" 2>"$dir/link.stderr" || rc=$?
  record "$dir" link "$rc"
  if [[ $rc -ne 0 ]]; then build_ok=0; return 0; fi
  build_ok=1

  # Baseline witness: the library must still match the baseline pattern.
  rc=0
  ( cd "$tree" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$b" checks/witness.c \
        "$b/libonig.a" -o "$dir/witness" ) \
      >"$dir/witness-link.stdout" 2>"$dir/witness-link.stderr" || rc=$?
  record "$dir" witness-link "$rc"
  if [[ $rc -eq 0 ]]; then
    rc=0
    "$dir/witness" >"$dir/witness.stdout" 2>"$dir/witness.stderr" || rc=$?
    record "$dir" witness "$rc"
  fi
}

# Run one test group (with a wall-clock guard) and require a concrete budget
# rejection: a CASE_FAIL together with a BUDGET_DIFF whose predicted code is
# the expected one and whose actual code differs (first_diff=-1).
# Signals and timeouts are never accepted as detections.
run_group() {
  local dir=$1 label=$2 group=$3 expect=$4
  local out="$dir/$label.stdout" err="$dir/$label.stderr"
  local rc=0 pid timer
  ( "$dir/target-$group" --seed "$seed" --group "$group" \
      >"$out" 2>"$err" ) &
  pid=$!
  timer=0
  while kill -0 "$pid" 2>/dev/null; do
    sleep 1
    timer=$((timer + 1))
    if [[ $timer -ge $deadline ]]; then
      kill -TERM "$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
      printf '%s\n' 124 >"$dir/$label.exit"
      group_rc=124
      group_saw_expect=0
      say "MUTATION_TIMEOUT group=$group"
      return 0
    fi
  done
  wait "$pid" || rc=$?
  printf '%s\n' "$rc" >"$dir/$label.exit"
  group_rc=$rc
  group_saw_expect=0
  if [[ $rc -ge 128 ]]; then
    return 0
  fi
  if grep -q "CASE_FAIL" "$out" "$err" &&
     grep -q "BUDGET_DIFF" "$out" &&
     grep -q "PREDICT code=$expect " "$out" &&
     grep -q "first_diff=-1" "$out"; then
    group_saw_expect=1
  fi
}

# Copy the repository (without build artefacts or the mutation logs) into a
# fresh directory.  The copy is the isolated source tree patches apply to.
make_tree() {
  local dest=$1
  mkdir -p "$dest"
  ( cd "$repo_root" && tar -cf - \
      --exclude=.git --exclude=.budget-logs --exclude=.budget-mutations \
      --exclude=.scratch --exclude=build . ) | ( cd "$dest" && tar -xf - )
}

# Append the exact anchors used by both variants so a later upstream edit
# fails loudly instead of silently patching nothing.
require_anchor() {
  local file=$1 needle=$2
  if ! grep -qF "$needle" "$file"; then
    say "MUTATION_ANCHOR_MISSING $file"
    return 1
  fi
  return 0
}

# ---------------------------------------------------------------- baseline --
say "MUTATION_BASELINE root=$repo_root seed=$seed"
base="$work_root/base"
make_tree "$base"
d="$log_root/baseline"
mkdir -p "$d"
build_ok=0
build_and_run "$base" "$d" baseline
if [[ $build_ok -ne 1 ]]; then
  say "MUTATION_FAIL baseline-build"
  exit 1
fi
# The unmodified library must pass every group.
all_ok=1
for g in corpus search calls reuse; do
  rc=0
  ( cd "$base" && "$d/baseline" --seed "$seed" --group "$g" ) \
      >"$d/baseline-$g.stdout" 2>"$d/baseline-$g.stderr" || rc=$?
  printf '%s\n' "$rc" >"$d/baseline-$g.exit"
  if [[ $rc -ne 0 ]]; then
    all_ok=0
    say "MUTATION_FAIL baseline group=$g rc=$rc"
  fi
done
# The baseline witness must succeed.
if ! grep -q "ONIG_BUDGET_BASELINE_OK" "$d/witness.stdout" 2>/dev/null; then
  all_ok=0
  say "MUTATION_FAIL baseline witness"
fi
if [[ $all_ok -ne 1 ]]; then
  say "MUTATION_BASELINE_BROKEN"
  exit 1
fi
say "MUTATION_BASELINE_OK"
pass=$((pass + 1))

# ------------------------------------------------------ variant 1: retry ----
v1="$work_root/retry"
make_tree "$v1"
d="$log_root/search-retry-forgotten"
mkdir -p "$d"
cp "$v1/src/regexec.c" "$d/regexec.c.orig"
if ! require_anchor "$v1/src/regexec.c" \
    'msa->retry_limit_in_search_counter += retry_in_match_counter;'; then
  say "MUTATION_FAIL retry-anchor"
  exit 1
fi
python3 - "$v1/src/regexec.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = "    msa->retry_limit_in_search_counter += retry_in_match_counter;\n"
new = "    /* variant: search retry accumulation dropped */\n"
assert s.count(old) == 1, "retry anchor not unique"
open(p, "w").write(s.replace(old, new))
PY
cp "$v1/src/regexec.c" "$d/regexec.c.patch"
build_ok=0
build_and_run "$v1" "$d" retry
if [[ $build_ok -ne 1 ]]; then
  say "MUTATION_FAIL retry-build"
  fail=$((fail + 1))
else
  ( cd "$v1" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$d/build" \
        checks/budget_driver.c test/redos_budget.c test/redos_model.c \
        "$d/build/libonig.a" -o "$d/target-search" ) \
      >"$d/search-link.stdout" 2>"$d/search-link.stderr"
  ( cd "$v1" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$d/build" \
        checks/budget_driver.c test/redos_budget.c test/redos_model.c \
        "$d/build/libonig.a" -o "$d/target-witness" ) \
      >"$d/corpus-link.stdout" 2>"$d/corpus-link.stderr"
  # The variant must still complete a normal successful match.
  witness_rc=0
  "$d/target-witness" --seed "$seed" --group corpus --case 0 \
      >"$d/witness-group.stdout" 2>"$d/witness-group.stderr" || witness_rc=$?
  printf '%s\n' "$witness_rc" >"$d/witness-group.exit"
  # The search group must reject the defect with a concrete budget error.
  run_group "$d" search search -18
  if [[ $group_saw_expect -eq 1 && $witness_rc -eq 0 ]]; then
    say "MUTATION_DETECTED retry group=search rc=$group_rc witness_rc=$witness_rc"
    pass=$((pass + 1))
    # Reduce the failing sample, save it, and replay it through the same
    # entry point.  A detection only counts if the replay reproduces the
    # recorded first difference.
    witness_file="$d/witness.txt"
    REDOS_WITNESS_FILE="$witness_file" \
      "$d/target-search" --seed "$seed" --group search --case 0 \
        >"$d/reduce.stdout" 2>"$d/reduce.stderr" || true
    if grep -q "REDUCE_END" "$d/reduce.stdout" &&
       grep -q "REDUCED_PATTERN" "$d/reduce.stdout" &&
       grep -q "BUDGET_DIFF" "$d/reduce.stdout" "$d/reduce.stderr" &&
       [[ -s "$witness_file" ]]; then
      replay_rc=0
      REDOS_WITNESS_REPLAY="$witness_file" \
        "$d/target-search" --seed "$seed" --group search --case 0 \
          >"$d/replay.stdout" 2>"$d/replay.stderr" || replay_rc=$?
      printf '%s\n' "$replay_rc" >"$d/replay.exit"
      if [[ $replay_rc -eq 0 ]] && grep -q "REPLAY_OK" "$d/replay.stdout"; then
        say "MUTATION_WITNESS_REPLAYED variant=retry"
      else
        say "MUTATION_WITNESS_REPLAY_FAILED variant=retry"
        fail=$((fail + 1))
        pass=$((pass - 1))
      fi
    else
      say "MUTATION_WITNESS_REDUCE_FAILED variant=retry"
      fail=$((fail + 1))
      pass=$((pass - 1))
    fi
  else
    say "MUTATION_FAIL retry group=search rc=$group_rc"
    fail=$((fail + 1))
  fi
fi

# ------------------------------------------------------ variant 2: calls ----
v2="$work_root/calls"
make_tree "$v2"
d="$log_root/call-counter-reset"
mkdir -p "$d"
cp "$v2/src/regexec.c" "$d/regexec.c.orig"
if ! require_anchor "$v2/src/regexec.c" \
    '  retry_in_match_counter = 0;'; then
  say "MUTATION_FAIL calls-anchor"
  exit 1
fi
python3 - "$v2/src/regexec.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = "  retry_in_match_counter = 0;\n"
new = ("  retry_in_match_counter = 0;\n"
       "#ifdef USE_CALL\n"
       "  /* variant: subexpression CALL counter reset per match attempt */\n"
       "  msa->subexp_call_in_search_counter = 0;\n"
       "#endif\n")
assert s.count(old) == 1, "match_at reset anchor not unique"
open(p, "w").write(s.replace(old, new))
PY
cp "$v2/src/regexec.c" "$d/regexec.c.patch"
build_ok=0
build_and_run "$v2" "$d" calls
if [[ $build_ok -ne 1 ]]; then
  say "MUTATION_FAIL calls-build"
  fail=$((fail + 1))
else
  ( cd "$v2" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$d/build" \
        checks/budget_driver.c test/redos_budget.c test/redos_model.c \
        "$d/build/libonig.a" -o "$d/target-calls" ) \
      >"$d/calls-link.stdout" 2>"$d/calls-link.stderr"
  ( cd "$v2" && cc -std=c11 -DONIG_STATIC -I. -Isrc -I"$d/build" \
        checks/budget_driver.c test/redos_budget.c test/redos_model.c \
        "$d/build/libonig.a" -o "$d/target-witness" ) \
      >"$d/witness-link.stdout" 2>"$d/witness-link.stderr"
  witness_rc=0
  "$d/target-witness" --seed "$seed" --group corpus --case 0 \
      >"$d/witness-group.stdout" 2>"$d/witness-group.stderr" || witness_rc=$?
  printf '%s\n' "$witness_rc" >"$d/witness-group.exit"
  run_group "$d" calls calls -19
  if [[ $group_saw_expect -eq 1 && $witness_rc -eq 0 ]]; then
    say "MUTATION_DETECTED calls group=calls rc=$group_rc witness_rc=$witness_rc"
    pass=$((pass + 1))
    witness_file="$d/witness.txt"
    REDOS_WITNESS_FILE="$witness_file" \
      "$d/target-calls" --seed "$seed" --group calls --case 0 \
        >"$d/reduce.stdout" 2>"$d/reduce.stderr" || true
    if grep -q "REDUCE_END" "$d/reduce.stdout" &&
       grep -q "REDUCED_PATTERN" "$d/reduce.stdout" &&
       grep -q "BUDGET_DIFF" "$d/reduce.stdout" "$d/reduce.stderr" &&
       [[ -s "$witness_file" ]]; then
      replay_rc=0
      REDOS_WITNESS_REPLAY="$witness_file" \
        "$d/target-calls" --seed "$seed" --group calls --case 0 \
          >"$d/replay.stdout" 2>"$d/replay.stderr" || replay_rc=$?
      printf '%s\n' "$replay_rc" >"$d/replay.exit"
      if [[ $replay_rc -eq 0 ]] && grep -q "REPLAY_OK" "$d/replay.stdout"; then
        say "MUTATION_WITNESS_REPLAYED variant=calls"
      else
        say "MUTATION_WITNESS_REPLAY_FAILED variant=calls"
        fail=$((fail + 1))
        pass=$((pass - 1))
      fi
    else
      say "MUTATION_WITNESS_REDUCE_FAILED variant=calls"
      fail=$((fail + 1))
      pass=$((pass - 1))
    fi
  else
    say "MUTATION_FAIL calls group=calls rc=$group_rc"
    fail=$((fail + 1))
  fi
fi

say "MUTATION_LOGS $log_root"
if [[ $fail -ne 0 ]]; then
  say "MUTATION_SUMMARY pass=$pass fail=$fail"
  exit 1
fi
say "MUTATION_SUMMARY pass=$pass fail=$fail"
say "ONIG_BUDGET_MUTATIONS_OK pass=$pass"