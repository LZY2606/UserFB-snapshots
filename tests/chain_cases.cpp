// Task cases for the x64 load-chain planner. Every case uses hand-written
// machine code and an independent concrete-value replay (a compact emulator
// written for these tests) rather than comparing two planner outputs.
#include "chain.hpp"
#include "options.hpp"
#include "program.hpp"
#include "toolbox.hpp"
#include "x64.hpp"
#include "task_support/check.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace rc = rp_chain;
using rc::R_R12;
using rc::R_RBX;

void put16(std::vector<uint8_t> &b, size_t off, uint64_t v) {
  b[off + 0] = uint8_t(v);
  b[off + 1] = uint8_t(v >> 8);
}
void put32(std::vector<uint8_t> &b, size_t off, uint64_t v) {
  for (int i = 0; i < 4; ++i) {
    b[off + i] = uint8_t(v >> (8 * i));
  }
}
void put64(std::vector<uint8_t> &b, size_t off, uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    b[off + i] = uint8_t(v >> (8 * i));
  }
}

bool parse_plan(const std::string &text, rc::ChainPlan &plan) {
  std::istringstream is(text);
  std::string err;
  return rc::parse_chain_plan(is, plan, err);
}

// Run the production searcher followed by the planner on a raw x64 image.
rc::ChainResult run_raw(const std::vector<uint8_t> &code,
                        const rc::ChainPlan &plan, const uint32_t depth = 4,
                        const uint64_t vaddr = 0) {
  x64 cpu;
  std::mutex m;
  GadgetMultiset gadgets;
  cpu.find_gadget_in_memory(code, vaddr, depth, gadgets, 0, m);

  rc::ChainRequest req;
  req.rop_depth = depth;
  req.plan = plan;
  req.sections.push_back({code.data(), code.size(), vaddr});
  return rc::plan_chain(req, gadgets);
}

rc::ChainResult run_raw_text(const std::vector<uint8_t> &code,
                             const std::string &plan_text,
                             const uint32_t depth = 4) {
  rc::ChainPlan plan;
  if (!parse_plan(plan_text, plan)) {
    rc::ChainResult r;
    r.status = rc::ChainStatus::InvalidPlan;
    return r;
  }
  return run_raw(code, plan, depth);
}

// ---------------------------------------------------------------------------
// Independent concrete replay. This emulator only understands the exact
// hand-written opcode forms used by the tests; it shares no execution logic
// with the planner.
// ---------------------------------------------------------------------------

struct Replay {
  const std::vector<uint8_t> &image;
  uint64_t image_base = 0;
  std::array<uint64_t, 16> gpr{};
  std::array<uint64_t, 16> initial{};
  const std::vector<uint64_t> &words;
  const rc::ChainPlan &plan;
  size_t sp = 0; // word index, models RSP
  std::string failure;

  Replay(const std::vector<uint8_t> &img, uint64_t base,
         const std::vector<uint64_t> &w, const rc::ChainPlan &p)
      : image(img), image_base(base), words(w), plan(p) {}

  uint8_t rb(size_t o) { return image.at(o); }
  uint16_t r16(size_t o) { return uint16_t(rb(o) | (rb(o + 1) << 8)); }
  uint32_t r32(size_t o) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      v |= uint32_t(rb(o + i)) << (8 * i);
    }
    return v;
  }

  bool run() {
    for (int i = 0; i < 16; ++i) {
      // Distinct concrete opaque initial values.
      initial[i] = gpr[i] = 0x6161000000000000ULL + uint64_t(i) * 0x10101;
    }
    if (words.empty()) {
      failure = "empty payload";
      return false;
    }

    uint64_t rip = words[sp++];
    while (true) {
      if (rip == plan.terminal) {
        if (sp != words.size()) {
          failure = "terminal reached before payload end";
          return false;
        }
        for (const auto &goal : plan.goals) {
          if (gpr[goal.first] != goal.second) {
            failure = "goal mismatch in replay";
            return false;
          }
        }
        for (const int keep : plan.keeps) {
          if (gpr[keep] != initial[keep]) {
            failure = "keep violated in replay";
            return false;
          }
        }
        return true;
      }

      size_t p = size_t(rip - image_base);
      bool done = false;
      while (!done) {
        uint8_t rex = 0;
        if ((rb(p) & 0xf0) == 0x40) {
          rex = rb(p++);
        }
        const bool rexR = (rex & 0x04) != 0;
        const bool rexB = (rex & 0x01) != 0;
        const uint8_t op = rb(p++);

        if (op >= 0x58 && op <= 0x5f) { // POP r64
          const int reg = (op & 7) | (rexB ? 8 : 0);
          if (sp >= words.size()) {
            failure = "pop past payload";
            return false;
          }
          gpr[reg] = words[sp++];
        } else if (op == 0x89 || op == 0x8b) { // MOV r64,r64 (ModRM reg)
          const uint8_t m = rb(p++);
          if ((m & 0xc0) != 0xc0) {
            failure = "unexpected mov modrm";
            return false;
          }
          const int reg = ((m >> 3) & 7) | (rexR ? 8 : 0);
          const int rm = (m & 7) | (rexB ? 8 : 0);
          if (op == 0x89) {
            gpr[rm] = gpr[reg];
          } else {
            gpr[reg] = gpr[rm];
          }
        } else if (op == 0x87) { // XCHG r64,r64
          const uint8_t m = rb(p++);
          if ((m & 0xc0) != 0xc0) {
            failure = "unexpected xchg modrm";
            return false;
          }
          const int reg = ((m >> 3) & 7) | (rexR ? 8 : 0);
          const int rm = (m & 7) | (rexB ? 8 : 0);
          std::swap(gpr[reg], gpr[rm]);
        } else if (op == 0x31) { // XOR r,r (same register clear)
          const uint8_t m = rb(p++);
          if ((m & 0xc0) != 0xc0) {
            failure = "unexpected xor modrm";
            return false;
          }
          const int reg = ((m >> 3) & 7) | (rexR ? 8 : 0);
          const int rm = (m & 7) | (rexB ? 8 : 0);
          if (reg != rm) {
            failure = "xor of distinct registers";
            return false;
          }
          gpr[reg] = 0;
        } else if (op >= 0xb8 && op <= 0xbf) { // MOV r32,imm32
          const int reg = (op & 7) | (rexB ? 8 : 0);
          gpr[reg] = r32(p); // zero-extended
          p += 4;
        } else if (op == 0x83 || op == 0x81) { // ADD RSP,imm
          const uint8_t m = rb(p++);
          if ((m & 0xc0) != 0xc0 || (m & 7) != 4 || ((m >> 3) & 7) != 0) {
            failure = "unexpected add form";
            return false;
          }
          uint64_t imm = 0;
          if (op == 0x83) {
            imm = rb(p++);
          } else {
            imm = r32(p);
            p += 4;
          }
          if (imm % 8 != 0) {
            failure = "misaligned add rsp";
            return false;
          }
          sp += imm / 8;
        } else if (op == 0x90) { // NOP
        } else if (op == 0xc3) { // RET
          if (sp >= words.size()) {
            failure = "ret past payload";
            return false;
          }
          rip = words[sp++];
          done = true;
        } else if (op == 0xc2) { // RET imm16
          const uint16_t imm = r16(p);
          p += 2;
          if (imm % 8 != 0 || sp >= words.size()) {
            failure = "bad ret imm16";
            return false;
          }
          rip = words[sp++];
          sp += imm / 8;
          done = true;
        } else {
          failure = "unsupported opcode in replay";
          return false;
        }
      }
    }
  }
};

