// This file is part of AsmJit project <https://asmjit.com>
//
// See <asmjit/core.h> or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <asmjit/core/api_build_p.h>
#if !defined(ASMJIT_NO_X86) && !defined(ASMJIT_NO_COMPILER)

#include <asmjit/x86/x86_assembler.h>
#include <asmjit/x86/x86_compiler.h>
#include <asmjit/x86/x86_inst_api_p.h>
#include <asmjit/x86/x86_ra_pass_p.h>

#include <cstdarg>
#include <cstring>

ASMJIT_BEGIN_SUB_NAMESPACE(x86)

// x86::Compiler - Construction & Destruction
// ==========================================

Compiler::Compiler(CodeHolder* code) noexcept : BaseCompiler() {
  _arch_mask = (uint64_t(1) << uint32_t(Arch::kX86)) |
              (uint64_t(1) << uint32_t(Arch::kX64)) ;
  init_emitter_funcs(this);

  if (code) {
    code->attach(this);
  }
}
Compiler::~Compiler() noexcept {}

// X86IndirectBranchPass
// =====================
//
// Implements CET-IBT landing pads (ENDBR32/ENDBR64) for internal indirect
// jump targets declared through \ref JumpAnnotation.
//
// The pass runs before the register allocator, so the guard is inserted as a
// real `InstNode` at the target entry: the label nodes bound at that position
// keep their identity (their final offset is the offset of the ENDBR), the CFG
// sees the guard as the first instruction of the target block, and the final
// serialization emits exactly one guard per distinct entry.
//
// A "entry" is a maximal run of consecutive label nodes that share one code
// position (e.g. several aliases bound back-to-back). All labels of such a run
// point at the single guard inserted after the run, and multiple annotations
// or jumps that share the same target are deduplicated by the run anchor.
class X86IndirectBranchPass : public Pass {
  ASMJIT_NONCOPYABLE(X86IndirectBranchPass)

  struct GuardSite {
    LabelNode* anchor;   // Last label of the alias run; the guard is inserted after it.
    bool explicit_endbr; // The entry already starts with an explicit ENDBR.
  };

public:
  using Base = Pass;

  explicit X86IndirectBranchPass(BaseCompiler& cc) noexcept
    : Pass(cc, "X86IndirectBranchPass") {}

