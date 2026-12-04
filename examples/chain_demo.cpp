// End-to-end demonstration of the x64 load-chain planner library interface.
// It builds a small raw x64 image, runs one solvable and one unsolvable plan
// through the public API, independently verifies the solvable payload word by
// word against the plan, and finishes with CHAIN_DEMO_OK.
#include "chain.hpp"
#include "options.hpp"
#include "program.hpp"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool check(const bool condition, const std::string &what) {
  if (!condition) {
    std::fprintf(stderr, "chain_demo failure: %s\n", what.c_str());
  }
  return condition;
}

std::string write_image(const std::vector<uint8_t> &code) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "rp-chain-demo";
  fs::create_directories(dir);
  const fs::path path = dir / "code.bin";
  std::ofstream os(path, std::ios::binary);
  os.write(reinterpret_cast<const char *>(code.data()),
           std::streamsize(code.size()));
  return path.string();
}

bool run_and_verify_solvable() {
  // pop rdi ; ret                5f c3
  // mov rdi, rsi ; ret           48 89 f7 c3
  const std::vector<uint8_t> code = {0x5f, 0xc3, 0x48, 0x89, 0xf7, 0xc3};
  const std::string path = write_image(code);

  const std::string text =
      "goal rdi 0x1122334455667788\n"
      "value 0x1122334455667788\n"
      "value 0x4141414141414141\n"
      "terminal 0xdeadbeefcafebabe\n"
      "max_gadgets 0x4\n"
      "max_states 0x186a0\n";

  rp_chain::ChainPlan plan;
  std::istringstream in(text);
  std::string error;
  if (!check(rp_chain::parse_chain_plan(in, plan, error),
             "parse solvable plan")) {
    return false;
  }

  rp_chain::ChainResult result;
  {
    Program program(path, CPU::CPU_x64, true);
    const uint64_t base = program.get_image_base_address();
    result = rp_chain::plan_chain_from_program(program, 2, base, plan);
  } // program and all search inputs are destroyed here

  if (!check(result.status == rp_chain::ChainStatus::Ok, "solvable status ok"))
    return false;
  if (!check(!result.words.empty(), "solvable produced words")) return false;
  if (!check(result.gadgets.size() == 1, "shortest chain is one gadget"))
    return false;

  // Independent word-level verification: address, POP constant, terminal.
  if (!check(result.words.size() == 3, "payload has three words")) return false;
  if (!check(result.words[0] == result.gadgets[0].address,
             "first word is the gadget address"))
    return false;
  if (!check(result.words[1] == 0x1122334455667788ULL,
             "pop word carries the goal constant"))
    return false;
  if (!check(result.words[2] == plan.terminal, "final word is terminal"))
    return false;
  if (!check(result.gadgets[0].bytes ==
                 std::vector<uint8_t>({0x5f, 0xc3}),
             "gadget bytes are pop rdi;ret"))
    return false;

  const rp_chain::Term rdi = result.gadgets[0].regs[rp_chain::R_RDI];
  if (!check(!rdi.symbolic && rdi.value == 0x1122334455667788ULL,
             "reported rdi state matches the goal"))
    return false;

  // Every payload byte must avoid the (empty here) bad-byte set and the JSON
  // document must be well-formed enough to carry the status and words.
  const std::string json = rp_chain::render_chain_json(result);
  if (!check(json.find("\"status\": \"ok\"") != std::string::npos,
             "json reports ok"))
    return false;
  if (!check(json.find("0x1122334455667788") != std::string::npos,
             "json carries the goal word"))
    return false;

  std::printf("solvable plan: %zu payload words, %zu gadget(s)\n",
              result.words.size(), result.gadgets.size());
  return true;
}

bool run_and_verify_unsolvable() {
  // No instruction can materialize the requested constant.
  const std::vector<uint8_t> code = {0x31, 0xc0, 0xc3}; // xor eax,eax; ret
  const std::string path = write_image(code);

  const std::string text =
      "goal rdi 0x0badf00d00000001\n"
      "value 0x4141414141414141\n"
      "terminal 0xdeadbeefcafebabe\n"
      "max_gadgets 0x2\n"
      "max_states 0x100\n";

  rp_chain::ChainPlan plan;
  std::istringstream in(text);
  std::string error;
  if (!check(rp_chain::parse_chain_plan(in, plan, error),
             "parse unsolvable plan")) {
    return false;
  }

  Program program(path, CPU::CPU_x64, true);
  const uint64_t base = program.get_image_base_address();
  const rp_chain::ChainResult result =
      rp_chain::plan_chain_from_program(program, 2, base, plan);

  if (!check(result.status == rp_chain::ChainStatus::NoSolution,
             "unsolvable plan returns no_solution"))
    return false;
  if (!check(result.words.empty(), "no_solution exposes no words"))
    return false;
  const std::string json = rp_chain::render_chain_json(result);
  if (!check(json.find("\"status\": \"no_solution\"") != std::string::npos,
             "json reports no_solution"))
    return false;

  std::printf("unsolvable plan: no_solution after %llu extensions\n",
              static_cast<unsigned long long>(result.expanded));
  return true;
}

} // namespace

int main() {
  if (!run_and_verify_solvable()) {
    return 1;
  }
  if (!run_and_verify_unsolvable()) {
    return 1;
  }
  std::printf("CHAIN_DEMO_OK\n");
  return 0;
}
