// This file is part of AsmJit project <https://asmjit.com>
//
// See <asmjit/core.h> or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Regression tests for automatic ENDBR32/ENDBR64 insertion at internal
// JumpAnnotation targets (CET-IBT) in x86::Compiler.
//
// The tests independently read final label offsets from CodeHolder and the
// actual assembled bytes, so they verify the identity between Compiler
// labels/nodes and the emitted machine code. On a native x86 host the
// generated functions are also executed; on other architectures the x86/x64
// bytes are still verified (no OS CET support is required).

#include <asmjit/core/api_build_test_p.h>
#if !defined(ASMJIT_NO_X86) && !defined(ASMJIT_NO_COMPILER)

#include <asmjit/core/compiler_test_p.h>
#include <asmjit/x86/x86_compiler.h>

#include <cstdint>
#include <cstring>
#include <cstdio>

ASMJIT_BEGIN_SUB_NAMESPACE(Tests)

namespace {

using namespace asmjit;

// Error handler that keeps the detailed locatable message produced by the
// production Compiler pass.
class CetErrorHandler : public ErrorHandler {
public:
  Error _err = Error::kOk;
  String _message;

  void handle_error(Error err, const char* message, [[maybe_unused]] BaseEmitter* origin) override {
    _err = err;
    if (message != nullptr) {
      _message.append(message);
    }
  }
};

void cet_init_code(CodeHolder& code, CetErrorHandler& eh, Arch arch) noexcept {
  Environment env;
  env.init(arch);

  CpuFeatures features;
  features.add(CpuFeatures::X86::kSSE,
               CpuFeatures::X86::kSSE2,
               CpuFeatures::X86::kCMOV,
               CpuFeatures::X86::kPOPCNT);

  EXPECT_OK(code.init(env, features));
  code.set_error_handler(&eh);
}

const uint8_t* cet_text(const CodeHolder& code, size_t& size_out) noexcept {
  const Section* section = code.section_by_id(0);
  size_out = section->buffer().size();
  return section->buffer().data();
}

bool cet_is_endbr(const uint8_t* p, bool is_64bit) noexcept {
  static const uint8_t kEndbr32[4] = { 0xF3, 0x0F, 0x1E, 0xFB };
  static const uint8_t kEndbr64[4] = { 0xF3, 0x0F, 0x1E, 0xFA };
  return std::memcmp(p, is_64bit ? kEndbr64 : kEndbr32, 4u) == 0;
}

bool cet_contains(const String& text, const char* needle) noexcept {
  return text.data() != nullptr && std::strstr(text.data(), needle) != nullptr;
}

void cet_expect_endbr_at(const uint8_t* text, size_t text_size,
                         bool is_64bit, uint64_t offset, bool expected) {
  EXPECT_LT(size_t(offset), text_size)
    .message("ENDBR offset out of bounds");
  if (size_t(offset) + 4u <= text_size) {
    EXPECT_EQ(cet_is_endbr(text + offset, is_64bit), expected)
      .message(expected ? "expected ENDBR at label offset" : "did not expect ENDBR at label offset");
  }
}

// Labels of the canonical 4-case jump-table function.
struct CetTableLabels {
  Label func;
  Label table;
  Label case_label[4];
  Label alias_label[2];
  Label end_label;
};

struct CetTableOptions {
  bool protect = true;         // Enable FuncAttributes::kIndirectBranchProtection.
  bool aliases = false;         // Bind two extra alias labels at case 0.
  bool explicit_endbr = false;  // User emits an explicit ENDBR at every case entry.
};

// Builds the canonical jump-table function:
//
//   int f(int idx) {
//     base = &table;
//     target = table[idx] + base;   // table holds int32 relative deltas
//     jmp target [annotation: C0..C3 (+ aliases)];
//     C0: result = 10; jmp End;   // (aliases A0,A1 bound here)
//     C1: result = 20; jmp End;
//     C2: result = 30; jmp End;
//     C3: result = 40;
//     End: return result;
//     table: embed_label_delta(Ci, table, 4) * 4
//   }
//
// The target architecture (32/64-bit) is taken from the CodeHolder environment
// initialized by cet_init_code(); the builder only uses cc.is_64bit().
Error cet_build_table(CodeHolder& code, const CetTableOptions& options,
                      CetTableLabels& labels) {
  x86::Compiler cc(&code);

  labels.table = cc.new_label();
  labels.case_label[0] = cc.new_label();
  labels.case_label[1] = cc.new_label();
  labels.case_label[2] = cc.new_label();
  labels.case_label[3] = cc.new_label();
  labels.alias_label[0] = cc.new_label();
  labels.alias_label[1] = cc.new_label();
  labels.end_label = cc.new_label();

  FuncNode* func = cc.add_func(FuncSignature::build<int, int>());
  labels.func = func->label();

  if (options.protect) {
    func->add_attributes(FuncAttributes::kIndirectBranchProtection);
  }

  x86::Gp idx = cc.new_gp32("idx");
  x86::Gp result = cc.new_gp32("result");
  x86::Gp target = cc.new_gp_ptr("target");
  x86::Gp base = cc.new_gp_ptr("base");
  func->set_arg(0, idx);

  JumpAnnotation* annotation = cc.new_jump_annotation();
  annotation->add_label(labels.case_label[0]);
  annotation->add_label(labels.case_label[1]);
  annotation->add_label(labels.case_label[2]);
  annotation->add_label(labels.case_label[3]);
  if (options.aliases) {
    annotation->add_label(labels.alias_label[0]);
    annotation->add_label(labels.alias_label[1]);
  }

  cc.lea(base, x86::ptr(labels.table));
  if (cc.is_64bit()) {
    cc.movsxd(target, x86::dword_ptr(base, idx.clone_as(base), 2));
  }
  else {
    cc.mov(target, x86::dword_ptr(base, idx.clone_as(base), 2));
  }
  cc.add(target, base);
  cc.jmp(target, annotation);

  // Case 0 - optionally with consecutive alias labels at the same entry.
  cc.bind(labels.case_label[0]);
  if (options.aliases) {
    cc.bind(labels.alias_label[0]);
    cc.bind(labels.alias_label[1]);
  }
  if (options.explicit_endbr) {
    if (cc.is_64bit()) cc.endbr64(); else cc.endbr32();
  }
  cc.mov(result, 10);
  cc.jmp(labels.end_label);

  cc.bind(labels.case_label[1]);
  if (options.explicit_endbr) {
    if (cc.is_64bit()) cc.endbr64(); else cc.endbr32();
  }
  cc.mov(result, 20);
  cc.jmp(labels.end_label);

  cc.bind(labels.case_label[2]);
  if (options.explicit_endbr) {
    if (cc.is_64bit()) cc.endbr64(); else cc.endbr32();
  }
  cc.mov(result, 30);
  cc.jmp(labels.end_label);

  cc.bind(labels.case_label[3]);
  if (options.explicit_endbr) {
    if (cc.is_64bit()) cc.endbr64(); else cc.endbr32();
  }
  cc.mov(result, 40);

  cc.bind(labels.end_label);
  cc.ret(result);
  cc.end_func();

  // Jump table embedded after the function end sentinel (the documented pattern).
  cc.bind(labels.table);
  for (uint32_t i = 0; i < 4; i++) {
    cc.embed_label_delta(labels.case_label[i], labels.table, 4);
  }

  return cc.finalize();
}

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
// Executes the canonical table function on a native x86 host. Only called when
// the generated architecture matches the host process.
void cet_execute_table(CodeHolder& code) {
  using TableFunc = int (*)(int);

  JitRuntime runtime;
  TableFunc func = nullptr;
  EXPECT_OK(runtime.add(&func, &code));

  const int expected[4] = { 10, 20, 30, 40 };
  for (int i = 0; i < 4; i++) {
    EXPECT_EQ(func(i), expected[i]).message("jump table case returned wrong value");
  }
}
#endif

// Verifies the ENDBR identity of a built canonical table.
void cet_verify_table_guards(const CodeHolder& code, const uint8_t* text, size_t text_size,
                            bool is_64bit, const CetTableLabels& labels,
                            bool expect_internal_guards, bool aliases) {
  uint64_t func_off = code.label_offset(labels.func);
  uint64_t case_off[4] = {
    code.label_offset(labels.case_label[0]),
    code.label_offset(labels.case_label[1]),
    code.label_offset(labels.case_label[2]),
    code.label_offset(labels.case_label[3]),
  };

  // The function entry guard is provided by the existing prolog insertion and
  // must remain at the start of the function.
  cet_expect_endbr_at(text, text_size, is_64bit, func_off, expect_internal_guards);

  for (uint32_t i = 0; i < 4; i++) {
    cet_expect_endbr_at(text, text_size, is_64bit, case_off[i], expect_internal_guards);

    if (expect_internal_guards && size_t(case_off[i]) + 8u <= text_size) {
      // Exactly one guard per entry: the bytes right after the 4-byte ENDBR
      // must not be another ENDBR (no stacking, no duplicate insertion).
      EXPECT_FALSE(cet_is_endbr(text + case_off[i] + 4u, is_64bit))
        .message("stacked/duplicate ENDBR at a table entry");
    }
  }

  if (aliases) {
    uint64_t alias0_off = code.label_offset(labels.alias_label[0]);
    uint64_t alias1_off = code.label_offset(labels.alias_label[1]);

    // All consecutive alias labels and the first case label share one identity:
    // every offset must be exactly the guard offset.
    EXPECT_EQ(alias0_off, case_off[0]).message("alias label 0 must point at the shared entry");
    EXPECT_EQ(alias1_off, case_off[0]).message("alias label 1 must point at the shared entry");

    cet_expect_endbr_at(text, text_size, is_64bit, alias0_off, expect_internal_guards);

    if (expect_internal_guards && size_t(case_off[0]) + 8u <= text_size) {
      EXPECT_FALSE(cet_is_endbr(text + case_off[0] + 4u, is_64bit))
        .message("alias entry must contain exactly one ENDBR");
    }
  }
}

} // anonymous namespace