// Every payload byte must respect the bad-byte set (independent check).
bool payload_bytes_clean(const rc::ChainResult &r, const rc::ChainPlan &plan) {
  if (!plan.has_bad) {
    return true;
  }
  for (const uint64_t w : r.words) {
    uint64_t v = w;
    for (int i = 0; i < 8; ++i) {
      if (plan.bad[v & 0xff]) {
        return false;
      }
      v >>= 8;
    }
  }
  return true;
}

const std::string kCommonTail =
    "terminal 0xdeadbeefcafebabe\nmax_gadgets 0x6\nmax_states 0x186a0\n";

// ---------------------------------------------------------------------------
// Synthetic executable containers. Every layout maps file offset == VA minus
// the image base for the code region.
// ---------------------------------------------------------------------------

std::vector<uint8_t> build_elf64(const std::vector<uint8_t> &code,
                                 const uint64_t base = 0x1000) {
  const size_t code_off = 0x200;
  const size_t filesize = code_off + code.size();
  std::vector<uint8_t> f(filesize, 0);
  f[0] = 0x7f;
  f[1] = 'E';
  f[2] = 'L';
  f[3] = 'F';
  f[4] = 2; // ELFCLASS64
  f[5] = 1; // little endian
  f[6] = 1;
  put16(f, 16, 2);          // e_type ET_EXEC
  put16(f, 18, 0x3e);       // e_machine x86-64
  put32(f, 20, 1);          // e_version
  put64(f, 24, base);       // e_entry
  put64(f, 32, 64);         // e_phoff
  put64(f, 40, 0);          // e_shoff
  put16(f, 52, 64);         // e_ehsize
  put16(f, 54, 56);         // e_phentsize
  put16(f, 56, 1);          // e_phnum
  // Program header at 64.
  put32(f, 64, 1);          // p_type LOAD
  put32(f, 68, 5);          // p_flags R+X
  put64(f, 72, 0);          // p_offset
  put64(f, 80, base);       // p_vaddr
  put64(f, 88, base);       // p_paddr
  put64(f, 96, filesize);   // p_filesz
  put64(f, 104, filesize);  // p_memsz
  put64(f, 112, 0x1000);    // p_align
  std::memcpy(f.data() + code_off, code.data(), code.size());
  return f;
}

