Build with the system C compiler, ar and libm:

    bash task_support/run.sh baseline

The baseline generates and decodes a stereo signal without hardware.
The target mode expects test/strict_packet_test.c and examples/strict_packet.c;
it runs the registered strict cases, the example and the encode-decode
baseline:

    bash task_support/run.sh target

The source contains libvorbis and the small libogg dependency.
Licenses are COPYING and vendor/ogg/COPYING.

Synthesis entry points
----------------------

Two audio packet entry points are exposed in `vorbis/codec.h`:

* `vorbis_synthesis(vb, op)` is the legacy tolerant entry point.  Its
  return behavior is unchanged: a truncated floor or residue is accepted
  as silence/partial data and decoding continues.  This keeps existing
  players working with imperfect streams.

* `vorbis_synthesis_strict(vb, op, error)` is the strict entry point for
  import/validation tools.  It accepts a packet only when every floor and
  residue field it declares can actually be decoded:

  - truncated header, floor0/floor1 and residue0/residue1/residue2
    fields fail instead of being tolerated;
  - unreadable Huffman codewords and out-of-range floor0 book selections
    fail;
  - a legal silent floor reads no data for that channel, and a type 2
    residue reads nothing unless some channel in its submap is active;
  - unused trailing padding bits of an otherwise complete packet are not
    an error, and a fast Huffman table whose pre-read runs past the end
    still succeeds when the bit-by-bit path can finish a short codeword.

On failure it returns the existing negative error code and fills
`error` (which may be NULL) with a `vorbis_packet_error`: `stage` is one
of HEADER, FLOOR or RESIDUE, `channel` and `submap` are zero-based (-1
when not applicable; type 2 interleaved reads always report channel -1),
and `bit_offset` is the packet-relative start of the first read that
could not be completed.  For a Huffman failure the offset is the
codeword start, never the fast lookup's pre-read position.  On success
the diagnostic is cleared to stage NONE and -1 for the numeric fields.

A failed strict call never touches the block already synthesized in
`vb` but not yet handed to `vorbis_synthesis_blockin()`: its PCM, window
flags, sequence, granule position, EOS flag and storage remain valid, and
the dsp state's PCM position, overlap and sample counters do not move.
The full packet can therefore be retried and then committed normally.
The strict decoder drives the same production floor/residue/codebook
paths as the legacy entry point rather than a separate validator; a
strict control block is attached to the block only for the duration of
the strict call, so the legacy path and its error policy are unchanged.

The example in examples/strict_packet.c shows a truncated packet being
rejected with a diagnostic while the previously synthesized block is
still committed, followed by a successful retry.
