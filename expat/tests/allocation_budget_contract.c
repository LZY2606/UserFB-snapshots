/*
 * allocation_budget_contract.c
 *
 * Contract regressions for the explicit, parser-family shared total-byte
 * allocation budget added to Expat alongside the historical allocation
 * amplification tracker (whose threshold behaviour is unchanged).
 *
 * The shared driver in task_support/driver.c supplies main(); this file
 * only registers task_cases / task_case_count as required by
 * task_support/README.md.  All cases use the public XML_ParserCreate_MM
 * entry point with a deterministic, instrumented allocator suite.
 *
 * The two self-made valid XML documents are:
 *   - MAIN_DOC: one import document with an internal entity declaration,
 *     enough attributes to force attribute-array reallocation, and a
 *     reference to the external general entity `part`;
 *   - PART_DOC: the well-formed document fed to the subparser created in
 *     the external-entity-ref handler.
 *
 * Coverage groups (required by the driver):
 *   budget     - cap enforcement and explainable diagnostics,
 *   accounting - shared-ledger reconciliation and failure semantics,
 *   lifecycle  - reset retention / new sampling period / re-import.
 */

#include "expat_config.h" /* generated build config: XML_GE, XML_DTD, ... */

#include "task_support/check.h"

#include "expat.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Deterministic counting allocator stub                              */
/* ------------------------------------------------------------------ */

typedef struct stub_block {
  void *ptr;
  size_t size; /* gross request size handed to the stub */
  struct stub_block *next;
} StubBlock;

typedef struct StubAlloc {
  unsigned long mallocCalls;
  unsigned long reallocCalls;
  unsigned long freeCalls;
  unsigned long failedMallocs; /* injections that returned NULL */
  int failNextMalloc;          /* arm: next malloc returns NULL once */
  size_t liveBytes;            /* sum of sizes of live stub blocks */
  size_t peakLiveBytes;
  StubBlock *blocks; /* registry for realloc old-size lookup */
} StubAlloc;

static StubAlloc *g_stub;

static StubBlock *stubFindBlock(StubAlloc *s, const void *ptr) {
  StubBlock *b = s->blocks;
  while (b != NULL) {
    if (b->ptr == ptr)
      return b;
    b = b->next;
  }
  return NULL;
}

static void *
stubMalloc(size_t size) {
  StubAlloc *const s = g_stub;

  if (s->failNextMalloc) {
    s->failNextMalloc = 0;
    ++s->failedMallocs;
    return NULL; /* simulated process allocation failure */
  }

  void *const p = malloc(size);
  if (p == NULL)
    return NULL;

  StubBlock *const b = (StubBlock *)calloc(1, sizeof(*b));
  if (b == NULL) {
    free(p);
    return NULL;
  }
  b->ptr = p;
  b->size = size;
  b->next = s->blocks;
  s->blocks = b;

  s->liveBytes += size;
  if (s->liveBytes > s->peakLiveBytes)
    s->peakLiveBytes = s->liveBytes;
  ++s->mallocCalls;
  return p;
}

static void *
stubRealloc(void *ptr, size_t size) {
  StubAlloc *const s = g_stub;

  if (ptr == NULL)
    return stubMalloc(size);

  StubBlock *const b = stubFindBlock(s, ptr);
  if (b == NULL) {
    /* Should never happen for Expat's wrapper-managed blocks. */
    return realloc(ptr, size);
  }

  const size_t oldSize = b->size;
  void *const p = realloc(ptr, size);
  if (p == NULL)
    return NULL; /* real allocator failure: live total unchanged */

  s->liveBytes -= oldSize;
  s->liveBytes += size;
  b->ptr = p;
  b->size = size;
  if (s->liveBytes > s->peakLiveBytes)
    s->peakLiveBytes = s->liveBytes;
  ++s->reallocCalls;
  return p;
}

