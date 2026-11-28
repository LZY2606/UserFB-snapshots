/* tests/offline_task.c -- Regression tests for the offline module state.
   Copyright (C) 2026 Free Software Foundation, Inc.

   The test builds synthetic ELF64 images with the fixture generator and
   drives them through backtrace_create_offline_state,
   backtrace_offline_add_module, backtrace_pcinfo and
   backtrace_syminfo.  No host assembler or linker is involved.  */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backtrace.h"
#include "internal.h"
#include "check.h"
#include "basic_fixture.h"

#define DIR ".task-build"
#define A_ELF DIR "/off_a.elf"
#define B_ELF DIR "/off_b.elf"
#define C_ELF DIR "/off_c.elf"
#define INLINE_ELF DIR "/off_inline.elf"
#define NODEBUG_ELF DIR "/off_nodebug.elf"
#define REL_ELF DIR "/off_rel.elf"
#define ELF32_FILE DIR "/off_elf32.elf"
#define MISSING_ELF DIR "/off_missing.elf"
#define LIFE_DEL DIR "/off_life_delete.elf"
#define LIFE_REN DIR "/off_life_rename.elf"
#define LIFE_REN_DST DIR "/off_life_renamed.elf"

/* Runtime layout.  A and C are adjacent; B and the others sit in
   separate ranges with holes between them.  */
#define A_LOW  ((uintptr_t) 0x400000)
#define A_HIGH ((uintptr_t) 0x400010)
#define C_LOW  ((uintptr_t) 0x400010)
#define C_HIGH ((uintptr_t) 0x400020)
#define B_LOW  ((uintptr_t) 0x500000)
#define B_HIGH ((uintptr_t) 0x500010)
#define INL_LOW  ((uintptr_t) 0x600000)
#define INL_HIGH ((uintptr_t) 0x600010)
#define ND_LOW  ((uintptr_t) 0x700000)
#define ND_HIGH ((uintptr_t) 0x700010)
#define LINK_LOW ((uintptr_t) 0x1000)
#define HOLE_PC ((uintptr_t) 0x480000)

static int error_count;

static void
err_cb (void *data ATTRIBUTE_UNUSED, const char *msg, int e)
{
  ++error_count;
  fprintf (stderr, "offline error: %s (%d)\n", msg, e);
}

/* Captured fileline callback records.  */

struct pc_cap
{
  int calls;
  uintptr_t pc[8];
  const char *file[8];
  int line[8];
  const char *fn[8];
};

static struct pc_cap pc_cap;

static int
pc_cb (void *data, uintptr_t pc, const char *file, int line,
       const char *fn)
{
  struct pc_cap *cap = (struct pc_cap *) data;

  if (cap->calls < 8)
    {
      cap->pc[cap->calls] = pc;
      cap->file[cap->calls] = file;
      cap->line[cap->calls] = line;
      cap->fn[cap->calls] = fn;
    }
  ++cap->calls;
  return 0;
}

/* Captured syminfo callback records.  */

struct sym_cap
{
  int calls;
  uintptr_t pc[8];
  const char *name[8];
  uintptr_t val[8];
  uintptr_t size[8];
};

static struct sym_cap sym_cap;

static void
sym_cb (void *data, uintptr_t pc, const char *name, uintptr_t val,
	uintptr_t size)
{
  struct sym_cap *cap = (struct sym_cap *) data;

  if (cap->calls < 8)
    {
      cap->pc[cap->calls] = pc;
      cap->name[cap->calls] = name;
      cap->val[cap->calls] = val;
      cap->size[cap->calls] = size;
    }
  ++cap->calls;
}

/* MOREDATA variants: the user data is a backtrace_moredata whose
   backtrace_data points at the capture structure.  */

static int
pc_cb_md (void *data, uintptr_t pc, const char *file, int line,
	  const char *fn)
{
  struct backtrace_moredata *md = (struct backtrace_moredata *) data;
  struct pc_cap *cap;

  if (md->backtrace_version != BACKTRACE_MOREDATA_VERSION)
    return 9;
  cap = (struct pc_cap *) md->backtrace_data;
  return pc_cb (cap, pc, file, line, fn);
}

