/*
 * allocation_budget_contract.c
 *
 * Regression contract for the explicit parser-family allocation byte
 * budget added on top of Expat's allocation amplification tracker.
 *
 * The contract is driven by task_support/driver.c (which provides main
 * and task_check) and is built by `bash task_support/run.sh target`.
 * It uses only C99 and the repository's task_support/check.h helper plus
 * the public Expat API and a deterministic XML_Memory_Handling_Suite
 * surrogate.  Two hand-written valid XML documents are used:
 *
 *   DOC_MAIN : a root document that declares and references an external
 *              general entity (the second document, DOC_EXT), so that
 *              XML_ExternalEntityParserCreate builds a root+sub family.
 *   DOC_EXT  : the well-formed external entity content parsed by the sub.
 *
 * Coverage is registered in the three required groups:
 *   budget    - explicit cap diagnostics, API usage/root-only rules, and
 *               the distinction between a ledger rejection and a real
 *               allocator surrogate failure;
 *   accounting- the shared family ledger identity, main/sub carry-over,
 *               per-kind contributions and realloc/resize delta rules;
 *   lifecycle - XML_ParserReset sampling period, retained buffers still
 *               counted, and re-running the identical import afterwards.
 */

#include "task_support/check.h"

#include "expat.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* The two self-made valid XML documents                               */
/* ------------------------------------------------------------------ */

