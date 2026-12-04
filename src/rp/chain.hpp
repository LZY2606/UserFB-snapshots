// x64 ROP load-chain planner: analysis only, no machine code is ever executed.
#pragma once

#include "gadget.hpp"
#include <array>
#include <cstdint>
#include <istream>
#include <string>
#include <utility>
#include <vector>

class Program;

namespace rp_chain {

// Architectural x64 register indices (the Intel encoding order; RSP keeps its
// architectural slot 4 but is never used as a data register).
enum RegIndex : int {
  R_RAX = 0,
  R_RCX = 1,
  R_RDX = 2,
  R_RBX = 3,
  R_RSP = 4,
  R_RBP = 5,
  R_RSI = 6,
  R_RDI = 7,
  R_R8 = 8,
  R_R9 = 9,
  R_R10 = 10,
  R_R11 = 11,
  R_R12 = 12,
  R_R13 = 13,
  R_R14 = 14,
  R_R15 = 15,
  R_COUNT = 16
};

// A register slot either holds the opaque initial value of one register
// (symbolic term) or a concrete 64-bit constant.
struct Term {
  bool symbolic = true;
  uint8_t origin = 0; // valid when symbolic: the RegIndex of the initial value
  uint64_t value = 0; // valid when !symbolic

  static Term symbol(const uint8_t r) {
    Term t;
    t.symbolic = true;
    t.origin = r;
    t.value = 0;
    return t;
  }

  static Term constant(const uint64_t v) {
    Term t;
    t.symbolic = false;
    t.origin = 0;
    t.value = v;
    return t;
  }

  bool operator==(const Term &o) const {
    return symbolic == o.symbolic && origin == o.origin && value == o.value;
  }
};

// A view over an executable section of the target. The planner never owns the
// pointed-to memory; it must outlive the plan_chain() call.
struct ChainSection {
  const uint8_t *data = nullptr;
  size_t size = 0;
  uint64_t vaddr = 0;
};

// The parsed planning request (one line per directive in the plan file).
struct ChainPlan {
  std::vector<std::pair<int, uint64_t>> goals; // register index -> target value
  std::vector<int> keeps;                      // registers keeping their input
  std::vector<uint64_t> values;                // sorted, de-duplicated, 1..8 words
  uint64_t terminal = 0;
  std::array<bool, 256> bad{};
  bool has_terminal = false;
  bool has_bad = false;
  uint32_t max_gadgets = 0;
  uint32_t max_states = 0;
  bool has_max_gadgets = false;
  bool has_max_states = false;
};

struct ChainRequest {
  std::vector<ChainSection> sections;
  uint32_t rop_depth = 0; // the same instruction budget as the --rop search
  ChainPlan plan;
};

enum class ChainStatus {
  InvalidPlan,
  NoSolution,
  BudgetExhausted,
  Ok
};

struct ChainGadget {
  uint64_t address = 0;
  std::vector<uint8_t> bytes;
  std::array<Term, R_COUNT> regs{}; // register state once the gadget completes
};

// The result owns every piece of data it exposes; the search inputs may be
// released as soon as plan_chain() returns.
struct ChainResult {
  ChainStatus status = ChainStatus::NoSolution;
  std::string error; // populated for InvalidPlan
  uint64_t expanded = 0;
  std::vector<uint64_t> words; // little-endian 8-byte payload words (ok only)
  std::vector<ChainGadget> gadgets; // ok only
};

// Parse the line-oriented plan format. On failure returns false and fills
// |error| with a human readable explanation.
bool parse_chain_plan(std::istream &is, ChainPlan &out, std::string &error);

// Run the planner. |gadgets| is the raw output of the production gadget
// searcher; the planner re-decodes every candidate address from |sections|.
ChainResult plan_chain(const ChainRequest &request,
                       const GadgetMultiset &gadgets);

// Convenience entry used by the CLI and embedding applications: it runs the
// production gadget search on |program|, gathers the executable sections and
// invokes the planner. Non-x64 programs fail with InvalidPlan instead of
// being planned.
ChainResult plan_chain_from_program(Program &program, uint32_t rop_depth,
                                    uint64_t base, const ChainPlan &plan);

// Render a result as the JSON document printed on stdout.
std::string render_chain_json(const ChainResult &result);

// Translate a status to the wire spelling used in the JSON document.
const char *chain_status_string(ChainStatus status);

} // namespace rp_chain