static void
sym_cb_md (void *data, uintptr_t pc, const char *name, uintptr_t val,
	   uintptr_t size)
{
  struct backtrace_moredata *md = (struct backtrace_moredata *) data;
  struct sym_cap *cap;

  if (md->backtrace_version != BACKTRACE_MOREDATA_VERSION)
    {
      ++sym_cap.calls;
      return;
    }
  cap = (struct sym_cap *) md->backtrace_data;
  sym_cb (cap, pc, name, val, size);
}

static int
write_all_fixtures (void)
{
  if (!task_write_elf (A_ELF, "funcA", "symbolA", "/fixture/alpha.c", 0))
    return 0;
  if (!task_write_elf (B_ELF, "funcB", "symbolB", "/fixture/beta.c", 1))
    return 0;
  if (!task_write_elf (C_ELF, "funcC", "symbolC", "/fixture/gamma.c", 0))
    return 0;
  if (!task_write_elf_inline (INLINE_ELF, 0))
    return 0;
  if (!task_write_elf_nodebug (NODEBUG_ELF, "symbolNoDbg", 0, 0))
    return 0;
  if (!task_write_elf_nodebug (REL_ELF, "symbolRel", 0, 1))
    return 0;
  if (!task_write_elf32 (ELF32_FILE))
    return 0;
  return 1;
}

/* A pcinfo callback that returns a fixed value, for return-value
   preservation checks.  */

static int
pc_cb_return42 (void *data ATTRIBUTE_UNUSED, uintptr_t pc ATTRIBUTE_UNUSED,
		const char *file ATTRIBUTE_UNUSED, int line ATTRIBUTE_UNUSED,
		const char *fn ATTRIBUTE_UNUSED)
{
  return 42;
}

/* modules group: state creation and registration validation.  */

static int
case_create_and_flags (void)
{
  struct backtrace_state *s;
  int before;

  before = error_count;
  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (s->offline);
  TASK_CHECK (!s->threaded && !s->moredata);
  TASK_CHECK (error_count == before);

  s = backtrace_create_offline_state (3, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (s->threaded && s->moredata);

  before = error_count;
  s = backtrace_create_offline_state (0x77, err_cb, NULL);
  TASK_CHECK (s == NULL);
  TASK_CHECK (error_count == before + 1);
  return 0;
}

static int
case_register_valid (void)
{
  struct backtrace_state *s;
  struct backtrace_state *normal;

  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);

  /* Two modules with identical link addresses but distinct runtime
     ranges must both register.  */
  TASK_CHECK (backtrace_offline_add_module (s, A_ELF, A_LOW, A_HIGH,
					    LINK_LOW, err_cb, NULL) == 1);
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, B_LOW, B_HIGH,
					    LINK_LOW, err_cb, NULL) == 1);
  /* Adjacent ranges are allowed.  */
  TASK_CHECK (backtrace_offline_add_module (s, C_ELF, C_LOW, C_HIGH,
					    LINK_LOW, err_cb, NULL) == 1);

  /* The entry point must reject a non-offline state.  */
  normal = backtrace_create_state (A_ELF, 0, err_cb, NULL);
  TASK_CHECK (normal != NULL);
  TASK_CHECK (backtrace_offline_add_module (normal, A_ELF, 0x800000,
					    0x800010, LINK_LOW, err_cb,
					    NULL) == 0);
  return 0;
}

static int
case_register_rejected (void)
{
  struct backtrace_state *s;
  int before;

  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (backtrace_offline_add_module (s, A_ELF, A_LOW, A_HIGH,
					    LINK_LOW, err_cb, NULL) == 1);

  before = error_count;

  /* Empty (or inverted) range.  */
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, 0x900000, 0x900000,
					    LINK_LOW, err_cb, NULL) == 0);
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, 0x900010, 0x900000,
					    LINK_LOW, err_cb, NULL) == 0);

  /* Overlap with module A, including an identical range.  */
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, 0x400008, 0x400018,
					    LINK_LOW, err_cb, NULL) == 0);
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, A_LOW, A_HIGH,
					    LINK_LOW, err_cb, NULL) == 0);

  /* Link range overflow.  */
  TASK_CHECK (backtrace_offline_add_module (s, B_ELF, 0x900000, 0x900010,
					    UINTPTR_MAX - 3, err_cb,
					    NULL) == 0);

  /* Wrong object type, wrong ELF class, missing file.  */
  TASK_CHECK (backtrace_offline_add_module (s, REL_ELF, 0x900000, 0x900010,
					    LINK_LOW, err_cb, NULL) == 0);
  TASK_CHECK (backtrace_offline_add_module (s, ELF32_FILE, 0x910000,
					    0x910010, LINK_LOW, err_cb,
					    NULL) == 0);
  TASK_CHECK (backtrace_offline_add_module (s, MISSING_ELF, 0x920000,
					    0x920010, LINK_LOW, err_cb,
					    NULL) == 0);

  /* Every rejection must have reported an error.  */
  TASK_CHECK (error_count - before >= 8);

  /* A failed registration leaves the earlier module queryable.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, A_LOW + 2, pc_cb, err_cb, &pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcA") == 0);
  return 0;
}

/* callbacks group: query dispatch and coordinate translation.  */