static const char DOC_MAIN[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE root [<!ENTITY ext SYSTEM \"entity1.xml\">]>\n"
    "<root><main>hello-main</main><out>&ext;</out>"
    "<tail>done</tail></root>\n";

static const char DOC_EXT[] =
    "<ext><child>hello-sub</child>"
    "<data>external-payload</data></ext>";

/* Expected element-start/end counts for the two documents. */
#define DOC_MAIN_START_COUNT 4 /* root, main, out, tail */
#define DOC_EXT_START_COUNT  3 /* ext, child, data      */

/* INIT_BUFFER_SIZE in xmlparse.c: the first input buffer block is 1024
 * bytes and the growth sequence doubles 1024 -> 2048. */
#define CONTRACT_INIT_BUFFER_SIZE 1024
#define CONTRACT_GROWN_BUFFER_SIZE 2048

/* ------------------------------------------------------------------ */
/* Deterministic allocation surrogate with a live-byte registry and a  */
/* one-shot failure injection.  The registry keys are the raw pointers  */
/* handed to the suite (the Expat wrapper header is part of the size    */
/* passed to malloc_fcn, so the ledger basis matches the registry).     */
/* ------------------------------------------------------------------ */

#define CONTRACT_REG_CAP 4096

struct contract_reg_entry {
  void *ptr;
  size_t size;
};

struct contract_alloc_env {
  XML_Memory_Handling_Suite suite;
  struct contract_reg_entry reg[CONTRACT_REG_CAP];
  int regCount;
  long mallocCalls;
  long reallocCalls;
  long freeCalls;
  long failures;
  int oneShotArmed;  /* a single malloc must fail once */
  int oneShotUsed;
  int armBeforeSubBuffer; /* test trigger: arm the one-shot in the handler */
  int tightenCapAtEntity; /* test trigger: pin the root cap to current at
                             the entity boundary so sub creation is rejected */
};

static struct contract_alloc_env g_alloc;

static void
contract_reg_add(void *ptr, size_t size) {
  int i;
  if (ptr == NULL)
    return;
  for (i = 0; i < g_alloc.regCount; ++i) {
    if (g_alloc.reg[i].ptr == ptr) {
      g_alloc.reg[i].size = size;
      return;
    }
  }
  if (g_alloc.regCount < CONTRACT_REG_CAP) {
    g_alloc.reg[g_alloc.regCount].ptr = ptr;
    g_alloc.reg[g_alloc.regCount].size = size;
    ++g_alloc.regCount;
  }
}

static size_t
contract_reg_remove(void *ptr) {
  int i;
  for (i = 0; i < g_alloc.regCount; ++i) {
    if (g_alloc.reg[i].ptr == ptr) {
      const size_t size = g_alloc.reg[i].size;
      g_alloc.reg[i] = g_alloc.reg[g_alloc.regCount - 1];
      --g_alloc.regCount;
      return size;
    }
  }
  return 0;
}

static size_t
contract_live_bytes(void) {
  size_t total = 0;
  int i;
  for (i = 0; i < g_alloc.regCount; ++i)
    total += g_alloc.reg[i].size;
  return total;
}

static void *
contract_malloc(size_t size) {
  ++g_alloc.mallocCalls;
  if (g_alloc.oneShotArmed && !g_alloc.oneShotUsed) {
    g_alloc.oneShotUsed = 1;
    ++g_alloc.failures;
    return NULL; /* the existing allocation surrogate returns failure once */
  }
  void *ptr = malloc(size);
  if (ptr != NULL)
    contract_reg_add(ptr, size);
  return ptr;
}

static void *
contract_realloc(void *ptr, size_t size) {
  size_t oldSize;
  void *newPtr;
  ++g_alloc.reallocCalls;
  if (ptr == NULL)
    return contract_malloc(size);
  oldSize = contract_reg_remove(ptr);
  newPtr = realloc(ptr, size);
  if (newPtr != NULL)
    contract_reg_add(newPtr, size);
  else
    contract_reg_add(ptr, oldSize); /* old block remains valid */
  return newPtr;
}

static void
contract_free(void *ptr) {
  ++g_alloc.freeCalls;
  if (ptr != NULL) {
    contract_reg_remove(ptr);
    free(ptr);
  }
}

static void
contract_alloc_reset(void) {
  memset(&g_alloc, 0, sizeof(g_alloc));
  g_alloc.suite.malloc_fcn = contract_malloc;
  g_alloc.suite.realloc_fcn = contract_realloc;
  g_alloc.suite.free_fcn = contract_free;
}

static void
contract_arm_one_failure(void) {
  g_alloc.oneShotArmed = 1;
  g_alloc.oneShotUsed = 0;
}

/* ------------------------------------------------------------------ */
/* Family observations shared with the parser callbacks               */
/* ------------------------------------------------------------------ */

struct family_stats {
  int inSub;
  int rootStarts;
  int rootEnds;
  int subStarts;
  int subEnds;
  int subCreated;
  int subStatus;
  int subErrorCode;
  int subBufferFailed;
  int rootStatus;
  int rootErrorCode;
  long snapshotEntryCurrent;
  long beforeSubBufferCurrent;
  long afterSubBufferFailCurrent;
  long afterSubParseCurrent;
  long afterSubFreeCurrent;
  long rejectKindAtSubCreate;
  long rejectCountAtSubCreate;
  long afterSubCreateFailedCurrent;
};

static struct family_stats g_stats;

static int
contract_kinds_sum_to_current(const XML_AllocationBudgetInfo *info) {
  uint64_t sum = 0;
  int k;
  for (k = 0; k < XML_ALLOCATION_BUDGET_KIND_COUNT; ++k)
    sum += info->kindCurrentBytes[k];
  return sum == info->currentBytes;
}

static void XMLCALL
contract_start_element(void *userData, const XML_Char *name,
                       const XML_Char **atts) {
  struct family_stats *st = (struct family_stats *)userData;
  (void)name;
  (void)atts;
  if (st->inSub)
    ++st->subStarts;
  else
    ++st->rootStarts;
}

static void XMLCALL
contract_end_element(void *userData, const XML_Char *name) {
  struct family_stats *st = (struct family_stats *)userData;
  (void)name;
  if (st->inSub)
    ++st->subEnds;
  else
    ++st->rootEnds;
}

/* External entity ref handler: build the sub-parser on the same root
 * family ledger, drive DOC_EXT through the public buffer API, record the
 * ledger carry-over around sub parse/free, and always release the sub
 * per the original API lifecycle. */
static int XMLCALL
contract_external_entity_handler(XML_Parser parser,
                                 const XML_Char *context,
                                 const XML_Char *base,
                                 const XML_Char *systemId,
                                 const XML_Char *publicId) {
  XML_AllocationBudgetInfo info;
  XML_Parser sub;
  int extLen;
  void *buffer;

  (void)base;
  (void)systemId;
  (void)publicId;

  XML_GetAllocationBudgetInfo(parser, &info);
  g_stats.snapshotEntryCurrent = (long)info.currentBytes;

  if (g_alloc.tightenCapAtEntity) {
    /* Pin the root cap to the exact held total at the family boundary.
     * The root document's allocations are already counted; the next
     * family allocation (the sub-parser struct) must be rejected. */
    XML_SetAllocationBudgetLimit(parser, (uint64_t)info.currentBytes);
  }

  sub = XML_ExternalEntityParserCreate(parser, context, NULL);
  g_stats.subCreated = (sub != NULL);
  if (sub == NULL) {
    XML_GetAllocationBudgetInfo(parser, &info);
    g_stats.afterSubCreateFailedCurrent = (long)info.currentBytes;
    g_stats.rejectKindAtSubCreate = (long)info.firstRejectKind;
    g_stats.rejectCountAtSubCreate = (long)info.rejectCount;
    return XML_STATUS_ERROR;
  }

  XML_SetUserData(sub, &g_stats);
  XML_SetStartElementHandler(sub, contract_start_element);
  XML_SetEndElementHandler(sub, contract_end_element);

  extLen = (int)strlen(DOC_EXT);

  if (g_alloc.armBeforeSubBuffer)
    contract_arm_one_failure();

  XML_GetAllocationBudgetInfo(parser, &info);
  g_stats.beforeSubBufferCurrent = (long)info.currentBytes;

  g_stats.inSub = 1;
  buffer = XML_GetBuffer(sub, extLen);
  if (buffer == NULL) {
    g_stats.subBufferFailed = 1;
    g_stats.subErrorCode = XML_GetErrorCode(sub);
    XML_GetAllocationBudgetInfo(parser, &info);
    g_stats.afterSubBufferFailCurrent = (long)info.currentBytes;
  } else {
    memcpy(buffer, DOC_EXT, (size_t)extLen);
    g_stats.subStatus = XML_ParseBuffer(sub, extLen, XML_TRUE);
    g_stats.subErrorCode = XML_GetErrorCode(sub);
  }
  g_stats.inSub = 0;

  XML_GetAllocationBudgetInfo(parser, &info);
  g_stats.afterSubParseCurrent = (long)info.currentBytes;

  /* The sub-parser and all of its pools/buffers are released here,
   * returning their contributions to the shared root ledger. */
  XML_ParserFree(sub);

  XML_GetAllocationBudgetInfo(parser, &info);
  g_stats.afterSubFreeCurrent = (long)info.currentBytes;

  return (g_stats.subStatus == XML_STATUS_OK) ? XML_STATUS_OK
                                             : XML_STATUS_ERROR;
}

static void
contract_configure_handlers(XML_Parser parser) {
  XML_SetUserData(parser, &g_stats);
  XML_SetStartElementHandler(parser, contract_start_element);
  XML_SetEndElementHandler(parser, contract_end_element);
  XML_SetExternalEntityRefHandler(parser, contract_external_entity_handler);
}

static XML_Parser
contract_make_root(void) {
  XML_Parser parser;
  contract_alloc_reset();
  memset(&g_stats, 0, sizeof(g_stats));
  parser = XML_ParserCreate_MM(NULL, &g_alloc.suite, NULL);
  if (parser == NULL)
    return NULL;
  contract_configure_handlers(parser);
  return parser;
}

/* Drive DOC_MAIN through XML_GetBuffer + XML_ParseBuffer, the same
 * streaming entry point that makes the input-buffer ledger contribution
 * explicit.  Returns the XML_Status of the final parse call. */
static int
contract_run_main_import(XML_Parser parser) {
  int mainLen = (int)strlen(DOC_MAIN);
  void *buffer = XML_GetBuffer(parser, mainLen);
  if (buffer == NULL) {
    g_stats.rootStatus = XML_STATUS_ERROR;
    g_stats.rootErrorCode = XML_GetErrorCode(parser);
    return XML_STATUS_ERROR;
  }
  memcpy(buffer, DOC_MAIN, (size_t)mainLen);
  g_stats.rootStatus = XML_ParseBuffer(parser, mainLen, XML_TRUE);
  g_stats.rootErrorCode = XML_GetErrorCode(parser);
  return g_stats.rootStatus;
}

/* ------------------------------------------------------------------ */
/* Group: budget                                                       */
/* ------------------------------------------------------------------ */

/* A very small proactive quota rejects the first input-buffer request
 * with a structured, kind-tagged diagnostic; the surrogate is not
 * called and the held total/peak do not move. */
static int
case_budget_tiny_cap_rejects_input_buffer(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info0;
  XML_AllocationBudgetInfo info;
  long callsBefore;
  int mainLen = (int)strlen(DOC_MAIN);

  TASK_CHECK(parser != NULL);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info0) == XML_TRUE);
  TASK_CHECK(info0.size == (uint64_t)sizeof(info0));
  TASK_CHECK(info0.limitBytes == 0); /* cap disabled by default */
  TASK_CHECK(info0.currentBytes > 0);
  TASK_CHECK(info0.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_PARSER] > 0);
  TASK_CHECK(contract_kinds_sum_to_current(&info0));

  /* Headroom smaller than the 1024-byte initial input block. */
  TASK_CHECK(XML_SetAllocationBudgetLimit(parser,
                                          info0.currentBytes + 512)
             == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.limitBytes == info0.currentBytes + 512);

  callsBefore = g_alloc.mallocCalls;
  TASK_CHECK(XML_GetBuffer(parser, mainLen) == NULL);
  TASK_CHECK(XML_GetErrorCode(parser)
             == XML_ERROR_ALLOCATION_BUDGET_EXCEEDED);
  /* A ledger rejection must not reach the underlying allocator. */
  TASK_CHECK(g_alloc.mallocCalls == callsBefore);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_TRUE);
  TASK_CHECK(info.firstRejectKind
             == XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER);
  TASK_CHECK(info.rejectCount == 1);
  TASK_CHECK(info.firstRejectRequestedBytes
             == (uint64_t)CONTRACT_INIT_BUFFER_SIZE);
  TASK_CHECK(info.firstRejectLimitBytes == info0.currentBytes + 512);
  TASK_CHECK(info.firstRejectCurrentBytes == info0.currentBytes);
  /* Rejection changes neither current holding nor the period peak. */
  TASK_CHECK(info.currentBytes == info0.currentBytes);
  TASK_CHECK(info.peakBytes == info0.currentBytes);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* Call-shape / lifecycle rules: NULL arguments fail, the cap is set on
 * the root only, a sub-parser handle still reads the shared ledger, and
 * a sampling reset clears diagnostics while keeping held bytes. */
