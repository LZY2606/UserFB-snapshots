// Parses the sample files written by gen_numbers.py with fast_float, checks
// every result against the C library (strtod/strtof) and reports the cost
// per number for each file.
#include "fast_float/fast_float.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <libproc.h>
#include <unistd.h>
#endif

namespace {

struct item {
  bool is_float;
  std::string text;
};

double cpu_ns() {
  timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return double(ts.tv_sec) * 1e9 + double(ts.tv_nsec);
}

unsigned long long instructions() {
#if defined(__APPLE__)
  rusage_info_v4 ri;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4,
                      reinterpret_cast<rusage_info_t *>(&ri)) == 0) {
    return ri.ri_instructions;
  }
#endif
  return 0;
}

std::vector<item> load(char const *path) {
  std::vector<item> v;
  FILE *f = std::fopen(path, "r");
  if (!f) {
    std::perror(path);
    std::exit(2);
  }
  std::string line;
  int c;
  while (true) {
    line.clear();
    while ((c = std::fgetc(f)) != EOF && c != '\n') {
      line.push_back(char(c));
    }
    if (line.size() > 2) {
      v.push_back({line[0] == 'f', line.substr(2)});
    }
    if (c == EOF) {
      break;
    }
  }
  std::fclose(f);
  return v;
}

double sink = 0;

void parse_all(std::vector<item> const &v) {
  for (auto const &it : v) {
    char const *b = it.text.data();
    char const *e = b + it.text.size();
    if (it.is_float) {
      float x;
      fast_float::from_chars(b, e, x);
      sink += x;
    } else {
      double x;
      fast_float::from_chars(b, e, x);
      sink += x;
    }
  }
}

size_t mismatches(std::vector<item> const &v) {
  size_t bad = 0;
  for (auto const &it : v) {
    char const *b = it.text.data();
    char const *e = b + it.text.size();
    if (it.is_float) {
      float x, y = std::strtof(it.text.c_str(), nullptr);
      fast_float::from_chars(b, e, x);
      bad += std::memcmp(&x, &y, sizeof x) != 0;
    } else {
      double x, y = std::strtod(it.text.c_str(), nullptr);
      fast_float::from_chars(b, e, x);
      bad += std::memcmp(&x, &y, sizeof x) != 0;
    }
  }
  return bad;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s file...\n", argv[0]);
    return 2;
  }
  int const reps = 20;
  std::printf("%-12s %7s %9s %12s %14s %6s\n", "file", "numbers", "avg len",
              "ns/number", "instr/number", "diff");
  int status = 0;
  for (int a = 1; a < argc; a++) {
    std::vector<item> v = load(argv[a]);
    double chars = 0;
    for (auto const &it : v) {
      chars += double(it.text.size());
    }
    parse_all(v); // warm up
    double t0 = cpu_ns();
    unsigned long long i0 = instructions();
    for (int r = 0; r < reps; r++) {
      parse_all(v);
    }
    unsigned long long i1 = instructions();
    double t1 = cpu_ns();
    size_t bad = mismatches(v);
    if (bad) {
      status = 1;
    }
    char const *name = std::strrchr(argv[a], '/');
    name = name ? name + 1 : argv[a];
    double n = double(v.size()) * reps;
    std::printf("%-12s %7zu %9.1f %12.1f %14.0f %6zu\n", name, v.size(),
                chars / double(v.size()), (t1 - t0) / n,
                i1 > i0 ? double(i1 - i0) / n : 0.0, bad);
  }
  return status;
}
