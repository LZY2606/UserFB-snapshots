// Decode benchmark for term-frequency posting lists.
//
// Builds a synthetic index shard (Zipf-like list lengths, mostly small
// term frequencies with occasional large ones, a few very long lists for
// hot terms), compresses every list with the chosen codec and then decodes
// the whole shard list by list, the way the query path does.
//
// Usage: postings_bench [codec] [seed]
#include "codecfactory.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#if defined(__APPLE__)
#include <libproc.h>
#include <malloc/malloc.h>
#include <unistd.h>
#endif

using namespace FastPForLib;

namespace {

// Retired instructions of this process (0 when not available).
unsigned long long instructions() {
#if defined(__APPLE__)
  rusage_info_v4 ri;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4,
                      reinterpret_cast<rusage_info_t *>(&ri)) == 0)
    return ri.ri_instructions;
#endif
  return 0;
}

double cpu_ns() {
  timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return double(ts.tv_sec) * 1e9 + double(ts.tv_nsec);
}

size_t heap_in_use() {
#if defined(__APPLE__)
  malloc_statistics_t st;
  malloc_zone_statistics(nullptr, &st);
  return st.size_in_use;
#else
  return 0;
#endif
}

// A fresh codec instance (the factory map shares one instance per name).
std::unique_ptr<IntegerCODEC> make_codec(const std::string &name) {
  if (name == "simdfastpfor256") return simdfastpfor256_codec();
  if (name == "simdfastpfor128") return simdfastpfor128_codec();
  if (name == "fastpfor256") return fastpfor256_codec();
  if (name == "fastpfor128") return fastpfor128_codec();
  if (name == "varint") return varint_codec();
  fprintf(stderr, "unsupported codec %s\n", name.c_str());
  exit(2);
}

struct Shard {
  std::vector<std::vector<uint32_t>> lists;
  std::vector<std::vector<uint32_t>> packed;
  size_t ints = 0;
  size_t words = 0;
};

uint32_t draw_tf(std::mt19937 &rng, double heavy) {
  std::uniform_real_distribution<double> u;
  const double q = u(rng);
  uint32_t tf = q < 0.52 ? 1 : q < 0.78 ? 2 : q < 0.89 ? 3 : 1 + rng() % 14;
  if (u(rng) < heavy) tf = 128 + rng() % (1u << (7 + rng() % 10));
  return tf;
}

void add_list(Shard &s, std::vector<uint32_t> v, IntegerCODEC &codec) {
  std::vector<uint32_t> out(v.size() + 1024);
  size_t n = out.size();
  codec.encodeArray(v.data(), v.size(), out.data(), n);
  out.resize(n);
  s.ints += v.size();
  s.words += n;
  s.lists.push_back(std::move(v));
  s.packed.push_back(std::move(out));
}

Shard build(IntegerCODEC &codec, unsigned seed, size_t nlists, size_t lo,
            size_t hi, size_t hot, double heavy) {
  Shard s;
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> u;
  while (s.lists.size() < nlists) {
    size_t n = static_cast<size_t>(6.0 / std::pow(u(rng) + 1e-4, 0.9));
    if (n < lo || n > hi) continue;
    std::vector<uint32_t> v(n);
    for (auto &x : v) x = draw_tf(rng, heavy);
    add_list(s, std::move(v), codec);
  }
  for (size_t h = 0; h < hot; ++h) {
    // hot term: long list, tf spread over many magnitudes
    std::vector<uint32_t> v(70000 + rng() % 50000);
    for (auto &x : v) x = u(rng) < 0.6 ? draw_tf(rng, 0.03) : rng() >> (rng() % 31);
    add_list(s, std::move(v), codec);
  }
  return s;
}

bool decode_all(IntegerCODEC &codec, const Shard &s, std::vector<uint32_t> &buf,
                bool check) {
  for (size_t i = 0; i < s.packed.size(); ++i) {
    size_t n = buf.size();
    codec.decodeArray(s.packed[i].data(), s.packed[i].size(), buf.data(), n);
    if (check && (n != s.lists[i].size() ||
                  memcmp(buf.data(), s.lists[i].data(), n * 4) != 0))
      return false;
  }
  return true;
}

void report(const char *label, const char *name, const Shard &s) {
  auto codec = make_codec(name);
  std::vector<uint32_t> buf(1 << 17);
  const size_t before = heap_in_use();
  const bool ok = decode_all(*codec, s, buf, true);
  const size_t after = heap_in_use();
  unsigned long long best_i = ~0ull;
  double best_t = 1e300;
  for (int r = 0; r < 5; ++r) {
    const unsigned long long i0 = instructions();
    const double t0 = cpu_ns();
    decode_all(*codec, s, buf, false);
    const double t = cpu_ns() - t0;
    const unsigned long long di = instructions() - i0;
    if (di < best_i) best_i = di;
    if (t < best_t) best_t = t;
  }
  printf("%-14s %-16s lists=%-6zu ints=%-8zu bits/int=%6.3f  "
         "instr/int=%7.3f  ns/int=%6.3f  retained=%zu B  %s\n",
         label, name, s.lists.size(), s.ints, 32.0 * s.words / s.ints,
         double(best_i) / s.ints, best_t / s.ints,
         after > before ? after - before : 0, ok ? "ok" : "MISMATCH");
}

}  // namespace

int main(int argc, char **argv) {
  const char *name = argc > 1 ? argv[1] : "simdfastpfor256";
  const unsigned seed = argc > 2 ? unsigned(atoi(argv[2])) : 2024;
  auto enc = make_codec(name);
  auto enc_v = make_codec("varint");
  const Shard rare = build(*enc, seed, 5000, 1, 255, 0, 0.004);
  const Shard mid = build(*enc, seed + 1, 600, 256, 9000, 0, 0.03);
  const Shard mixed = build(*enc, seed + 2, 4000, 1, 40000, 2, 0.02);
  const Shard rare_v = build(*enc_v, seed, 5000, 1, 255, 0, 0.004);
  report("rare terms", name, rare);
  report("rare terms", "varint", rare_v);
  report("mid terms", name, mid);
  report("mixed shard", name, mixed);
  return 0;
}