static int
case_budget_api_usage_and_root_only(void) {
  XML_Parser root = contract_make_root();
  XML_Parser sub;
  XML_AllocationBudgetInfo info;
  XML_AllocationBudgetInfo rootInfo;

  TASK_CHECK(root != NULL);

  TASK_CHECK(XML_SetAllocationBudgetLimit(NULL, 1) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(NULL, &info) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(root, NULL) == XML_FALSE);
  TASK_CHECK(XML_ResetAllocationBudgetSampling(NULL) == XML_FALSE);

  sub = XML_ExternalEntityParserCreate(root, (const XML_Char *)"context",
                                       NULL);
  TASK_CHECK(sub != NULL);

  /* The cap belongs to the root parser; a sub-parser is a usage error. */
  TASK_CHECK(XML_SetAllocationBudgetLimit(sub, 1) == XML_FALSE);
  TASK_CHECK(XML_ResetAllocationBudgetSampling(sub) == XML_FALSE);

  /* Reading through a sub handle observes the same root ledger. */
  TASK_CHECK(XML_GetAllocationBudgetInfo(sub, &info) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(root, &rootInfo) == XML_TRUE);
  TASK_CHECK(info.currentBytes == rootInfo.currentBytes);
  TASK_CHECK(info.currentBytes > 0);

  /* 0 disables the cap; a value round-trips. */
  TASK_CHECK(XML_SetAllocationBudgetLimit(root, 0) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(root, &info) == XML_TRUE);
  TASK_CHECK(info.limitBytes == 0);
  TASK_CHECK(XML_SetAllocationBudgetLimit(root, 123456789ULL) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(root, &info) == XML_TRUE);
  TASK_CHECK(info.limitBytes == 123456789ULL);

  /* New sampling period: diagnostic cleared, held total retained. */
  TASK_CHECK(XML_ResetAllocationBudgetSampling(root) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(root, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.firstRejectKind == XML_ALLOCATION_BUDGET_KIND_UNKNOWN);
  TASK_CHECK(info.rejectCount == 0);
  TASK_CHECK(info.peakBytes == info.currentBytes);
  TASK_CHECK(info.periodStartBytes == info.currentBytes);
  TASK_CHECK(contract_kinds_sum_to_current(&info));

  XML_ParserFree(sub);
  XML_ParserFree(root);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* The deterministic surrogate returns NULL once (for the sub input
 * buffer).  This is a genuine process allocation failure, distinct from
 * a budget rejection: the parser reports XML_ERROR_NO_MEMORY at the sub
 * and XML_ERROR_EXTERNAL_ENTITY_HANDLING at the root, while the budget
 * ledger records no rejection and the failed request moves no bytes. */
static int
case_budget_surrogate_failure_is_distinct(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info;
  int status;

  TASK_CHECK(parser != NULL);
  g_alloc.armBeforeSubBuffer = 1;

  status = contract_run_main_import(parser);

  TASK_CHECK(status == XML_STATUS_ERROR);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_EXTERNAL_ENTITY_HANDLING);
  TASK_CHECK(g_stats.subCreated == 1);
  TASK_CHECK(g_stats.subBufferFailed == 1);
  TASK_CHECK(g_stats.subErrorCode == XML_ERROR_NO_MEMORY);
  TASK_CHECK(g_alloc.failures == 1); /* exactly one surrogate failure */

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.firstRejectKind == XML_ALLOCATION_BUDGET_KIND_UNKNOWN);
  TASK_CHECK(info.rejectCount == 0);

  /* The failed allocation did not change the current held total while
   * the sub was alive; after the handler released the failed sub, the
   * shared ledger carries back to the root-only level. */
  TASK_CHECK(g_stats.beforeSubBufferCurrent
             == g_stats.afterSubBufferFailCurrent);
  TASK_CHECK(info.currentBytes
             == (uint64_t)g_stats.afterSubFreeCurrent);
  TASK_CHECK(g_stats.afterSubFreeCurrent == g_stats.snapshotEntryCurrent);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* A root-set cap also gates sub-parser creation through the shared
 * ledger.  The cap is tightened at the family boundary to the exact
 * current total, so the very next family allocation (the sub parser
 * struct, kind PARSER) is the first rejection; the surrogate is not
 * called and the root parse fails via the entity handler. */
static int
case_budget_cap_covers_subparser_creation(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info;
  int status;

  TASK_CHECK(parser != NULL);

  /* Wrap the handler to tighten the cap once the root has reached the
   * entity reference: the root document's holdings are already counted,
   * and any growth for the sub-family then exceeds the cap. */
  /* Implemented via a dedicated trigger flag checked by the handler
   * through g_stats-independent global below. */
  g_alloc.tightenCapAtEntity = 1;

  status = contract_run_main_import(parser);

  TASK_CHECK(status == XML_STATUS_ERROR);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_EXTERNAL_ENTITY_HANDLING);
  TASK_CHECK(g_stats.subCreated == 0);
  TASK_CHECK(g_stats.rejectKindAtSubCreate
             == (long)XML_ALLOCATION_BUDGET_KIND_PARSER);
  TASK_CHECK(g_stats.rejectCountAtSubCreate >= 1);
  TASK_CHECK(g_stats.afterSubCreateFailedCurrent
             == g_stats.snapshotEntryCurrent);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_TRUE);
  TASK_CHECK(info.firstRejectKind == XML_ALLOCATION_BUDGET_KIND_PARSER);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());
  TASK_CHECK(g_alloc.failures == 0); /* rejection, not a surrogate fault */

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Group: accounting                                                   */
/* ------------------------------------------------------------------ */

