#ifndef LM_NGRAM_QUERY_H
#define LM_NGRAM_QUERY_H

#include "enumerate_vocab.hh"
#include "model.hh"
#include "../util/file_stream.hh"
#include "../util/file_piece.hh"
#include "../util/usage.hh"

#include <cstdlib>
#include <string>
#include <vector>
#include <cmath>

namespace lm {
namespace ngram {

// Small fixed direct-mapped cache for surface-word -> vocabulary-id lookups.
// The vocabulary has only tens of thousands of distinct strings while the
// input repeats them millions of times (n-best rescoring).  The key is the
// same 64-bit hash both vocabulary implementations index by, and the stored
// value is exactly what Vocabulary::Index returns (0 for OOV), so the mapping
// is exact.  A conflict only causes a recomputation.  ~0.5 MiB.
class WordIdCache {
  public:
    static const std::size_t kSlots = 1u << 15; // 32768 slots

    WordIdCache() : slots_(kSlots) {}

    template <class Vocabulary>
    WordIndex Index(const StringPiece &word, const Vocabulary &vocab) {
      const uint64_t h = detail::HashForVocab(word.data(), word.size());
      Slot &s = slots_[Mix(h) & (kSlots - 1)];
      if (s.used && s.hash == h) return s.id;
      const WordIndex id = vocab.Index(word);
      s.hash = h;
      s.id = id;
      s.used = 1;
      return id;
    }

  private:
    struct Slot {
      uint64_t hash = 0;
      WordIndex id = 0;
      unsigned char used = 0;
    };

    static uint64_t Mix(uint64_t x) {
      x += 0x9e3779b97f4a7c15ULL;
      x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
      x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
      return x ^ (x >> 31);
    }

    std::vector<Slot> slots_;
};

// Memoizes whole FullScore transitions for the query loop.  A transition is
// determined by the input State (KenLM defines State equality as length plus
// the word ids, ignoring the derived backoff floats) and the new word id;
// the model is immutable.  On a hit we replay the exact final log-probability
// and matched n-gram length that FullScore returned and restore the resulting
// State, so every emitted byte and accumulated total is unchanged.  Fixed
// direct-mapped table (~1.2 MiB); full-key compare makes conflicts exact.
class TransitionCache {
  public:
    static const std::size_t kSlots = 1u << 14; // 16384

    TransitionCache() : slots_(kSlots) {}

    bool Lookup(const State &in, WordIndex word, FullScoreReturn &ret, State &out) const {
      const Entry &e = slots_[Index(in, word)];
      if (!e.used || e.ctx_len != in.length || e.word != word) return false;
      for (unsigned char k = 0; k < in.length; ++k) {
        if (e.ctx[k] != in.words[k]) return false;
      }
      ret.prob = e.prob;
      ret.ngram_length = e.ngram_length;
      out = e.out_state;
      return true;
    }

    void Store(const State &in, WordIndex word, const FullScoreReturn &ret, const State &out) const {
      Entry &e = slots_[Index(in, word)];
      e.ctx_len = in.length;
      e.word = word;
      for (unsigned char k = 0; k < KENLM_MAX_ORDER - 1; ++k) e.ctx[k] = 0;
      for (unsigned char k = 0; k < in.length; ++k) e.ctx[k] = in.words[k];
      e.prob = ret.prob;
      e.ngram_length = ret.ngram_length;
      e.out_state = out;
      e.used = 1;
    }

  private:
    struct Entry {
      State out_state;
      uint32_t ctx[KENLM_MAX_ORDER - 1];
      float prob = 0.0f;
      WordIndex word = 0;
      unsigned char ctx_len = 0;
      unsigned char ngram_length = 0;
      unsigned char used = 0;
    };

    static uint64_t Mix(uint64_t x) {
      x += 0x9e3779b97f4a7c15ULL;
      x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
      x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
      return x ^ (x >> 31);
    }

    static std::size_t Index(const State &in, WordIndex word) {
      uint64_t h = static_cast<uint64_t>(in.length) * 0x9e3779b97f4a7c15ULL +
                   static_cast<uint64_t>(word) * 0xbf58476d1ce4e5b9ULL;
      for (unsigned char k = 0; k < in.length; ++k) {
        h ^= static_cast<uint64_t>(in.words[k]) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      }
      return static_cast<std::size_t>(Mix(h)) & (kSlots - 1);
    }

