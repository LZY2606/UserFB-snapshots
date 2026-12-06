#!/usr/bin/env bash
#
# check_cng_variants.sh -- mutation checks for the independent CNG contract
# suite (tests/cng_contract.c + tests/cng_reference.c).
#
# It builds and runs the SAME task suite in three isolated copies of the
# repository:
#   1. pristine source            -> must pass (TARGET_COMPLETE, all groups);
#   2. variant-root-larger        -> src/cng.c root selection is changed from
#                                    "pick the smaller abs root" to
#                                    "pick the larger abs root";
#   3. variant-seed-reset-subframe2 -> the CNG random seed is reset to
#                                    CNG_DTX_RANDOM_SEED_INIT (11111) at the
#                                    start of the second subframe.
#
# Each mutated copy must COMPILE and then fail on concrete content differences;
# the first mismatch line must be structured CONTENT_MISMATCH with instance,
# frame, subframe, sample/state name and expected/actual values. Build errors,
# crashes before any mismatch or a missing target binary are reported as
# harness failures and are NEVER counted as mutation detections.
#
# The script handles every expected failure explicitly (no global set -e),
# so a variant that fails its suite is a verdict, not a script abort.
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
WORK="$REPO/.cng-variant-work.$$"
COPIES="$WORK/copies"
LOGS="$WORK/logs"
mkdir -p "$COPIES" "$LOGS" "$WORK/tmp" "$WORK/bin"

# Some sandboxed sessions expose a TMPDIR that the OS sandbox refuses to
# write. Force compiler/temp files and run.sh's `mktemp` into the work tree.
export TMPDIR="$WORK/tmp"
export CNG_MKTEMP_DIR="$WORK"
cat > "$WORK/bin/mktemp" <<'WRAPPER'
#!/bin/sh
d="${CNG_MKTEMP_DIR:-$TMPDIR}"
[ -n "$d" ] || d="/tmp"
exec /usr/bin/mktemp "$d/cng-run-XXXXXX"
WRAPPER
chmod +x "$WORK/bin/mktemp"
export PATH="$WORK/bin:$PATH"

NOTE() { printf '%s\n' "$*"; }
FAIL() { printf 'VARIANT_CHECK_ERROR %s\n' "$*" >&2; exit 1; }

# Copy the repository into an isolated directory, excluding build products,
# git state and this script's own work tree.
copy_repo() {
	local dst="$1"
	mkdir -p "$dst"
	if command -v rsync >/dev/null 2>&1; then
		rsync -a \
			--exclude='.task-build' \
			--exclude='.cng-variant-work.*' \
			--exclude='.git' \
			--exclude='*.o' \
			--exclude='*.a' \
			"$REPO"/ "$dst"/ || FAIL "rsync copy to $dst failed"
	else
		cp -R "$REPO/." "$dst/" || FAIL "cp copy to $dst failed"
		rm -rf "$dst/.task-build" "$dst/.git" "$REPO/.cng-variant-work.$$"
	fi
}

# Run task_support/run.sh target inside a copy; return its exit status.
run_suite() {
	local dst="$1" log="$2"
	( cd "$dst" && bash task_support/run.sh target ) >"$log" 2>&1
	return $?
}

# Fail the script if the log shows a toolchain/build problem rather than a
# test content failure.
assert_built_and_ran() {
	local dst="$1" log="$2"
	if grep -qE "(: error:|error: |Error [0-9]+|make(\[[0-9]+\])?: \*\*\*|ld: .*duplicate symbol|cannot find )" "$log"; then
		NOTE "---- build/toolchain output ($log) ----"
		grep -nE "(: error:|error: |Error [0-9]+|make(\[[0-9]+\])?: \*\*\*|ld: |cannot find )" "$log" | head -20 || true
		FAIL "build/toolchain failure in $dst (not a valid mutation detection); see $log"
	fi
	if [ ! -x "$dst/.task-build/target" ]; then
		FAIL "target binary missing in $dst; see $log"
	fi
}

# Extract and validate the first CONTENT_MISMATCH line of a variant log.
# Prints the line on success; returns non-zero with a verdict on failure.
check_first_mismatch() {
	local log="$1" line field
	line="$(grep -m1 '^CONTENT_MISMATCH ' "$log" || true)"
	if [ -z "$line" ]; then
		printf 'NO_CONTENT_MISMATCH'
		return 3
	fi
	for field in 'instance=' 'frame=' 'subframe=' 'sample=' 'name=' 'expected=' 'actual='; do
		case "$line" in
			*"$field"*) ;;
			*)
				printf 'MALFORMED_MISMATCH_LINE missing %s: %s' "$field" "$line"
				return 4
				;;
		esac
	done
	printf '%s' "$line"
	return 0
}