static void
stubFree(void *ptr) {
  StubAlloc *const s = g_stub;

  if (ptr == NULL)
    return;

  StubBlock *const b = stubFindBlock(s, ptr);
  if (b != NULL) {
    StubBlock **pp = &s->blocks;
    while (*pp != b)
      pp = &(*pp)->next;
    *pp = b->next;
    s->liveBytes -= b->size;
    free(b);
  }
  free(ptr);
  ++s->freeCalls;
}

/* ------------------------------------------------------------------ */
/* The two self-made valid XML documents                               */
/* ------------------------------------------------------------------ */

#define ATTRS_24                                                              \
  " a0=\"0\" a1=\"1\" a2=\"2\" a3=\"3\" a4=\"4\" a5=\"5\" a6=\"6\""          \
  " a7=\"7\" a8=\"8\" a9=\"9\" a10=\"10\" a11=\"11\" a12=\"12\""             \
  " a13=\"13\" a14=\"14\" a15=\"15\" a16=\"16\" a17=\"17\" a18=\"18\""       \
  " a19=\"19\" a20=\"20\" a21=\"21\" a22=\"22\" a23=\"23\""

static const char MAIN_DOC[] =
    "<!DOCTYPE import [\n"
    "  <!ENTITY part SYSTEM \"part.xml\">\n"
    "]>\n"
    "<import id=\"root\"" ATTRS_24 ">"
    "<item name=\"first\">&part;</item>"
    "</import>";

static const char PART_DOC[] =
    "<part><line>hello-from-subparser</line></part>";

#define PART_TEXT "hello-from-subparser"
#define PART_TEXT_LEN 20

/* ------------------------------------------------------------------ */
/* Family observations                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
  StubAlloc stub;
  XML_Memory_Handling_Suite suite;

  int handlerCalled;
  int rootStarts;
  int rootEnds;
  int rootChars;
  int subStarts;
  int subEnds;
  int subChars;
  char subText[128];
  size_t subTextLen;

  /* Ledger checkpoints taken from inside the external entity handler. */
  size_t rootCurBeforeSub;
  size_t rootLiveBeforeSub;
  XML_AllocBudgetBreakdown bdBeforeSub;

  size_t curWithSub;
  size_t curViaSubHandle;
  size_t stubLiveWithSub;
  XML_AllocBudgetBreakdown bdWithSub;
  int rejectCategoryViaSub;

  size_t curAfterSubFree;
  size_t stubLiveAfterSubFree;
  XML_AllocBudgetBreakdown bdAfterSubFree;
} FamilyHarness;

static XML_Parser
createFamilyParser(FamilyHarness *h) {
  memset(h, 0, sizeof(*h));
  g_stub = &h->stub;
  h->suite.malloc_fcn = stubMalloc;
  h->suite.realloc_fcn = stubRealloc;
  h->suite.free_fcn = stubFree;
  return XML_ParserCreate_MM(NULL, &h->suite, NULL);
}

static void XMLCALL
rootStartHandler(void *userData, const XML_Char *name,
                  const XML_Char **atts) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  (void)name;
  (void)atts;
  ++h->rootStarts;
}

static void XMLCALL
rootEndHandler(void *userData, const XML_Char *name) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  (void)name;
  ++h->rootEnds;
}

static void XMLCALL
rootCharHandler(void *userData, const XML_Char *text, int len) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  (void)text;
  (void)len;
  ++h->rootChars;
}

static void XMLCALL
subStartHandler(void *userData, const XML_Char *name,
                const XML_Char **atts) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  (void)name;
  (void)atts;
  ++h->subStarts;
}

static void XMLCALL
subEndHandler(void *userData, const XML_Char *name) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  (void)name;
  ++h->subEnds;
}

static void XMLCALL
subCharHandler(void *userData, const XML_Char *text, int len) {
  FamilyHarness *const h = (FamilyHarness *)userData;
  ++h->subChars;
  if (len > 0 && h->subTextLen + (size_t)len < sizeof(h->subText)) {
    memcpy(h->subText + h->subTextLen, text, (size_t)len);
    h->subTextLen += (size_t)len;
  }
}

