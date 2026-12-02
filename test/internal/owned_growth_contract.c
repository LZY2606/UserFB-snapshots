//
//  owned_growth_contract.c
//
//  Growth-protection regression for a Wasm3 host that gives one runtime a
//  very small shared memory/table quota while every module still declares its
//  own tiny objects and maxima.
//
//  The contract under test is observed through the real execution path:
//    - two test-only modules are generated as Wasm bytes by the C builder
//      below (no WAT toolchain is involved), then parsed and loaded with the
//      public m3_ParseModule / m3_LoadModule;
//    - every memory.grow / table.grow is a call to an exported guest function
//      that runs the repository interpreter's own grow opcode;
//    - shared quota usage comes from m3_GetResourceUsage, the memory size from
//      m3_GetMemorySize, and the table size from a guest-exported table.size;
//    - the small amount of content the test wrote beforehand is read back
//      through the public memory pointer and through real call_indirect
//      dispatches into the module's own marker function.
//
//  The independent integer ledger keeps the two limits apart: the per-module
//  declared page/element maximum (a Wasm unit) and the runtime-wide shared
//  quota (bytes for memory, elements for tables). It also records the real
//  Wasm page size and the table element unit.
//
//  Registered with task_support/check.h exactly as task_support/README.md
//  requires; task_support/driver.c supplies main() and task_check().
//  Build (see task_support/run.sh target):
//    cc -std=c99 -O2 -Isource -I. \
//       test/internal/owned_growth_contract.c \
//       .task-build/driver-standard.o .task-build/wasm3/source/libm3.a -lm
//

#include "task_support/check.h"

#include "wasm3.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
//  test fixtures: the two tiny modules share one environment and one runtime
// ---------------------------------------------------------------------------

#define FIXTURE_MEM_INIT_PAGES   1u    // one real Wasm page per module
#define FIXTURE_MEM_MAX_PAGES    4u    // module-declared memory ceiling
#define FIXTURE_TAB_INIT_ELEMS   2u    // two funcref slots per module
#define FIXTURE_TAB_MAX_ELEMS    8u    // module-declared table ceiling
#define MARKER_VALUE_A           101   // returned by module A's marker func
#define MARKER_VALUE_B           202   // returned by module B's marker func
#define TAG_A                    0xA1u // byte tag written into A's memory
#define TAG_B                    0xB2u // byte tag written into B's memory

// ---------------------------------------------------------------------------
//  minimal growable byte buffer and Wasm encoding helpers (test-only)
// ---------------------------------------------------------------------------

typedef struct Wb {
    uint8_t* data;
    size_t   len;
    size_t   cap;
} Wb;

static void wb_init(Wb* b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void wb_reset(Wb* b)
{
    free(b->data);
    wb_init(b);
}

static int wb_reserve(Wb* b, size_t extra)
{
    if (b->len + extra <= b->cap) {
        return 0;
    }
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra) {
        cap <<= 1;
    }
    uint8_t* p = (uint8_t*)realloc(b->data, cap);
    if (!p) {
        return -1;
    }
    b->data = p;
    b->cap = cap;
    return 0;
}

static int wb_u8(Wb* b, uint8_t v)
{
    if (wb_reserve(b, 1)) {
        return -1;
    }
    b->data[b->len++] = v;
    return 0;
}

static int wb_bytes(Wb* b, const void* p, size_t n)
{
    if (wb_reserve(b, n)) {
        return -1;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return 0;
}

static int wb_leb_u32(Wb* b, uint32_t v)
{
    for (;;) {
        uint8_t c = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v != 0) {
            if (wb_u8(b, (uint8_t)(c | 0x80u))) {
                return -1;
            }
        } else {
            return wb_u8(b, c);
        }
    }
}

// Signed LEB128 for the small i32.const values used by the marker bodies.
static int wb_leb_s32(Wb* b, int32_t value)
{
    uint32_t v = (uint32_t)value;
    for (;;) {
        uint8_t c = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if ((v == 0 && (c & 0x40u) == 0) || (v == 0x0fffffffu && (c & 0x40u) != 0)) {
            return wb_u8(b, c);
        }
        if (wb_u8(b, (uint8_t)(c | 0x80u))) {
            return -1;
        }
    }
}

// Append a whole section: section id, LEB128 payload length, payload.
static int wb_append_section(Wb* out, uint8_t id, const Wb* payload)
{
    if (wb_u8(out, id) || wb_leb_u32(out, (uint32_t)payload->len) ||
        wb_bytes(out, payload->data, payload->len)) {
        return -1;
    }
    return 0;
}

typedef struct ModuleShape {
    int32_t  marker;     // marker function's i32 result (identity of the module)
    uint32_t mem_max;   // declared memory maximum, in Wasm pages
    uint32_t tab_init;  // declared table minimum, in elements
    uint32_t tab_max;   // declared table maximum, in elements
} ModuleShape;

/*
 * Generate one small normal module. Its shape is identical for A and B except
 * for the marker constant, so the two modules are independent objects that
 * happen to share the runtime's quota.
 *
 *   (memory 1 <mem_max>)
 *   (table <tab_init> <tab_max> funcref)
 *   (elem (i32.const 0) func $marker)
 *   (func $marker (result i32) (i32.const <marker>))                 f0
 *   (func (export "mem_grow") (param i32) (result i32)
 *      local.get 0; memory.grow 0)                                   f1
 *   (func (export "tab_grow") (param i32) (result i32)
 *      ref.func $marker; local.get 0; table.grow 0)                 f2
 *   (func (export "tab_size") (result i32) table.size 0)               f3
 *   (func (export "tab_mark") (param i32)
 *      local.get 0; ref.func $marker; table.set 0)                   f4
 *   (func (export "tab_call") (param i32) (result i32)
 *      local.get 0; call_indirect (type (func () (result i32))) 0)   f5
 *   (func (export "mem_size") (result i32) memory.size 0)             f6
 *   (export "marker" (func 0))  (export "mem_grow" (func 1)) ...
 *   (export "memory" (memory 0))  (export "table" (table 0))
 *
 * tab_grow fills every new element with the module's own marker reference, so
 * a successful grow's new region follows the table.grow initialization rule
 * and can be probed through tab_call.
 */
