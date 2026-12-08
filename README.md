# expat (vendored) + saxpos

This directory carries the Expat XML parser library sources (`lib/`, MIT
licensed, see `COPYING`) as vendored by our ingestion service, plus a small
driver, `tools/saxpos.c`, that feeds documents to the parser in arbitrary
slices and prints where each SAX event happened.

Build: `make` (plain C99 compiler, no other dependencies). Outputs go to
`build/`: `libexpat.a` and `saxpos`.

    ./build/saxpos FILE                         # one XML_Parse call
    ./build/saxpos --chunks 1 FILE              # one byte at a time
    ./build/saxpos --chunks rand:7:5000 FILE    # random 1..5000 byte slices
    ./build/saxpos --api buffer ...             # XML_GetBuffer/XML_ParseBuffer
    ./build/saxpos --quiet --stats --synth 64 --chunks 4096
                                                # 64 MiB generated stream

`make demo` runs a short reproduction.