static int XMLCALL
externalEntityHandler(XML_Parser parser, const XML_Char *context,
                      const XML_Char *base, const XML_Char *systemId,
                      const XML_Char *publicId) {
  FamilyHarness *const h = (FamilyHarness *)XML_GetUserData(parser);
  XML_Parser sub;
  enum XML_Status subStatus;

  (void)base;
  (void)systemId;
  (void)publicId;
  ++h->handlerCalled;

  /* Checkpoint 1: root-only ledger, right before the subparser exists. */
  h->rootCurBeforeSub = XML_GetAllocationBudgetCurrent(parser);
  h->rootLiveBeforeSub = h->stub.liveBytes;
  if (!XML_GetAllocationBudgetBreakdown(parser, &h->bdBeforeSub))
    return XML_STATUS_ERROR;

  /* Create the family subparser from the root, passing the entity context
   * so Expat copies the DTD/context as it does for real imports. */
  sub = XML_ExternalEntityParserCreate(parser, context, NULL);
  if (sub == NULL)
    return XML_STATUS_ERROR;

  XML_SetStartElementHandler(sub, subStartHandler);
  XML_SetEndElementHandler(sub, subEndHandler);
  XML_SetCharacterDataHandler(sub, subCharHandler);

  subStatus = XML_Parse(sub, PART_DOC, (int)strlen(PART_DOC), XML_TRUE);
  if (subStatus != XML_STATUS_OK) {
    XML_ParserFree(sub);
    return XML_STATUS_ERROR;
  }

  /* Checkpoint 2: subparser finished its document but is still alive; its
   * string pools and input cache must be visible in the same ledger. */
  h->curWithSub = XML_GetAllocationBudgetCurrent(parser);
  h->curViaSubHandle = XML_GetAllocationBudgetCurrent(sub);
  h->stubLiveWithSub = h->stub.liveBytes;
  h->rejectCategoryViaSub
      = XML_GetAllocationBudgetFirstRejectCategory(sub);
  if (!XML_GetAllocationBudgetBreakdown(parser, &h->bdWithSub)) {
    XML_ParserFree(sub);
    return XML_STATUS_ERROR;
  }

  /* End of the subparser: its blocks are released into the shared ledger. */
  XML_ParserFree(sub);

  /* Checkpoint 3: sub gone, root-held total carries forward. */
  h->curAfterSubFree = XML_GetAllocationBudgetCurrent(parser);
  h->stubLiveAfterSubFree = h->stub.liveBytes;
  if (!XML_GetAllocationBudgetBreakdown(parser, &h->bdAfterSubFree))
    return XML_STATUS_ERROR;

  return XML_STATUS_OK;
}

static void
wireRootHandlers(XML_Parser parser, FamilyHarness *h) {
  XML_SetUserData(parser, h);
  XML_SetStartElementHandler(parser, rootStartHandler);
  XML_SetEndElementHandler(parser, rootEndHandler);
  XML_SetCharacterDataHandler(parser, rootCharHandler);
  XML_SetExternalEntityRefHandler(parser, externalEntityHandler);
}

static enum XML_Status
parseMainDocument(XML_Parser parser) {
  return XML_Parse(parser, MAIN_DOC, (int)strlen(MAIN_DOC), XML_TRUE);
}

/* ------------------------------------------------------------------ */
/* Group: budget                                                       */
/* ------------------------------------------------------------------ */

/* API contract: NULL/non-root misuse is rejected; queries route to the
 * root ledger from a subparser; a context-less subparser sharing the root
 * DTD does not double-count shared resources and its exit carries the
 * ledger back to the root-only total. */