patch_root_larger() {
	local f="$1/src/cng.c"
	[ -f "$f" ] || FAIL "missing $f"
	# Flip the smaller-abs selection to the larger-abs root. The mutated
	# line stays a valid single statement and keeps the same integer types.
	sed -i.bak -e 's|if (ABS(x2)<ABS(Gf)) Gf = x2;|if (ABS(x2)>ABS(Gf)) Gf = x2; /* MUTATION-CNG-VARIANT-LARGER-ROOT */|' "$f" \
		|| FAIL "sed root patch failed"
	grep -q 'MUTATION-CNG-VARIANT-LARGER-ROOT' "$f" || FAIL "root patch marker absent"
	if grep -q 'if (ABS(x2)<ABS(Gf)) Gf = x2;' "$f"; then
		FAIL "root patch did not replace the original selection"
	fi
}

patch_seed_reset() {
	local f="$1/src/cng.c"
	[ -f "$f" ] || FAIL "missing $f"
	# At the top of every subframe iteration the declaration line is the
	# first body statement; append the reset right after it so the second
	# subframe (subframeIndex == L_SUBFRAME == 40) restarts the CNG seed at
	# the documented initial value. Subframe 0 is untouched.
	sed -i.bak -e 's|word16_t gaussianRandomExcitation\[L_SUBFRAME\];|word16_t gaussianRandomExcitation[L_SUBFRAME]; if (subframeIndex != 0) *randomGeneratorSeed = CNG_DTX_RANDOM_SEED_INIT; /* MUTATION-CNG-VARIANT-SEED-RESET */|' "$f" \
		|| FAIL "sed seed patch failed"
	grep -q 'MUTATION-CNG-VARIANT-SEED-RESET' "$f" || FAIL "seed patch marker absent"
}

NOTE "CNG variant verification work dir: $WORK"

# ------------------------------------------------------------------
# 1. Pristine copy: the unchanged suite must pass end to end.
# ------------------------------------------------------------------
PRISTINE="$COPIES/pristine"
PLOG="$LOGS/pristine.log"
copy_repo "$PRISTINE"
NOTE "== pristine source =="
run_suite "$PRISTINE" "$PLOG"
PSTATUS=$?
if [ "$PSTATUS" -ne 0 ]; then
	NOTE "pristine run failed (status $PSTATUS); tail of $PLOG:"
	tail -40 "$PLOG" || true
	FAIL "the contract suite must pass on the normal source"
fi
grep -q '^TARGET_COMPLETE cases=11$' "$PLOG" || FAIL "pristine log lacks TARGET_COMPLETE cases=11"
for g in excitation timeline isolation; do
	grep -Eq "^GROUP ${g} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$PLOG" \
		|| FAIL "pristine log lacks complete $g group marker"
done
grep -q '^BCG729_BASELINE ' "$PLOG" || FAIL "pristine log did not run the original baseline"
NOTE "PRISTINE_PASS"

# ------------------------------------------------------------------
# 2 & 3. Mutated copies: each must compile, run and hit a content diff.
# ------------------------------------------------------------------
run_variant() {
	local name="$1" patchfn="$2"
	local dst="$COPIES/$name" log="$LOGS/$name.log" status line verdict rc
	NOTE "== variant $name =="
	copy_repo "$dst"
	"$patchfn" "$dst"
	run_suite "$dst" "$log"
	status=$?
	assert_built_and_ran "$dst" "$log"
	if [ "$status" -eq 0 ]; then
		FAIL "variant $name: suite unexpectedly PASSED on mutated source (mutation not covered)"
	fi
	verdict="$(check_first_mismatch "$log")"
	rc=$?
	if [ "$rc" -ne 0 ]; then
		NOTE "variant $name did not produce a structured CONTENT_MISMATCH (rc=$rc): $verdict"
		NOTE "---- tail of $log ----"
		tail -40 "$log" || true
		FAIL "variant $name must fail on a concrete CONTENT_MISMATCH, not on build/crash/absence"
	fi
	NOTE "VARIANT_DETECTED $name status=$status"
	NOTE "  first diff: $verdict"
	# The first diff must come from the contract target rather than the
	# baseline (the baseline only runs after a successful target).
	case "$verdict" in
		CONTENT_MISMATCH*) ;;
		*) FAIL "variant $name: unexpected mismatch line: $verdict" ;;
	esac
}

run_variant root-larger-abs patch_root_larger
run_variant seed-reset-subframe2 patch_seed_reset

NOTE ""
NOTE "ALL_VARIANT_CHECKS_OK pristine=PASS root-larger-abs=CONTENT_MISMATCH seed-reset-subframe2=CONTENT_MISMATCH"
NOTE "Logs and isolated copies retained under: $WORK"
exit 0