static int generate_module(const ModuleShape* shape, Wb* out)
{
    static const uint8_t wasm_header[8] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00
    };
    Wb sec;
    int rc = -1;

    wb_init(&sec);

    if (wb_bytes(out, wasm_header, sizeof(wasm_header))) {
        goto done;
    }

    // Type section: index 0 = (i32)->i32, 1 = ()->i32, 2 = (i32)->().
    if (wb_u8(&sec, 3) ||
        wb_u8(&sec, 0x60) || wb_u8(&sec, 1) || wb_u8(&sec, 0x7f) ||
        wb_u8(&sec, 1) || wb_u8(&sec, 0x7f) ||
        wb_u8(&sec, 0x60) || wb_u8(&sec, 0x00) ||
        wb_u8(&sec, 1) || wb_u8(&sec, 0x7f) ||
        wb_u8(&sec, 0x60) || wb_u8(&sec, 1) || wb_u8(&sec, 0x7f) ||
        wb_u8(&sec, 0x00)) {
        goto done;
    }
    if (wb_append_section(out, 1, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    // Function section: f0->type1, f1/f2/f5->type0, f3/f6->type1, f4->type2.
    if (wb_u8(&sec, 7)) {
        goto done;
    }
    {
        const uint8_t type_indices[7] = { 1, 0, 0, 1, 2, 0, 1 };
        size_t i;
        for (i = 0; i < sizeof(type_indices); ++i) {
            if (wb_u8(&sec, type_indices[i])) {
                goto done;
            }
        }
    }
    if (wb_append_section(out, 3, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    // Table section (id 4, before memory id 5): one funcref table,
    // min <tab_init>, max <tab_max>.
    if (wb_u8(&sec, 1) ||            // one table
        wb_u8(&sec, 0x70) ||         // elem type: funcref
        wb_u8(&sec, 1) ||            // limits: min + max present
        wb_leb_u32(&sec, shape->tab_init) ||
        wb_leb_u32(&sec, shape->tab_max)) {
        goto done;
    }
    if (wb_append_section(out, 4, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    // Memory section (id 5): one memory, min 1 page, max <mem_max> pages.
    if (wb_u8(&sec, 1) ||            // one memory
        wb_u8(&sec, 1) ||            // limits: min + max present
        wb_u8(&sec, FIXTURE_MEM_INIT_PAGES) ||
        wb_leb_u32(&sec, shape->mem_max)) {
        goto done;
    }
    if (wb_append_section(out, 5, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    // Export section.
    {
        struct Export {
            const char* name;
            uint8_t      kind;   // 0 func, 1 table, 2 memory
            uint32_t     index;
        };
        static const struct Export exports[] = {
            { "marker",      0x00, 0 },
            { "mem_grow",    0x00, 1 },
            { "tab_grow",    0x00, 2 },
            { "tab_size",    0x00, 3 },
            { "tab_mark",    0x00, 4 },
            { "tab_call",    0x00, 5 },
            { "mem_size",    0x00, 6 },
            { "memory",      0x02, 0 },
            { "table",       0x01, 0 },
        };
        size_t i;
        if (wb_u8(&sec, (uint8_t)(sizeof(exports) / sizeof(exports[0])))) {
            goto done;
        }
        for (i = 0; i < sizeof(exports) / sizeof(exports[0]); ++i) {
            size_t name_len = strlen(exports[i].name);
            if (wb_leb_u32(&sec, (uint32_t)name_len) ||
                wb_bytes(&sec, exports[i].name, name_len) ||
                wb_u8(&sec, exports[i].kind) ||
                wb_leb_u32(&sec, exports[i].index)) {
                goto done;
            }
        }
        if (wb_append_section(out, 7, &sec)) {
            goto done;
        }
        wb_reset(&sec);
    }

    // Element section: one active segment (flags 0) on table 0 at offset 0,
    // initializing slot 0 with function 0 (the marker).
    if (wb_u8(&sec, 1) ||                       // one segment
        wb_u8(&sec, 0x00) ||                     // active, table 0, func indices
        wb_u8(&sec, 0x41) || wb_u8(&sec, 0x00) || // i32.const 0
        wb_u8(&sec, 0x0b) ||                      // end of offset expression
        wb_u8(&sec, 1) ||                         // one element
        wb_u8(&sec, 0x00)) {                      // function index 0
        goto done;
    }
    if (wb_append_section(out, 9, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    // Code section: seven bodies, each prefixed by its byte length.
    if (wb_u8(&sec, 7)) {
        goto done;
    }

    // f0 marker: [0 locals] i32.const <marker> end.
    {
        Wb body;
        wb_init(&body);
        if (wb_u8(&body, 0x00) || wb_u8(&body, 0x41) ||
            wb_leb_s32(&body, shape->marker) || wb_u8(&body, 0x0b)) {
            wb_reset(&body);
            goto done;
        }
        if (wb_leb_u32(&sec, (uint32_t)body.len) ||
            wb_bytes(&sec, body.data, body.len)) {
            wb_reset(&body);
            goto done;
        }
        wb_reset(&body);
    }

    // f1 mem_grow: local.get 0; memory.grow 0 (0x40 + reserved mem index).
    {
        static const uint8_t body[] = { 0x00, 0x20, 0x00, 0x40, 0x00, 0x0b };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    // f2 tab_grow: ref.func 0; local.get 0; table.grow 0 (FC 0x0F + table).
    {
        static const uint8_t body[] = {
            0x00, 0xd2, 0x00, 0x20, 0x00, 0xfc, 0x0f, 0x00, 0x0b
        };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    // f3 tab_size: table.size 0 (FC 0x10 + table).
    {
        static const uint8_t body[] = { 0x00, 0xfc, 0x10, 0x00, 0x0b };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    // f4 tab_mark: local.get 0; ref.func 0; table.set 0 (0x26 + table).
    {
        static const uint8_t body[] = {
            0x00, 0x20, 0x00, 0xd2, 0x00, 0x26, 0x00, 0x0b
        };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    // f5 tab_call: local.get 0; call_indirect type 1, table 0 (0x11).
    {
        static const uint8_t body[] = {
            0x00, 0x20, 0x00, 0x11, 0x01, 0x00, 0x0b
        };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    // f6 mem_size: memory.size 0 (0x3f + reserved mem index).
    {
        static const uint8_t body[] = { 0x00, 0x3f, 0x00, 0x0b };
        if (wb_leb_u32(&sec, sizeof(body)) || wb_bytes(&sec, body, sizeof(body))) {
            goto done;
        }
    }

    if (wb_append_section(out, 10, &sec)) {
        goto done;
    }
    wb_reset(&sec);

    rc = 0;
done:
    wb_reset(&sec);
    return rc;
}

// ---------------------------------------------------------------------------
//  runtime pair: one environment, one runtime, two independently owned modules
// ---------------------------------------------------------------------------

typedef struct OwnedModule {
    const char*    label;
    uint8_t        tag;
    int32_t        marker;
    Wb             wasm;           // bytes must outlive the loaded module
    IM3Module      module;
    IM3Function    marker_fn;
    IM3Function    mem_grow;
    IM3Function    tab_grow;
    IM3Function    tab_size;
    IM3Function    tab_mark;
    IM3Function    tab_call;
    IM3Function    mem_size;
} OwnedModule;

typedef struct GrowthPair {
    IM3Environment  env;
    IM3Runtime      runtime;
    OwnedModule     a;
    OwnedModule     b;
} GrowthPair;

static int owned_module_load(GrowthPair* pair, OwnedModule* m, const char* label,
                             uint8_t tag, int32_t marker)
{
    ModuleShape shape;
    M3Result result;

    shape.marker = marker;
    shape.mem_max = FIXTURE_MEM_MAX_PAGES;
    shape.tab_init = FIXTURE_TAB_INIT_ELEMS;
    shape.tab_max = FIXTURE_TAB_MAX_ELEMS;

    m->label = label;
    m->tag = tag;
    m->marker = marker;
    wb_init(&m->wasm);
    m->module = NULL;
    m->marker_fn = m->mem_grow = m->tab_grow = m->tab_size = NULL;
    m->tab_mark = m->tab_call = m->mem_size = NULL;

    if (generate_module(&shape, &m->wasm)) {
        printf("CONTRACT setup=%s request=generate cap=- obs=generator\n", label);
        return 1;
    }

    result = m3_ParseModule(pair->env, &m->module, m->wasm.data,
                            (uint32_t)m->wasm.len);
    if (result != m3Err_none) {
        printf("CONTRACT setup=%s request=m3_ParseModule cap=- obs=result detail=%s\n",
               label, result ? result : "none");
        return 2;
    }

    result = m3_LoadModule(pair->runtime, m->module);
    if (result != m3Err_none) {
        printf("CONTRACT setup=%s request=m3_LoadModule cap=- obs=result detail=%s\n",
               label, result ? result : "none");
        return 3;
    }

    // Public export lookup; this also compiles each body through the normal
    // lazy-compile path, so a malformed fixture fails here instead of at call.
    if (m3_FindFunctionIn(&m->marker_fn, m->module, "marker") != m3Err_none ||
        m3_FindFunctionIn(&m->mem_grow, m->module, "mem_grow") != m3Err_none ||
        m3_FindFunctionIn(&m->tab_grow, m->module, "tab_grow") != m3Err_none ||
        m3_FindFunctionIn(&m->tab_size, m->module, "tab_size") != m3Err_none ||
        m3_FindFunctionIn(&m->tab_mark, m->module, "tab_mark") != m3Err_none ||
        m3_FindFunctionIn(&m->tab_call, m->module, "tab_call") != m3Err_none ||
        m3_FindFunctionIn(&m->mem_size, m->module, "mem_size") != m3Err_none) {
        printf("CONTRACT setup=%s request=m3_FindFunctionIn cap=- obs=lookup\n", label);
        return 4;
    }
    return 0;
}

static int pair_setup(GrowthPair* pair)
{
    memset(pair, 0, sizeof(*pair));

    pair->env = m3_NewEnvironment();
    if (!pair->env) {
        return 1;
    }
    pair->runtime = m3_NewRuntime(pair->env, 64 * 1024, NULL);
    if (!pair->runtime) {
        return 2;
    }
    if (owned_module_load(pair, &pair->a, "A", TAG_A, MARKER_VALUE_A)) {
        return 3;
    }
    if (owned_module_load(pair, &pair->b, "B", TAG_B, MARKER_VALUE_B)) {
        return 4;
    }
    return 0;
}

static void pair_teardown(GrowthPair* pair)
{
    // m3_FreeRuntime releases every loaded module; the generated byte buffers
    // only need to outlive that call.
    if (pair->runtime) {
        m3_FreeRuntime(pair->runtime);
    }
    if (pair->env) {
        m3_FreeEnvironment(pair->env);
    }
    wb_reset(&pair->a.wasm);
    wb_reset(&pair->b.wasm);
    memset(pair, 0, sizeof(*pair));
}

// ---------------------------------------------------------------------------
//  independent integer ledger: Wasm-declared units vs shared runtime quota
// ---------------------------------------------------------------------------

typedef struct GrowthLedger {
    uint64_t page_bytes;       // observed real Wasm page size (memory unit)
    uint32_t elem_unit;       // one table element per quota count
    uint32_t elem_ptr_bytes;  // storage width of one element (observation only)
    uint32_t mem_init_pages;  // per-module declared initial pages
    uint32_t mem_max_pages;   // per-module declared maximum pages
    uint32_t tab_init_elems;  // per-module declared initial elements
    uint32_t tab_max_elems;   // per-module declared maximum elements
    uint64_t mem_quota_bytes; // runtime shared memory cap in bytes; 0 = unset
    uint64_t tab_quota_elems; // runtime shared table cap in elements; 0 = unset
} GrowthLedger;

static GrowthLedger ledger_capture(const GrowthPair* pair)
{
    GrowthLedger ledger;
    memset(&ledger, 0, sizeof(ledger));
    ledger.elem_unit = 1;
    ledger.elem_ptr_bytes = (uint32_t)sizeof(void*);
    ledger.mem_init_pages = FIXTURE_MEM_INIT_PAGES;
    ledger.mem_max_pages = FIXTURE_MEM_MAX_PAGES;
    ledger.tab_init_elems = FIXTURE_TAB_INIT_ELEMS;
    ledger.tab_max_elems = FIXTURE_TAB_MAX_ELEMS;
    // Each fixture declares exactly one initial page, so the backed size is
    // the page size the interpreter actually used.
    ledger.page_bytes = m3_GetMemorySize(pair->a.module, 0);
    return ledger;
}

static uint64_t ledger_memory_used(const GrowthLedger* l, uint32_t pages_a, uint32_t pages_b)
{
    return (uint64_t)pages_a * l->page_bytes + (uint64_t)pages_b * l->page_bytes;
}

static uint64_t ledger_table_used(uint32_t elems_a, uint32_t elems_b)
{
    return (uint64_t)elems_a + (uint64_t)elems_b;
}

// ---------------------------------------------------------------------------
//  structured step log: only case step, request type, cap and observation
// ---------------------------------------------------------------------------

static const char* g_case_name = "";
static unsigned    g_step_no = 0;

static void contract_case_begin(const char* name, const GrowthLedger* l)
{
    g_case_name = name;
    g_step_no = 0;
    printf("CONTRACT case=%s ledger page_bytes=%llu elem_unit=%u elem_slot_bytes=%u "
           "mem_init_pages=%u mem_max_pages=%u tab_init_elems=%u tab_max_elems=%u "
           "mem_quota_bytes=%llu tab_quota_elems=%llu\n",
           name,
           (unsigned long long)l->page_bytes, l->elem_unit, l->elem_ptr_bytes,
           l->mem_init_pages, l->mem_max_pages, l->tab_init_elems, l->tab_max_elems,
           (unsigned long long)l->mem_quota_bytes,
           (unsigned long long)l->tab_quota_elems);
}

static void contract_step(const char* request, uint64_t cap, const char* category,
                          long observed, long expected)
{
    printf("CONTRACT case=%s step=%u request=%s cap=%llu obs_category=%s "
           "observed=%ld expected=%ld\n",
           g_case_name, ++g_step_no, request, (unsigned long long)cap,
           category, observed, expected);
}

// ---------------------------------------------------------------------------
//  public-API call and observation helpers
// ---------------------------------------------------------------------------

static int32_t call_i32_with_arg(IM3Function fn, int32_t arg, M3Result* call_result)
{
    M3Result r = m3_CallV(fn, arg);
    if (call_result) {
        *call_result = r;
    }
    if (r != m3Err_none) {
        return 0;
    }
    int32_t value = 0;
    m3_GetResultsV(fn, &value);
    return value;
}

static int32_t call_i32_no_arg(IM3Function fn, M3Result* call_result)
{
    M3Result r = m3_CallV(fn);
    if (call_result) {
        *call_result = r;
    }
    if (r != m3Err_none) {
        return 0;
    }
    int32_t value = 0;
    m3_GetResultsV(fn, &value);
    return value;
}

static int call_void_with_arg(IM3Function fn, int32_t arg)
{
    return m3_CallV(fn, arg) == m3Err_none;
}

static int guest_mem_pages(OwnedModule* m)
{
    M3Result r;
    int32_t v = call_i32_no_arg(m->mem_size, &r);
    return r == m3Err_none ? (int)v : -1;
}

static int guest_table_size(OwnedModule* m)
{
    M3Result r;
    int32_t v = call_i32_no_arg(m->tab_size, &r);
    return r == m3Err_none ? (int)v : -1;
}

// Read the marker function's constant through a real call_indirect at idx.
static int table_call_marker(OwnedModule* m, uint32_t idx, int32_t* value)
{
    M3Result r;
    int32_t v = call_i32_with_arg(m->tab_call, (int32_t)idx, &r);
    if (r != m3Err_none) {
        return 0;
    }
    *value = v;
    return 1;
}

// Public table query: the slot must name the module's own marker function.
static int table_slot_is_marker_fn(OwnedModule* m, uint32_t idx)
{
    IM3Function fn = NULL;
    M3Result r = m3_GetTableFunction(&fn, m->module, idx);
    return r == m3Err_none && fn == m->marker_fn;
}

// Write a small deterministic tag region into the module's own memory.
static void memory_seed_tag(OwnedModule* m)
{
    size_t size = 0;
    uint8_t* p = m3_GetMemory(m->module, &size, 0);
    size_t i;
    if (!p || size < 4100) {
        return;
    }
    for (i = 0; i < 16; ++i) {
        p[i] = (uint8_t)(m->tag ^ (uint8_t)(i * 0x11u) ^ 0x37u);
    }
    p[4096] = m->tag;
    p[4097] = (uint8_t)(m->tag ^ 0x5Au);
    p[4098] = (uint8_t)(0x5Au ^ m->tag);
    p[4099] = (uint8_t)(m->tag ^ 0xA5u);
}

static int memory_tag_present(OwnedModule* m)
{
    size_t size = 0;
    uint8_t* p = m3_GetMemory(m->module, &size, 0);
    size_t i;
    if (!p || size < 4100) {
        return 0;
    }
    for (i = 0; i < 16; ++i) {
        if (p[i] != (uint8_t)(m->tag ^ (uint8_t)(i * 0x11u) ^ 0x37u)) {
            return 0;
        }
    }
    return p[4096] == m->tag &&
           p[4097] == (uint8_t)(m->tag ^ 0x5Au) &&
           p[4098] == (uint8_t)(0x5Au ^ m->tag) &&
           p[4099] == (uint8_t)(m->tag ^ 0xA5u);
}

// The Wasm initialization rule for freshly grown memory is all-zero bytes.
static int memory_region_is_zero(OwnedModule* m, uint64_t offset, size_t length)
{
    size_t size = 0;
    uint8_t* p = m3_GetMemory(m->module, &size, 0);
    size_t i;
    if (!p || offset > size || length > size - (size_t)offset) {
        return 0;
    }
    for (i = 0; i < length; ++i) {
        if (p[offset + i] != 0) {
            return 0;
        }
    }
    return 1;
}

static M3Result set_memory_cap(GrowthPair* p, uint64_t bytes)
{
    return m3_SetResourceLimit(p->runtime, c_m3Limit_MemoryBytes, bytes);
}

static M3Result set_table_cap(GrowthPair* p, uint64_t elements)
{
    return m3_SetResourceLimit(p->runtime, c_m3Limit_TableElements, elements);
}

// ---------------------------------------------------------------------------
//  group "memory": module-declared page maximum is a separate ledger entry
// ---------------------------------------------------------------------------

static int case_memory_declared_max(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result call_rc;
    int32_t ret;
    uint64_t used;

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    contract_case_begin("memory.declared_max_boundary", &ledger);

    // The fixture declares one page; the interpreter backs the default 64 KiB
    // Wasm page size, which the ledger records rather than assuming.
    TASK_CHECK(ledger.page_bytes == 65536);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == ledger.page_bytes);
    TASK_CHECK(m3_GetMemorySize(pair.b.module, 0) == ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(FIXTURE_TAB_INIT_ELEMS, FIXTURE_TAB_INIT_ELEMS));
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == 0);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == 0);

    memory_seed_tag(&pair.a);
    memory_seed_tag(&pair.b);
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(memory_tag_present(&pair.b));

    // A grows 1 -> 2 pages: the instruction returns the old page count (1).
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; module_max_pages=4)", 0, "grow_return", ret, 1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 1);
    TASK_CHECK(guest_mem_pages(&pair.a) == 2);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 2 * ledger.page_bytes);
    used = m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes);
    TASK_CHECK(used == ledger_memory_used(&ledger, 2, 1));
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(memory_region_is_zero(&pair.a, ledger.page_bytes,
                                     (size_t)ledger.page_bytes));

    // 2 -> 3 pages.
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; module_max_pages=4)", 0, "grow_return", ret, 2);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    TASK_CHECK(guest_mem_pages(&pair.a) == 3);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 3 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 3, 1));
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(memory_region_is_zero(&pair.a, 2 * ledger.page_bytes,
                                     (size_t)ledger.page_bytes));

    // 3 -> 4 pages: exactly the module-declared maximum.
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; module_max_pages=4)", 0, "grow_return", ret, 3);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 3);
    TASK_CHECK(guest_mem_pages(&pair.a) == 4);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 4 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 4, 1));
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(memory_region_is_zero(&pair.a, 3 * ledger.page_bytes,
                                     (size_t)ledger.page_bytes));

    // Zero growth at the declared ceiling returns the current size and moves
    // no quota and no bytes.
    ret = call_i32_with_arg(pair.a.mem_grow, 0, &call_rc);
    contract_step("memory.grow(delta=0; at_module_max)", 0, "grow_return", ret, 4);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 4);
    TASK_CHECK(guest_mem_pages(&pair.a) == 4);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 4 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 4, 1));

    // One more page exceeds the MODULE declaration (the shared quota is
    // unset): the instruction answers -1 and publishes nothing.
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; request_past_module_max)",
                 FIXTURE_MEM_MAX_PAGES, "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none); // failure is a Wasm result, not a trap
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_mem_pages(&pair.a) == 4);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 4 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 4, 1));
    TASK_CHECK(memory_tag_present(&pair.a));

    // Module B is an independent object and stays at its initial page.
    TASK_CHECK(guest_mem_pages(&pair.b) == 1);
    TASK_CHECK(m3_GetMemorySize(pair.b.module, 0) == ledger.page_bytes);
    TASK_CHECK(memory_tag_present(&pair.b));
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(FIXTURE_TAB_INIT_ELEMS, FIXTURE_TAB_INIT_ELEMS));

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  group "memory": shared byte quota hit exactly, zero grow and quota refusal
// ---------------------------------------------------------------------------