// ----------------------------------------------------------------------------
// Core 32-bit and 64-bit jump-table coverage with automatic internal guards.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_jump_table_x64) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX64);

  CetTableLabels labels;
  CetTableOptions options;
  options.protect = true;
  options.aliases = false;
  options.explicit_endbr = false;

  Error err = cet_build_table(code, options, labels);
  EXPECT_EQ(err, Error::kOk).message("protected x64 jump table finalize failed");
  EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

  size_t text_size = 0;
  const uint8_t* text = cet_text(code, text_size);
  EXPECT_GT(text_size, 0u);

  cet_verify_table_guards(code, text, text_size, /*is_64bit=*/true, labels,
                          /*expect_internal_guards=*/true, /*aliases=*/false);

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
  if (Arch::kHost == Arch::kX64) {
    cet_execute_table(code);
  }
#endif
}

TEST_CASE(x86_compiler_cet_jump_table_x86) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX86);

  CetTableLabels labels;
  CetTableOptions options;
  options.protect = true;
  options.aliases = false;
  options.explicit_endbr = false;

  Error err = cet_build_table(code, options, labels);
  EXPECT_EQ(err, Error::kOk).message("protected x86 jump table finalize failed");
  EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

  size_t text_size = 0;
  const uint8_t* text = cet_text(code, text_size);
  EXPECT_GT(text_size, 0u);

  cet_verify_table_guards(code, text, text_size, /*is_64bit=*/false, labels,
                          /*expect_internal_guards=*/true, /*aliases=*/false);

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
  if (Arch::kHost == Arch::kX86) {
    cet_execute_table(code);
  }
