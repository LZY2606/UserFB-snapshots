set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d) || dir=$(mktemp -d "${TMPDIR:-/tmp}/spc-echo.XXXXXXXX")
trap 'rm -rf "$dir"' EXIT
if [[ ${1:-baseline} == target ]]; then
  test -s tests/task_regression.cpp
  c++ -std=c++17 -DBLARGG_LITTLE_ENDIAN=1 -I. -Igme gme/Spc_Dsp.cpp task_support/driver.cpp tests/task_regression.cpp -o "$dir/regression"
  "$dir/regression" > "$dir/target.log"
  cat "$dir/target.log"
  grep -Eq '^GROUP SpcEchoRing cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$' "$dir/target.log"
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$dir/target.log"

  for mutation in edl write_enable mute; do
    case "$mutation" in
      edl)         expression='s/if ( !echo_offset )/if ( 1 )/' ;;
      write_enable) expression='s/if ( !(REG(flg) \& 0x20) )/if ( 1 )/' ;;
      mute)         expression='s/if ( (REG(flg) \& 0x40) )/if ( 0 )/' ;;
    esac
    sed "$expression" gme/Spc_Dsp.cpp > "$dir/Spc_Dsp-$mutation.cpp"
    if cmp -s gme/Spc_Dsp.cpp "$dir/Spc_Dsp-$mutation.cpp"; then
      printf 'mutation did not change source: %s\n' "$mutation" >&2
      exit 1
    fi
    c++ -std=c++17 -DBLARGG_LITTLE_ENDIAN=1 -I. -Igme "$dir/Spc_Dsp-$mutation.cpp" task_support/driver.cpp tests/task_regression.cpp -o "$dir/mutant"
    status=0
    "$dir/mutant" > "$dir/mutant-$mutation.log" 2>&1 || status=$?
    if [[ "$status" != 4 ]] || ! grep -q '^FAIL ' "$dir/mutant-$mutation.log"; then
      printf 'target failed to reject %s with an assertion, exit=%s\n' "$mutation" "$status" >&2
      cat "$dir/mutant-$mutation.log" >&2
      exit 1
    fi
    printf 'SPC_MUTANT_REJECTED %s\n' "$mutation"
  done
fi
c++ -std=c++17 -DBLARGG_LITTLE_ENDIAN=1 -I. -Igme gme/Spc_Dsp.cpp task_support/baseline.cpp -o "$dir/baseline"
"$dir/baseline"