std::vector<uint8_t> build_pe64(const std::vector<uint8_t> &code,
                                const uint64_t base = 0x140000000ULL) {
  const size_t headers = 0x1000;
  const size_t filesize = headers + code.size();
  std::vector<uint8_t> f(filesize, 0);
  put16(f, 0, 0x5a4d);      // MZ
  put32(f, 0x3c, 64);       // e_lfanew
  put32(f, 64, 0x4550);     // PE signature
  put16(f, 68, 0x8664);     // AMD64
  put16(f, 70, 1);          // one section
  put16(f, 84, 240);        // SizeOfOptionalHeader
  const size_t opt = 88;
  put16(f, opt + 0, 0x20b); // PE32+ magic
  put32(f, opt + 4, uint64_t(code.size()));
  put32(f, opt + 16, 0x1000); // AddressOfEntryPoint
  put32(f, opt + 20, 0x1000); // BaseOfCode
  put64(f, opt + 24, base);   // ImageBase
  put32(f, opt + 32, 0x1000); // SectionAlignment
  put32(f, opt + 36, 0x200);  // FileAlignment
  put32(f, opt + 56, 0x2000); // SizeOfImage
  put32(f, opt + 60, headers); // SizeOfHeaders
  put32(f, opt + 108, 16);    // NumberOfRvaAndSizes
  const size_t sect = 64 + 4 + 20 + 240;
  std::memcpy(f.data() + sect, ".text", 5);
  put32(f, sect + 8, uint64_t(code.size())); // VirtualSize
  put32(f, sect + 12, 0x1000);               // VirtualAddress
  put32(f, sect + 16, uint64_t(code.size())); // SizeOfRawData
  put32(f, sect + 20, headers);              // PointerToRawData
  put32(f, sect + 36, 0x60000020);           // CODE|EXEC|READ
  std::memcpy(f.data() + headers, code.data(), code.size());
  return f;
}

std::vector<uint8_t> build_macho64(const std::vector<uint8_t> &code,
                                   const uint64_t base = 0x100000000ULL) {
  const size_t headers = 32 + 152;
  std::vector<uint8_t> f(headers + code.size(), 0);
  put32(f, 0, 0xfeedfacf);        // MH_MAGIC_64
  put32(f, 4, 0x01000007);        // CPU_TYPE_X86_64
  put32(f, 8, 3);                 // CPU_SUBTYPE
  put32(f, 12, 2);                // MH_EXECUTE
  put32(f, 16, 1);                // ncmds
  put32(f, 20, 152);              // sizeofcmds
  const size_t cmd = 32;
  put32(f, cmd + 0, 0x19);        // LC_SEGMENT_64
  put32(f, cmd + 4, 152);         // cmdsize
  std::memcpy(f.data() + cmd + 8, "__TEXT", 6);
  put64(f, cmd + 24, base);       // vmaddr
  put64(f, cmd + 32, f.size());   // vmsize
  put64(f, cmd + 40, 0);          // fileoff
  put64(f, cmd + 48, f.size());   // filesize
  put32(f, cmd + 56, 7);          // maxprot rwx
  put32(f, cmd + 60, 5);          // initprot r-x
  put32(f, cmd + 64, 1);          // nsects
  const size_t sect = cmd + 72;
  std::memcpy(f.data() + sect, "__text", 6);
  std::memcpy(f.data() + sect + 16, "__TEXT", 6);
  put64(f, sect + 32, base + headers); // addr
  put64(f, sect + 40, code.size());    // size
  put32(f, sect + 48, uint64_t(headers)); // offset
  put32(f, sect + 64, 0x80000400);     // PURE_INSTRUCTIONS|SOME_INSTRUCTIONS
  std::memcpy(f.data() + headers, code.data(), code.size());
  return f;
}

std::string write_temp(const std::vector<uint8_t> &bytes) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "rp-chain-cases";
  fs::create_directories(dir);
  static std::atomic<uint64_t> counter{0};
  const fs::path p =
      dir / ("bin_" + std::to_string(counter.fetch_add(1)) + ".bin");
  std::ofstream os(p, std::ios::binary);
  os.write(reinterpret_cast<const char *>(bytes.data()),
           std::streamsize(bytes.size()));
  return p.string();
}

} // namespace

// ===========================================================================
// transfers: instruction-level semantics verified by concrete replay.
// ===========================================================================