#endif
}

// ----------------------------------------------------------------------------
// Entry aliases: several consecutive labels bound at one position and listed
// in one annotation share a single ENDBR, and every alias label offset points
// at that same guard. Multiple jumps sharing one annotation are deduplicated
// by the shared entry identity as well.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_entry_aliases) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    const bool is_64bit = arch == Arch::kX64;

    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    CetTableLabels labels;
    CetTableOptions options;
    options.protect = true;
    options.aliases = true;
    options.explicit_endbr = false;

    Error err = cet_build_table(code, options, labels);
    EXPECT_EQ(err, Error::kOk).message("aliased jump table finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    size_t text_size = 0;
    const uint8_t* text = cet_text(code, text_size);
    EXPECT_GT(text_size, 0u);

    cet_verify_table_guards(code, text, text_size, is_64bit, labels,
                            /*expect_internal_guards=*/true, /*aliases=*/true);

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost) {
      cet_execute_table(code);
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// A label that is both a direct jump target and an annotated indirect jump
// target: both paths reach the same ENDBR entry. The shared case contains a
// loop with a back-edge, which validation and register allocation must accept.
// ----------------------------------------------------------------------------

// ----------------------------------------------------------------------------
// A label that is both a direct jump target and an annotated indirect jump
// target: both paths reach the same ENDBR entry. The shared case contains a
// loop with a back-edge. The annotation lists a single target here, so the
// ordinary (non-shared) block entry assignment path is used and both edges
// are handled by the register allocator.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_direct_and_indirect_shared_target) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    const bool is_64bit = arch == Arch::kX64;

    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    Label table = Label();
    Label shared = Label();
    Label end_label = Label();
    Label loop_label = Label();

    Error final_err = Error::kOk;
    uint64_t shared_off = 0;
    size_t text_size = 0;
    const uint8_t* text = nullptr;

    {
      x86::Compiler cc(&code);

      table = cc.new_label();
      shared = cc.new_label();
      end_label = cc.new_label();
      loop_label = cc.new_label();

      FuncNode* func = cc.add_func(FuncSignature::build<int, int>());
      func->add_attributes(FuncAttributes::kIndirectBranchProtection);

      x86::Gp x = cc.new_gp32("x");
      x86::Gp idx = cc.new_gp32("idx");
      x86::Gp result = cc.new_gp32("result");
      x86::Gp counter = cc.new_gp32("counter");
      x86::Gp target = cc.new_gp_ptr("target");
      x86::Gp base = cc.new_gp_ptr("base");
      func->set_arg(0, x);

      // Direct path: x == 0 jumps straight to the shared entry, which is also
      // the single target of the annotated indirect jump table below.
      cc.cmp(x, 0);
      cc.je(shared);

      // Indirect path: x == 1 indexes the one-entry table.
      cc.mov(idx, x);
      cc.sub(idx, 1);

      JumpAnnotation* annotation = cc.new_jump_annotation();
      annotation->add_label(shared);

      cc.lea(base, x86::ptr(table));
      if (is_64bit) {
        cc.movsxd(target, x86::dword_ptr(base, idx.clone_as(base), 2));
      }
      else {
        cc.mov(target, x86::dword_ptr(base, idx.clone_as(base), 2));
      }
      cc.add(target, base);
      cc.jmp(target, annotation);

      // Shared entry: reached by the direct branch and by the table. The loop
      // back-edge is accepted by validation and register allocation. The body
      // yields 10 + 2 + 1 = 13.
      cc.bind(shared);
      cc.mov(result, 10);
      cc.mov(counter, 2);
      cc.bind(loop_label);
      cc.add(result, counter);
      cc.dec(counter);
      cc.jnz(loop_label);
      cc.jmp(end_label);

      cc.bind(end_label);
      cc.ret(result);
      cc.end_func();

      cc.bind(table);
      cc.embed_label_delta(shared, table, 4);

      final_err = cc.finalize();
      if (final_err == Error::kOk) {
        shared_off = code.label_offset(shared);
        text = cet_text(code, text_size);
      }
    }

    EXPECT_EQ(final_err, Error::kOk).message("shared direct/indirect target finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    if (final_err == Error::kOk) {
      EXPECT_GT(text_size, 0u);
      cet_expect_endbr_at(text, text_size, is_64bit, shared_off, true);
      if (shared_off + 4u <= text_size) {
        EXPECT_FALSE(cet_is_endbr(text + shared_off + 4u, is_64bit))
          .message("shared entry must contain exactly one ENDBR");
      }
    }

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost && final_err == Error::kOk) {
      using SharedFunc = int (*)(int);
      JitRuntime runtime;
      SharedFunc func = nullptr;
      EXPECT_OK(runtime.add(&func, &code));

      // Direct path x == 0 and indirect table path x == 1 both reach shared.
      EXPECT_EQ(func(0), 13);
      EXPECT_EQ(func(1), 13);
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// Multiple jump instructions can share one JumpAnnotation; the pass must
// still emit exactly one guard per distinct target entry.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_shared_annotation_two_jumps) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    const bool is_64bit = arch == Arch::kX64;

    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    Label table = Label();
    Label t0 = Label();
    Label t1 = Label();
    Label second_dispatch = Label();
    Label end_label = Label();

    Error final_err = Error::kOk;
    uint64_t t0_off = 0;
    uint64_t t1_off = 0;
    size_t text_size = 0;
    const uint8_t* text = nullptr;

    {
      x86::Compiler cc(&code);

      table = cc.new_label();
      t0 = cc.new_label();
      t1 = cc.new_label();
      second_dispatch = cc.new_label();
      end_label = cc.new_label();

      FuncNode* func = cc.add_func(FuncSignature::build<int, int, int>());
      func->add_attributes(FuncAttributes::kIndirectBranchProtection);

      x86::Gp mode = cc.new_gp32("mode");
      x86::Gp idx = cc.new_gp32("idx");
      x86::Gp result = cc.new_gp32("result");
      x86::Gp target = cc.new_gp_ptr("target");
      x86::Gp base = cc.new_gp_ptr("base");
      x86::Gp target2 = cc.new_gp_ptr("target2");
      x86::Gp base2 = cc.new_gp_ptr("base2");
      func->set_arg(0, mode);
      func->set_arg(1, idx);

      // One annotation shared by both dispatch sites.
      JumpAnnotation* annotation = cc.new_jump_annotation();
      annotation->add_label(t0);
      annotation->add_label(t1);

      // mode != 0 uses the second dispatch site.
      cc.cmp(mode, 0);
      cc.jne(second_dispatch);

      // First dispatch site.
      cc.lea(base, x86::ptr(table));
      if (is_64bit) {
        cc.movsxd(target, x86::dword_ptr(base, idx.clone_as(base), 2));
      }
      else {
        cc.mov(target, x86::dword_ptr(base, idx.clone_as(base), 2));
      }
      cc.add(target, base);
      cc.jmp(target, annotation);

      // Second dispatch site (same annotation object).
      cc.bind(second_dispatch);
      cc.lea(base2, x86::ptr(table));
      if (is_64bit) {
        cc.movsxd(target2, x86::dword_ptr(base2, idx.clone_as(base2), 2));
      }
      else {
        cc.mov(target2, x86::dword_ptr(base2, idx.clone_as(base2), 2));
      }
      cc.add(target2, base2);
      cc.jmp(target2, annotation);

      cc.bind(t0);
      cc.mov(result, 10);
      cc.jmp(end_label);

      cc.bind(t1);
      cc.mov(result, 20);

      cc.bind(end_label);
      cc.ret(result);
      cc.end_func();

      cc.bind(table);
      cc.embed_label_delta(t0, table, 4);
      cc.embed_label_delta(t1, table, 4);

      final_err = cc.finalize();
      if (final_err == Error::kOk) {
        t0_off = code.label_offset(t0);
        t1_off = code.label_offset(t1);
        text = cet_text(code, text_size);
      }
    }

    EXPECT_EQ(final_err, Error::kOk).message("shared-annotation table finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    if (final_err == Error::kOk) {
      EXPECT_GT(text_size, 0u);
      cet_expect_endbr_at(text, text_size, is_64bit, t0_off, true);
      cet_expect_endbr_at(text, text_size, is_64bit, t1_off, true);
      if (t0_off + 8u <= text_size) {
        EXPECT_FALSE(cet_is_endbr(text + t0_off + 4u, is_64bit))
          .message("shared-annotation target 0 must have exactly one ENDBR");
      }
      if (t1_off + 8u <= text_size) {
        EXPECT_FALSE(cet_is_endbr(text + t1_off + 4u, is_64bit))
          .message("shared-annotation target 1 must have exactly one ENDBR");
      }
    }

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost && final_err == Error::kOk) {
      using SharedAnnFunc = int (*)(int, int);
      JitRuntime runtime;
      SharedAnnFunc func = nullptr;
      EXPECT_OK(runtime.add(&func, &code));

      // Both dispatch sites (mode 0 and mode 1) must produce the same result.
      for (int mode_value = 0; mode_value < 2; mode_value++) {
        EXPECT_EQ(func(mode_value, 0), 10);
        EXPECT_EQ(func(mode_value, 1), 20);
      }
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// Explicit ENDBR emitted by the user must not be duplicated by the pass.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_explicit_endbr_not_duplicated) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    CetTableLabels labels;
    CetTableOptions options;
    options.protect = true;
    options.aliases = false;
    options.explicit_endbr = true;

    Error err = cet_build_table(code, options, labels);
    EXPECT_EQ(err, Error::kOk).message("explicit-ENDBR table finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    size_t text_size = 0;
    const uint8_t* text = cet_text(code, text_size);
    const bool is_64bit = arch == Arch::kX64;

    // Every case entry already has the user's ENDBR; the pass must keep it and
    // must not insert a second one.
    for (uint32_t i = 0; i < 4; i++) {
      uint64_t off = code.label_offset(labels.case_label[i]);
      cet_expect_endbr_at(text, text_size, is_64bit, off, true);
      if (size_t(off) + 8u <= text_size) {
        EXPECT_FALSE(cet_is_endbr(text + off + 4u, is_64bit))
          .message("pass must not stack an ENDBR after an explicit one");
      }
    }

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost) {
      cet_execute_table(code);
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// With the function attribute disabled the original encoding is preserved:
// no automatic internal ENDBR is inserted and the function still runs.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_disabled_keeps_original_encoding) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    CetTableLabels labels;
    CetTableOptions options;
    options.protect = false;
    options.aliases = true;
    options.explicit_endbr = false;

    Error err = cet_build_table(code, options, labels);
    EXPECT_EQ(err, Error::kOk).message("unprotected table finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    size_t text_size = 0;
    const uint8_t* text = cet_text(code, text_size);
    const bool is_64bit = arch == Arch::kX64;

    // No function-entry guard and no internal guards (including aliases).
    cet_expect_endbr_at(text, text_size, is_64bit,
                        code.label_offset(labels.func), false);
    for (uint32_t i = 0; i < 4; i++) {
      cet_expect_endbr_at(text, text_size, is_64bit,
                          code.label_offset(labels.case_label[i]), false);
    }
    cet_expect_endbr_at(text, text_size, is_64bit,
                        code.label_offset(labels.alias_label[0]), false);
    cet_expect_endbr_at(text, text_size, is_64bit,
                        code.label_offset(labels.alias_label[1]), false);

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost) {
      cet_execute_table(code);
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// Jump table with high register pressure forcing register spills during RA,
// while the automatic guards are present at every table entry.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_spill_jump_table) {
  for (Arch arch : { Arch::kX64, Arch::kX86 }) {
    const bool is_64bit = arch == Arch::kX64;
    const uint32_t live_regs = is_64bit ? 14u : 10u;
    const uint32_t case_count = 6u;

    CetErrorHandler eh;
    CodeHolder code;
    cet_init_code(code, eh, arch);

    Label table = Label();
    Label case_label[6];
    Label end_label;

    x86::Compiler cc(&code);

    table = cc.new_label();
    end_label = cc.new_label();
    for (uint32_t i = 0; i < case_count; i++) {
      case_label[i] = cc.new_label();
    }

    FuncNode* func = cc.add_func(FuncSignature::build<int, int>());
    func->add_attributes(FuncAttributes::kIndirectBranchProtection);

    x86::Gp idx = cc.new_gp32("idx");
    x86::Gp result = cc.new_gp32("result");
    x86::Gp target = cc.new_gp_ptr("target");
    x86::Gp base = cc.new_gp_ptr("base");
    func->set_arg(0, idx);

    // Many live values spanning the indirect jump; the allocator must spill
    // some of them to the stack.
    x86::Gp live[16];
    for (uint32_t i = 0; i < live_regs; i++) {
      live[i] = cc.new_gp32("live%u", i);
      cc.mov(live[i], uint32_t(i + 1u));
    }

    JumpAnnotation* annotation = cc.new_jump_annotation();
    for (uint32_t i = 0; i < case_count; i++) {
      annotation->add_label(case_label[i]);
    }

    cc.lea(base, x86::ptr(table));
    if (is_64bit) {
      cc.movsxd(target, x86::dword_ptr(base, idx.clone_as(base), 2));
    }
    else {
      cc.mov(target, x86::dword_ptr(base, idx.clone_as(base), 2));
    }
    cc.add(target, base);
    cc.jmp(target, annotation);

    uint32_t sum_constants = live_regs * (live_regs + 1u) / 2u;
    (void)sum_constants; // Used by the native x86 execution check below.

    for (uint32_t c = 0; c < case_count; c++) {
      cc.bind(case_label[c]);
      cc.mov(result, live[0]);
      for (uint32_t i = 1; i < live_regs; i++) {
        cc.add(result, live[i]);
      }
      cc.add(result, uint32_t(c * 100u + 7u));
      cc.jmp(end_label);
    }

    cc.bind(end_label);
    cc.ret(result);
    cc.end_func();

    cc.bind(table);
    for (uint32_t c = 0; c < case_count; c++) {
      cc.embed_label_delta(case_label[c], table, 4);
    }

    Error err = cc.finalize();
    EXPECT_EQ(err, Error::kOk).message("spill jump table finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());

    size_t text_size = 0;
    const uint8_t* text = cet_text(code, text_size);
    EXPECT_GT(text_size, 0u);

    cet_expect_endbr_at(text, text_size, is_64bit,
                         code.label_offset(func->label()), true);
    for (uint32_t c = 0; c < case_count; c++) {
      uint64_t off = code.label_offset(case_label[c]);
      cet_expect_endbr_at(text, text_size, is_64bit, off, true);
      if (size_t(off) + 8u <= text_size) {
        EXPECT_FALSE(cet_is_endbr(text + off + 4u, is_64bit))
          .message("spill table entry must have exactly one ENDBR");
      }
    }

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
    if (arch == Arch::kHost) {
      using SpillFunc = int (*)(int);
      JitRuntime runtime;
      SpillFunc fn = nullptr;
      EXPECT_OK(runtime.add(&fn, &code));

      for (uint32_t c = 0; c < case_count; c++) {
        int expected = int(sum_constants + c * 100u + 7u);
        EXPECT_EQ(fn(int(c)), expected).message("spill jump table result mismatch");
      }
    }
#endif
  }
}

// ----------------------------------------------------------------------------
// Multiple protected functions in a single CodeHolder compile and keep their
// own guard identities.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_multiple_functions_one_codeholder) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX64);

  Label f1_cases[3];
  Label f2_cases[3];
  Label f1_table, f2_table;
  Label f1_end, f2_end;
  FuncNode* f1 = nullptr;
  FuncNode* f2 = nullptr;

  {
    x86::Compiler cc(&code);

    f1_table = cc.new_label();
    f1_end = cc.new_label();
    for (uint32_t i = 0; i < 3; i++) f1_cases[i] = cc.new_label();

    f1 = cc.add_func(FuncSignature::build<int, int>());
    f1->add_attributes(FuncAttributes::kIndirectBranchProtection);
    x86::Gp idx = cc.new_gp32("idx");
    x86::Gp res = cc.new_gp32("res");
    x86::Gp tgt = cc.new_gp_ptr("tgt");
    x86::Gp base = cc.new_gp_ptr("base");
    f1->set_arg(0, idx);

    JumpAnnotation* ann = cc.new_jump_annotation();
    for (uint32_t i = 0; i < 3; i++) ann->add_label(f1_cases[i]);

    cc.lea(base, x86::ptr(f1_table));
    cc.movsxd(tgt, x86::dword_ptr(base, idx.clone_as(base), 2));
    cc.add(tgt, base);
    cc.jmp(tgt, ann);

    cc.bind(f1_cases[0]); cc.mov(res, 100); cc.jmp(f1_end);
    cc.bind(f1_cases[1]); cc.mov(res, 200); cc.jmp(f1_end);
    cc.bind(f1_cases[2]); cc.mov(res, 300);
    cc.bind(f1_end); cc.ret(res);
    cc.end_func();

    cc.bind(f1_table);
    for (uint32_t i = 0; i < 3; i++) cc.embed_label_delta(f1_cases[i], f1_table, 4);

    // Second function in the same CodeHolder.
    f2_table = cc.new_label();
    f2_end = cc.new_label();
    for (uint32_t i = 0; i < 3; i++) f2_cases[i] = cc.new_label();

    f2 = cc.add_func(FuncSignature::build<int, int>());
    f2->add_attributes(FuncAttributes::kIndirectBranchProtection);
    x86::Gp idx2 = cc.new_gp32("idx2");
    x86::Gp res2 = cc.new_gp32("res2");
    x86::Gp tgt2 = cc.new_gp_ptr("tgt2");
    x86::Gp base2 = cc.new_gp_ptr("base2");
    f2->set_arg(0, idx2);

    JumpAnnotation* ann2 = cc.new_jump_annotation();
    for (uint32_t i = 0; i < 3; i++) ann2->add_label(f2_cases[i]);

    cc.lea(base2, x86::ptr(f2_table));
    cc.movsxd(tgt2, x86::dword_ptr(base2, idx2.clone_as(base2), 2));
    cc.add(tgt2, base2);
    cc.jmp(tgt2, ann2);

    cc.bind(f2_cases[0]); cc.mov(res2, 7); cc.jmp(f2_end);
    cc.bind(f2_cases[1]); cc.mov(res2, 8); cc.jmp(f2_end);
    cc.bind(f2_cases[2]); cc.mov(res2, 9);
    cc.bind(f2_end); cc.ret(res2);
    cc.end_func();

    cc.bind(f2_table);
    for (uint32_t i = 0; i < 3; i++) cc.embed_label_delta(f2_cases[i], f2_table, 4);

    Error err = cc.finalize();
    EXPECT_EQ(err, Error::kOk).message("multi-function finalize failed");
    EXPECT_EQ(eh._err, Error::kOk).message(eh._message.data());
  }

  size_t text_size = 0;
  const uint8_t* text = cet_text(code, text_size);
  EXPECT_GT(text_size, 0u);

  for (uint32_t i = 0; i < 3; i++) {
    cet_expect_endbr_at(text, text_size, true, code.label_offset(f1_cases[i]), true);
    cet_expect_endbr_at(text, text_size, true, code.label_offset(f2_cases[i]), true);
  }
  cet_expect_endbr_at(text, text_size, true, code.label_offset(f1->label()), true);
  cet_expect_endbr_at(text, text_size, true, code.label_offset(f2->label()), true);

#if ASMJIT_TARGET_ARCH_X86 && !defined(ASMJIT_NO_JIT)
  if (Arch::kHost == Arch::kX64) {
    JitRuntime runtime;
    void* base = nullptr;
    EXPECT_OK(runtime.add(&base, &code));

    using Func1 = int (*)(int);
    using Func2 = int (*)(int);
    Func1 f1_ptr = reinterpret_cast<Func1>(static_cast<uint8_t*>(base) +
                                           code.label_offset_from_base(f1->label()));
    Func2 f2_ptr = reinterpret_cast<Func2>(static_cast<uint8_t*>(base) +
                                           code.label_offset_from_base(f2->label()));

    EXPECT_EQ(f1_ptr(0), 100);
    EXPECT_EQ(f1_ptr(1), 200);
    EXPECT_EQ(f1_ptr(2), 300);
    EXPECT_EQ(f2_ptr(0), 7);
    EXPECT_EQ(f2_ptr(1), 8);
    EXPECT_EQ(f2_ptr(2), 9);
  }
#endif
}

// ----------------------------------------------------------------------------
// Error references: the production pass must reject invalid annotations
// before any publishable machine code is produced, with a locatable message
// naming the jump/annotation and the offending target label.
// ----------------------------------------------------------------------------

TEST_CASE(x86_compiler_cet_error_unbound_label) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX64);

  Label LBad = Label();
  Label LGood = Label();

  {
    x86::Compiler cc(&code);
    LBad = cc.new_label(); // never bound
    LGood = cc.new_label();

    FuncNode* func = cc.add_func(FuncSignature::build<void>());
    func->add_attributes(FuncAttributes::kIndirectBranchProtection);

    JumpAnnotation* annotation = cc.new_jump_annotation();
    annotation->add_label(LBad);
    annotation->add_label(LGood);

    x86::Gp target = cc.new_gp_ptr("target");
    cc.jmp(target, annotation);

    cc.bind(LGood);
    cc.ret();
    cc.end_func();

    Error err = cc.finalize();
    EXPECT_NE(err, Error::kOk).message("unbound annotation target must fail finalize");
    EXPECT_EQ(eh._err, err).message("error handler must observe the same error");

    // No machine code must have been published.
    EXPECT_EQ(code.section_by_id(0)->buffer().size(), size_t(0))
      .message("failed validation must not emit any code bytes");

    char needle[64];
    std::snprintf(needle, sizeof(needle), "#%u", LBad.id());
    EXPECT_TRUE(cet_contains(eh._message, needle))
      .message("error message must identify the unbound target label id");
    EXPECT_TRUE(cet_contains(eh._message, "never bound"))
      .message("error message must explain that the label is unbound");
  }
}

