/* offline.c -- Offline module backtrace state.
   Copyright (C) 2026 Free Software Foundation, Inc.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

    (1) Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.

    (2) Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in
    the documentation and/or other materials provided with the
    distribution.

    (3) The name of the author may not be used to
    endorse or promote products derived from this software without
    specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.  */

#include "config.h"

#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include "backtrace.h"
#include "internal.h"

/* A single registered offline module.  Each module owns a private
   backtrace state whose DWARF and symbol data are indexed purely by
   link address (the ELF backend is given a zero base address).  This
   keeps modules with identical link addresses but different contents
   fully isolated: a query is only ever answered by the module whose
   runtime range contains the PC.  */

struct backtrace_offline_module
{
  /* The next module in the list.  */
  struct backtrace_offline_module *next;
  /* The half-open runtime range [runtime_low, runtime_high).  */
  uintptr_t runtime_low;
  uintptr_t runtime_high;
  /* The link address corresponding to runtime_low.  */
  uintptr_t link_low;
  /* The private state holding this module's parsed data.  */
  struct backtrace_state *substate;
  /* The DWARF fileline function, or NULL if the module has no DWARF.  */
  fileline fileline_fn;
  /* Non-zero if a symbol table was read.  */
  int has_syminfo;
};

/* Create an offline backtrace state.  The state starts with no modules
   and is only populated through backtrace_offline_add_module.  */

struct backtrace_state *
backtrace_create_offline_state (int flags,
					backtrace_error_callback error_callback,
					void *data)
{
  return backtrace_alloc_state (flags, 1, error_callback, data);
}

/* Translate a runtime PC known to belong to a module covering
   [RUNTIME_LOW, ...) whose link base is LINK_LOW into its link PC.
   Returns 1 on success, 0 if the translation overflows.  */

static int
offline_runtime_to_link (uintptr_t runtime_low, uintptr_t link_low,
				uintptr_t runtime_pc, uintptr_t *link_pc)
{
  uintptr_t offset;

  /* The caller guarantees runtime_pc >= runtime_low.  */
  offset = runtime_pc - runtime_low;
  if (offset > UINTPTR_MAX - link_low)
    return 0;
  *link_pc = link_low + offset;
  return 1;
}

/* Translate a link address back to a runtime address.  Returns 1 on
   success, 0 if the result cannot be represented as a uintptr_t.  */

static int
offline_link_to_runtime (uintptr_t runtime_low, uintptr_t link_low,
				uintptr_t link_addr, uintptr_t *runtime_addr)
{
  if (link_addr >= link_low)
    {
      uintptr_t offset = link_addr - link_low;

      if (offset > UINTPTR_MAX - runtime_low)
	return 0;
      *runtime_addr = runtime_low + offset;
      return 1;
    }
  else
    {
      uintptr_t back = link_low - link_addr;

      if (back > runtime_low)
	return 0;
      *runtime_addr = runtime_low - back;
      return 1;
    }
}

/* Find the module whose half-open runtime range contains PC.  Returns
   NULL if no registered module covers the address.  */

static struct backtrace_offline_module *
offline_find_module (struct backtrace_state *state, uintptr_t pc)
{
  struct backtrace_offline_module *module;

  for (module = (struct backtrace_offline_module *) state->offline_modules;
       module != NULL;
       module = module->next)
    {
      if (pc >= module->runtime_low && pc < module->runtime_high)
	return module;
    }
  return NULL;
}

/* Data shared by the fileline wrapper callbacks.  The substate carries
   the same MOREDATA bit as the outer state, so the backend either hands
   this structure straight to the plain callback or wraps it in a
   backtrace_moredata for the MOREDATA callback.  */

struct offline_pcinfo_data
{
  /* The runtime PC the caller asked about.  */
  uintptr_t runtime_pc;
  /* The user's fileline callback.  */
  backtrace_full_callback callback;
  /* The user's error callback.  */
  backtrace_error_callback error_callback;
  /* The user's data.  */
  void *data;
};

/* Forward backend errors with the user's original data.  The DWARF and
   symbol backends never wrap the error callback in MOREDATA, so the
   data they hand here is our own structure.  */

static void
offline_pcinfo_error (void *vdata, const char *msg, int errnum)
{
  struct offline_pcinfo_data *odata = (struct offline_pcinfo_data *) vdata;

  odata->error_callback (odata->data, msg, errnum);
}

