#ifndef LM_SEARCH_TRIE_H
#define LM_SEARCH_TRIE_H

#include "config.hh"
#include "model_type.hh"
#include "return.hh"
#include "trie.hh"
#include "weights.hh"

#include "../util/file.hh"
#include "../util/file_piece.hh"

#include <vector>
#include <cstdlib>
#include <cassert>
#include <cstdint>

namespace lm {
namespace ngram {
class BinaryFormat;
class SortedVocabulary;
namespace trie {

template <class Quant, class Bhiksha> class TrieSearch;
class SortedFiles;
template <class Quant, class Bhiksha> void BuildTrie(SortedFiles &files, std::vector<uint64_t> &counts, const Config &config, TrieSearch<Quant, Bhiksha> &out, Quant &quant, SortedVocabulary &vocab, BinaryFormat &backing);

// Bounded, exact memoization of BitPackedMiddle::Find results for the query
// scoring loop.  n-best rescoring feeds many hypotheses through the same
// contexts, so identical (order, node range, word) lookup keys recur across
// lines.  The table is direct-mapped and every slot stores the full key; a
// slot conflict or hash collision only causes a recompute, never a wrong
// result.  Storage is a fixed ~1.5 MiB preallocated array.
class MiddleFindCache {
  public:
    static const std::size_t kSlots = 1u << 15;

    struct Result {
      uint64_t pointer;       // Entry index in the order's bit-packed table.
      uint64_t next_begin;    // Output NodeRange after the Bhiksha next read.
      uint64_t next_end;
      bool found;
    };

    MiddleFindCache() : slots_(kSlots) {}

    bool Lookup(unsigned char order, WordIndex word, uint64_t begin, uint64_t end, Result &out) const {
      const Slot &s = slots_[Index(order, word, begin, end)];
      if (!s.occupied || s.order != order || s.word != word ||
          s.begin != begin || s.end != end) {
        return false;
      }
      out.pointer = s.pointer;
      out.next_begin = s.next_begin;
      out.next_end = s.next_end;
      out.found = (s.found != 0);
      return true;
    }

    void Insert(unsigned char order, WordIndex word, uint64_t begin, uint64_t end, const Result &result) const {
      Slot &s = slots_[Index(order, word, begin, end)];
      s.begin = begin;
      s.end = end;
      s.pointer = result.pointer;
      s.next_begin = result.next_begin;
      s.next_end = result.next_end;
      s.word = word;
      s.order = order;
      s.found = result.found ? 1 : 0;
      s.occupied = 1;
    }

  private:
    struct Slot {
      uint64_t begin = 0;
      uint64_t end = 0;
      uint64_t pointer = 0;
      uint64_t next_begin = 0;
      uint64_t next_end = 0;
      WordIndex word = 0;
      unsigned char order = 0;
      unsigned char found = 0;
      unsigned char occupied = 0;
    };

    static uint64_t Mix(uint64_t x) {
      // SplitMix64 finalizer; only used to pick a slot, so distribution
      // quality affects hit rate, never correctness.
      x += 0x9e3779b97f4a7c15ULL;
      x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
      x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
      return x ^ (x >> 31);
    }

    static std::size_t Index(unsigned char order, WordIndex word, uint64_t begin, uint64_t end) {
      uint64_t key = begin ^ (end * 0x9e3779b97f4a7c15ULL) ^
                     (static_cast<uint64_t>(word) * 0xbf58476d1ce4e5b9ULL) ^
                     (static_cast<uint64_t>(order) * 0x94d049bb133111ebULL);
      return static_cast<std::size_t>(Mix(key)) & (kSlots - 1);
    }

