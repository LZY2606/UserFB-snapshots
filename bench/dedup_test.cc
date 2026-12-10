// Correctness and edge-case tests for the bulk insert paths.
// Compares container contents against reference std::unordered_* containers and
// exercises every required scenario. Exits non-zero on any failure.
#include <parallel_hashmap/phmap.h>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

static int g_failures = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

static uint64_t mix(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33; return x;
}

// An input iterator (NOT random access): subtraction is intentionally absent,
// so the bulk path must fall back to streaming behavior without losing data.
template <class It>
class InputIter {
public:
    using iterator_category = std::input_iterator_tag;
    using value_type = typename std::iterator_traits<It>::value_type;
    using difference_type = ptrdiff_t;
    using pointer = const value_type*;
    using reference = const value_type&;
    InputIter() = default;
    explicit InputIter(It it) : it_(it) {}
    reference operator*() const { return *it_; }
    InputIter& operator++() { ++it_; return *this; }
    InputIter operator++(int) { InputIter t = *this; ++it_; return t; }
    bool operator!=(const InputIter& o) const { return it_ != o.it_; }
    bool operator==(const InputIter& o) const { return it_ == o.it_; }
private:
    It it_{};
};

// ---- HLL estimator sanity ------------------------------------------------
static void test_hll() {
    std::mt19937_64 rng(123);
    for (size_t distinct : {size_t(100), size_t(30000), size_t(500000),
                            size_t(2000000)}) {
        phmap::priv::hll_estimator<14> hll;
        // each distinct value repeated several times
        for (size_t rep = 0; rep < 5; ++rep)
            for (size_t i = 0; i < distinct; ++i)
                hll.add(mix(i + 11));
        size_t est = hll.estimate();
        double err = std::abs(double(est) - double(distinct)) / double(distinct);
        std::printf("hll distinct=%zu estimate=%zu err=%.3f\n", distinct, est, err);
        CHECK(err < 0.05);
    }
    phmap::priv::hll_estimator<14> empty;
    CHECK(empty.estimate() == 0);
    // A second precision instantiation must also behave at the small end.
    phmap::priv::hll_estimator<10> small;
    small.add(mix(1)); small.add(mix(1)); small.add(mix(2));
    CHECK(small.estimate() == 2);
}

// ---- flat set contents match a reference set -----------------------------
template <class C, class Ref>
static bool same_set(const C& c, const Ref& ref) {
    if (c.size() != ref.size()) return false;
    for (auto& k : ref) if (!c.count(k)) return false;
    size_t n = 0; for (auto& k : c) { (void)k; ++n; }
    return n == ref.size();
}

static void test_flat_set_scenarios() {
    std::mt19937_64 rng(7);
    // half-duplicate batch
    {
        std::vector<uint64_t> v;
        for (size_t i = 0; i < 500000; ++i) v.push_back(mix(i));
        for (size_t i = 0; i < 500000; ++i) v.push_back(mix(i)); // dup
        std::shuffle(v.begin(), v.end(), rng);
        phmap::flat_hash_set<uint64_t> s(v.begin(), v.end());
        std::unordered_set<uint64_t> ref(v.begin(), v.end());
        CHECK(same_set(s, ref));
        CHECK(s.size() == 500000);
    }
    // pre-populated table then bulk insert that overlaps and extends it
    {
        phmap::flat_hash_set<uint64_t> s;
        std::unordered_set<uint64_t> ref;
        for (size_t i = 0; i < 10000; ++i) { s.insert(mix(i)); ref.insert(mix(i)); }
        std::vector<uint64_t> v;
        for (size_t i = 5000; i < 40000; ++i) { v.push_back(mix(i)); ref.insert(mix(i)); }
        s.insert(v.begin(), v.end());
        CHECK(same_set(s, ref));
        CHECK(s.size() == 40000);
    }
    // non-random-access input iterator range
    {
        std::vector<uint64_t> v;
        for (size_t i = 0; i < 100000; ++i) v.push_back(mix(i * 3));
        phmap::flat_hash_set<uint64_t> s;
        s.insert(InputIter<decltype(v.begin())>(v.begin()),
                 InputIter<decltype(v.begin())>(v.end()));
        std::unordered_set<uint64_t> ref(v.begin(), v.end());
        CHECK(same_set(s, ref));
    }
    // empty and singleton ranges
    {
        phmap::flat_hash_set<uint64_t> s;
        std::vector<uint64_t> empty;
        s.insert(empty.begin(), empty.end());
        CHECK(s.empty());
        std::vector<uint64_t> one{mix(42)};
        s.insert(one.begin(), one.end());
        CHECK(s.size() == 1 && s.count(mix(42)));
    }
    // strings (non-trivial, heap-holding values)
    {
        std::vector<std::string> v;
        for (int i = 0; i < 50000; ++i) v.push_back("id-" + std::to_string(i % 7777));
        phmap::flat_hash_set<std::string> s(v.begin(), v.end());
        std::unordered_set<std::string> ref(v.begin(), v.end());
        CHECK(s.size() == ref.size());
        for (auto& k : ref) CHECK(s.count(k));
    }
}

