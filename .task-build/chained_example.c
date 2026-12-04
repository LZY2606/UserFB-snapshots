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

    nestegg_free_packet(packet);
    packet = NULL;
  }

  if (status < 0)
    fprintf(stderr, "nestegg_read_packet failed\n");

  nestegg_destroy(ctx);
  fclose(fp);
  return status == 0 ? 0 : 1;
}