static int
case_budget_api_contract(void) {
  FamilyHarness h;
  XML_Parser root;
  XML_Parser sharedSub;
  size_t rootCur;
  size_t rootLive;
  XML_AllocBudgetSnapshot snap;
  XML_AllocBudgetBreakdown bd;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);

  /* Calling-usage errors must be distinguishable and safe. */
  TASK_CHECK(XML_SetAllocationByteBudget(NULL, 1024) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetCurrent(NULL) == 0);
  TASK_CHECK(XML_GetAllocationBudgetPeak(NULL) == 0);
  TASK_CHECK(XML_GetAllocationBudgetLimit(NULL) == 0);
  TASK_CHECK(XML_GetAllocationBudgetFirstRejectCategory(NULL)
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(XML_GetAllocationBudgetSnapshot(NULL, &snap) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, NULL) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetBreakdown(NULL, &bd) == XML_FALSE);
  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, NULL) == XML_FALSE);

  /* Default is unlimited and the ledger matches the stub's live bytes. */
  TASK_CHECK(XML_GetAllocationBudgetLimit(root) == 0);
  rootCur = XML_GetAllocationBudgetCurrent(root);
  rootLive = h.stub.liveBytes;
  TASK_CHECK(rootCur == rootLive);
  TASK_CHECK(rootCur > 0); /* parser struct + atts + dataBuf + DTD */

  TASK_CHECK(XML_SetAllocationByteBudget(root, 1024u * 1024u) == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetLimit(root) == 1024u * 1024u);

  /* A subparser is not a valid cap-setting target. */
  sharedSub = XML_ExternalEntityParserCreate(root, NULL, NULL);
  TASK_CHECK(sharedSub != NULL);
  TASK_CHECK(XML_SetAllocationByteBudget(sharedSub, 1) == XML_FALSE);

  /* Queries through the subparser observe the root family ledger. */
  TASK_CHECK(XML_GetAllocationBudgetCurrent(sharedSub)
             == XML_GetAllocationBudgetCurrent(root));
  TASK_CHECK(XML_GetAllocationBudgetLimit(sharedSub) == 1024u * 1024u);
  TASK_CHECK(XML_GetAllocationBudgetFirstRejectCategory(sharedSub)
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) > rootCur); /* sub blocks */

  /* The context-less sub shares the root DTD (no second DTD ledger).
   * Freeing it removes exactly its own blocks and returns to the
   * root-only footprint; the shared DTD was never counted twice. */
  XML_ParserFree(sharedSub);
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == rootCur);
  TASK_CHECK(h.stub.liveBytes == rootLive);

  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bd) == XML_TRUE);
  TASK_CHECK(bd.totalBytes == rootCur);
  TASK_CHECK(bd.parserBytes > 0);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  TASK_CHECK(h.stub.blocks == NULL);
  g_stub = NULL;
  return 0;
}

/* A very small proactive quota rejects an allocation before the allocator
 * stub is consulted; the diagnostic records the category and the failed
 * rejection leaves current/peak exactly reconciled with the stub. */
static int
case_budget_tiny_quota_rejection(void) {
  FamilyHarness h;
  XML_Parser root;
  enum XML_Status status;
  enum XML_Error errorCode;
  int category;
  XML_AllocBudgetSnapshot snap;
  XML_AllocBudgetBreakdown bd;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);
  wireRootHandlers(root, &h);

  TASK_CHECK(XML_SetAllocationByteBudget(root, 1) == XML_TRUE);

  status = parseMainDocument(root);
  TASK_CHECK(status == XML_STATUS_ERROR);

  errorCode = XML_GetErrorCode(root);
  TASK_CHECK(errorCode == XML_ERROR_ALLOCATION_BUDGET_EXCEEDED);
  TASK_CHECK(XML_ErrorString(errorCode) != NULL);

  category = XML_GetAllocationBudgetFirstRejectCategory(root);
  TASK_CHECK(category >= XML_ALLOC_BUDGET_CATEGORY_PARSER);
  TASK_CHECK(category <= XML_ALLOC_BUDGET_CATEGORY_OTHER);

  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &snap) == XML_TRUE);
  TASK_CHECK(snap.limitBytes == 1);
  TASK_CHECK(snap.samplePeriod == 0);
  TASK_CHECK(snap.rejectCount >= 1);
  TASK_CHECK(snap.firstRejectCategory == category);
  TASK_CHECK(snap.firstRejectRequestedBytes > 0);
  TASK_CHECK(snap.firstRejectLimitBytes == 1);
  TASK_CHECK(snap.firstRejectCurrentBytes > 0);

  /* Rejected and successful-but-failed-nowhere requests never moved the
   * held total; the ledger still equals the stub's live byte count and
   * the peak equals the stub's own high-water mark. */
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == h.stub.liveBytes);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) == h.stub.peakLiveBytes);

  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bd) == XML_TRUE);
  TASK_CHECK(bd.totalBytes == XML_GetAllocationBudgetCurrent(root));
  TASK_CHECK(bd.parserBytes + bd.inputBufferBytes + bd.stringPoolBytes
                 + bd.otherBytes
             == bd.totalBytes);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  g_stub = NULL;
  return 0;
}