    mutable std::vector<Slot> slots_;
};

template <class Quant, class Bhiksha> class TrieSearch {
  public:
    typedef NodeRange Node;

    typedef ::lm::ngram::trie::UnigramPointer UnigramPointer;
    typedef typename Quant::MiddlePointer MiddlePointer;
    typedef typename Quant::LongestPointer LongestPointer;

    static const bool kDifferentRest = false;

    static const ModelType kModelType = static_cast<ModelType>(TRIE_SORTED + Quant::kModelTypeAdd + Bhiksha::kModelTypeAdd);

    static const unsigned int kVersion = 1;

    static void UpdateConfigFromBinary(const BinaryFormat &file, const std::vector<uint64_t> &counts, uint64_t offset, Config &config) {
      Quant::UpdateConfigFromBinary(file, offset, config);
      // Currently the unigram pointers are not compresssed, so there will only be a header for order > 2.
      if (counts.size() > 2)
        Bhiksha::UpdateConfigFromBinary(file, offset + Quant::Size(counts.size(), config) + Unigram::Size(counts[0]), config);
    }

    static uint64_t Size(const std::vector<uint64_t> &counts, const Config &config) {
      uint64_t ret = Quant::Size(counts.size(), config) + Unigram::Size(counts[0]);
      for (unsigned char i = 1; i < counts.size() - 1; ++i) {
        ret += Middle::Size(Quant::MiddleBits(config), counts[i], counts[0], counts[i+1], config);
      }
      return ret + Longest::Size(Quant::LongestBits(config), counts.back(), counts[0]);
    }

    TrieSearch() : middle_begin_(NULL), middle_end_(NULL) {}

    ~TrieSearch() { FreeMiddles(); }

    uint8_t *SetupMemory(uint8_t *start, const std::vector<uint64_t> &counts, const Config &config);

    void InitializeFromARPA(const char *file, util::FilePiece &f, std::vector<uint64_t> &counts, const Config &config, SortedVocabulary &vocab, BinaryFormat &backing);

    unsigned char Order() const {
      return middle_end_ - middle_begin_ + 2;
    }

    ProbBackoff &UnknownUnigram() { return unigram_.Unknown(); }

    UnigramPointer LookupUnigram(WordIndex word, Node &next, bool &independent_left, uint64_t &extend_left) const {
      extend_left = static_cast<uint64_t>(word);
      UnigramPointer ret(unigram_.Find(word, next));
      independent_left = (next.begin == next.end);
      return ret;
    }

    MiddlePointer Unpack(uint64_t extend_pointer, unsigned char extend_length, Node &node) const {
      return MiddlePointer(quant_, extend_length - 2, middle_begin_[extend_length - 2].ReadEntry(extend_pointer, node));
    }

    MiddlePointer LookupMiddle(unsigned char order_minus_2, WordIndex word, Node &node, bool &independent_left, uint64_t &extend_left) const {
      // Memoize the sorted search + next-pointer read.  n-best rescoring
      // repeats the same contexts across hypotheses; the cache is exact
      // (full-key compare), so a hit replays the entry pointer and the child
      // node range while a miss runs the original search and fills the slot.
      MiddleFindCache::Result cached;
      if (find_cache_.Lookup(order_minus_2, word, node.begin, node.end, cached)) {
        node.begin = cached.next_begin;
        node.end = cached.next_end;
        extend_left = cached.pointer;
        util::BitAddress address = cached.found ?
          middle_begin_[order_minus_2].AddressFor(cached.pointer) :
          util::BitAddress(NULL, 0);
        independent_left = (address.base == NULL) || (node.begin == node.end);
        return MiddlePointer(quant_, order_minus_2, address);
      }

      const uint64_t key_begin = node.begin;
      const uint64_t key_end = node.end;
      uint64_t pointer = 0;
      util::BitAddress address(middle_begin_[order_minus_2].Find(word, node, pointer));
      extend_left = pointer;

      MiddleFindCache::Result result;
      result.pointer = pointer;
      result.next_begin = node.begin;
      result.next_end = node.end;
      result.found = (address.base != NULL);
      find_cache_.Insert(order_minus_2, word, key_begin, key_end, result);

      independent_left = (address.base == NULL) || (node.begin == node.end);
      return MiddlePointer(quant_, order_minus_2, address);
    }

    LongestPointer LookupLongest(WordIndex word, const Node &node) const {
      return LongestPointer(quant_, longest_.Find(word, node));
    }

    bool FastMakeNode(const WordIndex *begin, const WordIndex *end, Node &node) const {
      assert(begin != end);
      bool independent_left;
      uint64_t ignored;
      LookupUnigram(*begin, node, independent_left, ignored);
      for (const WordIndex *i = begin + 1; i < end; ++i) {
        if (independent_left || !LookupMiddle(i - begin - 1, *i, node, independent_left, ignored).Found()) return false;
      }
      return true;
    }

  private:
    friend void BuildTrie<Quant, Bhiksha>(SortedFiles &files, std::vector<uint64_t> &counts, const Config &config, TrieSearch<Quant, Bhiksha> &out, Quant &quant, SortedVocabulary &vocab, BinaryFormat &backing);

    // Middles are managed manually so we can delay construction and they don't have to be copyable.
    void FreeMiddles() {
      for (const Middle *i = middle_begin_; i != middle_end_; ++i) {
        i->~Middle();
      }
      std::free(middle_begin_);
    }

    typedef trie::BitPackedMiddle<Bhiksha> Middle;

    typedef trie::BitPackedLongest Longest;
    Longest longest_;

    Middle *middle_begin_, *middle_end_;
    Quant quant_;

    // Bounded memoization of LookupMiddle outcomes; only touched by the query
    // scoring path (and inert during model construction/building).
    MiddleFindCache find_cache_;

    typedef ::lm::ngram::trie::Unigram Unigram;
    Unigram unigram_;
};

} // namespace trie
} // namespace ngram
} // namespace lm

#endif // LM_SEARCH_TRIE_H
