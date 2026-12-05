/* audit_debug_inputs.c -- Regression tests for the optional debug
   source callback that controls how libbacktrace obtains external
   ELF debug files (build ID, .gnu_debuglink and supplementary
   .gnu_debugaltlink files).

   These tests build their own small ELF objects with the local
   compiler and objcopy.  They verify that, when a debug source
   callback is installed, external debug files are read only from
   descriptors the callback explicitly approved, that the requested
   identities are verified against those descriptors, that denied or
   mismatched requests fall back without ever resuming automatic file
   lookup, and that the structured results carry only the request
   kind, the request number and the source number.

   The library is linked statically into this test program, so the
   open(2)/close(2) definitions below interpose on the library's own
   file activity and prove which paths, if any, the library opened.  */

#define _GNU_SOURCE

#include "task_support/check.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include "backtrace.h"

/* ------------------------------------------------------------------ */
/* Local open/close records.                                           */
/* ------------------------------------------------------------------ */

#define MAX_OPEN_LOG 4096
#define OPEN_LOG_PATH 512

static char open_log[MAX_OPEN_LOG][OPEN_LOG_PATH];
static int open_log_count;

#define MAX_CLOSE_LOG 4096

static int close_log[MAX_CLOSE_LOG];
static int close_log_count;

static void
record_open (const char *path)
{
  if (open_log_count < MAX_OPEN_LOG)
    {
      snprintf (open_log[open_log_count], OPEN_LOG_PATH, "%s",
		path != NULL ? path : "(null)");
      ++open_log_count;
    }
}

/* Open a file without going through the recording interposition.  */

static int
real_open (const char *path, int flags, int mode)
{
  return (int) syscall (SYS_openat, AT_FDCWD, path, flags, mode);
}

int
open (const char *path, int flags, ...)
{
  int mode;

  mode = 0;
  if ((flags & O_CREAT) != 0)
    {
      va_list ap;

      va_start (ap, flags);
      mode = va_arg (ap, int);
      va_end (ap);
    }
  record_open (path);
  return real_open (path, flags, mode);
}

int
close (int fd)
{
  if (close_log_count < MAX_CLOSE_LOG)
    close_log[close_log_count++] = fd;
  return (int) syscall (SYS_close, fd);
}

static int
open_log_has (const char *substr)
{
  int i;

  for (i = 0; i < open_log_count; ++i)
    if (strstr (open_log[i], substr) != NULL)
      return 1;
  return 0;
}