static int case_pop_transfer() {
  // 0x00 pop rdi ; ret
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x1122334455667788\n"
                           "value 0x1122334455667788\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.words.size() == 3);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x1122334455667788ULL);
  TASK_CHECK(r.words[2] == 0xdeadbeefcafebabeULL);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_mov_through_intermediate() {
  // No POP RDI: the goal must transit through RSI.
  // 0x00 pop rsi ; ret        5e c3
  // 0x02 mov rdi, rsi ; ret   48 89 f7 c3
  const std::vector<uint8_t> code = {0x5e, 0xc3, 0x48, 0x89, 0xf7, 0xc3};
  const std::string text = "goal rdi 0x0a0b0c0d0e0f1011\n"
                           "value 0x0a0b0c0d0e0f1011\n"
                           "value 0x4141414141414141\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 2);
  TASK_CHECK(r.gadgets[0].address == 0);
  TASK_CHECK(r.gadgets[1].address == 2);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_xchg_interlocked_goals() {
  // One gadget whose two POPs and the exchange fix the physical word order:
  // pop rax ; pop rcx ; xchg rax, rcx ; ret
  //   58 59 48 87 c1 c3
  // After the swap RAX holds the second POP word and RCX the first, so the
  // two goals mutually constrain which stack word goes where.
  const std::vector<uint8_t> code = {0x58, 0x59, 0x48, 0x87, 0xc1, 0xc3};
  const std::string text = "goal rax 0x2222000000000000\n"
                           "goal rcx 0x1111000000000000\n"
                           "value 0x1111000000000000\n"
                           "value 0x2222000000000000\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.words.size() == 4);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x1111000000000000ULL); // first POP -> RCX
  TASK_CHECK(r.words[2] == 0x2222000000000000ULL); // second POP -> RAX
  TASK_CHECK(r.words[3] == plan.terminal);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_clear_and_movimm32() {
  // xor eax, eax ; ret            31 c0 c3
  // mov r8d, 0x12345678 ; ret     41 b8 78 56 34 12 c3
  const std::vector<uint8_t> code = {0x31, 0xc0, 0xc3, 0x41, 0xb8, 0x78,
                                     0x56, 0x34, 0x12, 0xc3};
  const std::string text = "goal rax 0x0\n"
                           "goal r8 0x0000000012345678\n"
                           "value 0x4141414141414141\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 2);
  // A 32-bit immediate cannot produce a value whose high half is non-zero.
  const std::string impossible = "goal r8 0xaa00000012345678\n"
                                 "value 0x4141414141414141\n" +
                                 kCommonTail;
  TASK_CHECK(run_raw_text(code, impossible, 2).status ==
             rc::ChainStatus::NoSolution);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_keep_initial_values() {
  // pop rdi ; ret ; RBX is never touched and must stay opaque.
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x3333000000000000\n"
                           "keep rbx\n"
                           "keep r12\n"
                           "value 0x3333000000000000\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets[0].regs[R_RBX].symbolic);
  TASK_CHECK(r.gadgets[0].regs[R_RBX].origin == R_RBX);
  TASK_CHECK(r.gadgets[0].regs[R_R12].symbolic);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());

  // The only path for a constant into RDI goes through RAX (POP RAX then
  // MOV RDI,RAX), so RAX cannot keep its opaque initial value.
  // pop rax ; ret            58 c3
  // mov rdi, rax ; ret       48 89 c7 c3
  const std::vector<uint8_t> clobber = {0x58, 0xc3, 0x48, 0x89, 0xc7, 0xc3};
  const std::string bad = "goal rdi 0x3333000000000000\n"
                          "keep rax\n"
                          "value 0x3333000000000000\n" +
                          kCommonTail;
  TASK_CHECK(run_raw_text(clobber, bad, 2).status ==
             rc::ChainStatus::NoSolution);
  return 0;
}

static int case_unknown_insn_excludes_candidate() {
  // The first sequence contains an unsupported memory MOV; that whole
  // candidate is ineligible, and every mid-entry inside it is ineligible too,
  // so only the later clean POP RDI;RET participates.
  // 0x00 mov [rax], rdi ; pop rdi ; ret   48 89 38 5f c3
  // 0x03 pop rdi ; ret                     5f c3
  const std::vector<uint8_t> code = {0x48, 0x89, 0x38, 0x5f, 0xc3};
  const std::string text = "goal rdi 0x4444000000000000\n"
                           "value 0x4444000000000000\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.gadgets[0].address == 3); // none of the memory-MOV entries
  TASK_CHECK(r.gadgets[0].bytes ==
             std::vector<uint8_t>({0x5f, 0xc3}));
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

// ===========================================================================
// layout: payload word ordering and RSP consumption.
// ===========================================================================

static int case_layout_basic_and_multi_pop() {
  // pop rdi ; pop rsi ; ret  5f 5e c3
  const std::vector<uint8_t> code = {0x5f, 0x5e, 0xc3};
  const std::string text = "goal rdi 0x1000000000000001\n"
                           "goal rsi 0x2000000000000002\n"
                           "value 0x1000000000000001\n"
                           "value 0x2000000000000002\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.words.size() == 4);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x1000000000000001ULL); // front POP first
  TASK_CHECK(r.words[2] == 0x2000000000000002ULL);
  TASK_CHECK(r.words[3] == plan.terminal);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_layout_add_rsp_skip_region() {
  // add rsp, 0x10 ; ret  48 83 c4 10 c3 ; the bare RET at offset 4 is ruled
  // out by bad byte 0x04 so the ADD-RSP gadget must be used.
  const std::vector<uint8_t> code = {0x48, 0x83, 0xc4, 0x10, 0xc3};
  const std::string text = "keep rdi\n"
                           "value 0x4141414141414141\n"
                           "bad 04\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.gadgets[0].address == 0);
  // words: gadget addr, two skipped words, terminal
  TASK_CHECK(r.words.size() == 4);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x4141414141414141ULL);
  TASK_CHECK(r.words[2] == 0x4141414141414141ULL);
  TASK_CHECK(r.words[3] == plan.terminal);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_layout_ret_imm16_after_address() {
  // pop rdi ; ret 8   5f c2 08 00 ; bad byte 0x03 removes the bare RET at
  // offset 3 so the RET imm16 gadget is exercised.
  const std::vector<uint8_t> code = {0x5f, 0xc2, 0x08, 0x00};
  const std::string text = "goal rdi 0x5555000000000000\n"
                           "value 0x5555000000000000\n"
                           "value 0x4141414141414141\n"
                           "bad 03\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets[0].address == 0);
  // words: addr, pop value, terminal (RET target), skipped word (post-RET)
  TASK_CHECK(r.words.size() == 4);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x5555000000000000ULL);
  TASK_CHECK(r.words[2] == plan.terminal);
  TASK_CHECK(r.words[3] == 0x4141414141414141ULL);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_layout_add_vs_retimm_different_orders() {
  const std::string add_text =
      "keep rdi\nvalue 0x4141414141414141\nbad 04\n" + kCommonTail;

  // ADD RSP,8 image: the bare RET at offset 4 is removed by bad byte 0x04,
  // leaving the ADD form whose skip region precedes the RET address.
  const std::vector<uint8_t> add_code = {0x48, 0x83, 0xc4, 0x08, 0xc3};
  const rc::ChainResult r = run_raw_text(add_code, add_text, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.gadgets[0].address == 0);
  TASK_CHECK(r.words.size() == 3);
  TASK_CHECK(r.words[0] == 0);
  TASK_CHECK(r.words[1] == 0x4141414141414141ULL); // skipped word
  TASK_CHECK(r.words[2] == 0xdeadbeefcafebabeULL); // then RET address
  rc::ChainPlan add_plan;
  TASK_CHECK(parse_plan(add_text, add_plan));
  Replay replay(add_code, 0, r.words, add_plan);
  TASK_CHECK(replay.run());

  // RET imm16 image: the skip region follows the RET address, the inverse
  // ordering with the same number of payload words.
  const std::vector<uint8_t> ret_code = {0xc2, 0x08, 0x00};
  const std::string ret_text =
      "keep rdi\nvalue 0x4141414141414141\n" + kCommonTail;
  const rc::ChainResult r2 = run_raw_text(ret_code, ret_text, 2);
  TASK_CHECK(r2.status == rc::ChainStatus::Ok);
  TASK_CHECK(r2.gadgets[0].address == 0);
  TASK_CHECK(r2.words.size() == 3);
  TASK_CHECK(r2.words[0] == 0);
  TASK_CHECK(r2.words[1] == 0xdeadbeefcafebabeULL); // RET address first
  TASK_CHECK(r2.words[2] == 0x4141414141414141ULL); // skipped word after
  rc::ChainPlan ret_plan;
  TASK_CHECK(parse_plan(ret_text, ret_plan));
  Replay replay2(ret_code, 0, r2.words, ret_plan);
  TASK_CHECK(replay2.run());
  return 0;
}

static int case_layout_same_state_cheaper_payload() {
  // Both set RDI from one POP; the ADD RSP variant costs an extra word and
  // must lose on payload size even though the register outcome is identical.
  // 0x00 pop rdi ; ret            5f c3
  // 0x02 pop rdi ; add rsp,8;ret  5f 48 83 c4 08 c3
  const std::vector<uint8_t> code = {0x5f, 0xc3, 0x5f, 0x48, 0x83,
                                     0xc4, 0x08, 0xc3};
  const std::string text = "goal rdi 0x6666000000000000\n"
                           "value 0x6666000000000000\n"
                           "value 0x4141414141414141\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets[0].address == 0);
  TASK_CHECK(r.words.size() == 3);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_layout_multi_gadget_words() {
  // Two chained gadgets: pop rsi ; ret / mov rdi, rsi ; ret, with concrete
  // word-level reconstruction including the inter-gadget RET address.
  const std::vector<uint8_t> code = {0x5e, 0xc3, 0x48, 0x89, 0xf7, 0xc3};
  const std::string text = "goal rdi 0x7777000000000000\n"
                           "value 0x7777000000000000\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.words.size() == 4);
  TASK_CHECK(r.words[0] == 0); // first gadget
  TASK_CHECK(r.words[1] == 0x7777000000000000ULL);
  TASK_CHECK(r.words[2] == 2); // RET target = second gadget
  TASK_CHECK(r.words[3] == plan.terminal);
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

// ===========================================================================
// search: budgets, bad bytes, tie-breaking and parsing.
// ===========================================================================

static int case_search_budget_exhausted() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x3000000000000000\n"
                           "value 0x1000000000000000\n"
                           "value 0x2000000000000000\n"
                           "value 0x3000000000000000\n"
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x1\n"
                           "max_states 0x2\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  // One bare-RET candidate enumerates three POP values; the second extension
  // already crosses the budget of two.
  TASK_CHECK(r.status == rc::ChainStatus::BudgetExhausted);
  TASK_CHECK(r.expanded == 2);
  TASK_CHECK(r.words.empty());
  return 0;
}

static int case_search_bad_extensions_are_counted() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  // Both pool words contain 0x41, so every POP extension is illegal.
  const std::string text = "goal rdi 0x4141000000000000\n"
                           "value 0x4141000000000000\n"
                           "value 0x4142000000000000\n"
                           "bad 41\n"
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x1\n"
                           "max_states 0x100\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::NoSolution);
  // Two rejected POP assignments plus the bare-RET candidate still count.
  TASK_CHECK(r.expanded == 3);
  return 0;
}

static int case_search_duplicate_text_later_address() {
  // Two byte-identical POP RDI;RET gadgets; the low address carries bad byte
  // 0x10, only the later instance is usable.
  std::vector<uint8_t> code(0x40, 0xc3);
  code[0x10] = 0x5f;
  code[0x11] = 0xc3;
  code[0x30] = 0x5f;
  code[0x31] = 0xc3;
  const std::string text = "goal rdi 0x8888000000000000\n"
                           "value 0x8888000000000000\n"
                           "bad 10\n"
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x2\n"
                           "max_states 0x1000\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets[0].address == 0x30);
  TASK_CHECK(payload_bytes_clean(r, plan));
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_search_high_bad_byte() {
  // Gadget addresses live in a range whose *high* byte is bad. The legacy
  // four-byte filter cannot see this; the full eight-byte check must.
  const uint64_t base = 0xaa00000000000000ULL;
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x9999000000000000\n"
                           "value 0x9999000000000000\n"
                           "bad aa\n"
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x1\n"
                           "max_states 0x100\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2, base);
  TASK_CHECK(r.status == rc::ChainStatus::NoSolution);
  // Demonstrate the old low-four-byte filter would have missed 0xaa.
  const std::vector<uint8_t> legacy_bad = {0xaa};
  TASK_CHECK(!does_badbytes_filter_apply(base, legacy_bad));
  return 0;
}

static int case_search_lexicographic_tie() {
  // Identical text at two clean addresses: equal gadget count and payload
  // size, so the numerically smaller word sequence (lower address) wins.
  std::vector<uint8_t> code(0x40, 0xc3);
  code[0x20] = 0x5f;
  code[0x21] = 0xc3;
  code[0x30] = 0x5f;
  code[0x31] = 0xc3;
  const std::string text = "goal rdi 0xaaaaaaaaaaaaaaaa\n"
                           "value 0xaaaaaaaaaaaaaaaa\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets[0].address == 0x20);
  TASK_CHECK(r.words[0] == 0x20);
  return 0;
}

static int case_search_fewest_gadgets_beats_payload_size() {
  // One gadget with three filler words versus a two-gadget chain without
  // fillers: gadget count is minimized first.
  // 0x00 pop rdi ; add rsp,0x18 ; ret
  // 0x06 pop rsi ; ret
  // 0x08 mov rdi, rsi ; ret
  const std::vector<uint8_t> code = {0x5f, 0x48, 0x83, 0xc4, 0x18, 0xc3,
                                     0x5e, 0xc3, 0x48, 0x89, 0xf7, 0xc3};
  const std::string text = "goal rdi 0xabab000000000000\n"
                           "value 0xabab000000000000\n"
                           "value 0x4141414141414141\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.gadgets[0].address == 0);
  TASK_CHECK(r.words.size() == 6); // addr, pop, 3 fillers, terminal
  Replay replay(code, 0, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_search_no_legal_fill() {
  // ADD RSP needs a filler, but the only pool word contains bad byte 0x00 and
  // the terminal does too, so even the bare RET alternative cannot complete.
  const std::vector<uint8_t> code = {0x48, 0x83, 0xc4, 0x08, 0xc3};
  const std::string text = "keep rdi\n"
                           "value 0x1000000000000000\n"
                           "bad 00\n"
                           "terminal 0x0000000000000001\n"
                           "max_gadgets 0x1\n"
                           "max_states 0x10\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::NoSolution);
  // Two candidate gadgets (ADD RSP and bare RET), both extensions counted.
  TASK_CHECK(r.expanded == 2);
  return 0;
}

static int case_search_zero_goal_without_any_fill() {
  // XOR EAX,EAX reaches the zero goal with no POP or skip word, so the chain
  // must succeed even though the only pool word carries bad byte 0x00 and no
  // legal filler exists. The image is based at an all-non-zero address so the
  // gadget address itself contains no 0x00 byte.
  const uint64_t base = 0x1111111111111111ULL;
  const std::vector<uint8_t> code = {0x31, 0xc0, 0xc3};
  const std::string text = "goal rax 0x0\n"
                           "value 0x1000000000000000\n"
                           "bad 00\n"
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x2\n"
                           "max_states 0x10\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 1);
  TASK_CHECK(r.gadgets[0].address == base);
  TASK_CHECK(r.words.size() == 2); // gadget address then terminal, no fillers
  TASK_CHECK(r.words[0] == base);
  TASK_CHECK(r.words[1] == 0xdeadbeefcafebabeULL);
  TASK_CHECK(payload_bytes_clean(r, plan));
  Replay replay(code, base, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_search_deeper_chain_when_shallow_unterminalizable() {
  // The only one-gadget way to the goal ends in RET imm16, whose skip word
  // has no legal pool filler; it therefore cannot be terminalized. A two
  // gadget chain through two plain RETs must still be found rather than
  // reporting no_solution.
  // 0x00 mov edi, 0x12345678 ; ret 8   bf 78 56 34 12 c2 08 00
  // 0x08 mov r8d, 0x12345678 ; ret      41 b8 78 56 34 12 c3
  // 0x0f mov rdi, r8 ; ret              4c 89 c7 c3
  const std::vector<uint8_t> code = {0xbf, 0x78, 0x56, 0x34, 0x12, 0xc2, 0x08,
                                     0x00, 0x41, 0xb8, 0x78, 0x56, 0x34, 0x12,
                                     0xc3, 0x4c, 0x89, 0xc7, 0xc3};
  const uint64_t base = 0x1111111111111110ULL;
  const std::string text = "goal rdi 0x12345678\n"
                           "value 0x0102030405060708\n"
                           "bad 08\n" // makes the sole pool word unusable as
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x2\n"
                           "max_states 0x1000\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 3, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(r.gadgets.size() == 2);
  TASK_CHECK(r.gadgets[0].address == base + 0x08);
  TASK_CHECK(r.gadgets[1].address == base + 0x0f);
  TASK_CHECK(payload_bytes_clean(r, plan));
  Replay replay(code, base, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_search_terminal_bad_byte() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x1234000000000000\n"
                           "value 0x1234000000000000\n"
                           "bad be\n" // terminal 0x..babe contains 0xbe
                           "terminal 0xdeadbeefcafebabe\n"
                           "max_gadgets 0x1\n"
                           "max_states 0x10\n";
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  const rc::ChainResult r = run_raw(code, plan, 2);
  TASK_CHECK(r.status == rc::ChainStatus::NoSolution);
  return 0;
}

static int case_search_parse_validation() {
  const auto must_fail = [](const std::string &t) {
    rc::ChainPlan p;
    std::istringstream is(t);
    std::string err;
    return !rc::parse_chain_plan(is, p, err);
  };
  const std::string base =
      "goal rdi 0x1\nvalue 0x2\nterminal 0x3\nmax_gadgets 0x1\n"
      "max_states 0x10\n";
  TASK_CHECK(!must_fail(base));                       // well-formed
  TASK_CHECK(!must_fail("goal RDI 0x1\n" + base.substr(base.find('v'))));
  TASK_CHECK(must_fail("goal rdi 0x10000000000000000\n" + // overflow
                       base.substr(base.find('v'))));
  TASK_CHECK(must_fail("goal rdi 1\n" + base.substr(base.find('v')))); // no 0x
  TASK_CHECK(must_fail("goal rsp 0x1\n" + base.substr(base.find('v'))));
  TASK_CHECK(must_fail("goal rdi 0x1 extra\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x10\n"));
  TASK_CHECK(must_fail("frobnicate rdi 0x1\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x10\n"));
  TASK_CHECK(must_fail("goal rdi 0x1\nkeep rdi\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x10\n")); // overlap
  TASK_CHECK(must_fail("goal rdi 0x1\ngoal rdi 0x2\nvalue 0x3\nterminal 0x4\n"
                       "max_gadgets 0x1\nmax_states 0x10\n")); // duplicate
  // Missing terminal, out-of-range limits and bad-byte shapes must fail:
  TASK_CHECK(must_fail("goal rdi 0x1\nvalue 0x2\nmax_gadgets 0x1\n"
                       "max_states 0x10\n")); // missing terminal
  TASK_CHECK(must_fail("goal rdi 0x1\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x7\nmax_states 0x10\n")); // > 6
  TASK_CHECK(must_fail("goal rdi 0x1\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x0\nmax_states 0x10\n")); // < 1
  TASK_CHECK(must_fail("goal rdi 0x1\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x30d41\n")); // > 200000
  TASK_CHECK(must_fail("goal rdi 0x1\nbad 0\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x10\n")); // one hex char
  TASK_CHECK(must_fail("goal rdi 0x1\nbad 0gg\nvalue 0x2\nterminal 0x3\n"
                       "max_gadgets 0x1\nmax_states 0x10\n"));
  // A plan with no values cannot fill POP or skip words.
  TASK_CHECK(must_fail("goal rdi 0x1\nterminal 0x3\nmax_gadgets 0x1\n"
                       "max_states 0x10\n"));
  // Nine distinct values exceed the cap of eight.
  std::string nine = "goal rdi 0x1\n";
  for (int i = 1; i <= 9; ++i) {
    nine += "value 0x100000000000000" + std::to_string(i) + "\n";
  }
  nine += "terminal 0x3\nmax_gadgets 0x1\nmax_states 0x10\n";
  TASK_CHECK(must_fail(nine));
  // Duplicate values de-duplicate down to one.
  rc::ChainPlan dup;
  TASK_CHECK(parse_plan("goal rdi 0x1\nvalue 0x2\nvalue 0x2\nterminal 0x3\n"
                        "max_gadgets 0x1\nmax_states 0x10\n",
                        dup));
  TASK_CHECK(dup.values.size() == 1);
  return 0;
}

// ===========================================================================
// integration: the four file entries, architecture gating and ownership.
// ===========================================================================

static rc::ChainResult plan_via_program(const std::vector<uint8_t> &file,
                                        CPU::E_CPU arch,
                                        const std::string &plan_text,
                                        uint64_t &base_out) {
  const std::string path = write_temp(file);
  rc::ChainPlan plan;
  if (!parse_plan(plan_text, plan)) {
    rc::ChainResult r;
    r.status = rc::ChainStatus::InvalidPlan;
    return r;
  }
  Program program(path, arch, true);
  base_out = program.get_image_base_address();
  return rc::plan_chain_from_program(program, 3, base_out, plan);
}

static int case_integration_raw_x64() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x1111000000000000\n"
                           "value 0x1111000000000000\n" +
                           kCommonTail;
  uint64_t base = 0;
  const rc::ChainResult r =
      plan_via_program(code, CPU::CPU_x64, text, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(base == 0);
  TASK_CHECK(r.words.size() == 3);
  return 0;
}

static int case_integration_elf64() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::vector<uint8_t> file = build_elf64(code);
  const std::string text = "goal rdi 0x2222000000000000\n"
                           "value 0x2222000000000000\n" +
                           kCommonTail;
  uint64_t base = 0;
  const rc::ChainResult r =
      plan_via_program(file, CPU::CPU_UNKNOWN, text, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(base == 0x1000);
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  Replay replay(file, base, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_integration_pe64() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::vector<uint8_t> file = build_pe64(code);
  const std::string text = "goal rdi 0x3333000000000000\n"
                           "value 0x3333000000000000\n" +
                           kCommonTail;
  uint64_t base = 0;
  const rc::ChainResult r =
      plan_via_program(file, CPU::CPU_UNKNOWN, text, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(base == 0x140000000ULL);
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  Replay replay(file, base, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_integration_macho64() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::vector<uint8_t> file = build_macho64(code);
  const std::string text = "goal rdi 0x4444000000000000\n"
                           "value 0x4444000000000000\n" +
                           kCommonTail;
  uint64_t base = 0;
  const rc::ChainResult r =
      plan_via_program(file, CPU::CPU_UNKNOWN, text, base);
  TASK_CHECK(r.status == rc::ChainStatus::Ok);
  TASK_CHECK(base == 0x100000000ULL);
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));
  Replay replay(file, base, r.words, plan);
  TASK_CHECK(replay.run());
  return 0;
}

static int case_integration_other_architectures_rejected() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x1\nvalue 0x2\n" + kCommonTail;
  for (const CPU::E_CPU arch :
       {CPU::CPU_x86, CPU::CPU_ARM, CPU::CPU_ARM64}) {
    uint64_t base = 0;
    const rc::ChainResult r = plan_via_program(code, arch, text, base);
    TASK_CHECK(r.status == rc::ChainStatus::InvalidPlan);
    TASK_CHECK(!r.error.empty());
  }
  return 0;
}

static int case_integration_result_owns_data_and_json() {
  const std::vector<uint8_t> code = {0x5f, 0xc3};
  const std::string text = "goal rdi 0x5555000000000000\n"
                           "keep rbx\n"
                           "value 0x5555000000000000\n" +
                           kCommonTail;
  rc::ChainPlan plan;
  TASK_CHECK(parse_plan(text, plan));

  rc::ChainResult result;
  {
    std::vector<uint8_t> scoped_code = code;
    x64 cpu;
    std::mutex m;
    GadgetMultiset gadgets;
    cpu.find_gadget_in_memory(scoped_code, 0, 2, gadgets, 0, m);
    rc::ChainRequest req;
    req.rop_depth = 2;
    req.plan = plan;
    req.sections.push_back(
        {scoped_code.data(), scoped_code.size(), 0});
    result = rc::plan_chain(req, gadgets);
  }
  // Inputs are destroyed; the result must still be fully readable.
  TASK_CHECK(result.status == rc::ChainStatus::Ok);
  TASK_CHECK(result.words.size() == 3);
  TASK_CHECK(result.gadgets.size() == 1);
  TASK_CHECK(result.gadgets[0].bytes == std::vector<uint8_t>({0x5f, 0xc3}));
  TASK_CHECK(result.gadgets[0].regs[R_RBX].symbolic);

  const std::string json = rc::render_chain_json(result);
  TASK_CHECK(json.find("\"status\": \"ok\"") != std::string::npos);
  TASK_CHECK(json.find("0x0000000000000000") != std::string::npos);
  TASK_CHECK(json.find("0x5555000000000000") != std::string::npos);
  TASK_CHECK(json.find("\"bytes\": \"5fc3\"") != std::string::npos);
  TASK_CHECK(json.find("\"RBX\"") != std::string::npos);

  const rc::ChainResult nosol = run_raw_text(code, "goal rdi 0x9\nvalue 0x8\n" +
                                                       kCommonTail,
                                               2);
  TASK_CHECK(nosol.status == rc::ChainStatus::NoSolution);
  const std::string nosol_json = rc::render_chain_json(nosol);
  TASK_CHECK(nosol_json.find("\"words\"") == std::string::npos);
  return 0;
}

const struct task_case task_cases[] = {
    {"transfers", "pop_transfer", case_pop_transfer},
    {"transfers", "mov_intermediate", case_mov_through_intermediate},
    {"transfers", "xchg_interlocked", case_xchg_interlocked_goals},
    {"transfers", "clear_and_movimm32", case_clear_and_movimm32},
    {"transfers", "keep_initial", case_keep_initial_values},
    {"transfers", "unknown_insn_excluded", case_unknown_insn_excludes_candidate},

    {"layout", "basic_multi_pop", case_layout_basic_and_multi_pop},
    {"layout", "add_rsp_skip", case_layout_add_rsp_skip_region},
    {"layout", "ret_imm16_order", case_layout_ret_imm16_after_address},
    {"layout", "add_vs_retimm", case_layout_add_vs_retimm_different_orders},
    {"layout", "same_state_cheaper", case_layout_same_state_cheaper_payload},
    {"layout", "multi_gadget_words", case_layout_multi_gadget_words},

    {"search", "budget_exhausted", case_search_budget_exhausted},
    {"search", "bad_extensions_counted", case_search_bad_extensions_are_counted},
    {"search", "duplicate_text_later", case_search_duplicate_text_later_address},
    {"search", "high_bad_byte", case_search_high_bad_byte},
    {"search", "lexicographic_tie", case_search_lexicographic_tie},
    {"search", "fewest_gadgets_first", case_search_fewest_gadgets_beats_payload_size},
    {"search", "no_legal_fill", case_search_no_legal_fill},
    {"search", "zero_goal_no_fill", case_search_zero_goal_without_any_fill},
    {"search", "shallow_unterminalizable",
     case_search_deeper_chain_when_shallow_unterminalizable},
    {"search", "terminal_bad_byte", case_search_terminal_bad_byte},
    {"search", "parse_validation", case_search_parse_validation},

    {"integration", "raw_x64", case_integration_raw_x64},
    {"integration", "elf64", case_integration_elf64},
    {"integration", "pe64", case_integration_pe64},
    {"integration", "macho_x64", case_integration_macho64},
    {"integration", "other_arch_rejected",
     case_integration_other_architectures_rejected},
    {"integration", "ownership_and_json", case_integration_result_owns_data_and_json},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