/* Pin the first-rejection category to the per-parser input cache using a
 * tuned headroom cap and XML_GetBuffer(); then lift the cap and verify the
 * successful allocation is booked by its full (raw) size. */
static int
case_budget_input_buffer_category(void) {
  FamilyHarness h;
  XML_Parser root;
  size_t currentBefore;
  XML_AllocBudgetSnapshot snap;
  XML_AllocBudgetBreakdown bd;
  void *buffer;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);

  currentBefore = XML_GetAllocationBudgetCurrent(root);
  TASK_CHECK(currentBefore == h.stub.liveBytes);

  /* Only 64 bytes of headroom: the 4096-byte input cache request must be
   * rejected by the ledger as an INPUT_BUFFER allocation. */
  TASK_CHECK(XML_SetAllocationByteBudget(root, currentBefore + 64)
             == XML_TRUE);

  buffer = XML_GetBuffer(root, 4096);
  TASK_CHECK(buffer == NULL);
  TASK_CHECK(XML_GetErrorCode(root) == XML_ERROR_ALLOCATION_BUDGET_EXCEEDED);
  TASK_CHECK(XML_GetAllocationBudgetFirstRejectCategory(root)
             == XML_ALLOC_BUDGET_CATEGORY_INPUT_BUFFER);

  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &snap) == XML_TRUE);
  TASK_CHECK(snap.firstRejectCategory
             == XML_ALLOC_BUDGET_CATEGORY_INPUT_BUFFER);
  TASK_CHECK(snap.firstRejectRequestedBytes == 4096);
  TASK_CHECK(snap.firstRejectCurrentBytes == currentBefore);
  TASK_CHECK(snap.firstRejectLimitBytes == currentBefore + 64);
  TASK_CHECK(snap.rejectCount == 1);

  /* The rejection booked nothing. */
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == currentBefore);
  TASK_CHECK(h.stub.liveBytes == currentBefore);

  /* Disable the cap: the same request now succeeds and is accounted. */
  TASK_CHECK(XML_SetAllocationByteBudget(root, 0) == XML_TRUE);
  buffer = XML_GetBuffer(root, 4096);
  TASK_CHECK(buffer != NULL);
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == currentBefore + 4096);
  TASK_CHECK(h.stub.liveBytes == currentBefore + 4096);

  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bd) == XML_TRUE);
  TASK_CHECK(bd.inputBufferBytes == 4096);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) >= currentBefore + 4096);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  g_stub = NULL;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Group: accounting                                                   */
/* ------------------------------------------------------------------ */

/* Happy-path family import: root + external subparser share one ledger;
 * the handler checkpoints prove the subparser's pools/input cache are
 * counted, that queries through the sub handle agree, and that sub end
 * carries the ledger back to the root-held total.  The 24 attributes
 * force a successful realloc, whose delta-only booking is proven by the
 * exact ledger/stub reconciliation. */