TEST_CASE(x86_compiler_cet_error_foreign_function_label) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX64);

  Label LForeign = Label();

  {
    x86::Compiler cc(&code);
    LForeign = cc.new_label();

    // Function 1 contains the annotated jump.
    {
      FuncNode* func = cc.add_func(FuncSignature::build<void>());
      func->add_attributes(FuncAttributes::kIndirectBranchProtection);

      JumpAnnotation* annotation = cc.new_jump_annotation();
      annotation->add_label(LForeign);

      x86::Gp target = cc.new_gp_ptr("target");
      cc.jmp(target, annotation);
      cc.ret();
      cc.end_func();
    }

    // Function 2 binds the referenced label.
    {
      cc.add_func(FuncSignature::build<void>());
      cc.bind(LForeign);
      cc.ret();
      cc.end_func();
    }

    Error err = cc.finalize();
    EXPECT_NE(err, Error::kOk).message("cross-function annotation target must fail finalize");
    EXPECT_EQ(eh._err, err).message("error handler must observe the same error");
    EXPECT_EQ(code.section_by_id(0)->buffer().size(), size_t(0))
      .message("failed validation must not emit any code bytes");

    char needle[64];
    std::snprintf(needle, sizeof(needle), "#%u", LForeign.id());
    EXPECT_TRUE(cet_contains(eh._message, needle))
      .message("error message must identify the foreign target label id");
    EXPECT_TRUE(cet_contains(eh._message, "same function"))
      .message("error message must explain the cross-function reference");
  }
}