static struct backtrace_state *
build_query_state (int flags)
{
  struct backtrace_state *s;

  s = backtrace_create_offline_state (flags, err_cb, NULL);
  if (s == NULL)
    return NULL;
  if (!backtrace_offline_add_module (s, A_ELF, A_LOW, A_HIGH, LINK_LOW,
				     err_cb, NULL))
    return NULL;
  if (!backtrace_offline_add_module (s, B_ELF, B_LOW, B_HIGH, LINK_LOW,
				     err_cb, NULL))
    return NULL;
  if (!backtrace_offline_add_module (s, C_ELF, C_LOW, C_HIGH, LINK_LOW,
				     err_cb, NULL))
    return NULL;
  if (!backtrace_offline_add_module (s, INLINE_ELF, INL_LOW, INL_HIGH,
				     LINK_LOW, err_cb, NULL))
    return NULL;
  if (!backtrace_offline_add_module (s, NODEBUG_ELF, ND_LOW, ND_HIGH,
				     LINK_LOW, err_cb, NULL))
    return NULL;
  return s;
}

static int
case_pcinfo_ownership (void)
{
  struct backtrace_state *s = build_query_state (0);
  TASK_CHECK (s != NULL);

  /* Same link PC inside two modules: the hit module alone answers.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, A_LOW + 2, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == A_LOW + 2);
  TASK_CHECK (pc_cap.file[0] != NULL
	      && strcmp (pc_cap.file[0], "/fixture/alpha.c") == 0);
  TASK_CHECK (pc_cap.line[0] == 7);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcA") == 0);

  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, B_LOW + 2, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == B_LOW + 2);
  TASK_CHECK (pc_cap.file[0] != NULL
	      && strcmp (pc_cap.file[0], "/fixture/beta.c") == 0);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcB") == 0);
  return 0;
}

static int
case_pcinfo_hole_and_bounds (void)
{
  struct backtrace_state *s = build_query_state (0);
  TASK_CHECK (s != NULL);

  /* A PC in a hole: exactly one not-found callback.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, HOLE_PC, pc_cb, err_cb, &pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == HOLE_PC);
  TASK_CHECK (pc_cap.file[0] == NULL && pc_cap.fn[0] == NULL);
  TASK_CHECK (pc_cap.line[0] == 0);

  /* Low bound is included.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, A_LOW, pc_cb, err_cb, &pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 1 && pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcA") == 0);

  /* High bound is excluded: 0x400010 belongs to the adjacent module C.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, A_HIGH, pc_cb, err_cb, &pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == C_LOW);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcC") == 0);

  /* Just past the last module is a hole.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, C_HIGH, pc_cb, err_cb, &pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 1 && pc_cap.file[0] == NULL
	      && pc_cap.line[0] == 0 && pc_cap.fn[0] == NULL);

  /* The no-debug module must not borrow another module's DWARF.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, ND_LOW + 2, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == ND_LOW + 2);
  TASK_CHECK (pc_cap.file[0] == NULL && pc_cap.fn[0] == NULL
	      && pc_cap.line[0] == 0);
  return 0;
}

static int
case_pcinfo_inlined (void)
{
  struct backtrace_state *s = build_query_state (0);
  TASK_CHECK (s != NULL);

  /* Inside the inlined range: inlined function first, then the caller.
     Every callback still carries the original runtime PC.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, INL_LOW + 4, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 2);
  TASK_CHECK (pc_cap.pc[0] == INL_LOW + 4
	      && pc_cap.pc[1] == INL_LOW + 4);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "inner_func") == 0);
  TASK_CHECK (pc_cap.line[0] == 5);
  TASK_CHECK (pc_cap.fn[1] != NULL
	      && strcmp (pc_cap.fn[1], "outer_func") == 0);
  TASK_CHECK (pc_cap.line[1] == 6);

  /* Outside the inlined range: only the ordinary outer frame.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, INL_LOW + 10, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == INL_LOW + 10);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "outer_func") == 0);
  TASK_CHECK (pc_cap.line[0] == 6);

  /* The user callback's non-zero return value must be preserved.  */
  TASK_CHECK (backtrace_pcinfo (s, A_LOW + 2, pc_cb_return42, err_cb,
				NULL) == 42);
  return 0;
}