/* Healthy family import: the root and sub share one ledger; the sub's
 * string pool and input buffer contributions appear in the per-kind
 * breakdown, grow the shared peak while both are alive, and carry back
 * exactly to the handler-entry level when the sub ends and is freed.
 * The ledger total must equal the surrogate's live-byte registry. */
static int
case_accounting_family_ledger_carryover(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info;
  int status;

  TASK_CHECK(parser != NULL);
  TASK_CHECK(XML_SetAllocationBudgetLimit(parser, 64u * 1024u * 1024u)
             == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.limitBytes == 64u * 1024u * 1024u);

  status = contract_run_main_import(parser);

  TASK_CHECK(status == XML_STATUS_OK);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_NONE);
  TASK_CHECK(g_stats.rootStarts == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.rootEnds == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.subStarts == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subEnds == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subCreated == 1);
  TASK_CHECK(g_stats.subStatus == XML_STATUS_OK);

  /* Main/sub carry-over on the shared ledger. */
  TASK_CHECK(g_stats.snapshotEntryCurrent > 0);
  TASK_CHECK(g_stats.afterSubParseCurrent > g_stats.snapshotEntryCurrent);
  TASK_CHECK(g_stats.afterSubFreeCurrent < g_stats.afterSubParseCurrent);
  /* The sub owns every block it added; freeing it returns the ledger to
   * the root-only carry-forward level observed at handler entry. */
  TASK_CHECK(g_stats.afterSubFreeCurrent == g_stats.snapshotEntryCurrent);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.rejectCount == 0);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());
  TASK_CHECK(info.peakBytes >= info.currentBytes);
  /* The peak covers the simultaneous root+sub holdings. */
  TASK_CHECK(info.peakBytes
             >= (uint64_t)g_stats.afterSubParseCurrent);
  /* Each named contributor explains a real, positive contribution. */
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             >= (uint64_t)CONTRACT_INIT_BUFFER_SIZE);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_STRING_POOL]
             > 0);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_PARSER] > 0);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_GENERAL] > 0);
  /* Peak per kind is never below its current contribution. */
  TASK_CHECK(info.kindPeakBytes[XML_ALLOCATION_BUDGET_KIND_STRING_POOL]
             >= info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_STRING_POOL]);
  TASK_CHECK(info.kindPeakBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             >= info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]);

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* Input-buffer growth is booked by the old->new difference (realloc
 * delta rule): 1024 then 2048 contributes exactly 2048 to the
 * INPUT_BUFFER kind and +1024 to the total, never 1024+2048. */
