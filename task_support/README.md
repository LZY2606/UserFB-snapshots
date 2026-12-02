Run `bash task_support/run.sh baseline` to compile the production comparison and mangle closure.

Target mode requires tests/color_cmp.c, compiled with production target-library and parent probe sources. Export task_cases and task_case_count, use TASK_CHECK from check.h, and do not define main. Each group must execute assertions. The runner only checks execution protocol, not semantic completeness.

Support code is distributed under the repository Apache-2.0 license.
