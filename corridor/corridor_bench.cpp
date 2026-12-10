// corridor_bench long <fixes> | fleet <trips>
// Buffers synthetic trips into a corridor and reports CPU time and peak RSS.
#include "trips.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>

static double CpuSeconds()
{
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec +
    (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
}

static double PeakRssMiB()
{
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
  return ru.ru_maxrss / (1024.0 * 1024.0);
#else
  return ru.ru_maxrss / 1024.0;
#endif
}

int main(int argc, char** argv)
{
  if (argc != 3 || (std::strcmp(argv[1], "long") && std::strcmp(argv[1], "fleet")))
  {
    std::fprintf(stderr, "usage: %s long <fixes> | fleet <trips>\n", argv[0]);
    return 2;
  }
  size_t n = std::strtoul(argv[2], nullptr, 10);
  bool is_long = !std::strcmp(argv[1], "long");
  corridor::Paths64 trips = is_long ?
    corridor::Paths64{ corridor::LongTrip(n, 20261209) } :
    corridor::Fleet(n, 20261209);
  size_t fixes = 0;
  for (const auto& t : trips) fixes += t.size();

  double t0 = CpuSeconds();
  corridor::Paths64 out = corridor::Corridor(trips, is_long ? 200.0 : 12.0);
  double cpu = CpuSeconds() - t0;

  size_t pts = 0;
  for (const auto& p : out) pts += p.size();
  std::printf("%-5s trips %6zu fixes %7zu -> rings %5zu vertices %7zu area %.4e cm2  cpu %7.3f s  peak_rss %7.1f MiB\n",
    argv[1], trips.size(), fixes, out.size(), pts, Clipper2Lib::Area(out), cpu, PeakRssMiB());
  return 0;
}