static int
case_accounting_buffer_resize_delta(void) {
  XML_Parser parser;
  XML_AllocationBudgetInfo info;
  uint64_t currentAfterFirst;
  void *firstBuffer;
  void *grownBuffer;

  contract_alloc_reset();
  parser = XML_ParserCreate_MM(NULL, &g_alloc.suite, NULL);
  TASK_CHECK(parser != NULL);

  firstBuffer = XML_GetBuffer(parser, 100);
  TASK_CHECK(firstBuffer != NULL);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             == (uint64_t)CONTRACT_INIT_BUFFER_SIZE);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());
  currentAfterFirst = info.currentBytes;

  grownBuffer = XML_GetBuffer(parser, 2000);
  TASK_CHECK(grownBuffer != NULL);
  TASK_CHECK(grownBuffer != firstBuffer);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             == (uint64_t)CONTRACT_GROWN_BUFFER_SIZE);
  TASK_CHECK(info.currentBytes
             == currentAfterFirst
                + (CONTRACT_GROWN_BUFFER_SIZE - CONTRACT_INIT_BUFFER_SIZE));
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  /* The grown buffer is usable for a normal final parse. */
  memcpy(grownBuffer, "<r/>", 4);
  TASK_CHECK(XML_ParseBuffer(parser, 4, XML_TRUE) == XML_STATUS_OK);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_NONE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Group: lifecycle                                                    */
