// Reads every point of each LAS/LAZ file given on the command line through the
// laszip DLL API and prints one line per file:
//   <file> OK <points> <fnv64 of all point fields>
//   <file> ERR <points read before the error> <message>
#include "laszip_api.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static uint64_t mix(uint64_t h, const void* p, size_t n) {
  const unsigned char* b = (const unsigned char*)p;
  for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}

int main(int argc, char** argv) {
  for (int a = 1; a < argc; a++) {
    laszip_POINTER r = 0;
    laszip_create(&r);
    laszip_BOOL compressed = 0;
    if (laszip_open_reader(r, argv[a], &compressed)) {
      laszip_CHAR* e = 0; laszip_get_error(r, &e);
      printf("%s ERR 0 open: %s\n", argv[a], e ? e : "?");
      laszip_destroy(r);
      continue;
    }
    laszip_header* h; laszip_get_header_pointer(r, &h);
    laszip_point* p; laszip_get_point_pointer(r, &p);
    laszip_I64 n = h->number_of_point_records ? (laszip_I64)h->number_of_point_records : (laszip_I64)h->extended_number_of_point_records;
    uint64_t hs = 1469598103934665603ull;
    laszip_I64 i;
    int failed = 0;
    for (i = 0; i < n; i++) {
      if (laszip_read_point(r)) {
        laszip_CHAR* e = 0; laszip_get_error(r, &e);
        printf("%s ERR %lld read: %s\n", argv[a], (long long)i, e ? e : "?");
        failed = 1;
        break;
      }
      hs = mix(hs, &p->X, 4); hs = mix(hs, &p->Y, 4); hs = mix(hs, &p->Z, 4);
      hs = mix(hs, &p->intensity, 2);
      unsigned char bits[8] = { p->return_number, p->number_of_returns, p->scan_direction_flag, p->edge_of_flight_line,
                                p->classification, p->synthetic_flag, p->keypoint_flag, p->withheld_flag };
      hs = mix(hs, bits, 8);
      hs = mix(hs, &p->scan_angle_rank, 1); hs = mix(hs, &p->user_data, 1); hs = mix(hs, &p->point_source_ID, 2);
      unsigned char ext[5] = { p->extended_point_type, p->extended_scanner_channel, p->extended_classification_flags,
                               p->extended_classification, p->extended_return_number };
      hs = mix(hs, ext, 5);
      unsigned char nr = p->extended_number_of_returns; hs = mix(hs, &nr, 1);
      hs = mix(hs, &p->extended_scan_angle, 2);
      hs = mix(hs, &p->gps_time, 8); hs = mix(hs, p->rgb, 8); hs = mix(hs, p->wave_packet, 29);
      if (p->num_extra_bytes && p->extra_bytes) hs = mix(hs, p->extra_bytes, p->num_extra_bytes);
    }
    if (!failed) printf("%s OK %lld %016llx\n", argv[a], (long long)i, (unsigned long long)hs);
    laszip_close_reader(r);
    laszip_destroy(r);
  }
  return 0;
}