    mutable std::vector<Entry> slots_;
};

class QueryPrinter {
  public:
    QueryPrinter(int fd, bool print_word, bool print_line, bool print_summary, bool flush)
      : out_(fd), print_word_(print_word), print_line_(print_line), print_summary_(print_summary), flush_(flush) {}

    void Word(StringPiece surface, WordIndex vocab, const FullScoreReturn &ret) {
      if (!print_word_) return;
      out_ << surface << '=' << vocab << ' ' << static_cast<unsigned int>(ret.ngram_length)  << ' ' << ret.prob << '\t';
      if (flush_) out_.flush();
    }

    void Line(uint64_t oov, float total) {
      if (!print_line_) return;
      out_ << "Total: " << total << " OOV: " << oov << '\n';
      if (flush_) out_.flush();
    }

    void Summary(double ppl_including_oov, double ppl_excluding_oov, uint64_t corpus_oov, uint64_t corpus_tokens) {
      if (!print_summary_) return;
      out_ <<
        "Perplexity including OOVs:\t" << ppl_including_oov << "\n"
        "Perplexity excluding OOVs:\t" << ppl_excluding_oov << "\n"
        "OOVs:\t" << corpus_oov << "\n"
        "Tokens:\t" << corpus_tokens << '\n';
      out_.flush();
    }

  private:
    util::FileStream out_;
    bool print_word_;
    bool print_line_;
    bool print_summary_;
    bool flush_;
};

template <class Model, class Printer> void Query(const Model &model, bool sentence_context, Printer &printer) {
  typename Model::State state, out;
  lm::FullScoreReturn ret;
  StringPiece word;

  // The vocabulary has only tens of thousands of distinct strings while the
  // input repeats them millions of times; memoize the string -> id mapping
  // with a small fixed table.  The mapping is exactly the vocabulary's own
  // result, so OOV handling and printed ids are unchanged.
  WordIdCache word_ids;

  // Memoize complete scoring transitions across the many similar hypotheses.
  TransitionCache transitions;

  util::FilePiece in(0);

  double corpus_total = 0.0;
  double corpus_total_oov_only = 0.0;
  uint64_t corpus_oov = 0;
  uint64_t corpus_tokens = 0;

  while (true) {
    state = sentence_context ? model.BeginSentenceState() : model.NullContextState();
    float total = 0.0;
    uint64_t oov = 0;

    while (in.ReadWordSameLine(word)) {
      lm::WordIndex vocab = word_ids.Index(word, model.GetVocabulary());
      if (!transitions.Lookup(state, vocab, ret, out)) {
        ret = model.FullScore(state, vocab, out);
        transitions.Store(state, vocab, ret, out);
      }
      if (vocab == model.GetVocabulary().NotFound()) {
        ++oov;
        corpus_total_oov_only += ret.prob;
      }
      total += ret.prob;
      printer.Word(word, vocab, ret);
      ++corpus_tokens;
      state = out;
    }
    // If people don't have a newline after their last query, this won't add a </s>.
    // Sue me.
    try {
      UTIL_THROW_IF('\n' != in.get(), util::Exception, "FilePiece is confused.");
    } catch (const util::EndOfFileException &e) { break; }
    if (sentence_context) {
      const lm::WordIndex end_sentence = model.GetVocabulary().EndSentence();
      if (!transitions.Lookup(state, end_sentence, ret, out)) {
        ret = model.FullScore(state, end_sentence, out);
        transitions.Store(state, end_sentence, ret, out);
      }
      total += ret.prob;
      ++corpus_tokens;
      printer.Word("</s>", end_sentence, ret);
    }
    printer.Line(oov, total);
    corpus_total += total;
    corpus_oov += oov;
  }
  printer.Summary(
      pow(10.0, -(corpus_total / static_cast<double>(corpus_tokens))), // PPL including OOVs
      pow(10.0, -((corpus_total - corpus_total_oov_only) / static_cast<double>(corpus_tokens - corpus_oov))), // PPL excluding OOVs
      corpus_oov,
      corpus_tokens);
}

template <class Model> void Query(const char *file, const Config &config, bool sentence_context, QueryPrinter &printer) {
  Model model(file, config);
  Query<Model, QueryPrinter>(model, sentence_context, printer);
}

} // namespace ngram
} // namespace lm

#endif // LM_NGRAM_QUERY_H