static int
case_accounting_family_ledger(void) {
  FamilyHarness h;
  XML_Parser root;
  enum XML_Status status;
  size_t finalCurrent;
  XML_AllocBudgetBreakdown bd;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);
  wireRootHandlers(root, &h);

  TASK_CHECK(XML_SetAllocationByteBudget(root, 64u * 1024u * 1024u)
             == XML_TRUE);
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == h.stub.liveBytes);
  TASK_CHECK(h.stub.reallocCalls == 0);

  status = parseMainDocument(root);
  TASK_CHECK(status == XML_STATUS_OK);

  /* Both self-made documents were fully imported. */
  TASK_CHECK(h.handlerCalled == 1);
  TASK_CHECK(h.rootStarts == 2);  /* <import>, <item> */
  TASK_CHECK(h.rootEnds == 2);
  TASK_CHECK(h.subStarts == 2);   /* <part>, <line> */
  TASK_CHECK(h.subEnds == 2);
  TASK_CHECK(h.subChars >= 1);
  TASK_CHECK(h.subTextLen == PART_TEXT_LEN);
  TASK_CHECK(memcmp(h.subText, PART_TEXT, PART_TEXT_LEN) == 0);

  /* Checkpoint at sub creation: root-only contributions are explainable. */
  TASK_CHECK(h.rootCurBeforeSub == h.rootLiveBeforeSub);
  TASK_CHECK(h.bdBeforeSub.totalBytes == h.rootCurBeforeSub);
  TASK_CHECK(h.bdBeforeSub.parserBytes > 0);

  /* Checkpoint with the subparser alive: one shared ledger, observable
   * through either handle, and exactly matching the stub's live bytes. */
  TASK_CHECK(h.curViaSubHandle == h.curWithSub);
  TASK_CHECK(h.curWithSub == h.stubLiveWithSub);
  TASK_CHECK(h.bdWithSub.totalBytes == h.curWithSub);
  TASK_CHECK(h.bdWithSub.parserBytes > h.bdBeforeSub.parserBytes);
  TASK_CHECK(h.bdWithSub.inputBufferBytes > h.bdBeforeSub.inputBufferBytes);
  TASK_CHECK(h.bdWithSub.stringPoolBytes > h.bdBeforeSub.stringPoolBytes);
  TASK_CHECK(h.rejectCategoryViaSub
             == XML_ALLOC_BUDGET_CATEGORY_NONE);

  /* Checkpoint after sub end: the sub's held bytes left the ledger and
   * the root family total carries forward, still matching the stub. */
  TASK_CHECK(h.curAfterSubFree == h.stubLiveAfterSubFree);
  TASK_CHECK(h.curAfterSubFree < h.curWithSub);
  TASK_CHECK(h.bdAfterSubFree.totalBytes == h.curAfterSubFree);
  TASK_CHECK(h.bdAfterSubFree.inputBufferBytes >= h.bdBeforeSub.inputBufferBytes);
  TASK_CHECK(h.bdAfterSubFree.stringPoolBytes >= h.bdBeforeSub.stringPoolBytes);

  /* Final root state reconciles exactly; peak is a real held high-water. */
  finalCurrent = XML_GetAllocationBudgetCurrent(root);
  TASK_CHECK(finalCurrent == h.stub.liveBytes);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) == h.stub.peakLiveBytes);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) >= finalCurrent);

  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bd) == XML_TRUE);
  TASK_CHECK(bd.totalBytes == finalCurrent);
  TASK_CHECK(bd.parserBytes > 0);
  TASK_CHECK(bd.inputBufferBytes > 0); /* retained root input cache */
  TASK_CHECK(bd.stringPoolBytes > 0);   /* root/DTD string pool blocks */
  TASK_CHECK(bd.parserBytes + bd.inputBufferBytes + bd.stringPoolBytes
                 + bd.otherBytes
             == bd.totalBytes);

  /* The attribute array grew via successful realloc(s); delta accounting
   * keeps the ledger equal to the stub's exact live-byte registry. */
  TASK_CHECK(h.stub.reallocCalls > 0);
  TASK_CHECK(h.stub.mallocCalls > 0);
  TASK_CHECK(h.stub.freeCalls > 0);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  TASK_CHECK(h.stub.blocks == NULL);
  g_stub = NULL;
  return 0;
}