static int
case_syminfo_ownership (void)
{
  struct backtrace_state *s = build_query_state (0);
  TASK_CHECK (s != NULL);

  /* Symbol start is converted back to runtime coordinates, size kept.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, A_LOW + 2, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.pc[0] == A_LOW + 2);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolA") == 0);
  TASK_CHECK (sym_cap.val[0] == A_LOW);
  TASK_CHECK (sym_cap.size[0] == 16);

  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, B_LOW + 2, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolB") == 0);
  TASK_CHECK (sym_cap.val[0] == B_LOW);
  TASK_CHECK (sym_cap.size[0] == 16);

  /* Adjacent module boundary.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, C_LOW, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolC") == 0);
  TASK_CHECK (sym_cap.val[0] == C_LOW && sym_cap.size[0] == 16);

  /* Hole: not found, NULL name, zero value and size.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, HOLE_PC, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.pc[0] == HOLE_PC);
  TASK_CHECK (sym_cap.name[0] == NULL);
  TASK_CHECK (sym_cap.val[0] == 0 && sym_cap.size[0] == 0);

  /* The no-debug-info module still has its own symbol table.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, ND_LOW + 2, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolNoDbg") == 0);
  TASK_CHECK (sym_cap.val[0] == ND_LOW && sym_cap.size[0] == 16);
  return 0;
}

static int
case_moredata_layout (void)
{
  struct backtrace_state *s;

  /* MOREDATA state with the inline module: version, user data pointer
     and declaration line numbers must survive the wrapping.  */
  s = backtrace_create_offline_state (2, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (backtrace_offline_add_module (s, INLINE_ELF, INL_LOW,
					    INL_HIGH, LINK_LOW, err_cb,
					    NULL) == 1);

  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, INL_LOW + 4, pc_cb_md, err_cb,
				&pc_cap) == 0);
  TASK_CHECK (pc_cap.calls == 2);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "inner_func") == 0);
  TASK_CHECK (pc_cap.fn[1] != NULL
	      && strcmp (pc_cap.fn[1], "outer_func") == 0);

  /* MOREDATA syminfo keeps the runtime symbol value.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, INL_LOW + 2, sym_cb_md, err_cb,
				 &sym_cap) == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "outer_func") == 0);
  TASK_CHECK (sym_cap.val[0] == INL_LOW && sym_cap.size[0] == 16);
  return 0;
}

/* A symbol whose link start cannot be expressed in the runtime address
   space must be reported as an error rather than wrapped.  */

static int
case_syminfo_unrepresentable (void)
{
  struct backtrace_state *s;
  int before;

  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);

  /* Runtime base 4 is mapped from link base 0x1008.  The module's symbol
     starts at link 0x1000, below link_low; translating it back needs
     0x1008 - 0x1000 = 8, which underflows a runtime base of 4, so its
     runtime start cannot be represented.  */
  TASK_CHECK (backtrace_offline_add_module (s, A_ELF, 4, 20, LINK_LOW + 8,
					    err_cb, NULL) == 1);

  before = error_count;
  memset (&sym_cap, 0, sizeof sym_cap);
  /* PC 10 -> link 0x100e, still inside the symbol at link 0x1000.  */
  TASK_CHECK (backtrace_syminfo (s, 10, sym_cb, err_cb, &sym_cap) == 0);
  TASK_CHECK (error_count == before + 1);
  /* A translation failure must not produce a success callback.  */
  TASK_CHECK (sym_cap.calls == 0);
  return 0;
}

/* lifetime group: the registered contents outlive the source file.  */

