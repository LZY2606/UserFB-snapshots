// Replays the key families our session/object tables see in production and
// reports how many key comparisons the table performs per operation.
#include <tsl/robin_map.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <random>
#include <vector>

namespace {

std::uint64_t g_compares = 0;
std::uint64_t g_hashes = 0;

struct CountingEqual {
  template <class A, class B>
  bool operator()(const A& a, const B& b) const {
    g_compares++;
    return a == b;
  }
};

struct CountingHash64 {
  std::size_t operator()(std::uint64_t k) const {
    g_hashes++;
    return std::hash<std::uint64_t>()(k);
  }
};

struct ObjectKey {
  std::uint32_t volume;
  std::uint32_t inode;
  bool operator==(const ObjectKey& o) const {
    return volume == o.volume && inode == o.inode;
  }
};

struct ObjectKeyHash {
  std::size_t operator()(const ObjectKey& k) const {
    g_hashes++;
    return std::size_t((std::uint64_t(k.volume) << 32) | k.inode);
  }
};

using IdMap = tsl::robin_map<std::uint64_t, std::uint64_t, CountingHash64,
                             CountingEqual>;
using ObjMap =
    tsl::robin_map<ObjectKey, std::uint64_t, ObjectKeyHash, CountingEqual,
                   std::allocator<std::pair<ObjectKey, std::uint64_t>>, true>;

template <class Map, class Gen>
void replay(const char* name, Gen gen, long ops, long window, float mlf) {
  Map m;
  m.max_load_factor(mlf);
  g_compares = 0;
  g_hashes = 0;
  std::deque<typename Map::key_type> live;
  std::mt19937_64 rng(42);
  std::size_t peak_buckets = 0;
  for (long i = 0; i < ops; i++) {
    auto k = gen(i);
    m.insert({k, std::uint64_t(i)});
    live.push_back(k);
    if (long(live.size()) > window) {
      m.erase(live.front());
      live.pop_front();
    }
    if (i % 3 == 0) {
      m.find(live[rng() % live.size()]);
    }
    if (m.bucket_count() > peak_buckets) peak_buckets = m.bucket_count();
  }
  std::printf("%-22s ops %7ld  compares/op %9.2f  hash/op %5.2f  peak_buckets %8zu  size %7zu\n",
              name, ops, double(g_compares) / double(ops),
              double(g_hashes) / double(ops), peak_buckets, m.size());
}

// Overload shedding: when a shard table is over budget we keep the first half
// (in iteration order) and drop the rest with a single range erase.
void shed_replay(int tables) {
  std::mt19937_64 rng(2024);
  long lost = 0, kept_total = 0, size_mismatch = 0;
  for (int t = 0; t < tables; t++) {
    IdMap m;
    m.max_load_factor(0.9f);
    const long n = 1500 + long(rng() % 4000);
    for (long i = 0; i < n; i++) m.insert({rng(), std::uint64_t(i)});
    const long keep = long(m.size()) / 2;
    std::vector<std::uint64_t> kept;
    auto it = m.begin();
    for (long j = 0; j < keep; j++, ++it) kept.push_back(it->first);
    m.erase(it, m.end());
    if (long(m.size()) != keep) size_mismatch++;
    for (std::uint64_t k : kept) {
      if (m.find(k) == m.end()) lost++;
    }
    kept_total += keep;
  }
  std::printf("%-22s tables %d  kept %ld  lost_after_shed %ld  size_mismatch %ld\n",
              "overload shed", tables, kept_total, lost, size_mismatch);
}

}  // namespace

int main(int argc, char** argv) {
  const long scale = argc > 1 ? std::atol(argv[1]) : 1;
  std::mt19937_64 r(7);
  replay<IdMap>("random ids", [&](long) { return r(); }, 60000 * scale, 12000, 0.5f);
  replay<IdMap>("tenant<<32|seq (4)",
                [](long i) { return (std::uint64_t(i % 4) << 32) | std::uint64_t(i / 4); },
                30000 * scale, 6000, 0.5f);
  replay<IdMap>("arena slots 4KiB",
                [](long i) { return 0x7f3a00000000ull + std::uint64_t(i) * 4096; },
                60000 * scale, 12000, 0.5f);
  replay<ObjMap>("volume/inode",
                 [](long i) { return ObjectKey{std::uint32_t(i % 8), std::uint32_t(1000 + i / 8)}; },
                 30000 * scale, 6000, 0.5f);
  shed_replay(int(200 * scale));
  return 0;
}
