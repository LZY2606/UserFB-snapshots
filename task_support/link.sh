#!/bin/bash
set -euo pipefail
test -s tests/lattice_model.h
test -s tests/lattice_model.c
cc -std=c99 -O2 -DNeedFunctionPrototypes=1 -DSASR -DWAV49 -I. -Iinc -include tests/lattice_model.h task_support/driver.c tests/lattice_model.c tests/lattice_contract.c .task-build/libgsm.a -o .task-build/target
