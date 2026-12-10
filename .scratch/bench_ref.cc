// Telemetry CSV export benchmark.
//
// Formats a synthetic telemetry table the way our exporter does: every numeric
// cell goes through DoubleToStringConverter::ToPrecision with 17 significant
// digits so that the CSV round-trips back to the same double.  Prints the CPU
// cost per cell for every column plus a checksum of all produced text.
//
//   bench/telemetry_export [rows] [reps]

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "double-conversion/double-conversion.h"

using double_conversion::DoubleToStringConverter;
using double_conversion::StringBuilder;

namespace {

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ULL + 1) {}
  uint64_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
  }
  double unit() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
};

enum { kColumns = 8 };
const char* const kColumnNames[kColumns] = {
  "seq_no", "ts_ms", "latency_ms", "temp_c", "bus_voltage", "pcm_level", "irq_wait_s",
  "load_ratio"
};

double Cell(int column, int64_t row, Rng* rng) {
  switch (column) {
    case 0:  // monotonically increasing sequence counter
      return static_cast<double>(1000000 + row * 3 + (rng->next() & 1));
    case 1:  // wall clock in milliseconds
      return 1733700000000.0 + static_cast<double>(row * 50 + (rng->next() % 7));
    case 2:  // latency histogram bucket value, 1/1024 ms resolution
      return static_cast<double>(1 + rng->next() % 400000) / 1024.0;
    case 3:  // float32 sensor readings widened to double
      return static_cast<float>(18.0 + 25.0 * rng->unit());
    case 4:
      return static_cast<float>(11.5 + 1.5 * rng->unit());
    case 5:  // int16 PCM sample normalised, stored as float32
      return static_cast<float>(
          static_cast<double>(static_cast<int>(rng->next() % 65535) - 32767) / 32768.0);
    case 6:  // interrupt-to-handler wait in seconds, from the 2^22 Hz NIC clock
      return ldexp(static_cast<double>(1 + rng->next() % 300), -22);
    default:  // derived double
      return rng->unit() * 3.7;
  }
}

double CpuNow() {
  struct timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

}  // namespace

int main(int argc, char** argv) {
  int rows = argc > 1 ? atoi(argv[1]) : 200000;
  int reps = argc > 2 ? atoi(argv[2]) : 3;
  const DoubleToStringConverter& conv = DoubleToStringConverter::EcmaScriptConverter();

  double* values = static_cast<double*>(malloc(sizeof(double) * rows * kColumns));
  Rng rng(20241209);
  for (int r = 0; r < rows; ++r)
    for (int c = 0; c < kColumns; ++c) values[r * kColumns + c] = Cell(c, r, &rng);

  char buf[128];
  uint64_t checksum = 1469598103934665603ULL;
  double best[kColumns];
  for (int c = 0; c < kColumns; ++c) best[c] = 1e30;
  for (int rep = 0; rep < reps; ++rep) {
    for (int c = 0; c < kColumns; ++c) {
      uint64_t h = 1469598103934665603ULL;
      double t0 = CpuNow();
      for (int r = 0; r < rows; ++r) {
        StringBuilder sb(buf, sizeof(buf));
        conv.ToPrecision(values[r * kColumns + c], 17, &sb);
        int n = sb.position();
        const char* s = sb.Finalize();
        for (int i = 0; i < n; ++i) h = (h ^ static_cast<unsigned char>(s[i])) * 1099511628211ULL;
      }
      double dt = CpuNow() - t0;
      if (dt < best[c]) best[c] = dt;
      if (rep == 0) checksum = (checksum ^ h) * 1099511628211ULL;
    }
  }
  double total = 0;
  printf("%-12s %10s  %s\n", "column", "ns/cell", "sample");
  for (int c = 0; c < kColumns; ++c) {
    StringBuilder sb(buf, sizeof(buf));
    conv.ToPrecision(values[c], 17, &sb);
    printf("%-12s %10.1f  %s\n", kColumnNames[c], best[c] * 1e9 / rows, sb.Finalize());
    total += best[c];
  }
  printf("rows %d  cells %d  total %.1f ms  avg %.1f ns/cell  checksum %016llx\n",
         rows, rows * kColumns, total * 1e3, total * 1e9 / (rows * kColumns),
         static_cast<unsigned long long>(checksum));
  free(values);
  return 0;
}
