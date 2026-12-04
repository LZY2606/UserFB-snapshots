// x64 ROP load-chain planner: analysis only, no machine code is ever executed.
#include "chain.hpp"
#include "intelbeaengine.hpp"
#include "program.hpp"
#include "safeint.hpp"
#include <algorithm>
#include <array>
#include <beaengine/BeaEngine.h>
#include <cctype>
#include <cstring>
#include <fmt/format.h>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace rp_chain {

namespace {

const char *reg_name(const int idx) {
  static const char *names[R_COUNT] = {"rax", "rcx", "rdx", "rbx", "rsp",
                                       "rbp", "rsi", "rdi", "r8",  "r9",
                                       "r10", "r11", "r12", "r13", "r14",
                                       "r15"};
  return names[idx];
}

// Parse one of the 15 supported register names; returns -1 otherwise.
int parse_register(const std::string &in) {
  std::string s;
  s.reserve(in.size());
  for (const char c : in) {
    s.push_back(char(std::tolower(uint8_t(c))));
  }
  for (int i = 0; i < R_COUNT; ++i) {
    if (i == R_RSP) {
      continue;
    }
    if (s == reg_name(i)) {
      return i;
    }
  }
  return -1;
}

// Strict unsigned 64-bit hexadecimal: a 0x prefix, 1..16 hex digits, no sign,
// no leading whitespace games. Fails on overflow and any stray character.
bool parse_u64_hex(const std::string &tok, uint64_t &out) {
  if (tok.size() < 3 || tok[0] != '0' ||
      (tok[1] != 'x' && tok[1] != 'X')) {
    return false;
  }
  const std::string digits = tok.substr(2);
  if (digits.empty() || digits.size() > 16) {
    return false;
  }
  uint64_t v = 0;
  for (const char c : digits) {
    int d = -1;
    if (c >= '0' && c <= '9') {
      d = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      d = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      d = c - 'A' + 10;
    } else {
      return false;
    }
    v = (v << 4) | uint64_t(d);
  }
  out = v;
  return true;
}

bool parse_byte_hex(const std::string &tok, uint8_t &out) {
  if (tok.size() != 2) {
    return false;
  }
  int hi = -1, lo = -1;
  auto nibble = [](const char c) {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return -1;
  };
  hi = nibble(tok[0]);
  lo = nibble(tok[1]);
  if (hi < 0 || lo < 0) {
    return false;
  }
  out = uint8_t((hi << 4) | lo);
  return true;
}

std::vector<std::string> tokenize(const std::string &line) {
  std::vector<std::string> toks;
  std::string cur;
  for (const char c : line) {
    if (std::isspace(uint8_t(c))) {
      if (!cur.empty()) {
        toks.push_back(cur);
        cur.clear();
      }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) {
    toks.push_back(cur);
  }
  return toks;
}

// ---------------------------------------------------------------------------
// Machine code level semantics. Every candidate is re-decoded with BeaEngine
// (the production disassembler) and classified from its operand structures;
// disassembly strings are never matched.
// ---------------------------------------------------------------------------

enum MicroKind {
  Micro_Pop,
  Micro_Mov,
  Micro_Xchg,
  Micro_Clear,
  Micro_MovImm32,
  Micro_Nop,
  Micro_AddRsp
};

struct Micro {
  MicroKind kind = Micro_Nop;
  uint8_t dst = R_COUNT;
  uint8_t src = R_COUNT;
  uint64_t imm = 0;
};

enum SlotKind { Slot_Pop, Slot_Fill };

struct Slot {
  SlotKind kind;
  uint8_t reg = R_COUNT; // valid for Slot_Pop
};

struct SemanticGadget {
  uint64_t address = 0;
  std::vector<uint8_t> bytes;
  std::vector<Micro> ops;
  std::vector<Slot> data_slots; // POP words and ADD RSP skip words, in order
  uint64_t add_skip_words = 0;
  uint64_t ret_imm_words = 0;   // words skipped after the RET address
  bool ret_imm16 = false;
};

// BeaEngine encodes GPRs as one-hot bits in Registers.gpr (REG0..REG15).
int gpr_bit_to_index(const uint64_t gpr) {
  if (gpr == 0 || (gpr & (gpr - 1)) != 0) {
    return -1;
  }
  int idx = 0;
  uint64_t b = gpr >> 1;
  while (b) {
    ++idx;
    b >>= 1;
  }
  return idx < R_COUNT ? idx : -1;
}

// Walk legacy prefixes and the optional REX byte and hand back the opcode.
const uint8_t *opcode_byte(const uint8_t *p, const uint8_t *end) {
  static const std::unordered_set<uint8_t> legacy = {
      0xF0, 0xF2, 0xF3, 0x2E, 0x36, 0x3E, 0x26,
      0x64, 0x65, 0x66, 0x67};
  while (p < end && legacy.count(*p)) {
    ++p;
  }
  if (p < end && (*p & 0xF0) == 0x40) {
    ++p;
  }
  return p < end ? p : nullptr;
}

bool is_gpr(const OPTYPE &op, int &index) {
  // BeaEngine marks register operands with OpType == REGISTER_TYPE; the GPR
  // identity is the one-hot bitmask in Registers.gpr.
  if (op.OpType != REGISTER_TYPE) {
    return false;
  }
  index = gpr_bit_to_index(op.Registers.gpr);
  return index >= 0;
}

bool is_constant(const OPTYPE &op) { return (op.OpType & CONSTANT_TYPE) != 0; }

// Classify one non-terminal instruction. False means the whole candidate is
// ineligible: unknown forms can never be skipped inside a gadget.
bool classify_instruction(const DISASM &d, const uint8_t *insn_start,
                          const uint8_t *insn_end, Micro &out) {
  const std::string mnemonic = d.Instruction.Mnemonic;
  int idx1 = -1, idx2 = -1;
  const bool op1_gpr = is_gpr(d.Operand1, idx1);
  const bool op2_gpr = is_gpr(d.Operand2, idx2);

  if (mnemonic == "pop") {
    if (!op1_gpr || d.Operand1.OpSize != 64 || idx1 == R_RSP) {
      return false;
    }
    out = {Micro_Pop, uint8_t(idx1), R_COUNT, 0};
    return true;
  }

  if (mnemonic == "mov") {
    // MOV r64, r64
    if (op1_gpr && op2_gpr && d.Operand1.OpSize == 64 &&
        d.Operand2.OpSize == 64 && idx1 != R_RSP && idx2 != R_RSP) {
      out = {Micro_Mov, uint8_t(idx1), uint8_t(idx2), 0};
      return true;
    }
    // MOV r32, imm32 (the 32-bit write zeroes the upper half on x64).
    if (op1_gpr && d.Operand1.OpSize == 32 && idx1 != R_RSP &&
        is_constant(d.Operand2) && d.Operand2.OpSize == 32) {
      out = {Micro_MovImm32, uint8_t(idx1), R_COUNT,
             uint64_t(d.Instruction.Immediat) & 0xffffffffULL};
      return true;
    }
    return false;
  }

  if (mnemonic == "xchg") {
    // The short 0x90/0x91..0x97 encoding hides its operands from BeaEngine's
    // operand structures; only the ModRM 0x87 r64,r64 form is accepted.
    const uint8_t *opcode = opcode_byte(insn_start, insn_end);
    if (opcode == nullptr || *opcode != 0x87) {
      return false;
    }
    if (!op1_gpr || !op2_gpr || d.Operand1.OpSize != 64 ||
        d.Operand2.OpSize != 64 || idx1 == R_RSP || idx2 == R_RSP) {
      return false;
    }
    out = {Micro_Xchg, uint8_t(idx1), uint8_t(idx2), 0};
    return true;
  }

  if (mnemonic == "xor") {
    // Only the same-register clear is in the supported set.
    if (!op1_gpr || !op2_gpr || idx1 != idx2 || idx1 == R_RSP) {
      return false;
    }
    if (d.Operand1.OpSize != 32 && d.Operand1.OpSize != 64) {
      return false;
    }
    if (d.Operand2.OpSize != d.Operand1.OpSize) {
      return false;
    }
    out = {Micro_Clear, uint8_t(idx1), R_COUNT, 0};
    return true;
  }

  if (mnemonic == "nop") {
    // Plain NOP only; multi-byte NOPs read memory and show a memory operand.
    if (d.Operand1.OpType != NO_ARGUMENT) {
      return false;
    }
    out = {Micro_Nop, R_COUNT, R_COUNT, 0};
    return true;
  }

  if (mnemonic == "add") {
    if (!op1_gpr || idx1 != R_RSP || d.Operand1.OpSize != 64 ||
        !is_constant(d.Operand2)) {
      return false;
    }
    const int64_t signed_imm = d.Instruction.Immediat;
    if (signed_imm < 0) {
      return false;
    }
    const uint64_t imm = uint64_t(signed_imm);
    if (imm % 8 != 0) {
      return false;
    }
    out = {Micro_AddRsp, R_RSP, R_COUNT, imm};
    return true;
  }

  return false;
}

// Re-decode the gadget physically located at |address| in one section.
bool decode_gadget(const ChainSection &section, const uint64_t address,
                   const uint32_t depth, SemanticGadget &out) {
  if (address < section.vaddr) {
    return false;
  }
  const uint64_t offset = address - section.vaddr;
  if (offset >= section.size) {
    return false;
  }

  DISASM disasm{};
  disasm.Options = PrefixedNumeral + NasmSyntax;
  disasm.Archi = uint32_t(IntelBeaEngine::x64);

  const uint8_t *p = section.data + offset;
  const uint8_t *end = section.data + section.size;
  const uint32_t max_instructions = depth + 1; // --rop budget plus the RET
  uint32_t nb_instructions = 0;
  bool terminated = false;

  out = SemanticGadget();
  out.address = address;

  while (p < end) {
    if (nb_instructions >= max_instructions) {
      return false;
    }

    disasm.EIP = UIntPtr(p);
    disasm.VirtualAddr = SafeIntAdd(section.vaddr, uint64_t(p - section.data));
    disasm.SecurityBlock = uint32_t(end - p);
    const int len = Disasm(&disasm);
    if (len == UNKNOWN_OPCODE || len == OUT_OF_BLOCK || len <= 0) {
      return false;
    }

    const uint8_t *insn_start = p;
    const uint8_t *insn_end = p + len;
    p = insn_end;
    ++nb_instructions;
    out.bytes.insert(out.bytes.end(), insn_start, insn_end);

    const bool is_ret = disasm.Instruction.BranchType == RetType;
    if (is_ret) {
      // Near RET only: C3 (RET) or C2 (RET imm16), located after any legacy
      // or REX prefix. Far RET (CA/CB) and every other ending is rejected.
      const uint8_t *opcode = opcode_byte(insn_start, insn_end);
      if (opcode == nullptr || (*opcode != 0xc3 && *opcode != 0xc2)) {
        return false;
      }
      if (*opcode == 0xc2) {
        if (len < 3) {
          return false;
        }
        const uint64_t imm16 =
            uint64_t(insn_end[-2]) | (uint64_t(insn_end[-1]) << 8);
        if (imm16 % 8 != 0) {
          return false;
        }
        out.ret_imm16 = true;
        out.ret_imm_words = imm16 / 8;
      }
      terminated = true;
      break;
    }

    // No internal branch of any kind is tolerated.
    if (disasm.Instruction.BranchType != 0) {
      return false;
    }

    Micro micro{};
    if (!classify_instruction(disasm, insn_start, insn_end, micro)) {
      return false;
    }

    switch (micro.kind) {
    case Micro_Pop: {
      out.ops.push_back(micro);
      out.data_slots.push_back({Slot_Pop, micro.dst});
      break;
    }
    case Micro_AddRsp: {
      const uint64_t words = micro.imm / 8;
      if (out.add_skip_words > std::numeric_limits<uint64_t>::max() - words) {
        return false;
      }
      out.add_skip_words += words;
      out.ops.push_back(micro);
      for (uint64_t i = 0; i < words; ++i) {
        out.data_slots.push_back({Slot_Fill, R_COUNT});
      }
      break;
    }
    default: {
      out.ops.push_back(micro);
      break;
    }
    }
  }

  return terminated;
}

// ---------------------------------------------------------------------------
// Symbolic execution over the 15 data registers.
// ---------------------------------------------------------------------------

using RegState = std::array<Term, R_COUNT>;

RegState initial_state() {
  RegState s{};
  for (int i = 0; i < R_COUNT; ++i) {
    s[i] = Term::symbol(uint8_t(i));
  }
  return s;
}

void apply_micro(RegState &state, const Micro &m, const uint64_t pop_value) {
  switch (m.kind) {
  case Micro_Pop:
    state[m.dst] = Term::constant(pop_value);
    break;
  case Micro_Mov:
    state[m.dst] = state[m.src];
    break;
  case Micro_Xchg:
    std::swap(state[m.dst], state[m.src]);
    break;
  case Micro_Clear:
    state[m.dst] = Term::constant(0);
    break;
  case Micro_MovImm32:
    state[m.dst] = Term::constant(m.imm);
    break;
  case Micro_Nop:
  case Micro_AddRsp:
    break;
  }
}

bool goals_satisfied(const RegState &state, const ChainPlan &plan) {
  for (const auto &[reg, value] : plan.goals) {
    const Term &t = state[reg];
    if (t.symbolic || t.value != value) {
      return false;
    }
  }
  for (const int reg : plan.keeps) {
    const Term &t = state[reg];
    if (!t.symbolic || t.origin != reg) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Payload byte validation.
// ---------------------------------------------------------------------------

bool word_has_bad_byte(const uint64_t word, const ChainPlan &plan) {
  if (!plan.has_bad) {
    return false;
  }
  uint64_t w = word;
  for (int i = 0; i < 8; ++i) {
    if (plan.bad[w & 0xff]) {
      return true;
    }
    w >>= 8;
  }
  return false;
}

struct StateKey {
  RegState state;
  uint32_t post_fill = 0;
  std::vector<uint64_t> words;

  bool operator==(const StateKey &o) const {
    return post_fill == o.post_fill && words == o.words && state == o.state;
  }
};

struct StateKeyHash {
  size_t operator()(const StateKey &k) const {
    uint64_t h = 1469598103934665603ULL ^ k.post_fill;
    for (const Term &t : k.state) {
      const uint64_t kind = t.symbolic ? 0xa5a5a5a5a5a5a5a5ULL : 0;
      const uint64_t payload = t.symbolic ? uint64_t(t.origin) : t.value;
      for (const uint64_t v : {kind, payload}) {
        h ^= v;
        h *= 1099511628211ULL;
      }
    }
    for (const uint64_t w : k.words) {
      h ^= w;
      h *= 1099511628211ULL;
    }
    return size_t(h);
  }
};

struct Node {
  RegState state;
  size_t parent = size_t(-1);
  uint32_t depth = 0;
  uint64_t address = 0;
  std::vector<uint8_t> gadget_bytes;
  std::vector<uint64_t> words; // committed payload, pending RET address excluded
  uint32_t post_fill = 0;      // fillers after the pending RET address
};

// Smallest pool word whose eight bytes are all allowed.
bool smallest_legal_fill(const ChainPlan &plan, uint64_t &out) {
  for (const uint64_t v : plan.values) {
    if (!word_has_bad_byte(v, plan)) {
      out = v;
      return true;
    }
  }
  return false;
}

} // namespace

// ---------------------------------------------------------------------------
// Plan file parsing
// ---------------------------------------------------------------------------

bool parse_chain_plan(std::istream &is, ChainPlan &out, std::string &error) {
  out = ChainPlan();
  std::array<bool, R_COUNT> used{};
  bool has_terminal = false, has_max_gadgets = false, has_max_states = false;
  std::unordered_set<uint64_t> value_seen;
  std::string line;
  size_t line_no = 0;

  auto fail = [&](const std::string &msg) {
    error = fmt::format("line {}: {}", line_no, msg);
    return false;
  };

  while (std::getline(is, line)) {
    ++line_no;
    const std::vector<std::string> toks = tokenize(line);
    if (toks.empty()) {
      continue;
    }
    const std::string kw = toks[0];

    if (kw == "goal") {
      if (toks.size() != 3) {
        return fail("goal expects <register> <hex value>");
      }
      const int reg = parse_register(toks[1]);
      if (reg < 0) {
        return fail(fmt::format("unknown register '{}'", toks[1]));
      }
      uint64_t value = 0;
      if (!parse_u64_hex(toks[2], value)) {
        return fail(fmt::format("invalid 64-bit hex value '{}'", toks[2]));
      }
      if (used[reg]) {
        return fail(fmt::format("register {} appears more than once", toks[1]));
      }
      used[reg] = true;
      out.goals.emplace_back(reg, value);
    } else if (kw == "keep") {
      if (toks.size() != 2) {
        return fail("keep expects <register>");
      }
      const int reg = parse_register(toks[1]);
      if (reg < 0) {
        return fail(fmt::format("unknown register '{}'", toks[1]));
      }
      if (used[reg]) {
        return fail(fmt::format("register {} appears more than once", toks[1]));
      }
      used[reg] = true;
      out.keeps.push_back(reg);
    } else if (kw == "value") {
      if (toks.size() != 2) {
        return fail("value expects one hex word");
      }
      uint64_t value = 0;
      if (!parse_u64_hex(toks[1], value)) {
        return fail(fmt::format("invalid 64-bit hex value '{}'", toks[1]));
      }
      if (value_seen.insert(value).second) {
        out.values.push_back(value);
      }
    } else if (kw == "terminal") {
      if (toks.size() != 2) {
        return fail("terminal expects one hex word");
      }
      if (has_terminal) {
        return fail("terminal may appear only once");
      }
      if (!parse_u64_hex(toks[1], out.terminal)) {
        return fail(fmt::format("invalid 64-bit hex value '{}'", toks[1]));
      }
      has_terminal = true;
    } else if (kw == "bad") {
      if (toks.size() < 2) {
        return fail("bad expects at least one byte");
      }
      for (size_t i = 1; i < toks.size(); ++i) {
        uint8_t b = 0;
        if (!parse_byte_hex(toks[i], b)) {
          return fail(fmt::format("invalid bad byte '{}'", toks[i]));
        }
        out.bad[b] = true;
        out.has_bad = true;
      }
    } else if (kw == "max_gadgets") {
      if (toks.size() != 2) {
        return fail("max_gadgets expects one integer");
      }
      if (has_max_gadgets) {
        return fail("max_gadgets may appear only once");
      }
      uint64_t v = 0;
      if (!parse_u64_hex(toks[1], v) || v < 1 || v > 6) {
        return fail("max_gadgets must be a hex value in [0x1, 0x6]");
      }
      out.max_gadgets = uint32_t(v);
      has_max_gadgets = true;
    } else if (kw == "max_states") {
      if (toks.size() != 2) {
        return fail("max_states expects one integer");
      }
      if (has_max_states) {
        return fail("max_states may appear only once");
      }
      uint64_t v = 0;
      if (!parse_u64_hex(toks[1], v) || v < 1 || v > 200000) {
        return fail("max_states must be a hex value in [0x1, 0x30d40]");
      }
      out.max_states = uint32_t(v);
      has_max_states = true;
    } else {
      return fail(fmt::format("unknown directive '{}'", kw));
    }
  }

  if (out.values.empty() || out.values.size() > 8) {
    error = fmt::format("value must contain between 1 and 8 distinct words, "
                        "got {}",
                        out.values.size());
    return false;
  }
  if (!has_terminal) {
    error = "terminal is required";
    return false;
  }
  if (!has_max_gadgets) {
    error = "max_gadgets is required";
    return false;
  }
  if (!has_max_states) {
    error = "max_states is required";
    return false;
  }
  out.has_terminal = true;
  out.has_max_gadgets = true;
  out.has_max_states = true;
  std::sort(out.values.begin(), out.values.end());
  return true;
}

// ---------------------------------------------------------------------------
// Candidate extraction: production searcher output + physical re-decode
// ---------------------------------------------------------------------------

namespace {

std::vector<SemanticGadget>
build_candidates(const ChainRequest &request, const GadgetMultiset &gadgets) {
  std::vector<SemanticGadget> candidates;
  std::unordered_set<uint64_t> seen_addresses;

  for (const Gadget &g : gadgets) {
    const uint64_t address = g.get_first_absolute_address();
    if (!seen_addresses.insert(address).second) {
      continue;
    }

    const ChainSection *section = nullptr;
    for (const ChainSection &s : request.sections) {
      // Overflow-safe containment: section end must not wrap around.
      if (address >= s.vaddr && s.size != 0 &&
          address - s.vaddr < s.size) {
        section = &s;
        break;
      }
    }
    if (section == nullptr) {
      continue;
    }

    SemanticGadget sem;
    if (!decode_gadget(*section, address, request.rop_depth, sem)) {
      continue;
    }
    candidates.push_back(std::move(sem));
  }

  std::sort(candidates.begin(), candidates.end(),
            [](const SemanticGadget &a, const SemanticGadget &b) {
              return a.address < b.address;
            });
  return candidates;
}

std::string hex_word(const uint64_t w) { return fmt::format("0x{:016x}", w); }

std::string hex_bytes(const std::vector<uint8_t> &bytes) {
  std::string s;
  for (const uint8_t b : bytes) {
    s += fmt::format("{:02x}", b);
  }
  return s;
}

std::string term_to_string(const Term &t) {
  if (t.symbolic) {
    std::string name = reg_name(t.origin);
    for (char &c : name) {
      c = char(std::toupper(uint8_t(c)));
    }
    return name;
  }
  return hex_word(t.value);
}

// Escape a string for inclusion inside a JSON double-quoted value.
std::string json_escape(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  for (const char raw : in) {
    const uint8_t c = uint8_t(raw);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        out += fmt::format("\\u{:04x}", c);
      } else {
        out.push_back(char(c));
      }
    }
  }
  return out;
}

} // namespace

ChainResult plan_chain(const ChainRequest &request,
                       const GadgetMultiset &gadgets) {
  ChainResult result;
  const ChainPlan &plan = request.plan;
  const std::vector<SemanticGadget> candidates =
      build_candidates(request, gadgets);

  uint64_t fill_value = 0;
  const bool have_fill = smallest_legal_fill(plan, fill_value);

  Node root;
  root.state = initial_state();
  std::vector<Node> nodes;
  nodes.reserve(plan.max_states + 1);
  nodes.push_back(std::move(root));

  std::vector<size_t> current{0};
  std::unordered_set<StateKey, StateKeyHash> visited;
  visited.insert({nodes[0].state, 0, {}});

  uint64_t expanded = 0;
  bool exhausted = false;

  // Finalize a goal-satisfying node with the terminal word and its trailing
  // RET imm16 skip region, applying the full payload bad-byte check.
  const auto terminalize = [&](const size_t id,
                               std::vector<uint64_t> &out_words) -> bool {
    const Node &n = nodes[id];
    if (n.post_fill != 0 && !have_fill) {
      return false;
    }
    if (word_has_bad_byte(plan.terminal, plan)) {
      return false;
    }
    out_words = n.words;
    out_words.push_back(plan.terminal);
    for (uint32_t i = 0; i < n.post_fill; ++i) {
      if (word_has_bad_byte(fill_value, plan)) {
        return false;
      }
      out_words.push_back(fill_value);
    }
    return true;
  };

  // Enumerate every POP assignment of a gadget in lexicographic order (the
  // last POP slot varies fastest, values ascending numerically).
  const auto enumerate = [&](auto &&self, const size_t parent_id,
                             const SemanticGadget &sg,
                             std::vector<uint64_t> &pops,
                             const size_t pop_idx,
                             const std::vector<Slot> &slots) -> void {
    if (exhausted) {
      return;
    }
    if (pop_idx < pops.size()) {
      for (const uint64_t v : plan.values) {
        pops[pop_idx] = v;
        self(self, parent_id, sg, pops, pop_idx + 1, slots);
        if (exhausted) {
          return;
        }
      }
      return;
    }

    // One candidate chain extension: a gadget instance plus a complete choice
    // of POP words. The generation budget is checked first, so expanded never
    // exceeds max_states and any still-pending enumeration signals truncation.
    if (expanded >= plan.max_states) {
      exhausted = true;
      return;
    }
    ++expanded;

    const Node &parent = nodes[parent_id];

    // This extension needs a pool filler only for the previous gadget's
    // RET imm16 skip region and for this gadget's ADD-RSP skip words. Chains
    // without any skip region must work even when the pool has no usable
    // filler (for example a plain XOR-clear ending on a normal RET).
    const size_t skip_words =
        parent.post_fill +
        std::count_if(slots.begin(), slots.end(),
                      [](const Slot &s) { return s.kind == Slot_Fill; });
    if (skip_words != 0 && !have_fill) {
      return;
    }

    Node child;
    child.parent = parent_id;
    child.depth = parent.depth + 1;
    child.address = sg.address;
    child.gadget_bytes = sg.bytes;
    child.post_fill = uint32_t(sg.ret_imm_words);
    child.words = parent.words;

    if (parent.depth == 0) {
      // First payload word is the first gadget address.
      child.words.push_back(sg.address);
    } else {
      // Finalize the previous gadget's pending RET: its address word and the
      // RET imm16 skip region.
      child.words.push_back(sg.address);
      for (uint32_t i = 0; i < parent.post_fill; ++i) {
        child.words.push_back(fill_value);
      }
    }

    // Lay the gadget's data words out in real execution order.
    size_t pop_cursor = 0;
    for (const Slot &slot : slots) {
      const uint64_t word =
          slot.kind == Slot_Pop ? pops[pop_cursor++] : fill_value;
      child.words.push_back(word);
    }

    // Every payload byte, including high address bytes, must be legal.
    for (const uint64_t word : child.words) {
      if (word_has_bad_byte(word, plan)) {
        return;
      }
    }

    // Symbolic execution of the whole gadget.
    child.state = parent.state;
    pop_cursor = 0;
    for (const Micro &m : sg.ops) {
      const uint64_t pop_value =
          m.kind == Micro_Pop ? pops[pop_cursor++] : 0;
      apply_micro(child.state, m, pop_value);
    }

    // Equivalent states at an identical payload (same words and the same
    // pending RET imm16 skip count) are merged; the first occurrence is the
    // lexicographically smallest thanks to the traversal order. Counts and
    // truncation are unaffected (counting happened above).
    const StateKey key{child.state, child.post_fill, child.words};
    if (!visited.insert(key).second) {
      return;
    }

    nodes.push_back(std::move(child));
    current.push_back(nodes.size() - 1);
  };

  struct Complete {
    size_t node_id;
    std::vector<uint64_t> words;
  };
  std::vector<Complete> complete;

  for (uint32_t level = 1; level <= plan.max_gadgets && !exhausted; ++level) {
    const std::vector<size_t> parents = std::move(current);
    current.clear();

    for (const size_t parent_id : parents) {
      if (exhausted) {
        break;
      }

      // A node from a previous level whose register state already satisfies
      // every goal can terminate here, but only if it is terminalizable
      // (legal terminal word and any RET imm16 skip words). The root is
      // excluded since the chain must be non-empty.
      if (parent_id != 0 &&
          goals_satisfied(nodes[parent_id].state, plan)) {
        std::vector<uint64_t> words;
        if (terminalize(parent_id, words)) {
          complete.push_back({parent_id, std::move(words)});
        }
      }

      for (const SemanticGadget &sg : candidates) {
        if (exhausted) {
          break;
        }
        const size_t nb_pops =
            std::count_if(sg.data_slots.begin(), sg.data_slots.end(),
                          [](const Slot &s) { return s.kind == Slot_Pop; });
        std::vector<uint64_t> pops(nb_pops);
        enumerate(enumerate, parent_id, sg, pops, 0, sg.data_slots);
      }
    }

    // Goal-satisfying nodes produced at this exact depth; one that cannot be
    // terminalized yet is still extended on the next iteration, because a
    // deeper chain ending in a plain RET may remain viable.
    for (const size_t id : current) {
      if (goals_satisfied(nodes[id].state, plan)) {
        std::vector<uint64_t> words;
        if (terminalize(id, words)) {
          complete.push_back({id, std::move(words)});
        }
      }
    }

    // A terminalizable solution at a fully explored level is, by BFS, a
    // shortest one. If the budget tripped mid-level we cannot claim that, so
    // fall through to budget_exhausted even when candidates were found.
    if (!complete.empty() && !exhausted) {
      break;
    }
  }

  result.expanded = expanded;

  if (exhausted) {
    result.status = ChainStatus::BudgetExhausted;
    return result;
  }

  if (complete.empty()) {
    result.status = ChainStatus::NoSolution;
    return result;
  }

  // Fewest gadgets (all terminalizable solutions share the first BFS level
  // that produced one), then fewest payload bytes, then lexicographic order of
  // the unsigned word sequence.
  std::stable_sort(complete.begin(), complete.end(),
                   [&](const Complete &a, const Complete &b) {
                     const Node &na = nodes[a.node_id];
                     const Node &nb = nodes[b.node_id];
                     if (na.depth != nb.depth) {
                       return na.depth < nb.depth;
                     }
                     if (a.words.size() != b.words.size()) {
                       return a.words.size() < b.words.size();
                     }
                     return a.words < b.words;
                   });

  const Complete &best = complete.front();

  // Reconstruct the gadget chain in execution order.
  std::vector<size_t> chain;
  for (size_t id = best.node_id; id != size_t(-1); id = nodes[id].parent) {
    chain.push_back(id);
  }
  std::reverse(chain.begin(), chain.end());
  chain.erase(chain.begin()); // drop the root node

  result.status = ChainStatus::Ok;
  result.words = best.words;
  result.gadgets.reserve(chain.size());
  for (const size_t id : chain) {
    const Node &n = nodes[id];
    ChainGadget cg;
    cg.address = n.address;
    cg.bytes = n.gadget_bytes;
    cg.regs = n.state;
    result.gadgets.push_back(std::move(cg));
  }
  return result;
}

ChainResult plan_chain_from_program(Program &program, const uint32_t rop_depth,
                                    const uint64_t base,
                                    const ChainPlan &plan) {
  if (program.get_cpu_class_name() != "x64") {
    ChainResult r;
    r.status = ChainStatus::InvalidPlan;
    r.error = "chain planning is only supported on x64 binaries (got " +
              program.get_cpu_class_name() + ")";
    return r;
  }

  GadgetMultiset gadgets = program.find_gadgets(rop_depth, 0, 2, base);
  std::vector<Section> sections = program.get_executable_sections(base);

  ChainRequest request;
  request.rop_depth = rop_depth;
  request.plan = plan;
  for (const Section &section : sections) {
    const auto &buffer = section.get_section_buffer();
    request.sections.push_back(
        {buffer.data(), buffer.size(), section.get_vaddr()});
  }
  return plan_chain(request, gadgets);
}

const char *chain_status_string(const ChainStatus status) {
  switch (status) {
  case ChainStatus::InvalidPlan:
    return "invalid_plan";
  case ChainStatus::NoSolution:
    return "no_solution";
  case ChainStatus::BudgetExhausted:
    return "budget_exhausted";
  case ChainStatus::Ok:
    return "ok";
  }
  return "invalid_plan";
}

std::string render_chain_json(const ChainResult &result) {
  std::string out;
  out += "{\n";
  out += fmt::format("  \"status\": \"{}\",\n",
                     chain_status_string(result.status));
  out += fmt::format("  \"expanded\": {},\n", result.expanded);

  if (result.status != ChainStatus::Ok) {
    if (result.error.empty()) {
      out += "  \"error\": \"\"\n";
    } else {
      out += fmt::format("  \"error\": \"{}\"\n",
                         json_escape(result.error));
    }
    out += "}\n";
    return out;
  }

  out += "  \"words\": [";
  for (size_t i = 0; i < result.words.size(); ++i) {
    if (i) {
      out += ", ";
    }
    out += '"';
    out += hex_word(result.words[i]);
    out += '"';
  }
  out += "],\n";

  out += "  \"gadgets\": [\n";
  for (size_t gi = 0; gi < result.gadgets.size(); ++gi) {
    const ChainGadget &cg = result.gadgets[gi];
    out += "    {\n";
    out += fmt::format("      \"address\": \"{}\",\n", hex_word(cg.address));
    out += fmt::format("      \"bytes\": \"{}\",\n", hex_bytes(cg.bytes));
    out += "      \"regs\": {";
    bool first = true;
    for (int r = 0; r < R_COUNT; ++r) {
      if (r == R_RSP) {
        continue;
      }
      if (!first) {
        out += ",";
      }
      first = false;
      out += fmt::format("\n        \"{}\": \"{}\"", reg_name(r),
                         term_to_string(cg.regs[r]));
    }
    out += "\n      }\n";
    out += gi + 1 == result.gadgets.size() ? "    }\n" : "    },\n";
  }
  out += "  ]\n";
  out += "}\n";
  return out;
}

} // namespace rp_chain