  Error run(axl::Arena& arena, Logger* logger) override {
    axl::maybe_unused(logger);

    Compiler& cc = static_cast<Compiler&>(_cb);
    CodeHolder* code = cc.code();
    uint32_t label_count = uint32_t(code->label_count());

    // Owner function of every registered label id. Labels placed after a
    // function's end sentinel (for example an embedded jump table) keep the
    // current function as owner, but they are rejected as jump targets by the
    // data-entry check below.
    axl::ArenaVector<FuncNode*> label_owner;
    ASMJIT_PROPAGATE(label_owner.resize_grow(arena, label_count));
    std::memset(label_owner.data(), 0, size_t(label_count) * sizeof(FuncNode*));

    FuncNode* current_func = nullptr;
    for (BaseNode* node = cc.first_node(); node != nullptr; node = node->next()) {
      if (node->type() == NodeType::kFunc) {
        current_func = node->as<FuncNode>();
      }
      if (node->is_label()) {
        uint32_t id = node->as<LabelNode>()->label_id();
        if (id < label_count) {
          label_owner[id] = current_func;
        }
      }
    }

    // Marks anchor label ids for which a guard site was already collected.
    axl::ArenaVector<uint8_t> site_seen;
    ASMJIT_PROPAGATE(site_seen.resize_grow(arena, label_count));
    std::memset(site_seen.data(), 0, label_count);

    axl::ArenaVector<GuardSite> sites;

    uint32_t jump_ordinal = 0;
    current_func = nullptr;

    for (BaseNode* node = cc.first_node(); node != nullptr; node = node->next()) {
      if (node->type() == NodeType::kFunc) {
        current_func = node->as<FuncNode>();
      }

      if (node->type() != NodeType::kJump) {
        continue;
      }

      JumpNode* jump = node->as<JumpNode>();
      JumpAnnotation* annotation = jump->annotation();
      if (annotation == nullptr) {
        continue;
      }

      jump_ordinal++;
      uint32_t annotation_id = annotation->annotation_id();

      StringTmp<64> jump_name;
#ifndef ASMJIT_NO_TEXT
      (void)InstAPI::inst_id_to_string(cc.arch(), jump->inst_id(),
                                       InstStringifyOptions::kNone, jump_name);
#endif
      if (jump_name.size() == 0u) {
        ASMJIT_PROPAGATE(jump_name.append("jmp"));
      }

      // Annotated indirect jumps only make sense inside a function; the function
      // context is also required to resolve and validate the target identity.
      if (current_func == nullptr) {
        return report_error(cc, Error::kInvalidState,
          "jump annotation #%u attached to annotated %s jump #%u is emitted outside of any function: "
          "call Compiler::add_func() before emitting an annotated jump",
          annotation_id, jump_name.data(), jump_ordinal);
      }

      for (uint32_t target_id : annotation->label_ids()) {
        // 1) The target id must refer to a label known to the Compiler/CodeHolder.
        if (target_id >= label_count || !cc.has_registered_label_node(target_id)) {
          return report_error(cc, Error::kInvalidLabel,
            "jump annotation #%u of annotated %s jump #%u (in function label #%u) "
            "references unknown target label #%u: the label was not created by the Compiler",
            annotation_id, jump_name.data(), jump_ordinal,
            current_func->label_id(), target_id);
        }

        LabelNode* target = cc.label_nodes()[target_id];
        FuncNode* target_func = label_owner[target_id];

        // 2) The label must have been bound (added to the node stream). Forward
        //    references are fine because validation runs after all user code.
        if (!target->is_active()) {
          StringTmp<96> target_ref;
          append_label_ref(target_ref, code, target_id);
          return report_error(cc, Error::kInvalidLabel,
            "jump annotation #%u of annotated %s jump #%u (in function label #%u) "
            "references target %s, which is never bound: call Compiler::bind() on the label before finalize()",
            annotation_id, jump_name.data(), jump_ordinal,
            current_func->label_id(), target_ref.data());
        }

        // 3) The target must belong to the same function as the annotated jump.
        //    This rejects labels of other functions and labels outside any
        //    function (for example data placed between functions).
        if (target_func != current_func) {
          StringTmp<64> jump_func_ref;
          StringTmp<96> target_ref;
          StringTmp<64> target_func_ref;
          append_func_ref(jump_func_ref, current_func);
          append_label_ref(target_ref, code, target_id);
          append_func_ref(target_func_ref, target_func);
          return report_error(cc, Error::kInvalidLabel,
            "jump annotation #%u of annotated %s jump #%u in %s "
            "references target %s, which belongs to %s: an annotated indirect jump can only target "
            "labels of the same function",
            annotation_id, jump_name.data(), jump_ordinal,
            jump_func_ref.data(), target_ref.data(), target_func_ref.data());
        }

        // 4) The function exit/end label is the epilog entry, not an internal
        //    jump-table entry; it must not be treated as an indirect target.
        if (target == current_func->exit_node()) {
          StringTmp<96> target_ref;
          append_label_ref(target_ref, code, target_id);
          return report_error(cc, Error::kInvalidLabel,
            "jump annotation #%u of annotated %s jump #%u in function label #%u "
            "references target %s, which is the function exit/end label: indirect jump targets must be "
            "internal code labels, not the function end",
            annotation_id, jump_name.data(), jump_ordinal,
            current_func->label_id(), target_ref.data());
        }

        // The function entry already gets its own ENDBR from the prolog inserter
        // when indirect branch protection is enabled, so it needs no extra guard.
        if (target == current_func) {
          continue;
        }

        // 5) Resolve the alias run end: all consecutive plain label nodes at the
        //    same position form one entry identity. The run never crosses the
        //    function exit node. The guard is inserted after the run end, so
        //    every label of the run is bound at the guard's offset.
        LabelNode* run_end = target;

        for (BaseNode* n = target->next(); n != nullptr; n = n->next()) {
          if (n->type() != NodeType::kLabel || n == current_func->exit_node()) {
            break;
          }
          run_end = n->as<LabelNode>();
        }

        // 6) The entry must be backed by code, not by embedded data / a constant
        //    pool / an embedded label table.
        if (is_data_entry(run_end)) {
          StringTmp<96> target_ref;
          append_label_ref(target_ref, code, run_end->label_id());
          return report_error(cc, Error::kInvalidLabel,
            "jump annotation #%u of annotated %s jump #%u in function label #%u "
            "references target %s, which is bound to embedded data rather than executable code: "
            "annotate code labels of jump-table cases, not the table data label",
            annotation_id, jump_name.data(), jump_ordinal,
            current_func->label_id(), target_ref.data());
        }

        // Only functions that opted into indirect branch protection receive the
        // automatic internal guards. With the attribute disabled the generated
        // encoding is left untouched.
        if (!current_func->frame().has_indirect_branch_protection()) {
          continue;
        }

        uint32_t anchor_id = run_end->label_id();
        if (site_seen[anchor_id]) {
          continue;
        }
        site_seen[anchor_id] = 1u;

        bool explicit_endbr = has_explicit_endbr(run_end);
        ASMJIT_PROPAGATE(sites.append(arena, GuardSite { run_end, explicit_endbr }));
      }
    }

    // All references validated: now emit one guard per distinct entry.
    InstId endbr_id = cc.is_32bit() ? Inst::kIdEndbr32 : Inst::kIdEndbr64;

    for (const GuardSite& site : sites) {
      if (site.explicit_endbr) {
        // The user already placed an ENDBR at this entry; never stack another one.
        continue;
      }

      InstNode* guard = nullptr;
      ASMJIT_PROPAGATE(cc.new_inst_node(Out(guard), endbr_id, InstOptions::kNone, 0u));
      cc.add_after(guard, site.anchor);
    }

    return Error::kOk;
  }

private:
  //! Appends a short, human-readable reference to a label id (including its
  //! name when the label was created as a named label).
  static void append_label_ref(String& sb, CodeHolder* code, uint32_t label_id) noexcept {
    sb.append_format("label #%u", label_id);
    if (code->is_label_valid(label_id)) {
      const LabelEntry& entry = code->label_entry_of(label_id);
      if (entry.has_name() && entry.name_size() != 0u) {
        sb.append(" (\"");
        sb.append(entry.name(), entry.name_size());
        sb.append("\")");
      }
    }
  }