// ---- map first-occurrence value is retained ------------------------------
static void test_map_first_wins() {
    // Mutable pairs are the map's init_type; const-key pairs cannot be shuffled.
    std::vector<std::pair<uint64_t, uint64_t>> v;
    // key repeats with increasing values across rounds.
    for (size_t round = 0; round < 10; ++round)
        for (size_t k = 0; k < 5000; ++k)
            v.emplace_back(mix(k), round);
    std::shuffle(v.begin(), v.end(), std::mt19937_64(99));

    // Reference semantics: the first occurrence of each key wins.
    std::unordered_map<uint64_t, uint64_t> ref;
    for (auto& kv : v) ref.emplace(kv.first, kv.second);  // ignored if present

    phmap::flat_hash_map<uint64_t, uint64_t> m(v.begin(), v.end());
    CHECK(m.size() == ref.size());
    for (auto& kv : ref) {
        auto it = m.find(kv.first);
        CHECK(it != m.end() && it->second == kv.second);
    }

    // parallel variant
    phmap::parallel_flat_hash_map<uint64_t, uint64_t> pm;
    pm.insert(v.begin(), v.end());
    CHECK(pm.size() == ref.size());
    for (auto& kv : ref) {
        auto it = pm.find(kv.first);
        CHECK(it != pm.end() && it->second == kv.second);
    }
}

// ---- node containers share the raw_hash_set bulk path --------------------
static void test_node_set() {
    std::vector<uint64_t> v;
    for (size_t i = 0; i < 200000; ++i) v.push_back(mix(i % 40000));
    phmap::node_hash_set<uint64_t> s(v.begin(), v.end());
    std::unordered_set<uint64_t> ref(v.begin(), v.end());
    CHECK(s.size() == ref.size());
    for (auto& k : ref) CHECK(s.count(k));
}

// ---- node map bulk path and pre-existing key keeps its old value --------
static void test_node_map_and_prefilled() {
    phmap::node_hash_map<uint64_t, uint64_t> m;
    // pre-fill keys 0..999 with value 100
    for (size_t k = 0; k < 1000; ++k) m.emplace(mix(k), 100);
    std::vector<std::pair<uint64_t, uint64_t>> v;
    for (size_t k = 0; k < 3000; ++k) v.emplace_back(mix(k), 7);  // overlaps pre-fill
    m.insert(v.begin(), v.end());
    CHECK(m.size() == 3000);
    for (size_t k = 0; k < 1000; ++k) {
        auto it = m.find(mix(k));
        CHECK(it != m.end() && it->second == 100);  // old value retained
    }
    for (size_t k = 1000; k < 3000; ++k) {
        auto it = m.find(mix(k));
        CHECK(it != m.end() && it->second == 7);    // new value inserted
    }
}

// ---- many threads bulk-inserting into the same parallel set --------------
// The default parallel container mutex is NullMutex; concurrent writers must
// supply a real mutex, exactly as the production index does.
static void test_concurrent() {
    constexpr size_t kThreads = 8;
    constexpr size_t kPerThread = 250000;
    phmap::parallel_flat_hash_set<
        uint64_t, phmap::priv::hash_default_hash<uint64_t>,
        phmap::priv::hash_default_eq<uint64_t>, std::allocator<uint64_t>, 4,
        std::mutex> s;
    std::vector<std::thread> ths;
    std::atomic<size_t> checksum{0};
    for (size_t t = 0; t < kThreads; ++t) {
        ths.emplace_back([&] {
            // ranges overlap across threads on purpose
            std::vector<uint64_t> v;
            for (size_t i = 0; i < kPerThread; ++i) v.push_back(mix(i));
            s.insert(v.begin(), v.end());
            size_t local = 0;
            for (auto x : v) local += x;
            checksum.fetch_add(local);
        });
    }
    for (auto& th : ths) th.join();
    // every thread inserted the same kPerThread distinct ids
    CHECK(s.size() == kPerThread);
    for (size_t i = 0; i < kPerThread; ++i) CHECK(s.count(mix(i)));
    CHECK(checksum.load() != 0);
}

// ---- parallel set/map contents match reference, including pre-fill -------
static void test_parallel_contents() {
    std::mt19937_64 rng(55);
    std::vector<uint64_t> v;
    for (size_t i = 0; i < 300000; ++i) v.push_back(mix(i % 90000));
    std::shuffle(v.begin(), v.end(), rng);

    phmap::parallel_flat_hash_set<uint64_t> s;
    // pre-fill a quarter of the distinct keys first
    for (size_t i = 0; i < 22500; ++i) s.insert(mix(i));
    s.insert(v.begin(), v.end());
    std::unordered_set<uint64_t> ref(v.begin(), v.end());
    for (size_t i = 0; i < 22500; ++i) ref.insert(mix(i));
    CHECK(s.size() == ref.size());
    for (auto& k : ref) CHECK(s.count(k));
}

int main() {
    test_hll();
    test_flat_set_scenarios();
    test_map_first_wins();
    test_node_set();
    test_node_map_and_prefilled();
    test_concurrent();
    test_parallel_contents();
    if (g_failures == 0) std::printf("ALL TESTS PASSED\n");
    else std::printf("%d FAILURE(S)\n", g_failures);
    return g_failures ? 1 : 0;
}