TEST_CASE(x86_compiler_cet_error_data_entry) {
  CetErrorHandler eh;
  CodeHolder code;
  cet_init_code(code, eh, Arch::kX64);

  Label LData = Label();

  {
    x86::Compiler cc(&code);
    LData = cc.new_label();

    FuncNode* func = cc.add_func(FuncSignature::build<void>());
    func->add_attributes(FuncAttributes::kIndirectBranchProtection);

    JumpAnnotation* annotation = cc.new_jump_annotation();
    annotation->add_label(LData);

    x86::Gp target = cc.new_gp_ptr("target");
    cc.jmp(target, annotation);
    cc.ret();
    cc.end_func();

    // The annotated label is bound to raw embedded data (a jump-table-like
    // payload) rather than to executable code.
    static const uint8_t kData[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    cc.bind(LData);
    cc.embed(kData, sizeof(kData));

    Error err = cc.finalize();
    EXPECT_NE(err, Error::kOk).message("data annotation target must fail finalize");
    EXPECT_EQ(eh._err, err).message("error handler must observe the same error");
    EXPECT_EQ(code.section_by_id(0)->buffer().size(), size_t(0))
      .message("failed validation must not emit any code bytes");

    char needle[64];
    std::snprintf(needle, sizeof(needle), "#%u", LData.id());
    EXPECT_TRUE(cet_contains(eh._message, needle))
      .message("error message must identify the data target label id");
    EXPECT_TRUE(cet_contains(eh._message, "embedded data"))
      .message("error message must explain that the target is data");
  }
}

ASMJIT_END_SUB_NAMESPACE

#endif // !ASMJIT_NO_X86 && !ASMJIT_NO_COMPILER