/* ------------------------------------------------------------------ */

/* A quota rejection in period one, then XML_ParserReset opens a new
 * sampling period: the first-rejection diagnostic is cleared and the
 * peak baseline becomes the retained held total (which is still fully
 * counted).  After lifting the cap and re-registering the handlers the
 * identical two-document import completes with both families' events. */
static int
case_lifecycle_reset_restarts_sampling_and_reimports(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info;
  int status;

  TASK_CHECK(parser != NULL);

  /* Period one: tiny quota rejects the root input buffer. */
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(XML_SetAllocationBudgetLimit(parser, info.currentBytes + 512)
             == XML_TRUE);
  TASK_CHECK(XML_GetBuffer(parser, (int)strlen(DOC_MAIN)) == NULL);
  TASK_CHECK(XML_GetErrorCode(parser)
             == XML_ERROR_ALLOCATION_BUDGET_EXCEEDED);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.firstRejectKind
             == XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER);
  TASK_CHECK(info.rejectCount == 1);

  /* Reset the resettable root. */
  TASK_CHECK(XML_ParserReset(parser, NULL) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.firstRejectKind == XML_ALLOCATION_BUDGET_KIND_UNKNOWN);
  TASK_CHECK(info.rejectCount == 0);
  /* New sampling period starts from the retained held total. */
  TASK_CHECK(info.periodStartBytes == info.currentBytes);
  TASK_CHECK(info.peakBytes == info.currentBytes);
  TASK_CHECK(info.currentBytes > 0);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_PARSER] > 0);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  /* The cap is still configured by the setter; disable it for the
   * normal re-import.  Reset cleared the parser callbacks, so restore
   * the full family wiring exactly as for a fresh root. */
  TASK_CHECK(XML_SetAllocationBudgetLimit(parser, 0) == XML_TRUE);
  memset(&g_stats, 0, sizeof(g_stats));
  contract_configure_handlers(parser);

  status = contract_run_main_import(parser);
  TASK_CHECK(status == XML_STATUS_OK);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_NONE);
  TASK_CHECK(g_stats.rootStarts == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.rootEnds == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.subStarts == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subEnds == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subCreated == 1);
  TASK_CHECK(g_stats.subStatus == XML_STATUS_OK);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.rejectCount == 0);
  TASK_CHECK(info.peakBytes >= info.currentBytes);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* Surrogate failure in the sub import, then reset and replay the same
 * normal import successfully.  The root input buffer is an internal
 * buffer retained by XML_ParserReset and remains counted at its exact
 * size across the boundary; the replay reuses it. */
