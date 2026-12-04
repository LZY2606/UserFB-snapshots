[![Build Status](https://github.com/mozilla/nestegg/actions/workflows/build.yml/badge.svg)](https://github.com/mozilla/nestegg/actions/workflows/build.yml)

See INSTALL for build instructions.

Licensed under an ISC-style license.  See LICENSE for details.

## Chained WebM archives

A chained archive is several complete WebM members concatenated directly:
each member has its own EBML header, Segment and zero-based Cluster
timecodes.  `nestegg_init_chained` opens such a file once and feeds the
same `nestegg_read_packet` loop used for ordinary files.  The first member
establishes the public zero-based track order; later members are matched to
those tracks by `TrackUID`, so their `TrackNumber` values and the physical
order of their `TrackEntry` elements may differ.  Packet timestamps are
scaled with each member's own `TimecodeScale` and placed on one continuous
timeline by adding the sum of the preceding members' declared
`Info.Duration` values.  Trailing `Cues`/`Tags`/`Void` elements and
unknown-length Segments terminated by the next EBML header are handled
internally.  Chained mode is sequential only: `nestegg_track_seek`,
`nestegg_offset_seek`, `nestegg_read_last_packet` and
`nestegg_read_total_frames_count` return `-1`.  `nestegg_read_reset`
restores the state at the start of the last `nestegg_read_packet` call,
including the active member mapping and timeline base.

The example below uses only the C standard library for its I/O callbacks
(any `nestegg_io` implementation works):

```c
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <inttypes.h>

#include "nestegg/nestegg.h"

static int64_t
file_read(void * buffer, size_t length, void * userdata)
{
  FILE * fp = userdata;
  size_t got = fread(buffer, 1, length, fp);

  if (got == 0)
    return feof(fp) ? 0 : -1;
  return (int64_t) got;
}

static int
file_seek(int64_t offset, int whence, void * userdata)
{
  int stdio_whence;

  switch (whence) {
  case NESTEGG_SEEK_SET: stdio_whence = SEEK_SET; break;
  case NESTEGG_SEEK_CUR: stdio_whence = SEEK_CUR; break;
  case NESTEGG_SEEK_END: stdio_whence = SEEK_END; break;
  default: return -1;
  }
  return fseek((FILE *) userdata, (long) offset, stdio_whence);
}

static int64_t
file_tell(void * userdata)
{
  return (int64_t) ftell((FILE *) userdata);
}

int
main(int argc, char ** argv)
{
  nestegg_io io;
  nestegg * ctx = NULL;
  nestegg_packet * packet = NULL;
  unsigned int track_count = 0;
  int status;

  if (argc != 2) {
    fprintf(stderr, "usage: %s archive.webm\n", argv[0]);
    return 2;
  }

  FILE * fp = fopen(argv[1], "rb");
  if (!fp) {
    perror("fopen");
    return 2;
  }

  io.read = file_read;
  io.seek = file_seek;
  io.tell = file_tell;
  io.userdata = fp;

  /* max_offset -1 means no init-time read fence; its meaning is the same
     as for nestegg_init and applies to the first member's header. */
  if (nestegg_init_chained(&ctx, io, NULL, -1) != 0) {
    fprintf(stderr, "nestegg_init_chained failed\n");
    fclose(fp);
    return 1;
  }

  nestegg_track_count(ctx, &track_count);
  printf("chained archive: %u public tracks in first-member order\n",
         track_count);

  while ((status = nestegg_read_packet(ctx, &packet)) == 1) {
    unsigned int track = 0;
    unsigned int chunks = 0;
    uint64_t timestamp_ns = 0;

    nestegg_packet_track(packet, &track);
    nestegg_packet_tstamp(packet, &timestamp_ns);
    nestegg_packet_count(packet, &chunks);

    printf("track=%u pts=%" PRIu64 " ns chunks=%u\n",
           track, timestamp_ns, chunks);

    /* For each chunk call nestegg_packet_data() and decode it with the
       codec configuration returned by nestegg_track_codec_id() and the
       nestegg_track_*_params() queries for @track.  Packet duration,
       discard padding, reference block, lacing and BlockAdditions are
       reported by the ordinary packet queries and keep their usual
       meaning; only the track number and timestamp are remapped onto the
       continuous chained timeline. */

    nestegg_free_packet(packet);
    packet = NULL;
  }

  if (status < 0)
    fprintf(stderr, "nestegg_read_packet failed\n");

  nestegg_destroy(ctx);
  fclose(fp);
  return status == 0 ? 0 : 1;
}
```

Build it against an installed libnestegg:

```sh
cc -std=c99 -O2 -Iinclude chained_example.c -lnestegg -o chained_example
```

or compile the library source directly together with the example:

```sh
cc -std=c99 -O2 -Iinclude chained_example.c src/nestegg.c -lm -o chained_example
```

Ordinary single WebM files keep using `nestegg_init`; its behavior and the
existing indexing/seek regression paths are unchanged.
