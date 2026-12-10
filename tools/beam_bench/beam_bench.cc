// Small beam-search benchmark driver for a local decoder-only model.
//
//   beam_bench <model_dir> [--vocab-words N] [--prompts N] [--prompt-len N] [--batch N] [--beam N]
//              [--length-penalty F] [--max-length N] [--hyps N] [--seed N]
//              [--out results.txt]
//
// Prints CPU and wall time for the whole run; with --out, writes every
// hypothesis (tokens and score) so that runs can be compared.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include <sys/resource.h>

#include <ctranslate2/generator.h>

static double cpu_seconds() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec
    + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
}

int main(int argc, char* argv[]) {
  if (argc < 2) {
    std::cerr << "usage: beam_bench <model_dir> [options]" << std::endl;
    return 2;
  }
  std::string model_dir = argv[1];
  size_t vocab_words = 3997, num_prompts = 32, prompt_len = 6, batch = 8, beam = 4, max_length = 128, hyps = 1;
  float length_penalty = 1;
  unsigned seed = 7;
  std::string out_path;
  for (int i = 2; i + 1 < argc; i += 2) {
    std::string k = argv[i];
    std::string v = argv[i + 1];
    if (k == "--vocab-words") vocab_words = std::stoul(v);
    else if (k == "--prompts") num_prompts = std::stoul(v);
    else if (k == "--prompt-len") prompt_len = std::stoul(v);
    else if (k == "--batch") batch = std::stoul(v);
    else if (k == "--beam") beam = std::stoul(v);
    else if (k == "--max-length") max_length = std::stoul(v);
    else if (k == "--hyps") hyps = std::stoul(v);
    else if (k == "--length-penalty") length_penalty = std::stof(v);
    else if (k == "--seed") seed = std::stoul(v);
    else if (k == "--out") out_path = v;
    else { std::cerr << "unknown option " << k << std::endl; return 2; }
  }

  ctranslate2::Generator generator(model_dir, ctranslate2::Device::CPU,
                                   ctranslate2::ComputeType::FLOAT32,
                                   {0}, false, ctranslate2::ReplicaPoolConfig{1, 1});

  std::mt19937 rng(seed);
  std::uniform_int_distribution<size_t> dist(0, vocab_words - 1);
  std::vector<std::vector<std::string>> prompts(num_prompts);
  for (auto& p : prompts) {
    p.push_back("<s>");
    for (size_t j = 0; j < prompt_len; ++j)
      p.push_back("t" + std::to_string(dist(rng)));
  }

  ctranslate2::GenerationOptions options;
  options.beam_size = beam;
  options.length_penalty = length_penalty;
  options.max_length = max_length;
  options.num_hypotheses = hyps;
  options.return_scores = true;
  options.include_prompt_in_result = false;

  const double c0 = cpu_seconds();
  const auto w0 = std::chrono::steady_clock::now();
  std::vector<ctranslate2::GenerationResult> results;
  for (size_t start = 0; start < prompts.size(); start += batch) {
    std::vector<std::vector<std::string>> chunk(
      prompts.begin() + start, prompts.begin() + std::min(prompts.size(), start + batch));
    auto futures = generator.generate_batch_async(chunk, options);
    for (auto& f : futures)
      results.emplace_back(f.get());
  }
  const double cpu = cpu_seconds() - c0;
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();

  size_t total_tokens = 0;
  std::ofstream out;
  if (!out_path.empty())
    out.open(out_path);
  for (size_t i = 0; i < results.size(); ++i) {
    for (size_t h = 0; h < results[i].sequences.size(); ++h) {
      total_tokens += results[i].sequences[h].size();
      if (out) {
        out << i << "\t" << h << "\t";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6f", results[i].scores.empty() ? 0.f : results[i].scores[h]);
        out << buf << "\t";
        for (size_t t = 0; t < results[i].sequences[h].size(); ++t)
          out << (t ? " " : "") << results[i].sequences[h][t];
        out << "\n";
      }
    }
  }
  std::printf("prompts=%zu beam=%zu length_penalty=%g max_length=%zu tokens=%zu cpu_s=%.3f wall_s=%.3f\n",
              results.size(), beam, length_penalty, max_length, total_tokens, cpu, wall);
  return 0;
}
