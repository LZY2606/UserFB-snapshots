#!/bin/bash
set -euo pipefail
test -s tests/hf_model.h
test -s tests/hf_model.c
cc -std=c99 -O2 -DHAVE_STDINT_H=1 -DHAVE_INTTYPES_H=1 -DHAVE_STRING_H=1 -I. -Iinclude -Ilibfaad -include tests/hf_model.h task_support/driver.c tests/hf_model.c tests/hf_contract.c .task-build/faad/libfaad.a -lm -o .task-build/target
