# Theta sketches for the audience rollup job

Header-only subset of Apache DataSketches C++ (theta sketches and the common
headers they depend on), vendored for the audience rollup job.

- `theta/include`, `common/include`: library headers (Apache License 2.0, see LICENSE and NOTICE).
- `tools/rollup_report.cpp`: offline replay of the rollup job (exclusion report,
  click streams, heap report through the job allocator).

Build and run the replay:

    make repro            # builds ./rollup_report and runs it with 40 trials
    ./rollup_report 200   # more trials

Requires a C++17 compiler; no other dependencies.
