#!/bin/bash
# check_cng_variants.sh : mutation detector for the CNG numerical contract.
#
# Builds the unmodified sources, then two isolated copies of tests/cng_reference.c
# in which the production-matching behaviour is deliberately changed:
#
#   variant "large_root"   : the quadratic root of larger magnitude is selected
#                            instead of the one of smaller magnitude
#   variant "subframe_seed" : the random generator is re-seeded to 11111 at the
#                            start of the second subframe
#
# The normal source must pass; each variant must compile and then FAIL with a
# real CONTENT_MISMATCH that names the instance / frame / subframe / field and
# the expected vs actual values.  A build error, crash, empty output or missing
# file is NOT a detection and makes this script fail.
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD_DIR=".task-build"
WORK="${TMPDIR:-.}/cng_variants.$$"
mkdir -p "$WORK"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

# Build the library once (same flags as task_support/run.sh target).
cmake -S . -B "$BUILD_DIR" -DBUILD_SHARED_LIBS=OFF -DENABLE_STRICT=OFF \
      -DENABLE_UNIT_TESTS=OFF >/dev/null
cmake --build "$BUILD_DIR" --target bcg729 -j 2 >/dev/null
LIB="$BUILD_DIR/src/libbcg729.a"

build_run() {  # $1 = reference source, $2 = output binary, $3 = log
    cc -std=c99 -O2 -I. -Iinclude -Isrc -Itests \
       task_support/driver.c tests/cng_contract.c "$1" "$LIB" -lm -o "$2" \
       >"$WORK/build.err" 2>&1 || {
        echo "BUILD_ERROR: $(basename "$1")"
        cat "$WORK/build.err"
        return 2
    }
    # Capture the driver status without letting errexit terminate the script.
    if "$2" >"$3" 2>&1; then
        return 0
    else
        return $?
    fi
}

check_content_failure() {  # $1 = log, $2 = variant label
    local log=$1 label=$2
    if ! grep -q '^CONTENT_MISMATCH ' "$log"; then
        echo "NO_CONTENT_DIFF: variant $label produced no CONTENT_MISMATCH"
        cat "$log"
        return 1
    fi
    # the line must carry the required context fields
    local line
    line=$(grep -m1 '^CONTENT_MISMATCH ' "$log")
    for field in instance frame subframe field expected actual; do
        if ! grep -q "${field}=" <<<"$line"; then
            echo "MALFORMED_MISMATCH: variant $label missing ${field}= in: $line"
            return 1
        fi
    done
    echo "DETECTED variant=$label"
    echo "  $line"
    return 0
}

fail=0

# ---------------------------------------------------------------------------
# 1. normal source must pass
# ---------------------------------------------------------------------------
echo "== normal =="
if ! build_run tests/cng_reference.c "$WORK/target_normal" "$WORK/normal.log"; then
    echo "NORMAL_SOURCE_FAILED: unmodified sources did not pass"
    cat "$WORK/normal.log"
    exit 1
fi
if ! grep -q '^TARGET_COMPLETE ' "$WORK/normal.log"; then
    echo "NORMAL_SOURCE_INCOMPLETE"
    cat "$WORK/normal.log"
    exit 1
fi
echo "PASS normal"

# ---------------------------------------------------------------------------
# 2. variant: pick the larger-magnitude root
# ---------------------------------------------------------------------------
echo "== variant large_root =="
# The single site selects the smaller-magnitude root: flip '<' to '>'.
if ! grep -q 'x2) < (Gf < 0 ? -Gf : Gf)) {' tests/cng_reference.c; then
    echo "MUTATION_ANCHOR_MISSING large_root"
    fail=1
else
    sed 's/x2) < (Gf < 0 ? -Gf : Gf)) {/x2) > (Gf < 0 ? -Gf : Gf)) {/' \
        tests/cng_reference.c >"$WORK/ref_large_root.c"
    if ! grep -q 'x2) > (Gf < 0 ? -Gf : Gf)) {' "$WORK/ref_large_root.c"; then
        echo "MUTATION_NOT_APPLIED large_root"
        fail=1
    else
        set +e
        build_run "$WORK/ref_large_root.c" "$WORK/target_large_root" "$WORK/large_root.log"
        rc=$?
        set -e
        if [[ $rc -eq 2 ]]; then
            echo "BUILD_ERROR variant=large_root (not a detection)"
            fail=1
        elif [[ $rc -eq 0 ]]; then
            echo "FALSE_NEGATIVE variant=large_root compiled and passed"
            fail=1
        elif ! check_content_failure "$WORK/large_root.log" large_root; then
            fail=1
        fi
    fi
fi

# ---------------------------------------------------------------------------
# 3. variant: reset the random seed at the start of the second subframe
# ---------------------------------------------------------------------------
echo "== variant subframe_seed =="
ANCHOR='subframeIndex += CNG_REF_L_SUBFRAME) {'
if ! grep -qF "$ANCHOR" tests/cng_reference.c; then
    echo "MUTATION_ANCHOR_MISSING subframe_seed"
    fail=1
else
    awk -v anchor="$ANCHOR" '
        { print }
        index($0, anchor) {
            print "        if (subframeIndex == CNG_REF_L_SUBFRAME)"
            print "            e->seed = CNG_REF_SEED_INIT;"
        }' tests/cng_reference.c >"$WORK/ref_subframe_seed.c"
    if ! grep -qF 'e->seed = CNG_REF_SEED_INIT;' "$WORK/ref_subframe_seed.c"; then
        echo "MUTATION_NOT_APPLIED subframe_seed"
        fail=1
    else
        set +e
        build_run "$WORK/ref_subframe_seed.c" "$WORK/target_subframe_seed" "$WORK/subframe_seed.log"
        rc=$?
        set -e
        if [[ $rc -eq 2 ]]; then
            echo "BUILD_ERROR variant=subframe_seed (not a detection)"
            fail=1
        elif [[ $rc -eq 0 ]]; then
            echo "FALSE_NEGATIVE variant=subframe_seed compiled and passed"
            fail=1
        elif ! check_content_failure "$WORK/subframe_seed.log" subframe_seed; then
            fail=1
        fi
    fi
fi

if [[ $fail -ne 0 ]]; then
    echo "CNG_VARIANTS_FAILED"
    exit 1
fi
echo "CNG_VARIANTS_OK: normal passes, both variants fail on content"