/* Plain (non-MOREDATA) fileline wrapper.  The backend reports link
   coordinates; restore the original runtime PC.  */

static int
offline_pcinfo_callback_plain (void *vdata, uintptr_t pc ATTRIBUTE_UNUSED,
				      const char *filename, int lineno,
				      const char *function)
{
  struct offline_pcinfo_data *odata = (struct offline_pcinfo_data *) vdata;

  return odata->callback (odata->data, odata->runtime_pc, filename, lineno,
			  function);
}

/* MOREDATA fileline wrapper.  VDATA is the backend's backtrace_moredata
   whose backtrace_data points at our offline_pcinfo_data.  Rebuild the
   user-visible MOREDATA layout around the user's own data and restore
   the original runtime PC.  */

static int
offline_pcinfo_callback_moredata (void *vdata, uintptr_t pc ATTRIBUTE_UNUSED,
					 const char *filename, int lineno,
					 const char *function)
{
  struct backtrace_moredata *inner = (struct backtrace_moredata *) vdata;
  struct offline_pcinfo_data *odata;
  struct backtrace_moredata outer;

  odata = (struct offline_pcinfo_data *) inner->backtrace_data;

  memset (&outer, 0, sizeof outer);
  outer.backtrace_version = BACKTRACE_MOREDATA_VERSION;
  outer.backtrace_data = odata->data;
  outer.backtrace_discriminator = inner->backtrace_discriminator;
  outer.backtrace_decl_lineno = inner->backtrace_decl_lineno;
  return odata->callback (&outer, odata->runtime_pc, filename, lineno,
			  function);
}

/* Data shared by the syminfo wrapper callbacks.  */

struct offline_syminfo_data
{
  /* The runtime PC the caller asked about.  */
  uintptr_t runtime_pc;
  /* The address mapping of the owning module.  */
  uintptr_t runtime_low;
  uintptr_t link_low;
  /* The user's syminfo callback.  */
  backtrace_syminfo_callback callback;
  /* The user's error callback.  */
  backtrace_error_callback error_callback;
  /* The user's data.  */
  void *data;
  /* Set if the symbol start could not be expressed at runtime.  */
  int translate_failed;
};

/* Forward backend errors with the user's original data.  */

static void
offline_syminfo_error (void *vdata, const char *msg, int errnum)
{
  struct offline_syminfo_data *odata =
    (struct offline_syminfo_data *) vdata;

  odata->error_callback (odata->data, msg, errnum);
}

/* Plain (non-MOREDATA) syminfo wrapper.  Convert the symbol value from
   link back to runtime coordinates, keeping its size, and report the
   original runtime PC.  */

static void
offline_syminfo_callback_plain (void *vdata, uintptr_t pc ATTRIBUTE_UNUSED,
				       const char *symname, uintptr_t symval,
				       uintptr_t symsize)
{
  struct offline_syminfo_data *odata =
    (struct offline_syminfo_data *) vdata;

  if (symname == NULL)
    {
      /* Symbol table present but no symbol covers the address.  */
      odata->callback (odata->data, odata->runtime_pc, NULL, 0, 0);
      return;
    }

  uintptr_t runtime_symval;

  if (!offline_link_to_runtime (odata->runtime_low, odata->link_low,
				symval, &runtime_symval))
    {
      odata->translate_failed = 1;
      return;
    }

  odata->callback (odata->data, odata->runtime_pc, symname, runtime_symval,
		   symsize);
}

/* MOREDATA syminfo wrapper.  */

static void
offline_syminfo_callback_moredata (void *vdata, uintptr_t pc ATTRIBUTE_UNUSED,
					  const char *symname,
					  uintptr_t symval, uintptr_t symsize)
{
  struct backtrace_moredata *inner = (struct backtrace_moredata *) vdata;
  struct offline_syminfo_data *odata;
  struct backtrace_moredata outer;

  odata = (struct offline_syminfo_data *) inner->backtrace_data;

  memset (&outer, 0, sizeof outer);
  outer.backtrace_version = BACKTRACE_MOREDATA_VERSION;
  outer.backtrace_data = odata->data;
  outer.backtrace_discriminator = inner->backtrace_discriminator;
  outer.backtrace_decl_lineno = inner->backtrace_decl_lineno;

  if (symname == NULL)
    {
      odata->callback (&outer, odata->runtime_pc, NULL, 0, 0);
      return;
    }

  uintptr_t runtime_symval;

  if (!offline_link_to_runtime (odata->runtime_low, odata->link_low,
				symval, &runtime_symval))
    {
      odata->translate_failed = 1;
      return;
    }

  odata->callback (&outer, odata->runtime_pc, symname, runtime_symval,
		   symsize);
}