  //! Appends a short, human-readable reference to a function node.
  static void append_func_ref(String& sb, const FuncNode* func) noexcept {
    if (func == nullptr) {
      sb.append("outside of any function");
    }
    else {
      sb.append_format("function label #%u", func->label_id());
    }
  }

  //! Tests whether the nodes following the alias run emit data instead of code.
  static bool is_data_entry(LabelNode* run_end) noexcept {
    BaseNode* node = run_end->next();
    while (node != nullptr && node->is_comment()) {
      node = node->next();
    }
    if (node == nullptr) {
      // A label at the very end of the stream has no content at all; it cannot
      // be a valid code entry.
      return true;
    }
    return node->is_embed_data() ||
           node->is_embed_label() ||
           node->is_embed_label_delta() ||
           node->is_const_pool();
  }

  //! Tests whether the entry already starts with an explicit ENDBR instruction
  //! (either ENDBR32 or ENDBR64; both are valid CET landing pads).
  static bool has_explicit_endbr(LabelNode* run_end) noexcept {
    BaseNode* node = run_end->next();
    while (node != nullptr && node->is_comment()) {
      node = node->next();
    }
    if (node == nullptr || !node->is_inst()) {
      return false;
    }
    InstId id = node->as<InstNode>()->inst_id();
    return id == Inst::kIdEndbr32 || id == Inst::kIdEndbr64;
  }

  //! Reports a locatable validation error through the Compiler's error handler
  //! (which is the postponed handler while passes are running) and returns it.
  static Error report_error(BaseCompiler& cc, Error err, const char* fmt, ...) noexcept {
    StringTmp<512> message;
    va_list ap;
    va_start(ap, fmt);
    message.append_vformat(fmt, ap);
    va_end(ap);
    return cc.report_error(err, message.data());
  }
};

// x86::Compiler - Events
// ======================

Error Compiler::on_attach(CodeHolder& code) noexcept {
  ASMJIT_PROPAGATE(Base::on_attach(code));

  Error err = add_pass<X86IndirectBranchPass>();
  if (ASMJIT_UNLIKELY(err != Error::kOk)) {
    on_detach(code);
    return err;
  }

  err = add_pass<X86RAPass>();

  if (ASMJIT_UNLIKELY(err != Error::kOk)) {
    on_detach(code);
    return err;
  }

  _instruction_alignment = uint8_t(1);
  update_emitter_funcs(this);

  return Error::kOk;
}

Error Compiler::on_detach(CodeHolder& code) noexcept {
  return Base::on_detach(code);
}

Error Compiler::on_reinit(CodeHolder& code) noexcept {
  Error err = Base::on_reinit(code);
  if (err == Error::kOk) {
    err = add_pass<X86IndirectBranchPass>();
  }
  if (err == Error::kOk) {
    err = add_pass<X86RAPass>();
  }
  return err;
}

// x86::Compiler - Finalize
// ========================

Error Compiler::finalize() {
  ASMJIT_PROPAGATE(run_passes());
  Assembler a(_code);
  a.add_encoding_options(encoding_options());
  a.add_diagnostic_options(diagnostic_options());
  return serialize_to(&a);
}

ASMJIT_END_SUB_NAMESPACE

#endif // !ASMJIT_NO_X86 && !ASMJIT_NO_COMPILER