static int
case_lifecycle_failure_then_reset_reimport(void) {
  XML_Parser parser = contract_make_root();
  XML_AllocationBudgetInfo info;
  uint64_t inputBufferRetained;
  int status;

  TASK_CHECK(parser != NULL);

  /* First attempt: the surrogate fails once inside the sub input buffer. */
  g_alloc.armBeforeSubBuffer = 1;
  status = contract_run_main_import(parser);
  TASK_CHECK(status == XML_STATUS_ERROR);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_EXTERNAL_ENTITY_HANDLING);
  TASK_CHECK(g_stats.subBufferFailed == 1);
  TASK_CHECK(g_stats.subErrorCode == XML_ERROR_NO_MEMORY);
  TASK_CHECK(g_alloc.failures == 1);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());
  inputBufferRetained
      = info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER];
  TASK_CHECK(inputBufferRetained == (uint64_t)CONTRACT_INIT_BUFFER_SIZE);

  /* Reset: retained internal buffers (input buffer, pooled blocks, free
   * lists) are not freed; the new period still counts them. */
  TASK_CHECK(XML_ParserReset(parser, NULL) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             == inputBufferRetained);
  TASK_CHECK(info.currentBytes > 0);
  TASK_CHECK(info.periodStartBytes == info.currentBytes);
  TASK_CHECK(info.peakBytes == info.currentBytes);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(info.rejectCount == 0);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());

  /* Replay the identical two-document import with a healthy surrogate. */
  g_alloc.armBeforeSubBuffer = 0;
  memset(&g_stats, 0, sizeof(g_stats));
  contract_configure_handlers(parser);

  status = contract_run_main_import(parser);
  TASK_CHECK(status == XML_STATUS_OK);
  TASK_CHECK(XML_GetErrorCode(parser) == XML_ERROR_NONE);
  TASK_CHECK(g_stats.rootStarts == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.rootEnds == DOC_MAIN_START_COUNT);
  TASK_CHECK(g_stats.subStarts == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subEnds == DOC_EXT_START_COUNT);
  TASK_CHECK(g_stats.subCreated == 1);
  TASK_CHECK(g_stats.subStatus == XML_STATUS_OK);

  TASK_CHECK(XML_GetAllocationBudgetInfo(parser, &info) == XML_TRUE);
  TASK_CHECK(info.budgetRejected == XML_FALSE);
  TASK_CHECK(contract_kinds_sum_to_current(&info));
  TASK_CHECK(info.currentBytes == (uint64_t)contract_live_bytes());
  /* The retained root input buffer was reused, so its contribution is
   * still exactly the original block size. */
  TASK_CHECK(info.kindCurrentBytes[XML_ALLOCATION_BUDGET_KIND_INPUT_BUFFER]
             == (uint64_t)CONTRACT_INIT_BUFFER_SIZE);

  XML_ParserFree(parser);
  TASK_CHECK(contract_live_bytes() == 0);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Task driver registration (task_support/driver.c provides main)      */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"budget", "tiny_cap_rejects_input_buffer",
     case_budget_tiny_cap_rejects_input_buffer},
    {"budget", "api_usage_and_root_only", case_budget_api_usage_and_root_only},
    {"budget", "surrogate_failure_is_distinct",
     case_budget_surrogate_failure_is_distinct},
    {"budget", "cap_covers_subparser_creation",
     case_budget_cap_covers_subparser_creation},
    {"accounting", "family_ledger_carryover_and_kinds",
     case_accounting_family_ledger_carryover},
    {"accounting", "buffer_resize_uses_delta",
     case_accounting_buffer_resize_delta},
    {"lifecycle", "reset_restarts_sampling_and_reimports",
     case_lifecycle_reset_restarts_sampling_and_reimports},
    {"lifecycle", "failure_then_reset_reimport",
     case_lifecycle_failure_then_reset_reimport},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
