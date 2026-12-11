/* Aligns a document with a lightly revised copy of itself (typos, swapped letters, small insertions and
 * deletions) and reports how long the different editops variants take.
 *
 *   ./editops_demo [length ...]      default lengths: 1000 4000 12000
 */
#include <rapidfuzz/distance/DamerauLevenshtein.hpp>
#include <rapidfuzz/distance/Indel.hpp>
#include <rapidfuzz/distance/Levenshtein.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

static std::string make_document(std::mt19937& rng, size_t len)
{
    static const char* words[] = {"the",     "order",  "was",     "shipped", "to",     "customer", "on",
                                  "monday",  "invoice", "number",  "for",     "item",   "and",      "price",
                                  "updated", "after",  "review",  "by",      "team",   "with",     "status",
                                  "pending", "account", "billing", "address", "change", "request",  "note"};
    std::uniform_int_distribution<size_t> pick(0, sizeof(words) / sizeof(words[0]) - 1);
    std::string s;
    while (s.size() < len) {
        if (!s.empty()) s += (pick(rng) % 9 == 0) ? ". " : " ";
        s += words[pick(rng)];
    }
    s.resize(len);
    return s;
}

/* about one edit per 100 characters: replacements, swapped neighbours, insertions and deletions */
static std::string revise(std::mt19937& rng, std::string s)
{
    std::uniform_int_distribution<int> kind(0, 3);
    std::uniform_int_distribution<int> letter('a', 'z');
    size_t edits = s.size() / 100;
    for (size_t e = 0; e < edits && s.size() > 2; ++e) {
        std::uniform_int_distribution<size_t> pos(0, s.size() - 2);
        size_t p = pos(rng);
        switch (kind(rng)) {
        case 0: s[p] = static_cast<char>(letter(rng)); break;
        case 1: std::swap(s[p], s[p + 1]); break;
        case 2: s.insert(s.begin() + static_cast<std::ptrdiff_t>(p), static_cast<char>(letter(rng))); break;
        default: s.erase(s.begin() + static_cast<std::ptrdiff_t>(p)); break;
        }
    }
    return s;
}

template <typename F>
static double time_ms(F&& f, size_t& ops)
{
    auto t0 = std::chrono::steady_clock::now();
    ops = f().size();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

int main(int argc, char** argv)
{
    std::vector<size_t> lengths;
    for (int i = 1; i < argc; ++i)
        lengths.push_back(static_cast<size_t>(std::strtoul(argv[i], nullptr, 10)));
    if (lengths.empty()) lengths = {1000, 4000, 12000};

    std::printf("%8s %14s %14s %14s %10s\n", "length", "damerau[ms]", "levenshtein[ms]", "indel[ms]",
                "dl_ops");
    for (size_t len : lengths) {
        std::mt19937 rng(static_cast<unsigned>(len));
        std::string a = make_document(rng, len);
        std::string b = revise(rng, a);

        size_t dl_ops = 0, lev_ops = 0, indel_ops = 0;
        double dl = time_ms([&] { return rapidfuzz::damerau_levenshtein_editops(a, b); }, dl_ops);
        double lev = time_ms([&] { return rapidfuzz::levenshtein_editops(a, b); }, lev_ops);
        double ind = time_ms([&] { return rapidfuzz::indel_editops(a, b); }, indel_ops);
        std::printf("%8zu %14.2f %14.2f %14.2f %10zu\n", len, dl, lev, ind, dl_ops);
    }
    return 0;
}
