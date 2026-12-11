// Heap sample sanity demo.
//
// Simulates a small indexing service that keeps a working set alive,
// then asks tcmalloc for a heap sample (MallocExtension::GetHeapSample)
// and compares what the profile says about each call site with what the
// program really holds.  The profile is read the way pprof reads a
// "heap_v2/<period>" profile.
//
// Build/run: examples/run_heap_sample_demo.sh

#include <dlfcn.h>
#include <gperftools/malloc_extension.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Ledger {
  uint64_t objects = 0;
  uint64_t bytes = 0;
};

std::map<std::string, Ledger> g_actual;
std::vector<void*> g_live;

void note(const char* site, size_t bytes) {
  Ledger& l = g_actual[site];
  l.objects++;
  l.bytes += bytes;
}

}  // namespace

extern "C" {

__attribute__((noinline)) void* demo_intern_token(size_t len) {
  void* p = malloc(len);
  memset(p, 'x', len);
  note("demo_intern_token", len);
  return p;
}

struct Posting {
  uint64_t doc;
  uint32_t freq;
  uint32_t flags;
  Posting* next;
  double weight;
  char tag[20];
};

__attribute__((noinline)) void* demo_new_posting() {
  Posting* p = new Posting();
  note("demo_new_posting", sizeof(Posting));
  return p;
}

__attribute__((noinline)) void* demo_io_buffer(size_t align, size_t len) {
  void* p = nullptr;
  if (posix_memalign(&p, align, len) != 0) abort();
  memset(p, 0, len);
  note("demo_io_buffer", len);
  return p;
}

__attribute__((noinline)) void* demo_grow_text(size_t final_len) {
  size_t cap = 16;
  char* p = static_cast<char*>(malloc(cap));
  while (cap < final_len) {
    cap = cap * 2 < final_len ? cap * 2 : final_len;
    p = static_cast<char*>(realloc(p, cap));
  }
  note("demo_grow_text", cap);
  return p;
}

__attribute__((noinline)) void* demo_segment_blob(size_t len) {
  void* p = malloc(len);
  memset(p, 1, len);
  note("demo_segment_blob", len);
  return p;
}

}  // extern "C"

static const char* kSites[] = {"demo_intern_token", "demo_new_posting", "demo_io_buffer", "demo_grow_text",
                               "demo_segment_blob"};

static const char* site_of_pc(void* pc) {
  Dl_info info;
  if (dladdr(pc, &info) == 0 || info.dli_sname == nullptr) return nullptr;
  for (const char* s : kSites) {
    if (strcmp(info.dli_sname, s) == 0 || (info.dli_sname[0] == '_' && strcmp(info.dli_sname + 1, s) == 0)) return s;
  }
  return nullptr;
}

int main(int argc, char** argv) {
  unsigned seed = argc > 1 ? static_cast<unsigned>(atoi(argv[1])) : 1;
  std::mt19937_64 rng(seed);
  g_live.reserve(1 << 21);

  // A request mix roughly shaped like the indexer's steady state.
  for (int round = 0; round < 200; round++) {
    for (int i = 0; i < 3000; i++) g_live.push_back(demo_intern_token(18 + rng() % 23));
    for (int i = 0; i < 1000; i++) g_live.push_back(demo_new_posting());
    for (int i = 0; i < 6; i++) {
      size_t align = (rng() % 4 == 0) ? 32768 : 4096;
      g_live.push_back(demo_io_buffer(align, 6000 + rng() % 18000));
    }
    for (int i = 0; i < 40; i++) g_live.push_back(demo_grow_text(100 + rng() % 4000));
    if (round % 10 == 0) g_live.push_back(demo_segment_blob(300000 + rng() % 900000));
  }

  std::string profile;
  MallocExtension::instance()->GetHeapSample(&profile);
  const char* tag = strstr(profile.c_str(), "heap_v2/");
  if (tag == nullptr) {
    fprintf(stderr, "no heap_v2 profile (is TCMALLOC_SAMPLE_PARAMETER set?)\n%s\n", profile.c_str());
    return 1;
  }
  double period = atof(tag + 8);

  std::map<std::string, std::pair<double, double>> est;
  std::istringstream in(profile);
  std::string line;
  std::getline(in, line);
  while (std::getline(in, line)) {
    unsigned long count, bytes;
    int off = 0;
    if (sscanf(line.c_str(), " %lu: %lu [ %*lu: %*lu] @%n", &count, &bytes, &off) != 2 || off == 0) break;
    if (count == 0) continue;
    const char* site = nullptr;
    std::istringstream pcs(line.substr(off));
    std::string tok;
    while (site == nullptr && pcs >> tok) site = site_of_pc(reinterpret_cast<void*>(strtoull(tok.c_str(), nullptr, 16)));
    if (site == nullptr) continue;
    double avg = static_cast<double>(bytes) / count;
    double scale = 1.0 / (1.0 - exp(-avg / period));
    est[site].first += count * scale;
    est[site].second += bytes * scale;
  }

  printf("sample period %.0f\n", period);
  printf("%-20s %12s %12s %7s %14s %14s %7s\n", "site", "objects", "profile", "ratio", "bytes", "profile", "ratio");
  for (const char* s : kSites) {
    const Ledger& a = g_actual[s];
    double eo = est[s].first, eb = est[s].second;
    printf("%-20s %12llu %12.0f %7.3f %14llu %14.0f %7.3f\n", s, (unsigned long long)a.objects, eo,
           a.objects ? eo / a.objects : 0.0, (unsigned long long)a.bytes, eb, a.bytes ? eb / a.bytes : 0.0);
  }
  return 0;
}
