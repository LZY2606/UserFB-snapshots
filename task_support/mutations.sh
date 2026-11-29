#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s tests/rext_residual_cases.cc
test -s tests/rext_residual_model.cc
test -s tests/rext_residual_model.h
mutation_root=$(mktemp -d .task-build/mutations.XXXXXX)
failed=0
for mutation in no_cross no_zero_cbf swap_direction; do
  dest="$mutation_root/$mutation"
  mkdir -p "$dest"
  cp -R CMakeLists.txt libde265 libde265.pc.in cmake tests task_support COPYING "$dest/"
  case "$mutation" in
    no_cross)
      file=libde265/transform.cc
      from='const int ResScaleVal = tctx->ResScaleVal;'
      to='const int ResScaleVal = 0;'
      ;;
    no_zero_cbf)
      file=libde265/slice.cc
      from='else if (!cbf && cIdx != 0 && tctx->ResScaleVal)'
      to='else if (false && !cbf && cIdx != 0 && tctx->ResScaleVal)'
      ;;
    swap_direction)
      file=libde265/slice.cc
      from='residualDpcm = (tctx->explicit_rdpcm_dir ? 2 : 1);'
      to='residualDpcm = (tctx->explicit_rdpcm_dir ? 1 : 2);'
      ;;
  esac
  # Exact occurrence check prevents silently testing an unmodified copy.
  count=$(grep -F -c "$from" "$dest/$file")
  test "$count" = 1
  awk -v old="$from" -v new="$to" '{p=index($0,old); if(p){print substr($0,1,p-1) new substr($0,p+length(old));}else print;}' "$dest/$file" > "$dest/$file.next"
  mv "$dest/$file.next" "$dest/$file"
  if ! bash task_support/compile_cases.sh "$dest" "$dest/build" "$dest/cases" > "$dest/build.log" 2>&1; then
    echo "MUTATION_BUILD_FAILED $mutation log=$dest/build.log"; exit 20
  fi
  set +e
  "$dest/cases" > "$dest/result.log" 2>&1
  status=$?
  set -e
  if test "$status" -eq 0 || ! grep -Eq '^FAIL ' "$dest/result.log" || ! grep -Eq '^MISMATCH case=[^ ]+ c=[0-2] x=[0-9]+ y=[0-9]+ got=-?[0-9]+ expected=-?[0-9]+$' "$dest/result.log"; then
    echo "MUTATION_NOT_DETECTED $mutation status=$status log=$dest/result.log"
    failed=1
  else
    echo "MUTATION_DETECTED $mutation status=$status log=$dest/result.log"
  fi
done
test "$failed" -eq 0
echo 'MUTATIONS_COMPLETE count=3'