static int case_memory_shared_quota_exact_top(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result cap_rc, call_rc;
    int32_t ret;
    const uint64_t quota = 3u * 65536u; // initial 2 pages + room for exactly 1

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    ledger.mem_quota_bytes = quota;
    contract_case_begin("memory.shared_quota_exact_top_and_zero", &ledger);

    memory_seed_tag(&pair.a);
    memory_seed_tag(&pair.b);

    cap_rc = set_memory_cap(&pair, quota);
    contract_step("m3_SetResourceLimit(MemoryBytes)", quota, "set_result",
                  cap_rc == m3Err_none ? 0 : 1, 0);
    TASK_CHECK(cap_rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));

    // A grows one page: usage lands exactly on the shared cap.
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1)", quota, "grow_return", ret, 1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 1);
    TASK_CHECK(guest_mem_pages(&pair.a) == 2);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 2 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(memory_region_is_zero(&pair.a, ledger.page_bytes,
                                     (size_t)ledger.page_bytes));

    // Zero growth at the exact top returns the current size and consumes none.
    ret = call_i32_with_arg(pair.a.mem_grow, 0, &call_rc);
    contract_step("memory.grow(delta=0; at_shared_cap)", quota, "grow_return", ret, 2);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    TASK_CHECK(guest_mem_pages(&pair.a) == 2);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 2 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(memory_tag_present(&pair.a));

    // Another page is legal under A's module max (4) but the shared quota has
    // no room: the instruction returns -1 and must not consume quota or
    // publish a partial growth.
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; shared_quota_full)", quota,
                 "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_mem_pages(&pair.a) == 2);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == 2 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(memory_tag_present(&pair.a));

    // B's zero growth is likewise a no-op against the exhausted shared cap.
    ret = call_i32_with_arg(pair.b.mem_grow, 0, &call_rc);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 1);
    TASK_CHECK(m3_GetMemorySize(pair.b.module, 0) == ledger.page_bytes);
    TASK_CHECK(memory_tag_present(&pair.b));
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) == quota);

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  group "table": module-declared element maximum is a separate ledger entry
// ---------------------------------------------------------------------------