static int
case_delete_and_rename (void)
{
  struct backtrace_state *s;

  TASK_CHECK (task_write_elf (LIFE_DEL, "lifeDel", "symbolLifeDel",
			      "/fixture/life.c", 0));
  TASK_CHECK (task_write_elf (LIFE_REN, "lifeRen", "symbolLifeRen",
			      "/fixture/ren.c", 0));

  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (backtrace_offline_add_module (s, LIFE_DEL, 0xa00000,
					    0xa00010, LINK_LOW, err_cb,
					    NULL) == 1);
  TASK_CHECK (backtrace_offline_add_module (s, LIFE_REN, 0xb00000,
					    0xb00010, LINK_LOW, err_cb,
					    NULL) == 1);

  /* Remove and rename the sources after successful registration.  */
  TASK_CHECK (unlink (LIFE_DEL) == 0);
  TASK_CHECK (rename (LIFE_REN, LIFE_REN_DST) == 0);

  /* The first source queries after the files disappear still work.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, 0xa00002, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.pc[0] == 0xa00002);
  TASK_CHECK (pc_cap.file[0] != NULL
	      && strcmp (pc_cap.file[0], "/fixture/life.c") == 0);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "lifeDel") == 0);

  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, 0xb00002, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1);
  TASK_CHECK (pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "lifeRen") == 0);

  /* Symbol data survives as well.  */
  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, 0xa00002, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolLifeDel") == 0);
  TASK_CHECK (sym_cap.val[0] == 0xa00000 && sym_cap.size[0] == 16);

  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, 0xb00002, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolLifeRen") == 0);
  TASK_CHECK (sym_cap.val[0] == 0xb00000 && sym_cap.size[0] == 16);
  return 0;
}

static int
case_failure_is_isolated (void)
{
  struct backtrace_state *s;
  int before;

  s = backtrace_create_offline_state (0, err_cb, NULL);
  TASK_CHECK (s != NULL);
  TASK_CHECK (backtrace_offline_add_module (s, A_ELF, A_LOW, A_HIGH,
					    LINK_LOW, err_cb, NULL) == 1);

  before = error_count;
  TASK_CHECK (backtrace_offline_add_module (s, MISSING_ELF, 0xc00000,
					    0xc00010, LINK_LOW, err_cb,
					    NULL) == 0);
  TASK_CHECK (error_count == before + 1);

  /* Both pcinfo and syminfo on the surviving module still work.  */
  memset (&pc_cap, 0, sizeof pc_cap);
  TASK_CHECK (backtrace_pcinfo (s, A_LOW + 2, pc_cb, err_cb, &pc_cap)
	      == 0);
  TASK_CHECK (pc_cap.calls == 1
	      && pc_cap.fn[0] != NULL
	      && strcmp (pc_cap.fn[0], "funcA") == 0);

  memset (&sym_cap, 0, sizeof sym_cap);
  TASK_CHECK (backtrace_syminfo (s, A_LOW + 2, sym_cb, err_cb, &sym_cap)
	      == 1);
  TASK_CHECK (sym_cap.calls == 1
	      && sym_cap.name[0] != NULL
	      && strcmp (sym_cap.name[0], "symbolA") == 0);
  return 0;
}

static void
setup (void) __attribute__ ((constructor));
static void
setup (void)
{
  if (!write_all_fixtures ())
    {
      fprintf (stderr, "failed to write offline test fixtures\n");
      exit (2);
    }
}

const struct task_case task_cases[] =
{
  { "modules", "create_and_flags", case_create_and_flags },
  { "modules", "register_valid", case_register_valid },
  { "modules", "register_rejected", case_register_rejected },
  { "callbacks", "pcinfo_ownership", case_pcinfo_ownership },
  { "callbacks", "pcinfo_hole_and_bounds", case_pcinfo_hole_and_bounds },
  { "callbacks", "pcinfo_inlined", case_pcinfo_inlined },
  { "callbacks", "syminfo_ownership", case_syminfo_ownership },
  { "callbacks", "moredata_layout", case_moredata_layout },
  { "callbacks", "syminfo_unrepresentable", case_syminfo_unrepresentable },
  { "lifetime", "delete_and_rename", case_delete_and_rename },
  { "lifetime", "failure_is_isolated", case_failure_is_isolated },
};

const size_t task_case_count =
  sizeof (task_cases) / sizeof (task_cases[0]);
