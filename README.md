libcups IPP-only build
======================

This directory contains the IPP message code from libcups
(<https://github.com/OpenPrinting/libcups>) together with the small set of
support files it needs (arrays, strings, globals, threads).  The HTTP, TLS,
DNS-SD, and localization layers are not included; `cups/ipp-standalone.c`
provides the few entry points the IPP code references from them.

Building
--------

    make            # builds cups/libcupsipp.a, tools/ippchunk and tools/mkipp
    make demo       # generates sample messages and runs tools/ippchunk on them

Only a C99 compiler, `make`, and POSIX threads are required.

Tools
-----

- `tools/mkipp TYPE FILE [SCALE [SEED]]` writes a sample IPP message
  (`printer-attrs`, `get-jobs`, or `print-job`).
- `tools/ippchunk [--chunk N | --random MIN-MAX] [--seed N] [--repeat N] [--dump] FILE ...`
  reads each message once with a blocking `ippReadIO` call and once with
  non-blocking `ippReadIO` calls while the data arrives in pieces, then reports
  differences and the CPU time of both reads.

License
-------

libcups is licensed under the Apache License Version 2.0.  See the files
"LICENSE" and "NOTICE" for more information.