static int
close_log_has (int fd)
{
  int i;

  for (i = 0; i < close_log_count; ++i)
    if (close_log[i] == fd)
      return 1;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Debug source callback, driven by per-case approval rules.           */
/* ------------------------------------------------------------------ */

#define MAX_EVT_LOG 512

struct request_event
{
  int kind;
  unsigned int request_number;
  unsigned int build_id_size;
  unsigned char build_id[64];
  uint32_t crc32;
};

static struct request_event request_log[MAX_EVT_LOG];
static int request_log_count;

struct result_event
{
  int kind;
  unsigned int request_number;
  unsigned int source_number;
  int result;
};

static struct result_event result_log[MAX_EVT_LOG];
static int result_log_count;

struct approve_rule
{
  /* Request kind to match, or 0 for any kind.  */
  int kind;
  /* Build ID to match, or NULL for any build ID.  */
  const unsigned char *build_id;
  unsigned int build_id_size;
  /* File to hand over, or NULL to approve nothing.  */
  const char *path;
  /* Source number reported when approving.  */
  unsigned int source_number;
};

static const struct approve_rule *rules;
static size_t rule_count;

#define MAX_HANDED 64

static int handed_fds[MAX_HANDED];
static int handed_fd_count;

static void
set_rules (const struct approve_rule *r, size_t n)
{
  rules = r;
  rule_count = n;
}

static int
audit_source_callback (void *data,
		       const struct backtrace_debug_source_request *request,
		       unsigned int *source_number)
{
  size_t i;

  (void) data;

  if (request_log_count < MAX_EVT_LOG)
    {
      struct request_event *e = &request_log[request_log_count++];

      e->kind = request->kind;
      e->request_number = request->request_number;
      e->build_id_size = request->build_id_size;
      if (e->build_id_size > sizeof e->build_id)
	e->build_id_size = sizeof e->build_id;
      if (e->build_id_size > 0 && request->build_id != NULL)
	memcpy (e->build_id, request->build_id, e->build_id_size);
      e->crc32 = request->crc32;
    }

  for (i = 0; i < rule_count; ++i)
    {
      const struct approve_rule *r = &rules[i];
      int fd;

      if (r->kind != 0 && r->kind != request->kind)
	continue;
      if (r->build_id != NULL
	  && (request->build_id == NULL
	      || request->build_id_size != r->build_id_size
	      || memcmp (request->build_id, r->build_id,
			 r->build_id_size) != 0))
	continue;

      if (r->path == NULL)
	return -1;

      fd = real_open (r->path, O_RDONLY, 0);
      if (fd < 0)
	return -1;
      if (handed_fd_count < MAX_HANDED)
	handed_fds[handed_fd_count++] = fd;
      *source_number = r->source_number;
      return fd;
    }

  return -1;
}

static void
audit_result_callback (void *data, int kind, unsigned int request_number,
		       unsigned int source_number, int result)
{
  (void) data;

  if (result_log_count < MAX_EVT_LOG)
    {
      struct result_event *e = &result_log[result_log_count++];

      e->kind = kind;
      e->request_number = request_number;
      e->source_number = source_number;
      e->result = result;
    }
}

static void
reset_audit_logs (void)
{
  open_log_count = 0;
  close_log_count = 0;
  request_log_count = 0;
  result_log_count = 0;
  handed_fd_count = 0;
}

/* Check request/result log entries without failing directly, so the
   case can report the failing expectation through TASK_CHECK.  */

static int
request_is (int idx, int kind, unsigned int request_number)
{
  if (idx < 0 || idx >= request_log_count)
    return 0;
  return request_log[idx].kind == kind
    && request_log[idx].request_number == request_number;
}

static int
result_is (int idx, int kind, unsigned int request_number,
	   unsigned int source_number, int result)
{
  if (idx < 0 || idx >= result_log_count)
    return 0;
  return result_log[idx].kind == kind
    && result_log[idx].request_number == request_number
    && result_log[idx].source_number == source_number
    && result_log[idx].result == result;
}

static int
count_requests_for_build_id (const unsigned char *build_id,
			     unsigned int build_id_size)
{
  int i;
  int count;

  count = 0;
  for (i = 0; i < request_log_count; ++i)
    if (request_log[i].build_id_size == build_id_size
	&& memcmp (request_log[i].build_id, build_id, build_id_size) == 0)
      ++count;
  return count;
}

/* ------------------------------------------------------------------ */
/* Query callbacks.                                                    */
/* ------------------------------------------------------------------ */

struct query_out
{
  int full_calls;
  char filename[256];
  int lineno;
  char function[256];
  int no_debug;
  int other_errors;
  int sym_calls;
  char symname[256];
};

static int
query_full_callback (void *data, uintptr_t pc, const char *filename,
		     int lineno, const char *function)
{
  struct query_out *out = (struct query_out *) data;

  (void) pc;
  if (out->full_calls == 0)
    {
      snprintf (out->filename, sizeof out->filename, "%s",
		filename != NULL ? filename : "");
      out->lineno = lineno;
      snprintf (out->function, sizeof out->function, "%s",
		function != NULL ? function : "");
    }
  ++out->full_calls;
  return 0;
}

static void
query_error_callback (void *data, const char *msg, int errnum)
{
  struct query_out *out = (struct query_out *) data;

  (void) msg;
  if (errnum == -1)
    out->no_debug = 1;
  else
    ++out->other_errors;
}

static void
query_syminfo_callback (void *data, uintptr_t pc, const char *symname,
			uintptr_t symval, uintptr_t symsize)
{
  struct query_out *out = (struct query_out *) data;

  (void) pc;
  (void) symval;
  (void) symsize;
  ++out->sym_calls;
  snprintf (out->symname, sizeof out->symname, "%s",
	    symname != NULL ? symname : "");
}

/* ------------------------------------------------------------------ */
/* Artifact construction.                                              */
/* ------------------------------------------------------------------ */

static int
run_cmd (const char *fmt, ...)
{
  char cmd[4096];
  va_list ap;
  int ret;

  va_start (ap, fmt);
  vsnprintf (cmd, sizeof cmd, fmt, ap);
  va_end (ap);
  ret = system (cmd);
  return ret == 0;
}

static int
make_workdir (char *dir, size_t size)
{
  const char *tmp;

  tmp = getenv ("TMPDIR");
  if (tmp == NULL || tmp[0] == '\0')
    tmp = "/tmp";
  snprintf (dir, size, "%s/auditdbg.XXXXXX", tmp);
  return mkdtemp (dir) != NULL;
}

/* The generated program carries its line information in a #line
   marker, so the tests know exactly which file name and line number a
   genuine read of the debug info must produce.  The approved build
   uses line 100 in marker_approved.c; decoy builds use line 200 in
   marker_decoy.c.  */

static int
write_source (const char *path, int marker_line, const char *marker_file)
{
  FILE *f;
  int ok;

  f = fopen (path, "w");
  if (f == NULL)
    return 0;
  ok = fprintf (f, "static int anchor;\n") > 0;
  ok = ok && fprintf (f, "#line %d \"%s\"\n", marker_line, marker_file) > 0;
  ok = ok && fprintf (f, "int target_func(int x){return x+7;}\n") > 0;
  ok = ok && fprintf (f, "int main(void){anchor=target_func(41);return anchor;}\n") > 0;
  return fclose (f) == 0 && ok;
}

static int
compile_exe (const char *exe, const char *src, const char *build_id)
{
  return run_cmd ("cc -g -O0 -fno-pie -no-pie -Wl,-Ttext-segment=0x10000000 "
		  "-Wl,--build-id=%s -o '%s' '%s' >/dev/null",
		  build_id, exe, src);
}

/* Build NAME in DIR from generated source, with the given linker
   build ID ("none" for no build ID note) and line marker, then strip
   its debug sections.  If DEBUG_OUT is not NULL, also produce a
   debug copy with objcopy --only-keep-debug before stripping.  */

static int
build_stripped_exe (const char *dir, const char *name, const char *build_id,
		    int marker_line, const char *marker_file,
		    char *exe_out, char *debug_out)
{
  char src[700];
  char exe[700];
  char dbg[700];

  snprintf (src, sizeof src, "%s/%s.c", dir, name);
  snprintf (exe, sizeof exe, "%s/%s", dir, name);
  snprintf (dbg, sizeof dbg, "%s/%s.debug", dir, name);

  if (!write_source (src, marker_line, marker_file))
    return 0;
  if (!compile_exe (exe, src, build_id))
    return 0;
  if (debug_out != NULL
      && !run_cmd ("objcopy --only-keep-debug '%s' '%s' >/dev/null", exe, dbg))
    return 0;
  if (!run_cmd ("objcopy --strip-debug '%s' >/dev/null", exe))
    return 0;

  strcpy (exe_out, exe);
  if (debug_out != NULL)
    strcpy (debug_out, dbg);
  return 1;
}

/* Add a .gnu_debuglink section naming LINK_NAME to EXE_NAME.  Runs in
   DIR so the stored name is the plain LINK_NAME and the CRC is
   computed over DIR/LINK_NAME as it exists right now.  */

static int
add_debuglink (const char *dir, const char *exe_name, const char *link_name)
{
  return run_cmd ("cd '%s' && objcopy --add-gnu-debuglink=%s '%s' >/dev/null",
		  dir, link_name, exe_name);
}

/* Add a .gnu_debugaltlink section to TARGET naming NAME and carrying
   BUILD_ID.  */

static int
add_altlink_section (const char *target, const char *dir, const char *name,
		     const unsigned char *build_id, unsigned int build_id_size)
{
  char content[700];
  FILE *f;
  size_t name_len;
  int ok;

  snprintf (content, sizeof content, "%s/altlink.bin", dir);
  f = fopen (content, "wb");
  if (f == NULL)
    return 0;
  name_len = strlen (name) + 1;
  ok = fwrite (name, 1, name_len, f) == name_len;
  ok = ok && fwrite (build_id, 1, build_id_size, f) == build_id_size;
  if (fclose (f) != 0 || !ok)
    return 0;
  return run_cmd ("objcopy --add-section .gnu_debugaltlink='%s' '%s' >/dev/null",
		  content, target);
}

static int
find_symbol (const char *exe, const char *name, uintptr_t *addr)
{
  char cmd[1024];
  char line[512];
  FILE *p;
  int found;

  snprintf (cmd, sizeof cmd, "nm '%s' 2>/dev/null", exe);
  p = popen (cmd, "r");
  if (p == NULL)
    return 0;
  found = 0;
  while (fgets (line, sizeof line, p) != NULL)
    {
      unsigned long long a;
      char type;
      char sym[256];

      if (sscanf (line, "%llx %c %255s", &a, &type, sym) == 3
	  && strcmp (sym, name) == 0)
	{
	  *addr = (uintptr_t) a;
	  found = 1;
	  break;
	}
    }
  pclose (p);
  return found;
}

/* ------------------------------------------------------------------ */
/* State construction.                                                 */
/* ------------------------------------------------------------------ */

static void
silent_error_callback (void *data, const char *msg, int errnum)
{
  (void) data;
  (void) msg;
  (void) errnum;
}

static struct backtrace_state *
new_state (const char *exe, int with_source_callback)
{
  struct backtrace_state *state;
  char *keep;

  keep = strdup (exe);
  if (keep == NULL)
    return NULL;
  state = backtrace_create_state (keep, 0, silent_error_callback, NULL);
  if (state != NULL && with_source_callback)
    backtrace_set_debug_source_callback (state, audit_source_callback,
					 audit_result_callback, NULL);
  return state;
}

/* ------------------------------------------------------------------ */
/* Shared identities.                                                  */
/* ------------------------------------------------------------------ */

#define BID_EXE_HEX  "0x1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e"
#define BID_OTH_HEX  "0x2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d"
#define BID_SUP_HEX  "0x3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c"
#define BID_NEST_HEX "0x4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b"

static const unsigned char bid_exe[20] =
  { 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
    0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e };
static const unsigned char bid_sup[20] =
  { 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c,
    0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c, 0x3c };
static const unsigned char bid_nest[20] =
  { 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b,
    0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b };

#define APPROVED_LINE 100
#define APPROVED_FILE "marker_approved.c"
#define DECOY_LINE 200
#define DECOY_FILE "marker_decoy.c"

/* ------------------------------------------------------------------ */
/* approvals                                                           */
/* ------------------------------------------------------------------ */

/* A build ID request approved with the matching debug file yields the
   line information from the approved descriptor.  */

static int
case_buildid_approved (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = dbg;
  case_rules[0].source_number = 11;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The line information really came from the approved descriptor:
     the stripped executable has no debug info of its own.  */
  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (strstr (out.filename, APPROVED_FILE) != NULL);
  TASK_CHECK (strcmp (out.function, "target_func") == 0);

  /* Exactly one request, approved with the callback's source number.  */
  TASK_CHECK (request_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1));
  TASK_CHECK (request_log_count >= 1
	      && request_log[0].build_id_size == sizeof bid_exe
	      && memcmp (request_log[0].build_id, bid_exe,
			 sizeof bid_exe) == 0);
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 11,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));
  TASK_CHECK (count_requests_for_build_id (bid_exe, sizeof bid_exe) == 1);

  /* The descriptor handed to the library was closed by the library.  */
  TASK_CHECK (handed_fd_count == 1);
  TASK_CHECK (close_log_has (handed_fds[0]));

  /* No automatic file lookup happened.  */
  TASK_CHECK (!open_log_has (".build-id"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  TASK_CHECK (!open_log_has (".debug"));
  return 0;
}

/* A debuglink request approved with a descriptor for a file kept
   outside every default search directory yields that file's line
   information, even though a same-named decoy sits in a default
   location.  */

static int
case_debuglink_approved (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  char decoydir[700];
  char decoyexe[700];
  char decoydbg[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", "none",
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  /* The debuglink CRC must match the real debug file.  */
  TASK_CHECK (add_debuglink (dir, "prog", "prog.debug"));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);

  /* A decoy with different line information occupies the default
     search location next to the executable.  */
  snprintf (decoydir, sizeof decoydir, "%s/decoy", dir);
  TASK_CHECK (run_cmd ("mkdir '%s'", decoydir));
  TASK_CHECK (build_stripped_exe (decoydir, "decoy", "none",
				  DECOY_LINE, DECOY_FILE, decoyexe, decoydbg));
  TASK_CHECK (run_cmd ("cp '%s' '%s/prog.debug'", decoydbg, dir));

  /* Approve the real file from its non-default location.  */
  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_DEBUGLINK;
  case_rules[0].build_id = NULL;
  case_rules[0].build_id_size = 0;
  case_rules[0].path = real_path;
  case_rules[0].source_number = 22;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* Line 100 from the approved file, not line 200 from the decoy:
     this distinguishes a genuine read of the approved descriptor
     from a lucky guess of the file name.  */
  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (strstr (out.filename, APPROVED_FILE) != NULL);

  TASK_CHECK (request_is (0, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 1));
  TASK_CHECK (request_log_count >= 1 && request_log[0].crc32 != 0);
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 1, 22,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));

  TASK_CHECK (handed_fd_count == 1);
  TASK_CHECK (close_log_has (handed_fds[0]));

  /* Neither the decoy nor any other default location was probed.  */
  TASK_CHECK (!open_log_has (".debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* A supplementary debug file request is approved through the
   callback, and the approved file's own build ID reference back into
   the chain is refused as a duplicate instead of being approved
   again.  */

static int
case_supplementary_approved (void)
{
  char dir[512];
  char supdir[700];
  char supexe[700];
  char supdbg[700];
  char exe[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;

  TASK_CHECK (make_workdir (dir, sizeof dir));

  /* The supplementary file carries its own build ID note.  */
  snprintf (supdir, sizeof supdir, "%s/sup", dir);
  TASK_CHECK (run_cmd ("mkdir '%s'", supdir));
  TASK_CHECK (build_stripped_exe (supdir, "supp", BID_SUP_HEX,
				  APPROVED_LINE, APPROVED_FILE,
				  supexe, supdbg));

  /* The main image has no build ID and no debuglink, only a
     .gnu_debugaltlink section pointing at the supplementary file.  */
  TASK_CHECK (build_stripped_exe (dir, "prog", "none",
				  APPROVED_LINE, APPROVED_FILE, exe, NULL));
  TASK_CHECK (add_altlink_section (exe, dir, "supp.debug",
				   bid_sup, sizeof bid_sup));
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY;
  case_rules[0].build_id = bid_sup;
  case_rules[0].build_id_size = sizeof bid_sup;
  case_rules[0].path = supdbg;
  case_rules[0].source_number = 33;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The supplementary request was approved...  */
  TASK_CHECK (request_is (0, BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY, 1));
  TASK_CHECK (request_log_count >= 1
	      && request_log[0].build_id_size == sizeof bid_sup
	      && memcmp (request_log[0].build_id, bid_sup,
			 sizeof bid_sup) == 0);
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY, 1, 33,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));

  /* ...and the approved file's own build ID, reappearing in the same
     chain, was refused as a duplicate without asking the callback
     again.  */
  TASK_CHECK (result_is (1, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 2, 0,
			 BACKTRACE_DEBUG_SOURCE_DUPLICATE));
  TASK_CHECK (count_requests_for_build_id (bid_sup, sizeof bid_sup) == 1);

  TASK_CHECK (handed_fd_count == 1);
  TASK_CHECK (close_log_has (handed_fds[0]));

  TASK_CHECK (!open_log_has ("supp.debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* ------------------------------------------------------------------ */
/* fallbacks                                                           */
/* ------------------------------------------------------------------ */

/* After a build ID request is denied, an explicit debuglink request
   for the same image is still issued and may be approved.  */

static int
case_buildid_denied_then_debuglink (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  uintptr_t addr;
  struct approve_rule case_rules[2];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  TASK_CHECK (add_debuglink (dir, "prog", "prog.debug"));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = NULL;
  case_rules[0].source_number = 0;
  case_rules[1].kind = BACKTRACE_DEBUG_SOURCE_DEBUGLINK;
  case_rules[1].build_id = NULL;
  case_rules[1].build_id_size = 0;
  case_rules[1].path = real_path;
  case_rules[1].source_number = 44;
  set_rules (case_rules, 2);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The lookup hierarchy is visible in order: build ID first,
     debuglink second.  */
  TASK_CHECK (request_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1));
  TASK_CHECK (request_is (1, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 2));
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 0,
			 BACKTRACE_DEBUG_SOURCE_DENIED));
  TASK_CHECK (result_is (1, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 2, 44,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));

  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);

  TASK_CHECK (!open_log_has (".debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* A descriptor whose build ID does not match the requested identity
   is rejected, and processing falls back to the debuglink request.  */

static int
case_wrong_identity_then_fallback (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  char othdir[700];
  char othexe[700];
  char othdbg[700];
  uintptr_t addr;
  struct approve_rule case_rules[2];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  TASK_CHECK (add_debuglink (dir, "prog", "prog.debug"));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);

  /* A well-formed debug file with a different build ID.  */
  snprintf (othdir, sizeof othdir, "%s/other", dir);
  TASK_CHECK (run_cmd ("mkdir '%s'", othdir));
  TASK_CHECK (build_stripped_exe (othdir, "other", BID_OTH_HEX,
				  DECOY_LINE, DECOY_FILE, othexe, othdbg));
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = othdbg;
  case_rules[0].source_number = 55;
  case_rules[1].kind = BACKTRACE_DEBUG_SOURCE_DEBUGLINK;
  case_rules[1].build_id = NULL;
  case_rules[1].build_id_size = 0;
  case_rules[1].path = real_path;
  case_rules[1].source_number = 66;
  set_rules (case_rules, 2);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The wrong file was rejected as a mismatch, then the debuglink
     fallback supplied the real line information.  */
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 55,
			 BACKTRACE_DEBUG_SOURCE_MISMATCH));
  TASK_CHECK (result_is (1, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 2, 66,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));
  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (strstr (out.filename, APPROVED_FILE) != NULL);

  /* The mismatched descriptor was closed by the library.  */
  TASK_CHECK (handed_fd_count == 2);
  TASK_CHECK (close_log_has (handed_fds[0]));
  TASK_CHECK (close_log_has (handed_fds[1]));

  TASK_CHECK (!open_log_has (".debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* A descriptor that is not a usable ELF object at all is rejected,
   and the image's own symbol table remains available.  */

static int
case_invalid_descriptor_keeps_own_symbols (void)
{
  char dir[512];
  char exe[700];
  char notelf[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, NULL));
  snprintf (notelf, sizeof notelf, "%s/notelf.txt", dir);
  TASK_CHECK (run_cmd ("printf 'this is not an ELF object\\n' > '%s'",
		       notelf));
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = notelf;
  case_rules[0].source_number = 77;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The invalid descriptor was recorded as missing external
     evidence, and no line information came out of it: the query
     falls back to the symbol table and reports no line number.  */
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 77,
			 BACKTRACE_DEBUG_SOURCE_MISMATCH));
  TASK_CHECK (out.lineno == 0);

  /* The library closed the descriptor it was handed.  */
  TASK_CHECK (handed_fd_count == 1);
  TASK_CHECK (close_log_has (handed_fds[0]));

  /* The image's own symbol table still works on its own.  */
  memset (&out, 0, sizeof out);
  TASK_CHECK (backtrace_syminfo (state, addr, query_syminfo_callback,
				 query_error_callback, &out) == 1);
  TASK_CHECK (out.sym_calls == 1);
  TASK_CHECK (strcmp (out.symname, "target_func") == 0);

  TASK_CHECK (!open_log_has (".build-id"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* When the external request is denied, line information the main
   image already had remains usable on its own.  */

static int
case_own_line_info_survives_denial (void)
{
  char dir[512];
  char src[700];
  char exe[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;

  TASK_CHECK (make_workdir (dir, sizeof dir));
  snprintf (src, sizeof src, "%s/prog.c", dir);
  snprintf (exe, sizeof exe, "%s/prog", dir);
  TASK_CHECK (write_source (src, APPROVED_LINE, APPROVED_FILE));
  TASK_CHECK (compile_exe (exe, src, BID_EXE_HEX));
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = NULL;
  case_rules[0].source_number = 0;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 0,
			 BACKTRACE_DEBUG_SOURCE_DENIED));
  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (strstr (out.filename, APPROVED_FILE) != NULL);

  TASK_CHECK (!open_log_has (".build-id"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* A correct debug file sitting in a default search directory is not
   used while the callback approves nothing; a state without the
   callback still finds it automatically.  */

static int
case_unapproved_default_copy (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", "none",
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  TASK_CHECK (add_debuglink (dir, "prog", "prog.debug"));
  /* The correct file stays at the default location DIR/prog.debug.  */
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_DEBUGLINK;
  case_rules[0].build_id = NULL;
  case_rules[0].build_id_size = 0;
  case_rules[0].path = NULL;
  case_rules[0].source_number = 0;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The accessible but unapproved default copy was not used: no
     line information is available, only the symbol table fallback.  */
  TASK_CHECK (out.lineno == 0);
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 1, 0,
			 BACKTRACE_DEBUG_SOURCE_DENIED));
  TASK_CHECK (!open_log_has ("prog.debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));

  /* Control: without the callback, the same file is found
     automatically, proving it was both present and correct.  */
  state = new_state (exe, 0);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (open_log_has ("prog.debug"));
  return 0;
}

/* ------------------------------------------------------------------ */
/* provenance                                                          */
/* ------------------------------------------------------------------ */

/* The structured results of a chain that walks build ID, debuglink
   and a nested supplementary reference carry exactly the request
   kinds, request numbers and source numbers, in order.  */

static int
case_structured_results_sequence (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  uintptr_t addr;
  struct approve_rule case_rules[3];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  /* The approved debug file carries its own supplementary reference.  */
  TASK_CHECK (add_altlink_section (dbg, dir, "nested.sup",
				   bid_nest, sizeof bid_nest));
  TASK_CHECK (add_debuglink (dir, "prog", "prog.debug"));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = NULL;
  case_rules[0].source_number = 0;
  case_rules[1].kind = BACKTRACE_DEBUG_SOURCE_DEBUGLINK;
  case_rules[1].build_id = NULL;
  case_rules[1].build_id_size = 0;
  case_rules[1].path = real_path;
  case_rules[1].source_number = 88;
  case_rules[2].kind = BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY;
  case_rules[2].build_id = bid_nest;
  case_rules[2].build_id_size = sizeof bid_nest;
  case_rules[2].path = NULL;
  case_rules[2].source_number = 0;
  set_rules (case_rules, 3);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The approved debug file's own supplementary reference went
     through the same permission, as request number 3 in the chain.  */
  TASK_CHECK (request_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1));
  TASK_CHECK (request_is (1, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 2));
  TASK_CHECK (request_is (2, BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY, 3));
  TASK_CHECK (request_log_count >= 3
	      && request_log[2].build_id_size == sizeof bid_nest
	      && memcmp (request_log[2].build_id, bid_nest,
			 sizeof bid_nest) == 0);

  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 0,
			 BACKTRACE_DEBUG_SOURCE_DENIED));
  TASK_CHECK (result_is (1, BACKTRACE_DEBUG_SOURCE_DEBUGLINK, 2, 88,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));
  TASK_CHECK (result_is (2, BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY, 3, 0,
			 BACKTRACE_DEBUG_SOURCE_DENIED));

  /* The approved file's own line information was still used.  */
  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);

  /* The denied supplementary file was never looked up by name.  */
  TASK_CHECK (!open_log_has ("nested.sup"));
  TASK_CHECK (!open_log_has (".debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* An identity that already appeared in the current external
   reference chain is refused as a duplicate: one earlier approval is
   not a pass for the whole reference graph.  */

static int
case_duplicate_chain_blocked (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  /* The debug file's supplementary reference names the build ID that
     the chain already approved, i.e. the debug file's own.  */
  TASK_CHECK (add_altlink_section (dbg, dir, "self.sup",
				   bid_exe, sizeof bid_exe));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = real_path;
  case_rules[0].source_number = 99;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  /* The build ID request was approved; the reappearing identity was
     refused as a duplicate without a second callback request.  */
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 99,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));
  TASK_CHECK (result_is (1, BACKTRACE_DEBUG_SOURCE_SUPPLEMENTARY, 2, 0,
			 BACKTRACE_DEBUG_SOURCE_DUPLICATE));
  TASK_CHECK (count_requests_for_build_id (bid_exe, sizeof bid_exe) == 1);

  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);

  TASK_CHECK (!open_log_has ("self.sup"));
  TASK_CHECK (!open_log_has (".debug"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  return 0;
}

/* An approved file is used through the descriptor the callback handed
   over; the library never reopens it by path.  */

static int
case_approved_source_not_reopened (void)
{
  char dir[512];
  char exe[700];
  char dbg[700];
  char vault[700];
  uintptr_t addr;
  struct approve_rule case_rules[1];
  struct backtrace_state *state;
  struct query_out out;
  static char real_path[800];

  TASK_CHECK (make_workdir (dir, sizeof dir));
  TASK_CHECK (build_stripped_exe (dir, "prog", BID_EXE_HEX,
				  APPROVED_LINE, APPROVED_FILE, exe, dbg));
  snprintf (vault, sizeof vault, "%s/vault", dir);
  TASK_CHECK (run_cmd ("mkdir '%s' && mv '%s' '%s/real.debug'",
		       vault, dbg, vault));
  snprintf (real_path, sizeof real_path, "%s/real.debug", vault);
  TASK_CHECK (find_symbol (exe, "target_func", &addr));

  case_rules[0].kind = BACKTRACE_DEBUG_SOURCE_BUILD_ID;
  case_rules[0].build_id = bid_exe;
  case_rules[0].build_id_size = sizeof bid_exe;
  case_rules[0].path = real_path;
  case_rules[0].source_number = 111;
  set_rules (case_rules, 1);

  state = new_state (exe, 1);
  TASK_CHECK (state != NULL);

  reset_audit_logs ();
  memset (&out, 0, sizeof out);
  backtrace_pcinfo (state, addr, query_full_callback, query_error_callback,
		    &out);

  TASK_CHECK (out.full_calls > 0);
  TASK_CHECK (out.lineno == APPROVED_LINE);
  TASK_CHECK (result_is (0, BACKTRACE_DEBUG_SOURCE_BUILD_ID, 1, 111,
			 BACKTRACE_DEBUG_SOURCE_APPROVED));

  /* The approved file's path never appears in the local open record:
     verification and reading used only the handed-over descriptor.  */
  TASK_CHECK (!open_log_has ("real.debug"));
  TASK_CHECK (!open_log_has (".build-id"));
  TASK_CHECK (!open_log_has ("/usr/lib/debug"));
  TASK_CHECK (handed_fd_count == 1);
  TASK_CHECK (close_log_has (handed_fds[0]));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Registration.                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] =
  {
    { "approvals", "buildid_approved", case_buildid_approved },
    { "approvals", "debuglink_approved", case_debuglink_approved },
    { "approvals", "supplementary_approved", case_supplementary_approved },
    { "fallbacks", "buildid_denied_then_debuglink",
      case_buildid_denied_then_debuglink },
    { "fallbacks", "wrong_identity_then_fallback",
      case_wrong_identity_then_fallback },
    { "fallbacks", "invalid_descriptor_keeps_own_symbols",
      case_invalid_descriptor_keeps_own_symbols },
    { "fallbacks", "own_line_info_survives_denial",
      case_own_line_info_survives_denial },
    { "fallbacks", "unapproved_default_copy", case_unapproved_default_copy },
    { "provenance", "structured_results_sequence",
      case_structured_results_sequence },
    { "provenance", "duplicate_chain_blocked", case_duplicate_chain_blocked },
    { "provenance", "approved_source_not_reopened",
      case_approved_source_not_reopened }
  };

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