/* Emit the single "not found" fileline callback (NULL file and
   function, zero line), honoring the MOREDATA layout.  */

static int
offline_pcinfo_not_found (struct backtrace_state *state, uintptr_t pc,
				  backtrace_full_callback callback, void *data)
{
  if (!state->moredata)
    return callback (data, pc, NULL, 0, NULL);

  struct backtrace_moredata md;

  memset (&md, 0, sizeof md);
  md.backtrace_version = BACKTRACE_MOREDATA_VERSION;
  md.backtrace_data = data;
  return callback (&md, pc, NULL, 0, NULL);
}

/* Emit the single "not found" syminfo callback (NULL name, zero value
   and size), honoring the MOREDATA layout.  */

static void
offline_syminfo_not_found (struct backtrace_state *state, uintptr_t pc,
				   backtrace_syminfo_callback callback,
				   void *data)
{
  if (!state->moredata)
    {
      callback (data, pc, NULL, 0, 0);
      return;
    }

  struct backtrace_moredata md;

  memset (&md, 0, sizeof md);
  md.backtrace_version = BACKTRACE_MOREDATA_VERSION;
  md.backtrace_data = data;
  callback (&md, pc, NULL, 0, 0);
}

/* Offline replacement for backtrace_pcinfo.  */

int
backtrace_offline_pcinfo (struct backtrace_state *state, uintptr_t pc,
				  backtrace_full_callback callback,
				  backtrace_error_callback error_callback,
				  void *data)
{
  struct backtrace_offline_module *module;
  uintptr_t link_pc;
  struct offline_pcinfo_data odata;
  backtrace_full_callback module_callback;

  module = offline_find_module (state, pc);
  if (module == NULL)
    {
      /* Outside every registered range: one not-found callback, and
	 never anything read from the tool process.  */
      return offline_pcinfo_not_found (state, pc, callback, data);
    }

  if (!offline_runtime_to_link (module->runtime_low, module->link_low, pc,
				&link_pc))
    {
      error_callback (data, "offline PC address translation overflow", 0);
      return 0;
    }

  if (module->fileline_fn == NULL)
    {
      /* The owning module has no source information.  Report not found
	 rather than borrowing another module's result.  */
      return offline_pcinfo_not_found (state, pc, callback, data);
    }

  odata.runtime_pc = pc;
  odata.callback = callback;
  odata.error_callback = error_callback;
  odata.data = data;

  /* The substate's MOREDATA bit matches the outer state, so pick the
     matching wrapper.  The backend indexes this module at link
     coordinates with a zero base address, so look up the link PC; the
     wrapper restores the runtime PC in every ordinary or inlined
     callback.  */
  module_callback = (state->moredata
		     ? offline_pcinfo_callback_moredata
		     : offline_pcinfo_callback_plain);

  return module->fileline_fn (module->substate, link_pc, module_callback,
			      error_callback != NULL ? offline_pcinfo_error
						     : NULL,
			      &odata);
}

/* Offline replacement for backtrace_syminfo.  */

