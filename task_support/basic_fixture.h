#ifndef TASK_BASIC_FIXTURE_H
#define TASK_BASIC_FIXTURE_H
#include <stdint.h>
/* Creates one inert little-endian ELF64 with ordinary DWARF4 and one symbol.
   No host assembler, linker or target program is used. */
int task_write_elf(const char *path, const char *function_name,
                   const char *symbol_name, const char *source_name, int dynamic);

/* Like task_write_elf, but the DWARF describes an outer function with an
   inlined subroutine, so a pcinfo query inside the inline range produces
   two callbacks (the inlined function then its caller).  The single symbol
   is named outer_func.  */
int task_write_elf_inline(const char *path, int dynamic);

/* Creates an ELF64 with a symbol table but no DWARF sections.  When
   ET_REL is non-zero the file type is ET_REL (1), otherwise it is
   ET_EXEC (2) or, when DYNAMIC is non-zero, ET_DYN (3).  */
int task_write_elf_nodebug(const char *path, const char *symbol_name,
                           int dynamic, int et_rel);

/* Creates a minimal little-endian ELF32 file, used to verify that the
   offline loader rejects an ELF of a different class.  */
int task_write_elf32(const char *path);
#endif