/* Scenario 1 from the task: the allocator stub itself returns failure
 * once.  With no budget cap armed this must surface as XML_ERROR_NO_MEMORY
 * (process allocation failure), must not record a budget rejection, and
 * must not move the ledger for the failed request. */
static int
case_accounting_allocator_failure(void) {
  FamilyHarness h;
  XML_Parser root;
  enum XML_Status status;
  XML_AllocBudgetSnapshot snap;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);
  wireRootHandlers(root, &h);

  TASK_CHECK(XML_GetAllocationBudgetLimit(root) == 0);
  TASK_CHECK(XML_GetAllocationBudgetFirstRejectCategory(root)
             == XML_ALLOC_BUDGET_CATEGORY_NONE);

  h.stub.failNextMalloc = 1;
  status = parseMainDocument(root);
  TASK_CHECK(status == XML_STATUS_ERROR);
  TASK_CHECK(XML_GetErrorCode(root) == XML_ERROR_NO_MEMORY);
  TASK_CHECK(XML_ErrorString(XML_GetErrorCode(root)) != NULL);

  /* Exactly one injected stub failure was consumed. */
  TASK_CHECK(h.stub.failedMallocs == 1);

  /* The byte budget never rejected anything. */
  TASK_CHECK(XML_GetAllocationBudgetFirstRejectCategory(root)
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &snap) == XML_TRUE);
  TASK_CHECK(snap.rejectCount == 0);

  /* The failed allocation was not booked: ledger and stub agree. */
  TASK_CHECK(XML_GetAllocationBudgetCurrent(root) == h.stub.liveBytes);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) == h.stub.peakLiveBytes);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  TASK_CHECK(h.stub.blocks == NULL);
  g_stub = NULL;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Group: lifecycle                                                    */
/* ------------------------------------------------------------------ */

/* Resetting a resettable root starts a new sampling period while the
 * internal buffers that survived reset (parser object, input cache,
 * string-pool blocks, free lists) stay allocated and remain counted in the
 * ledger and breakdown.  The same two-document import then completes
 * again on the reset parser under the same cap. */
