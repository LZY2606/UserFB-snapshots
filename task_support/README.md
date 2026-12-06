Run `bash task_support/run.sh baseline` to compile and execute the existing REP and IVT/IRET paths.

The target mode builds tests/irq_replay.c with production sources (including irq.c). Export task_cases and task_case_count from that file and use TASK_CHECK from check.h; do not define main. Each registered group must execute at least one assertion. The irq_replay.c suite registers cases in the queue, windows, rep and lifecycle groups and ends with TARGET_COMPLETE cases=N. See the main README.md section "Schedulable external maskable IRQ replay" for the API, logical counting and replay routine.

Support code is distributed under the repository license.