int
backtrace_offline_syminfo (struct backtrace_state *state, uintptr_t pc,
				   backtrace_syminfo_callback callback,
				   backtrace_error_callback error_callback,
				   void *data)
{
  struct backtrace_offline_module *module;
  uintptr_t link_pc;
  struct offline_syminfo_data odata;
  backtrace_syminfo_callback module_callback;

  module = offline_find_module (state, pc);
  if (module == NULL || !module->has_syminfo
      || module->substate->syminfo_fn == NULL)
    {
      /* Outside every range, or the owning module has no symbol table:
	 one not-found callback.  */
      offline_syminfo_not_found (state, pc, callback, data);
      return 1;
    }

  if (!offline_runtime_to_link (module->runtime_low, module->link_low, pc,
				&link_pc))
    {
      error_callback (data, "offline PC address translation overflow", 0);
      return 0;
    }

  odata.runtime_pc = pc;
  odata.runtime_low = module->runtime_low;
  odata.link_low = module->link_low;
  odata.callback = callback;
  odata.error_callback = error_callback;
  odata.data = data;
  odata.translate_failed = 0;

  module_callback = (state->moredata
		     ? offline_syminfo_callback_moredata
		     : offline_syminfo_callback_plain);

  module->substate->syminfo_fn (module->substate, link_pc, module_callback,
				error_callback != NULL ? offline_syminfo_error
						       : NULL,
				&odata);

  if (odata.translate_failed)
    {
      error_callback (data,
		      "offline symbol start cannot be represented at runtime",
		      0);
      return 0;
    }

  return 1;
}

/* Register one offline module.  Returns 1 on success, 0 after reporting
   an error on failure.  A failure leaves already registered modules
   untouched.  */

int
backtrace_offline_add_module (struct backtrace_state *state,
				      const char *filename,
				      uintptr_t runtime_low,
				      uintptr_t runtime_high,
				      uintptr_t link_low,
				      backtrace_error_callback error_callback,
				      void *data)
{
  struct backtrace_offline_module *module;
  struct backtrace_offline_module *existing;
  struct backtrace_offline_module **tail;
  struct backtrace_state *substate;
  struct libbacktrace_base_address zero_base;
  fileline module_fileline_fn;
  int found_sym;
  int found_dwarf;
  int flags;
  uintptr_t range_size;

  if (state == NULL || !state->offline)
    {
      error_callback (data,
		      "backtrace_offline_add_module requires an offline state",
		      0);
      return 0;
    }

  /* The runtime range is half-open, so an empty range is rejected.  */
  if (runtime_low >= runtime_high)
    {
      error_callback (data, "offline module has an empty address range", 0);
      return 0;
    }

  range_size = runtime_high - runtime_low;

  /* The link range [link_low, link_low + range_size) must fit.  */
  if (range_size > UINTPTR_MAX - link_low)
    {
      error_callback (data, "offline module address translation overflows",
		      0);
      return 0;
    }

  /* Reject overlapping ranges; adjacent ranges are allowed.  */
  for (existing = (struct backtrace_offline_module *) state->offline_modules;
       existing != NULL;
       existing = existing->next)
    {
      if (runtime_low < existing->runtime_high
	  && existing->runtime_low < runtime_high)
	{
	  error_callback (data,
			  "offline module range overlaps an existing module",
			  0);
	  return 0;
	}
    }

  module = ((struct backtrace_offline_module *)
	    backtrace_alloc (state, sizeof *module, error_callback, data));
  if (module == NULL)
    return 0;
  memset (module, 0, sizeof *module);

  /* Each module gets a private state carrying the same THREADED and
     MOREDATA bits, so the backend uses the identical callback layout.  */
  flags = (state->threaded ? 1 : 0) | (state->moredata ? 2 : 0);
  substate = backtrace_alloc_state (flags, 1, error_callback, data);
  if (substate == NULL)
    {
      backtrace_free (state, module, sizeof *module, NULL, NULL);
      return 0;
    }

  /* A zero base address keeps the module's parsed symbols and DWARF at
     their pure link addresses; all runtime<->link translation is done
     by this file.  */
  memset (&zero_base, 0, sizeof zero_base);
  module_fileline_fn = NULL;
  found_sym = 0;
  found_dwarf = 0;

  if (!backtrace_elf_add_offline (substate, filename, zero_base,
				  error_callback, data, &module_fileline_fn,
				  &found_sym, &found_dwarf))
    {
      backtrace_free (state, module, sizeof *module, NULL, NULL);
      return 0;
    }

  module->runtime_low = runtime_low;
  module->runtime_high = runtime_high;
  module->link_low = link_low;
  module->substate = substate;
  module->fileline_fn = found_dwarf ? module_fileline_fn : NULL;
  module->has_syminfo = found_sym;

  /* Commit only after the whole module has been parsed successfully.  */
  tail = (struct backtrace_offline_module **) (void *) &state->offline_modules;
  while (*tail != NULL)
    tail = &(*tail)->next;
  *tail = module;

  return 1;
}
