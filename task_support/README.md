Run `bash task_support/run.sh baseline` to compile and execute the existing REP and IVT/IRET paths.

The target mode builds tests/irq_replay.c with production sources. Export task_cases and task_case_count from that file and use TASK_CHECK from check.h; do not define main. Each registered group must execute at least one assertion.

Support code is distributed under the repository license.