static int case_table_declared_max(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result call_rc;
    int32_t ret, marker_value;
    uint32_t i;

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    contract_case_begin("table.declared_max_boundary", &ledger);

    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(FIXTURE_TAB_INIT_ELEMS, FIXTURE_TAB_INIT_ELEMS));
    TASK_CHECK(guest_table_size(&pair.a) == FIXTURE_TAB_INIT_ELEMS);
    TASK_CHECK(guest_table_size(&pair.b) == FIXTURE_TAB_INIT_ELEMS);

    // Slot 0 came from the active element segment; slot 1 is written at
    // runtime through the guest table.set wrapper. Both name the marker.
    TASK_CHECK(table_call_marker(&pair.a, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_slot_is_marker_fn(&pair.a, 0));
    TASK_CHECK(call_void_with_arg(pair.a.tab_mark, 1));
    TASK_CHECK(table_call_marker(&pair.a, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_slot_is_marker_fn(&pair.a, 1));
    TASK_CHECK(table_call_marker(&pair.b, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);

    // A grows by 2 with the marker fill: 2 -> 4.
    ret = call_i32_with_arg(pair.a.tab_grow, 2, &call_rc);
    contract_step("table.grow(delta=2; module_max_elements=8)", 0, "grow_return", ret, 2);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    TASK_CHECK(guest_table_size(&pair.a) == 4);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(4, FIXTURE_TAB_INIT_ELEMS));
    for (i = 0; i < 4; ++i) {
        TASK_CHECK(table_call_marker(&pair.a, i, &marker_value));
        TASK_CHECK(marker_value == MARKER_VALUE_A);
        TASK_CHECK(table_slot_is_marker_fn(&pair.a, i));
    }

    // A grows by 4: 4 -> 8, exactly the module-declared maximum. New slots
    // carry the grow fill (the marker reference); old slots survive realloc.
    ret = call_i32_with_arg(pair.a.tab_grow, 4, &call_rc);
    contract_step("table.grow(delta=4; reach_module_max)", 0, "grow_return", ret, 4);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 4);
    TASK_CHECK(guest_table_size(&pair.a) == 8);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(8, FIXTURE_TAB_INIT_ELEMS));
    TASK_CHECK(table_call_marker(&pair.a, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 4, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 7, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);

    // Zero growth at the ceiling returns the current element count.
    ret = call_i32_with_arg(pair.a.tab_grow, 0, &call_rc);
    contract_step("table.grow(delta=0; at_module_max)", 0, "grow_return", ret, 8);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 8);
    TASK_CHECK(guest_table_size(&pair.a) == 8);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(8, FIXTURE_TAB_INIT_ELEMS));

    // One more element is past the module declaration: -1, no publication.
    ret = call_i32_with_arg(pair.a.tab_grow, 1, &call_rc);
    contract_step("table.grow(delta=1; request_past_module_max)",
                 FIXTURE_TAB_MAX_ELEMS, "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_table_size(&pair.a) == 8);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(8, FIXTURE_TAB_INIT_ELEMS));
    TASK_CHECK(table_call_marker(&pair.a, 7, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);

    // B's table is independent and unchanged.
    TASK_CHECK(guest_table_size(&pair.b) == FIXTURE_TAB_INIT_ELEMS);
    TASK_CHECK(table_call_marker(&pair.b, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == 10);

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  group "table": shared element quota hit exactly, zero grow and refusal
// ---------------------------------------------------------------------------

static int case_table_shared_quota_exact_top(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result cap_rc, call_rc;
    int32_t ret, marker_value;
    const uint64_t quota = 6; // initial 2 + 2 across A/B, room for A's +2

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    ledger.tab_quota_elems = quota;
    contract_case_begin("table.shared_quota_exact_top_and_zero", &ledger);

    TASK_CHECK(call_void_with_arg(pair.a.tab_mark, 1));
    TASK_CHECK(call_void_with_arg(pair.b.tab_mark, 1));

    cap_rc = set_table_cap(&pair, quota);
    contract_step("m3_SetResourceLimit(TableElements)", quota, "set_result",
                  cap_rc == m3Err_none ? 0 : 1, 0);
    TASK_CHECK(cap_rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(2, 2));

    // A grows by exactly the remaining two elements: usage hits the cap.
    ret = call_i32_with_arg(pair.a.tab_grow, 2, &call_rc);
    contract_step("table.grow(delta=2)", quota, "grow_return", ret, 2);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    TASK_CHECK(guest_table_size(&pair.a) == 4);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(table_call_marker(&pair.a, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 2, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 3, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);

    // Zero grow at the top returns the current size.
    ret = call_i32_with_arg(pair.a.tab_grow, 0, &call_rc);
    contract_step("table.grow(delta=0; at_shared_cap)", quota, "grow_return", ret, 4);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 4);
    TASK_CHECK(guest_table_size(&pair.a) == 4);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == quota);

    // A further element is within the module max but past the shared quota.
    ret = call_i32_with_arg(pair.a.tab_grow, 1, &call_rc);
    contract_step("table.grow(delta=1; shared_quota_full)", quota,
                 "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_table_size(&pair.a) == 4);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(table_call_marker(&pair.a, 3, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(guest_table_size(&pair.b) == 2);
    TASK_CHECK(table_call_marker(&pair.b, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  group "rejection": a legal grow refused by the shared quota leaves the
//  rejected object untouched; the remaining quota then grows the OTHER object
// ---------------------------------------------------------------------------

static int case_reject_memory_cross_object(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result cap_rc, call_rc;
    int32_t ret;
    const uint64_t quota = 3u * 65536u; // both initial pages + one page free

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    ledger.mem_quota_bytes = quota;
    contract_case_begin("rejection.memory_quota_refusal_then_other_grows", &ledger);

    memory_seed_tag(&pair.a);
    memory_seed_tag(&pair.b);

    cap_rc = set_memory_cap(&pair, quota);
    TASK_CHECK(cap_rc == m3Err_none);

    // A asks for TWO new pages (1 -> 3). A's module max is 4, so the
    // instruction is legal at module level; the shared quota only has one
    // page free. The request must be refused before any quota is consumed or
    // any part of A's memory is published.
    ret = call_i32_with_arg(pair.a.mem_grow, 2, &call_rc);
    contract_step("memory.grow(delta=2; module_max=4)", quota,
                 "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_mem_pages(&pair.a) == 1);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(memory_tag_present(&pair.a));

    // The still-available one page belongs to the shared runtime: grow B by
    // exactly one page and it must succeed, returning B's old size (1).
    ret = call_i32_with_arg(pair.b.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; other_module_B)", quota,
                 "grow_return", ret, 1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 1);
    TASK_CHECK(guest_mem_pages(&pair.b) == 2);
    TASK_CHECK(m3_GetMemorySize(pair.b.module, 0) == 2 * ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) == quota);
    TASK_CHECK(memory_tag_present(&pair.b));
    TASK_CHECK(memory_region_is_zero(&pair.b, ledger.page_bytes,
                                     (size_t)ledger.page_bytes));

    // A's history is still intact after B's successful growth.
    TASK_CHECK(memory_tag_present(&pair.a));
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == ledger.page_bytes);
    TASK_CHECK(guest_mem_pages(&pair.a) == 1);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 2));

    pair_teardown(&pair);
    return 0;
}

static int case_reject_table_cross_object(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result cap_rc, call_rc;
    int32_t ret, marker_value;
    const uint64_t quota = 5; // initial 4 elements + one element free

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    ledger.tab_quota_elems = quota;
    contract_case_begin("rejection.table_quota_refusal_then_other_grows", &ledger);

    // Give both tables a second owned slot via the guest table.set path.
    TASK_CHECK(call_void_with_arg(pair.a.tab_mark, 1));
    TASK_CHECK(call_void_with_arg(pair.b.tab_mark, 1));
    TASK_CHECK(table_call_marker(&pair.a, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.b, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);

    cap_rc = set_table_cap(&pair, quota);
    TASK_CHECK(cap_rc == m3Err_none);

    // A asks for two elements (2 -> 4); its module max is 8 so the instruction
    // is legal, but only one shared element remains. Refusal must leave A's
    // size, usage and both existing slots exactly as they were.
    ret = call_i32_with_arg(pair.a.tab_grow, 2, &call_rc);
    contract_step("table.grow(delta=2; module_max=8)", quota,
                 "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_table_size(&pair.a) == 2);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(2, 2));
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(table_call_marker(&pair.a, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_call_marker(&pair.a, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);
    TASK_CHECK(table_slot_is_marker_fn(&pair.a, 0));
    TASK_CHECK(table_slot_is_marker_fn(&pair.a, 1));

    // The one remaining shared element lets B grow by one: success returns
    // B's old size (2), and the new slot obeys the grow fill initialization.
    ret = call_i32_with_arg(pair.b.tab_grow, 1, &call_rc);
    contract_step("table.grow(delta=1; other_module_B)", quota,
                 "grow_return", ret, 2);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    TASK_CHECK(guest_table_size(&pair.b) == 3);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == quota);
    TASK_CHECK(table_call_marker(&pair.b, 0, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);
    TASK_CHECK(table_call_marker(&pair.b, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);
    TASK_CHECK(table_call_marker(&pair.b, 2, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_B);
    TASK_CHECK(table_slot_is_marker_fn(&pair.b, 2));

    // A remains refused and unchanged after B's success.
    TASK_CHECK(guest_table_size(&pair.a) == 2);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) ==
               ledger_table_used(2, 3));
    TASK_CHECK(table_call_marker(&pair.a, 1, &marker_value));
    TASK_CHECK(marker_value == MARKER_VALUE_A);

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  group "rejection": moving a cap below current usage is rejected and leaves
//  the previous cap and all usage untouched
// ---------------------------------------------------------------------------

static int case_reject_setter_below_usage(void)
{
    GrowthPair pair;
    GrowthLedger ledger;
    M3Result rc, call_rc;
    int32_t ret;

    TASK_CHECK(pair_setup(&pair) == 0);
    ledger = ledger_capture(&pair);
    contract_case_begin("rejection.set_limit_below_current_usage", &ledger);

    // Memory cap adjustment: a working cap first, then an attempt to set it
    // below the 128 KiB currently occupied by the two initial memories.
    rc = set_memory_cap(&pair, 4u * 65536u);
    TASK_CHECK(rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == 4u * 65536u);

    rc = set_memory_cap(&pair, 2u * 65536u - 1u);
    contract_step("m3_SetResourceLimit(MemoryBytes=used-1)", 2u * 65536u - 1u,
                 "set_result", rc == m3Err_resourceLimitBelowUsage ? 0 : 1, 0);
    TASK_CHECK(rc == m3Err_resourceLimitBelowUsage);
    // The rejected adjustment must not replace the previous cap.
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) == 4u * 65536u);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));

    // A cap exactly equal to current usage is accepted; growth then has no room.
    rc = set_memory_cap(&pair, ledger_memory_used(&ledger, 1, 1));
    TASK_CHECK(rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));
    ret = call_i32_with_arg(pair.a.mem_grow, 0, &call_rc);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 1);
    ret = call_i32_with_arg(pair.a.mem_grow, 1, &call_rc);
    contract_step("memory.grow(delta=1; cap==usage)",
                 ledger_memory_used(&ledger, 1, 1), "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(m3_GetMemorySize(pair.a.module, 0) == ledger.page_bytes);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_MemoryBytes) ==
               ledger_memory_used(&ledger, 1, 1));

    // Table cap adjustment: the same below-usage rule for element counts.
    rc = set_table_cap(&pair, 6);
    TASK_CHECK(rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == 6);

    rc = set_table_cap(&pair, 3); // current table usage is 2 + 2 = 4
    contract_step("m3_SetResourceLimit(TableElements=3<used4)", 3,
                 "set_result", rc == m3Err_resourceLimitBelowUsage ? 0 : 1, 0);
    TASK_CHECK(rc == m3Err_resourceLimitBelowUsage);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == 6);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == 4);

    rc = set_table_cap(&pair, 4); // exactly current usage
    TASK_CHECK(rc == m3Err_none);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, c_m3Limit_TableElements) == 4);
    ret = call_i32_with_arg(pair.a.tab_grow, 0, &call_rc);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == 2);
    ret = call_i32_with_arg(pair.a.tab_grow, 1, &call_rc);
    contract_step("table.grow(delta=1; cap==usage)", 4, "grow_failure_result", ret, -1);
    TASK_CHECK(call_rc == m3Err_none);
    TASK_CHECK(ret == (int32_t)-1);
    TASK_CHECK(guest_table_size(&pair.a) == 2);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, c_m3Limit_TableElements) == 4);

    // Unknown limit keys are rejected and report zero usage/limit.
    rc = m3_SetResourceLimit(pair.runtime, (M3ResourceLimit)99, 1);
    TASK_CHECK(rc == m3Err_unknownResourceLimit);
    TASK_CHECK(m3_GetResourceLimit(pair.runtime, (M3ResourceLimit)99) == 0);
    TASK_CHECK(m3_GetResourceUsage(pair.runtime, (M3ResourceLimit)99) == 0);

    pair_teardown(&pair);
    return 0;
}

// ---------------------------------------------------------------------------
//  registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    { "memory",    "memory_declared_max_boundary",      case_memory_declared_max },
    { "memory",    "memory_shared_quota_exact_top",     case_memory_shared_quota_exact_top },
    { "table",     "table_declared_max_boundary",       case_table_declared_max },
    { "table",     "table_shared_quota_exact_top",      case_table_shared_quota_exact_top },
    { "rejection", "memory_quota_refusal_cross_object", case_reject_memory_cross_object },
    { "rejection", "table_quota_refusal_cross_object",  case_reject_table_cross_object },
    { "rejection", "limit_setter_below_usage",          case_reject_setter_below_usage },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