static int
case_lifecycle_reset_retain_and_rerun(void) {
  FamilyHarness h;
  XML_Parser root;
  enum XML_Status status;
  XML_AllocBudgetSnapshot beforeReset;
  XML_AllocBudgetSnapshot afterReset;
  XML_AllocBudgetSnapshot afterRerun;
  XML_AllocBudgetBreakdown bdAfterReset;
  XML_AllocBudgetBreakdown bdAfterRerun;
  size_t currentAfterReset;
  size_t currentAfterRerun;

  root = createFamilyParser(&h);
  TASK_CHECK(root != NULL);
  wireRootHandlers(root, &h);
  TASK_CHECK(XML_SetAllocationByteBudget(root, 64u * 1024u * 1024u)
             == XML_TRUE);

  /* First complete import. */
  status = parseMainDocument(root);
  TASK_CHECK(status == XML_STATUS_OK);
  TASK_CHECK(h.handlerCalled == 1);
  TASK_CHECK(h.rootStarts == 2 && h.rootEnds == 2);
  TASK_CHECK(h.subStarts == 2 && h.subEnds == 2);
  TASK_CHECK(h.subTextLen == PART_TEXT_LEN);
  TASK_CHECK(memcmp(h.subText, PART_TEXT, PART_TEXT_LEN) == 0);

  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &beforeReset) == XML_TRUE);
  TASK_CHECK(beforeReset.samplePeriod == 0);
  TASK_CHECK(beforeReset.firstRejectCategory
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(beforeReset.currentBytes == h.stub.liveBytes);

  /* Reset the root.  Handlers/user data are cleared by parserInit, so
   * re-wire them for the next sampling period. */
  TASK_CHECK(XML_ParserReset(root, NULL) == XML_TRUE);
  wireRootHandlers(root, &h);

  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &afterReset) == XML_TRUE);
  TASK_CHECK(afterReset.samplePeriod == 1); /* new sampling period */
  TASK_CHECK(afterReset.retainedAtResetBytes == afterReset.currentBytes);
  TASK_CHECK(afterReset.currentBytes > 0); /* retained buffers still held */
  /* The new period's peak starts at the retained footprint, not at zero
   * and not at the previous document's peak. */
  TASK_CHECK(afterReset.peakBytes == afterReset.currentBytes);
  TASK_CHECK(afterReset.firstRejectCategory
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(afterReset.rejectCount == 0);

  currentAfterReset = XML_GetAllocationBudgetCurrent(root);
  TASK_CHECK(currentAfterReset == afterReset.currentBytes);
  TASK_CHECK(currentAfterReset == h.stub.liveBytes);

  /* Explain which internal buffers were retained. */
  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bdAfterReset)
             == XML_TRUE);
  TASK_CHECK(bdAfterReset.totalBytes == currentAfterReset);
  TASK_CHECK(bdAfterReset.parserBytes > 0);
  TASK_CHECK(bdAfterReset.inputBufferBytes > 0); /* m_buffer retained */
  TASK_CHECK(bdAfterReset.stringPoolBytes > 0);   /* pool blocks retained */
  TASK_CHECK(bdAfterReset.parserBytes + bdAfterReset.inputBufferBytes
                 + bdAfterReset.stringPoolBytes + bdAfterReset.otherBytes
             == bdAfterReset.totalBytes);

  /* Reset the observation counters and run the identical import again. */
  h.handlerCalled = 0;
  h.rootStarts = h.rootEnds = h.rootChars = 0;
  h.subStarts = h.subEnds = h.subChars = 0;
  h.subTextLen = 0;
  memset(h.subText, 0, sizeof(h.subText));

  status = parseMainDocument(root);
  TASK_CHECK(status == XML_STATUS_OK);
  TASK_CHECK(h.handlerCalled == 1);
  TASK_CHECK(h.rootStarts == 2 && h.rootEnds == 2);
  TASK_CHECK(h.subStarts == 2 && h.subEnds == 2);
  TASK_CHECK(h.subTextLen == PART_TEXT_LEN);
  TASK_CHECK(memcmp(h.subText, PART_TEXT, PART_TEXT_LEN) == 0);

  currentAfterRerun = XML_GetAllocationBudgetCurrent(root);
  TASK_CHECK(currentAfterRerun == h.stub.liveBytes);
  TASK_CHECK(XML_GetAllocationBudgetSnapshot(root, &afterRerun) == XML_TRUE);
  TASK_CHECK(afterRerun.samplePeriod == 1); /* no second reset */
  TASK_CHECK(afterRerun.firstRejectCategory
             == XML_ALLOC_BUDGET_CATEGORY_NONE);
  TASK_CHECK(XML_GetAllocationBudgetPeak(root) >= currentAfterRerun);

  TASK_CHECK(XML_GetAllocationBudgetBreakdown(root, &bdAfterRerun)
             == XML_TRUE);
  TASK_CHECK(bdAfterRerun.totalBytes == currentAfterRerun);
  TASK_CHECK(bdAfterRerun.inputBufferBytes > 0);
  TASK_CHECK(bdAfterRerun.stringPoolBytes > 0);

  XML_ParserFree(root);
  TASK_CHECK(h.stub.liveBytes == 0);
  TASK_CHECK(h.stub.blocks == NULL);
  g_stub = NULL;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Task harness registration                                           */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"budget", "api_contract_and_misuse", case_budget_api_contract},
    {"budget", "tiny_quota_rejects_with_diagnostic",
     case_budget_tiny_quota_rejection},
    {"budget", "input_buffer_first_reject_category",
     case_budget_input_buffer_category},
    {"accounting", "family_ledger_reconciles", case_accounting_family_ledger},
    {"accounting", "allocator_failure_is_distinct",
     case_accounting_allocator_failure},
    {"lifecycle", "reset_retains_buffers_and_reruns",
     case_lifecycle_reset_retain_and_rerun},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
