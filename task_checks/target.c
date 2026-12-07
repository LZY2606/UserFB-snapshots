/*
 * task_checks/target.c
 *
 * Acceptance model for the opt-in mpack_tree_t nesting depth limit
 * (mpack_tree_set_depth_limit()).
 *
 * The file is linked together with task_review/driver.c (which provides
 * main() and the normal/boundary/compatibility group runner). Every content
 * assertion goes through TASK_CHECK from task_review/check.h, and the three
 * groups are registered through task_cases[]/task_case_count below.
 *
 * The small model is generated in C from a fixed seed: independent,
 * depth-annotated array and map trees are built first, then encoded with the
 * ordinary mpack_writer API. The encoded bytes are fed back through streaming
 * trees under several zero-read/short-read schedules and compared with the
 * in-memory model (structure, annotated depth and exact message size).
 */

#include "../task_review/check.h"

#include "mpack/mpack.h"

/* Repository allocator test interface (test/unit/src/test-system.c), linked
 * in by task_checks/run.sh for the target build. It provides counting
 * allocators test_malloc()/test_free() and the total/active counters. */
#include "test-system.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * test-system.c routes its TEST_TRUE() checks through the unit test
 * framework's test_true_impl(), which is not linked into the task_review
 * driver. Provide a small implementation that aborts on a real allocator
 * contract violation (none are expected: all mpack allocations are
 * non-zero and the failure simulator is never armed).
 */
void test_true_impl(bool result, const char* file, int line, const char* format, ...) {
    if (!result) {
        va_list ap;
        va_start(ap, format);
        fprintf(stderr, "task target allocator check failed at %s:%d: ", file, line);
        vfprintf(stderr, format, ap);
        fputc('\n', stderr);
        va_end(ap);
        abort();
    }
}

/* ======================================================================
 * Fixed-seed depth-annotated model
 * ====================================================================== */

#define TASK_SEED 0x5EED2026u
#define TASK_MODEL_COUNT 8
#define TASK_MODEL_MAX_DEPTH 4
#define TASK_ENCODE_CAP (1u << 15)

typedef enum {
    MDL_LEAF = 0,
    MDL_ARRAY = 1,
    MDL_MAP = 2,
} mdl_kind_t;

typedef struct mdl_node {
    mdl_kind_t kind;
    size_t depth;          /* annotated container depth; root container = 1, leaf = 0 */
    uint64_t value;        /* leaf value */
    size_t count;          /* array elements or map pairs */
    struct mdl_node** items; /* array: elements; map: values */
    uint64_t* keys;        /* map keys (count) */
} mdl_node;

typedef struct {
    char name[24];
    mdl_node* model;
    uint8_t* bytes;
    size_t size;
    size_t max_depth;
} sample_t;

static uint32_t g_rng_state;

static uint32_t rng_u32(void) {
    /* xorshift-ish LCG; fixed seed makes the model reproducible. */
    g_rng_state = g_rng_state * 1664525u + 1013904223u;
    return g_rng_state;
}

static void rng_seed(uint32_t seed) {
    g_rng_state = seed;
}

static mdl_node* mdl_alloc(mdl_kind_t kind, size_t depth) {
    mdl_node* n = (mdl_node*)calloc(1, sizeof(*n));
    n->kind = kind;
    n->depth = (kind == MDL_LEAF) ? 0 : depth;
    return n;
}

/* Recursively generates one node. Container depths are numbered from the
 * message root (the root is generated separately at depth 1). */
static mdl_node* mdl_gen(size_t depth, size_t max_depth, mdl_kind_t kind) {
    mdl_node* n = mdl_alloc(kind, depth);

    if (kind == MDL_LEAF) {
        n->value = rng_u32() % 100000u;
        return n;
    }

    /* Keep the model small (width 0..3). At the deepest allowed layer,
     * force an empty container half the time so the model itself covers
     * empty containers sitting exactly at the depth limit. */
    size_t width = rng_u32() % 4;
    if (depth >= max_depth && (rng_u32() & 1u))
        width = 0;
    n->count = width;

    if (kind == MDL_ARRAY) {
        if (width != 0)
            n->items = (mdl_node**)calloc(width, sizeof(*n->items));
        for (size_t i = 0; i < width; ++i) {
            mdl_kind_t child_kind;
            if (depth >= max_depth) {
                child_kind = MDL_LEAF;
            } else {
                uint32_t r = rng_u32() % 10;
                child_kind = (r < 4) ? MDL_LEAF : (r < 7) ? MDL_ARRAY : MDL_MAP;
            }
            n->items[i] = mdl_gen(depth + 1, max_depth, child_kind);
        }
    } else {
        if (width != 0) {
            n->keys = (uint64_t*)calloc(width, sizeof(*n->keys));
            n->items = (mdl_node**)calloc(width, sizeof(*n->items));
        }
        for (size_t i = 0; i < width; ++i) {
            n->keys[i] = (uint64_t)(rng_u32() % 256u);
            mdl_kind_t value_kind;
            if (depth >= max_depth) {
                value_kind = MDL_LEAF;
            } else {
                uint32_t r = rng_u32() % 10;
                value_kind = (r < 4) ? MDL_LEAF : (r < 7) ? MDL_ARRAY : MDL_MAP;
            }
            n->items[i] = mdl_gen(depth + 1, max_depth, value_kind);
        }
    }
    return n;
}

static size_t mdl_max_depth(const mdl_node* n) {
    size_t d = n->depth;
    if (n->kind != MDL_LEAF) {
        for (size_t i = 0; i < n->count; ++i) {
            size_t child = mdl_max_depth(n->items[i]);
            if (child > d)
                d = child;
        }
    }
    return d;
}

static void mdl_free(mdl_node* n) {
    if (n == NULL)
        return;
    if (n->kind != MDL_LEAF) {
        for (size_t i = 0; i < n->count; ++i)
            mdl_free(n->items[i]);
        free(n->items);
        free(n->keys);
    }
    free(n);
}

static void mdl_encode(const mdl_node* n, mpack_writer_t* w) {
    if (n->kind == MDL_LEAF) {
        mpack_write_u32(w, (uint32_t)n->value);
    } else if (n->kind == MDL_ARRAY) {
        mpack_start_array(w, (uint32_t)n->count);
        for (size_t i = 0; i < n->count; ++i)
            mdl_encode(n->items[i], w);
        mpack_finish_array(w);
    } else {
        mpack_start_map(w, (uint32_t)n->count);
        for (size_t i = 0; i < n->count; ++i) {
            mpack_write_u32(w, (uint32_t)n->keys[i]);
            mdl_encode(n->items[i], w);
        }
        mpack_finish_map(w);
    }
}

static int sample_build(const char* name, mdl_node* model, sample_t* out) {
    uint8_t tmp[TASK_ENCODE_CAP];
    mpack_writer_t writer;
    mpack_writer_init(&writer, (char*)tmp, sizeof(tmp));
    mdl_encode(model, &writer);
    size_t used = mpack_writer_buffer_used(&writer);
    mpack_error_t err = mpack_writer_destroy(&writer);
    if (err != mpack_ok || used == 0) {
        fprintf(stderr, "model sample %s encode failed: %d\n", name, (int)err);
        return 1;
    }
    out->bytes = (uint8_t*)malloc(used);
    if (out->bytes == NULL)
        return 1;
    memcpy(out->bytes, tmp, used);
    snprintf(out->name, sizeof(out->name), "%s", name);
    out->model = model;
    out->size = used;
    out->max_depth = mdl_max_depth(model);
    return 0;
}

static void sample_free(sample_t* s) {
    mdl_free(s->model);
    free(s->bytes);
    s->model = NULL;
    s->bytes = NULL;
    s->size = 0;
}

/* Builds the fixed-seed corpus: alternating array/map roots. */
static int build_seed_set(sample_t* set, size_t count) {
    rng_seed(TASK_SEED);
    for (size_t i = 0; i < count; ++i) {
        mdl_kind_t root_kind = ((i & 1u) != 0) ? MDL_MAP : MDL_ARRAY;
        mdl_node* root = mdl_gen(1, TASK_MODEL_MAX_DEPTH, root_kind);
        char name[24];
        snprintf(name, sizeof(name), "seed%02zu-%s", i, root_kind == MDL_MAP ? "map" : "arr");
        if (sample_build(name, root, &set[i]) != 0) {
            mdl_free(root);
            return 1;
        }
    }
    return 0;
}

/* Recursively compares a parsed tree against the annotated model. `depth` is
 * the container level of `node` when it is a container (root = 1). */
static int verify_model(mpack_node_t node, const mdl_node* m, size_t depth) {
    if (m->kind == MDL_LEAF) {
        TASK_CHECK(mpack_node_type(node) == mpack_type_uint);
        TASK_CHECK(mpack_node_u64(node) == m->value);
        return 0;
    }

    if (m->kind == MDL_ARRAY) {
        TASK_CHECK(mpack_node_type(node) == mpack_type_array);
        TASK_CHECK(m->depth == depth); /* the parser's depth agrees with the annotation */
        TASK_CHECK(mpack_node_array_length(node) == m->count);
        for (size_t i = 0; i < m->count; ++i) {
            if (verify_model(mpack_node_array_at(node, i), m->items[i], depth + 1) != 0)
                return 1;
        }
        return 0;
    }

    /* MDL_MAP */
    TASK_CHECK(mpack_node_type(node) == mpack_type_map);
    TASK_CHECK(m->depth == depth);
    TASK_CHECK(mpack_node_map_count(node) == m->count);
    for (size_t i = 0; i < m->count; ++i) {
        mpack_node_t key = mpack_node_map_key_at(node, i);
        mpack_node_t value = mpack_node_map_value_at(node, i);
        TASK_CHECK(mpack_node_u64(key) == m->keys[i]);
        if (verify_model(value, m->items[i], depth + 1) != 0)
            return 1;
    }
    return 0;
}

static void mdl_dump(const mdl_node* n, int indent) {
    for (int i = 0; i < indent; ++i)
        putchar(' ');
    if (n->kind == MDL_LEAF) {
        printf("leaf value=%llu\n", (unsigned long long)n->value);
    } else {
        printf("%s depth=%zu count=%zu\n",
                n->kind == MDL_ARRAY ? "array" : "map", n->depth, n->count);
        if (n->kind == MDL_MAP) {
            for (size_t i = 0; i < n->count; ++i) {
                for (int j = 0; j < indent + 2; ++j)
                    putchar(' ');
                printf("key=%llu ->\n", (unsigned long long)n->keys[i]);
                mdl_dump(n->items[i], indent + 4);
            }
        } else {
            for (size_t i = 0; i < n->count; ++i)
                mdl_dump(n->items[i], indent + 2);
        }
    }
}

/* ======================================================================
 * Chunked / zero-read streaming harness
 * ====================================================================== */

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t pos;
    size_t step;          /* max bytes returned per read when no script entry */
    const size_t* script; /* optional per-read chunk sizes; 0 means a suspend */
    size_t script_len;
    size_t script_pos;
    size_t reads;
    size_t zeros;
} chunk_t;

static size_t chunk_read(mpack_tree_t* tree, char* dst, size_t count) {
    chunk_t* c = (chunk_t*)mpack_tree_context(tree);
    c->reads++;

    size_t want;
    if (c->script != NULL && c->script_pos < c->script_len) {
        want = c->script[c->script_pos++];
        if (want == 0) {
            /* Temporary no-data signal: try_parse must suspend without an
             * error and resume with the stack and bytes intact. */
            c->zeros++;
            return 0;
        }
    } else {
        want = c->step;
    }

    if (want > count)
        want = count;
    size_t available = c->len - c->pos;
    if (want > available)
        want = available;
    if (want == 0)
        return 0; /* clean EOF */

    memcpy(dst, c->data + c->pos, want);
    c->pos += want;
    return want;
}

typedef struct {
    int completed;
    int failed;
    mpack_error_t error;
    size_t try_calls;
    size_t read_calls;
    size_t zero_reads;
    size_t tree_size;
} probe_t;

/* Drives try_parse until the first terminal stage (complete or error).
 * Returns 0 on a terminal stage, 1 if the call budget was exhausted. */
static int drive_try(mpack_tree_t* tree, probe_t* out) {
    memset(out, 0, sizeof(*out));
    out->error = mpack_ok;
    for (size_t i = 0; i < 200000; ++i) {
        out->try_calls++;
        if (mpack_tree_try_parse(tree)) {
            out->completed = 1;
            out->tree_size = mpack_tree_size(tree);
            return 0;
        }
        mpack_error_t err = mpack_tree_error(tree);
        if (err != mpack_ok) {
            out->failed = 1;
            out->error = err;
            return 0;
        }
    }
    return 1;
}

typedef struct {
    const char* name;
    size_t step;
    const size_t* script;
    size_t script_len;
} sched_t;

static const size_t SCH_ZERO2[] = {0, 0};
static const size_t SCH_ALT[] = {0, 1, 0, 1, 0, 1, 0, 1};

static const sched_t SCHEDS[] = {
    {"one-batch",   SIZE_MAX, NULL, 0},
    {"short-1",     1,        NULL, 0},
    {"short-2",     2,        NULL, 0},
    {"short-3",     3,        NULL, 0},
    {"short-8",     8,        NULL, 0},
    {"zero-then-1", 1,        SCH_ZERO2, sizeof(SCH_ZERO2) / sizeof(SCH_ZERO2[0])},
    {"zero-alt",    1,        SCH_ALT,  sizeof(SCH_ALT)  / sizeof(SCH_ALT[0])},
};
#define SCHED_COUNT (sizeof(SCHEDS) / sizeof(SCHEDS[0]))

/* Runs one sample under one schedule with the given depth limit. When the
 * sample carries a model and completes, the tree is compared to it. The
 * tree is always destroyed here; TASK_CHECK failures return 1. */
static int probe_message(const sample_t* s, size_t depth_limit,
                         size_t node_limit, const sched_t* sch, probe_t* out) {
    chunk_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.data = s->bytes;
    ch.len = s->size;
    ch.step = sch->step;
    ch.script = sch->script;
    ch.script_len = sch->script_len;

    mpack_tree_t tree;
    mpack_tree_init_stream(&tree, chunk_read, &ch, SIZE_MAX, node_limit);
    if (depth_limit != SIZE_MAX)
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, depth_limit) == true);

    TASK_CHECK(drive_try(&tree, out) == 0);
    out->read_calls = ch.reads;
    out->zero_reads = ch.zeros;

    if (out->completed) {
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(out->tree_size == s->size);
        if (s->model != NULL)
            TASK_CHECK(verify_model(mpack_tree_root(&tree), s->model, 1) == 0);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    } else {
        TASK_CHECK(out->failed);
        TASK_CHECK(out->error == mpack_error_too_big);
        /* After a depth rejection the tree is permanently errored: another
         * try_parse must not look like a pending "need more input". */
        TASK_CHECK(mpack_tree_try_parse(&tree) == false);
        TASK_CHECK(mpack_tree_error(&tree) == out->error);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_error_too_big);
    }
    return 0;
}

/* Blocking parse over a short-read stream (no zero callbacks, matching the
 * blocking read contract that a read returns at least one byte). */
static int blocking_verify(const sample_t* s, size_t depth_limit, size_t step) {
    chunk_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.data = s->bytes;
    ch.len = s->size;
    ch.step = step;

    mpack_tree_t tree;
    mpack_tree_init_stream(&tree, chunk_read, &ch, SIZE_MAX, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&tree, depth_limit) == true);
    mpack_tree_parse(&tree);
    TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
    TASK_CHECK(mpack_tree_size(&tree) == s->size);
    TASK_CHECK(verify_model(mpack_tree_root(&tree), s->model, 1) == 0);
    TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    return 0;
}

/* ======================================================================
 * Writer-built boundary samples (every byte below comes from mpack writer)
 * ====================================================================== */

/*
 * Encodes `levels` nested single-child arrays. If empty_last is true the
 * innermost container is an empty array (adding one more depth layer);
 * otherwise the innermost array holds a u32 leaf. Returns the encoded size.
 */
static size_t enc_array_chain(uint8_t* buf, size_t cap, size_t levels,
                              int empty_last, uint32_t leaf) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)buf, cap);
    for (size_t i = 0; i < levels; ++i)
        mpack_start_array(&w, 1);
    if (empty_last) {
        mpack_start_array(&w, 0);
        mpack_finish_array(&w);
    } else {
        mpack_write_u32(&w, leaf);
    }
    for (size_t i = 0; i < levels; ++i)
        mpack_finish_array(&w);
    size_t used = mpack_writer_buffer_used(&w);
    mpack_error_t err = mpack_writer_destroy(&w);
    TASK_CHECK(err == mpack_ok);
    return used;
}

/* Encodes M1{0: M2{1: M3{}}} — three nested maps, deepest empty.
 * Wire bytes: 81 00 81 01 80 (depth 3). */
static size_t enc_empty_map_chain(uint8_t* buf, size_t cap) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)buf, cap);
    mpack_start_map(&w, 1);
    mpack_write_u32(&w, 0);
    mpack_start_map(&w, 1);
    mpack_write_u32(&w, 1);
    mpack_start_map(&w, 0);
    mpack_finish_map(&w);
    mpack_finish_map(&w);
    mpack_finish_map(&w);
    size_t used = mpack_writer_buffer_used(&w);
    mpack_error_t err = mpack_writer_destroy(&w);
    TASK_CHECK(err == mpack_ok);
    return used;
}

/* Structural checks for the mixed payload record used by the compatibility
 * group. Depth shape: root map(1) -> "c" array(2) -> [1] map(3) -> "d"
 * array(4) -> 40-byte string leaf. */
static int check_mixed_root(mpack_node_t root) {
    static const char long40[] = "0123456789012345678901234567890123456789";
    char tmp[64];

    TASK_CHECK(mpack_node_type(root) == mpack_type_map);
    TASK_CHECK(mpack_node_map_count(root) == 3);

    mpack_node_t a = mpack_node_map_cstr(root, "a");
    TASK_CHECK(mpack_node_type(a) == mpack_type_nil);

    mpack_node_t b = mpack_node_map_cstr(root, "b");
    TASK_CHECK(mpack_node_type(b) == mpack_type_bool);
    TASK_CHECK(mpack_node_bool(b) == true);

    mpack_node_t c = mpack_node_map_cstr(root, "c");
    TASK_CHECK(mpack_node_type(c) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(c) == 2);

    mpack_node_t hello = mpack_node_array_at(c, 0);
    mpack_node_copy_cstr(hello, tmp, sizeof(tmp));
    TASK_CHECK(strcmp(tmp, "hello") == 0);

    mpack_node_t mid = mpack_node_array_at(c, 1);
    TASK_CHECK(mpack_node_type(mid) == mpack_type_map);
    TASK_CHECK(mpack_node_map_count(mid) == 1);

    mpack_node_t d = mpack_node_map_cstr(mid, "d");
    TASK_CHECK(mpack_node_type(d) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(d) == 1);

    mpack_node_t deep = mpack_node_array_at(d, 0);
    mpack_node_copy_cstr(deep, tmp, sizeof(tmp));
    TASK_CHECK(strcmp(tmp, long40) == 0);
    return 0;
}

/* ======================================================================
 * Group: normal — model round-trip and schedule equivalence
 * ====================================================================== */

static int case_normal_seeded_model(void) {
    sample_t set[TASK_MODEL_COUNT];
    memset(set, 0, sizeof(set));
    TASK_CHECK(build_seed_set(set, TASK_MODEL_COUNT) == 0);

    /* Fixed seed must reproduce byte-identical annotated trees. */
    rng_seed(TASK_SEED);
    mdl_node* dup_root = mdl_gen(1, TASK_MODEL_MAX_DEPTH, MDL_ARRAY);
    sample_t dup;
    memset(&dup, 0, sizeof(dup));
    TASK_CHECK(sample_build("dup", dup_root, &dup) == 0);
    TASK_CHECK(dup.size == set[0].size);
    TASK_CHECK(dup.max_depth == set[0].max_depth);
    TASK_CHECK(memcmp(dup.bytes, set[0].bytes, dup.size) == 0);
    sample_free(&dup);

    size_t array_roots = 0, map_roots = 0, deepest = 0;
    for (size_t i = 0; i < TASK_MODEL_COUNT; ++i) {
        sample_t* s = &set[i];
        if (s->model->kind == MDL_ARRAY)
            ++array_roots;
        else
            ++map_roots;
        if (s->max_depth > deepest)
            deepest = s->max_depth;

        printf("MODEL %s bytes=%zu annotated_depth=%zu\n", s->name, s->size, s->max_depth);
        mdl_dump(s->model, 2);

        /* Default configuration (no depth setter call): existing behavior,
         * byte-for-byte structure and exact message size. */
        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)s->bytes, s->size);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == s->size);
        TASK_CHECK(verify_model(mpack_tree_root(&tree), s->model, 1) == 0);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    TASK_CHECK(array_roots >= 2 && map_roots >= 2);
    TASK_CHECK(deepest >= 3); /* the seeded model reaches the deep boundary */

    for (size_t i = 0; i < TASK_MODEL_COUNT; ++i)
        sample_free(&set[i]);
    return 0;
}

static int case_normal_schedule_equivalence(void) {
    sample_t set[TASK_MODEL_COUNT];
    memset(set, 0, sizeof(set));
    TASK_CHECK(build_seed_set(set, TASK_MODEL_COUNT) == 0);

    /* Same legal message under every zero-read/short-read arrangement must
     * reach the same complete stage with the same tree and exact size. */
    for (size_t i = 0; i < TASK_MODEL_COUNT; ++i) {
        size_t sizes[SCHED_COUNT];
        for (size_t q = 0; q < SCHED_COUNT; ++q) {
            probe_t out;
            TASK_CHECK(probe_message(&set[i], set[i].max_depth, SIZE_MAX,
                                     &SCHEDS[q], &out) == 0);
            TASK_CHECK(out.completed);
            TASK_CHECK(!out.failed);
            TASK_CHECK(out.tree_size == set[i].size);
            sizes[q] = out.tree_size;
            printf("SCHED %s %-13s calls=%3zu reads=%4zu zeros=%2zu size=%zu\n",
                    set[i].name, SCHEDS[q].name, out.try_calls,
                    out.read_calls, out.zero_reads, out.tree_size);
        }
        for (size_t q = 1; q < SCHED_COUNT; ++q)
            TASK_CHECK(sizes[q] == sizes[0]);

        /* Blocking parse with short reads must agree as well. */
        TASK_CHECK(blocking_verify(&set[i], set[i].max_depth, 1) == 0);
        TASK_CHECK(blocking_verify(&set[i], set[i].max_depth, 3) == 0);
    }

    /* The same over-depth message must reach the same rejection stage
     * (too_big) under every schedule; no schedule may leave it pending. */
    uint8_t over_buf[64];
    size_t over_n = enc_array_chain(over_buf, sizeof(over_buf), 4, 0, 7);
    TASK_CHECK(over_n == 5); /* 91 91 91 91 07 */
    sample_t over;
    memset(&over, 0, sizeof(over));
    over.name[0] = '\0';
    over.bytes = over_buf;
    over.size = over_n;
    over.max_depth = 4;

    for (size_t q = 0; q < SCHED_COUNT; ++q) {
        probe_t out;
        TASK_CHECK(probe_message(&over, 3, SIZE_MAX, &SCHEDS[q], &out) == 0);
        printf("REJECT depth4 limit3 %-13s calls=%3zu reads=%4zu zeros=%2zu error=%d\n",
                SCHEDS[q].name, out.try_calls, out.read_calls, out.zero_reads,
                (int)out.error);
        TASK_CHECK(!out.completed);
        TASK_CHECK(out.failed);
        TASK_CHECK(out.error == mpack_error_too_big);
    }

    for (size_t i = 0; i < TASK_MODEL_COUNT; ++i)
        sample_free(&set[i]);
    return 0;
}

/* Several independent model messages concatenated into one data tree: each
 * repeated parse restarts depth counting from the root and publishes the
 * next tree with its own exact size. */
static int case_normal_multi_message_reset(void) {
    enum { N = 4 };
    sample_t set[N];
    memset(set, 0, sizeof(set));
    /* build_seed_set builds TASK_MODEL_COUNT samples; rebuild just the first
     * N by using the same seed sequence and taking the first N. */
    TASK_CHECK(build_seed_set(set, N) == 0);

    static uint8_t blob[65536];
    size_t total = 0;
    for (size_t i = 0; i < N; ++i) {
        TASK_CHECK(total + set[i].size <= sizeof(blob));
        memcpy(blob + total, set[i].bytes, set[i].size);
        total += set[i].size;
    }

    mpack_tree_t tree;
    mpack_tree_init_data(&tree, (const char*)blob, total);
    TASK_CHECK(mpack_tree_set_depth_limit(&tree, TASK_MODEL_MAX_DEPTH) == true);

    for (size_t i = 0; i < N; ++i) {
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == set[i].size);
        TASK_CHECK(verify_model(mpack_tree_root(&tree), set[i].model, 1) == 0);
        /* The limit remains set and is accepted again after a complete tree. */
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, TASK_MODEL_MAX_DEPTH) == true);
    }
    TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);

    for (size_t i = 0; i < N; ++i)
        sample_free(&set[i]);
    return 0;
}

/* ======================================================================
 * Group: boundary — limit edges, independent old limits, reset and refusal
 * ====================================================================== */

static int case_boundary_empty_at_limit(void) {
    uint8_t buf[256];

    /* Array: A1{A2{A3{}}} — the layer-3 container is empty and sits exactly
     * at limit 3; limit 2 must reject it. */
    size_t n = enc_array_chain(buf, sizeof(buf), 2, 1, 0);
    TASK_CHECK(n == 3);
    TASK_CHECK(buf[0] == 0x91 && buf[1] == 0x91 && buf[2] == 0x90);

    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    mpack_node_t root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_type(root) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(root) == 1);
    mpack_node_t a1 = mpack_node_array_at(root, 0);
    TASK_CHECK(mpack_node_array_length(a1) == 1);
    mpack_node_t a3 = mpack_node_array_at(a1, 0);
    TASK_CHECK(mpack_node_type(a3) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(a3) == 0); /* empty at the limit layer */
    TASK_CHECK(mpack_tree_size(&t) == n);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 2) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big); /* root container at depth 1 */
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* Map: M1{0: M2{1: M3{}}} — deepest empty map at layer 3. */
    n = enc_empty_map_chain(buf, sizeof(buf));
    TASK_CHECK(n == 5);
    TASK_CHECK(buf[0] == 0x81 && buf[1] == 0x00 && buf[2] == 0x81 &&
               buf[3] == 0x01 && buf[4] == 0x80);

    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_type(root) == mpack_type_map);
    TASK_CHECK(mpack_node_map_count(root) == 1);
    TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(root, 0)) == 0);
    mpack_node_t m1 = mpack_node_map_value_at(root, 0);
    TASK_CHECK(mpack_node_type(m1) == mpack_type_map);
    TASK_CHECK(mpack_node_map_count(m1) == 1);
    TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(m1, 0)) == 1);
    mpack_node_t m3 = mpack_node_map_value_at(m1, 0);
    TASK_CHECK(mpack_node_type(m3) == mpack_type_map);
    TASK_CHECK(mpack_node_map_count(m3) == 0); /* empty map at the limit layer */
    TASK_CHECK(mpack_tree_size(&t) == n);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 2) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* Limit 1 accepts an empty root container (root is exactly layer 1). */
    uint8_t one[8];
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)one, sizeof(one));
    mpack_start_array(&w, 0);
    mpack_finish_array(&w);
    size_t one_n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(one_n == 1 && one[0] == 0x90);
    mpack_tree_init_data(&t, (const char*)one, one_n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    TASK_CHECK(mpack_node_array_length(mpack_tree_root(&t)) == 0);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    /* Limit 0 accepts root scalars of every common kind. */
    struct scalar_case { const char* label; uint8_t bytes[16]; size_t n; mpack_type_t kind; uint64_t value; };
    struct scalar_case scalars[4];
    memset(scalars, 0, sizeof(scalars));

    mpack_writer_init(&w, (char*)scalars[0].bytes, sizeof(scalars[0].bytes));
    mpack_write_u32(&w, 42);
    scalars[0].n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    scalars[0].kind = mpack_type_uint; scalars[0].value = 42;

    mpack_writer_init(&w, (char*)scalars[1].bytes, sizeof(scalars[1].bytes));
    mpack_write_bool(&w, true);
    scalars[1].n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    scalars[1].kind = mpack_type_bool;

    mpack_writer_init(&w, (char*)scalars[2].bytes, sizeof(scalars[2].bytes));
    mpack_write_nil(&w);
    scalars[2].n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    scalars[2].kind = mpack_type_nil;

    mpack_writer_init(&w, (char*)scalars[3].bytes, sizeof(scalars[3].bytes));
    mpack_write_cstr(&w, "ok");
    scalars[3].n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    scalars[3].kind = mpack_type_str;

    for (size_t i = 0; i < 4; ++i) {
        mpack_tree_init_data(&t, (const char*)scalars[i].bytes, scalars[i].n);
        TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == true);
        mpack_tree_parse(&t);
        TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
        mpack_node_t r2 = mpack_tree_root(&t);
        TASK_CHECK(mpack_node_type(r2) == scalars[i].kind);
        if (scalars[i].kind == mpack_type_uint)
            TASK_CHECK(mpack_node_u64(r2) == scalars[i].value);
        if (scalars[i].kind == mpack_type_bool)
            TASK_CHECK(mpack_node_bool(r2) == true);
        if (scalars[i].kind == mpack_type_str) {
            char tmp[16];
            mpack_node_copy_cstr(r2, tmp, sizeof(tmp));
            TASK_CHECK(strcmp(tmp, "ok") == 0);
        }
        TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);
    }

    /* SIZE_MAX revokes the new limit: a depth-12 chain parses and the parse
     * stack grows beyond its inline initial capacity as in the old behavior. */
    uint8_t deep[128];
    size_t dn = enc_array_chain(deep, sizeof(deep), 12, 0, 7);
    mpack_tree_init_data(&t, (const char*)deep, dn);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 2) == true);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, SIZE_MAX) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    mpack_node_t node = mpack_tree_root(&t);
    for (int i = 0; i < 12; ++i) {
        TASK_CHECK(mpack_node_array_length(node) == 1);
        node = mpack_node_array_at(node, 0);
    }
    TASK_CHECK(mpack_node_u64(node) == 7);
    TASK_CHECK(t.parser.stack_owned == true);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    return 0;
}

static int case_boundary_wide_shallow_limits(void) {
    static uint8_t wbuf[16384];

    /* Shallow but wide: a depth-1 array of 2000 integers. */
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)wbuf, sizeof(wbuf));
    mpack_start_array(&w, 2000);
    for (uint32_t i = 0; i < 2000; ++i)
        mpack_write_u16(&w, (uint16_t)i);
    mpack_finish_array(&w);
    size_t wn = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(wn > 5000 && wn < sizeof(wbuf));

    /* Depth limit is generous (8); the node limit is the one that fires. */
    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)wbuf, wn);
    mpack_tree_set_limits(&t, SIZE_MAX, 128);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 8) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* With the node limit removed the same shallow wide tree is fully read. */
    mpack_tree_init_data(&t, (const char*)wbuf, wn);
    mpack_tree_set_limits(&t, SIZE_MAX, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 8) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    mpack_node_t root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_type(root) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(root) == 2000);
    TASK_CHECK(mpack_node_u64(mpack_node_array_at(root, 0)) == 0);
    TASK_CHECK(mpack_node_u64(mpack_node_array_at(root, 256)) == 256);
    TASK_CHECK(mpack_node_u64(mpack_node_array_at(root, 1999)) == 1999);
    TASK_CHECK(mpack_tree_size(&t) == wn);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    /* Depth exactly at the root (1) still lets the independent node limit
     * reject the wide tree. */
    mpack_tree_init_data(&t, (const char*)wbuf, wn);
    mpack_tree_set_limits(&t, SIZE_MAX, 128);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* And a tight depth limit rejects the same wide root even with the node
     * limit wide open. */
    mpack_tree_init_data(&t, (const char*)wbuf, wn);
    mpack_tree_set_limits(&t, SIZE_MAX, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* Shallow wide map: 300 pairs => 600 child nodes, hits the node limit. */
    mpack_writer_init(&w, (char*)wbuf, sizeof(wbuf));
    mpack_start_map(&w, 300);
    for (uint32_t i = 0; i < 300; ++i) {
        mpack_write_u16(&w, (uint16_t)i);
        mpack_write_u16(&w, (uint16_t)(i + 1));
    }
    mpack_finish_map(&w);
    size_t mn = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);

    mpack_tree_init_data(&t, (const char*)wbuf, mn);
    mpack_tree_set_limits(&t, SIZE_MAX, 256);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 8) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    mpack_tree_init_data(&t, (const char*)wbuf, mn);
    mpack_tree_set_limits(&t, SIZE_MAX, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 8) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_map_count(root) == 300);
    TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(root, 150)) == 150);
    TASK_CHECK(mpack_node_u64(mpack_node_map_value_at(root, 150)) == 151);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    /* The old byte-size limit still executes independently on a stream:
     * a 2000-element declaration far exceeds a 32-byte allowance. */
    chunk_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.data = wbuf;
    ch.len = wn;
    ch.step = 64;
    mpack_tree_t st;
    mpack_tree_init_stream(&st, chunk_read, &ch, 32, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&st, 8) == true);
    mpack_tree_parse(&st);
    TASK_CHECK(mpack_tree_error(&st) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&st) == mpack_error_too_big);

    return 0;
}

/* A legal message sitting exactly at the depth boundary, immediately
 * followed by a shallower message, on the same tree (data and streaming). */
static int case_boundary_boundary_then_shallower(void) {
    uint8_t both[64];

    /* Message A: 91 91 90 — depth exactly 3 with an empty layer-3 array. */
    size_t na = enc_array_chain(both, sizeof(both), 2, 1, 0);
    TASK_CHECK(na == 3);

    /* Message B: 91 2a — depth-1 array containing 42. */
    size_t off = na;
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)both + off, sizeof(both) - off);
    mpack_start_array(&w, 1);
    mpack_write_u32(&w, 42);
    mpack_finish_array(&w);
    size_t nb = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(nb == 2);
    size_t total = na + nb;
    TASK_CHECK(total == 5);

    /* Data tree: two sequential parse() calls, limit stays at 3. */
    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)both, total);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);

    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    TASK_CHECK(mpack_tree_size(&t) == na);
    mpack_node_t root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_array_length(root) == 1);
    mpack_node_t a1 = mpack_node_array_at(root, 0);
    TASK_CHECK(mpack_node_array_length(a1) == 1);
    mpack_node_t empty3 = mpack_node_array_at(a1, 0);
    TASK_CHECK(mpack_node_type(empty3) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(empty3) == 0);

    /* Setter is allowed again after the complete first tree. */
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);

    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    TASK_CHECK(mpack_tree_size(&t) == nb);
    root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_type(root) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(root) == 1);
    TASK_CHECK(mpack_node_u64(mpack_node_array_at(root, 0)) == 42);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    /* Streaming tree, once with 1-byte reads and once with leading zero
     * reads; both messages must parse in order with depth restarted. */
    const sched_t* cfgs[2] = { &SCHEDS[1] /* short-1 */, &SCHEDS[5] /* zero-then-1 */ };
    for (size_t ci = 0; ci < 2; ++ci) {
        chunk_t ch;
        memset(&ch, 0, sizeof(ch));
        ch.data = both;
        ch.len = total;
        ch.step = cfgs[ci]->step;
        ch.script = cfgs[ci]->script;
        ch.script_len = cfgs[ci]->script_len;

        mpack_tree_t st;
        mpack_tree_init_stream(&st, chunk_read, &ch, 1024, 1024);
        TASK_CHECK(mpack_tree_set_depth_limit(&st, 3) == true);

        probe_t p;
        TASK_CHECK(drive_try(&st, &p) == 0);
        TASK_CHECK(p.completed);
        TASK_CHECK(p.tree_size == na);
        mpack_node_t ra = mpack_tree_root(&st);
        TASK_CHECK(mpack_node_array_length(ra) == 1);
        mpack_node_t ra1 = mpack_node_array_at(ra, 0);
        TASK_CHECK(mpack_node_array_length(ra1) == 1);
        TASK_CHECK(mpack_node_array_length(mpack_node_array_at(ra1, 0)) == 0);

        /* Second message on the same stream/tree. */
        TASK_CHECK(drive_try(&st, &p) == 0);
        TASK_CHECK(p.completed);
        TASK_CHECK(p.tree_size == nb);
        mpack_node_t rb = mpack_tree_root(&st);
        TASK_CHECK(mpack_node_array_length(rb) == 1);
        TASK_CHECK(mpack_node_u64(mpack_node_array_at(rb, 0)) == 42);

        TASK_CHECK(mpack_tree_destroy(&st) == mpack_ok);
    }

    return 0;
}

/* Changing the limit while a half message is suspended must fail and leave
 * the old configuration in effect; after resume the old limit decides. */
static int case_boundary_mid_change_refused(void) {
    uint8_t msg[64];
    size_t n = enc_array_chain(msg, sizeof(msg), 4, 0, 7); /* depth 4: 91*4 07 */
    TASK_CHECK(n == 5);

    /* Read schedule: one byte for the root tag, one for the depth-2 tag,
     * then a zero read while reserving the depth-2 container's child. */
    static const size_t mid_script[] = {1, 1, 0};
    chunk_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.data = msg;
    ch.len = n;
    ch.step = 1;
    ch.script = mid_script;
    ch.script_len = sizeof(mid_script) / sizeof(mid_script[0]);

    mpack_tree_t t;
    mpack_tree_init_stream(&t, chunk_read, &ch, 1024, 1024);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);

    /* A single try_parse suspends at the scripted zero read. */
    bool pending = mpack_tree_try_parse(&t);
    TASK_CHECK(pending == false);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok); /* suspension is not an error */
    TASK_CHECK(t.parser.state == mpack_tree_parse_state_in_progress);
    TASK_CHECK(t.parser.level == 1); /* root container frame pushed; depth-2 frame not yet */
    TASK_CHECK(ch.pos == 2);         /* stack and remaining bytes keep their contract */
    TASK_CHECK(ch.zeros == 1);

    /* Mid-message changes are refused, with the old limit untouched. */
    TASK_CHECK(mpack_tree_set_depth_limit(&t, SIZE_MAX) == false);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == false);
    TASK_CHECK(t.max_depth == 3);

    /* Resume with ordinary 1-byte reads; the retained limit 3 rejects the
     * depth-4 container with too_big rather than pending forever. */
    ch.script = NULL;
    ch.script_len = 0;
    ch.step = 1;

    probe_t p;
    TASK_CHECK(drive_try(&t, &p) == 0);
    TASK_CHECK(p.failed);
    TASK_CHECK(p.error == mpack_error_too_big);
    TASK_CHECK(mpack_tree_try_parse(&t) == false);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    return 0;
}

/*
 * Allocation-level proof that a depth-rejected container is judged before
 * the parse stack is grown or child storage is taken. Uses the repository
 * counting allocator interface linked into this target.
 */
static int case_boundary_rejected_container_no_stack_growth(void) {
    TASK_CHECK(test_malloc_active_count() == 0);

    uint8_t msg[64];
    size_t n = enc_array_chain(msg, sizeof(msg), 8, 0, 7); /* depth 8, 9 bytes */
    TASK_CHECK(n == 9);

    /* Limit 7 rejects the depth-8 container exactly at the stack growth
     * boundary (the inline stack holds MPACK_NODE_INITIAL_DEPTH levels). */
    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)msg, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 7) == true);

    size_t before = test_malloc_total_count();
    mpack_tree_parse(&t);
    size_t after = test_malloc_total_count();

    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(t.parser.stack_owned == false);
    TASK_CHECK(t.parser.stack_capacity == MPACK_NODE_INITIAL_DEPTH);
    TASK_CHECK(t.parser.stack == t.parser.stack_local);
    TASK_CHECK(t.parser.level == 7);
    TASK_CHECK(t.node_count == 8); /* root + seven accepted single children */
    /* Only the initial node page was allocated; no stack-growth allocation
     * and no page for the rejected depth-8 container's children. */
    TASK_CHECK(after - before == 1);

    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);
    TASK_CHECK(test_malloc_active_count() == 0);

    /* Control: the same message with the limit revoked parses, grows the
     * stack to double capacity and makes exactly one additional allocation. */
    mpack_tree_init_data(&t, (const char*)msg, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, SIZE_MAX) == true);

    before = test_malloc_total_count();
    mpack_tree_parse(&t);
    after = test_malloc_total_count();

    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    mpack_node_t node = mpack_tree_root(&t);
    for (int i = 0; i < 8; ++i) {
        TASK_CHECK(mpack_node_array_length(node) == 1);
        node = mpack_node_array_at(node, 0);
    }
    TASK_CHECK(mpack_node_u64(node) == 7);
    TASK_CHECK(mpack_tree_size(&t) == n);
    TASK_CHECK(t.parser.stack_owned == true);
    TASK_CHECK(t.parser.stack_capacity == MPACK_NODE_INITIAL_DEPTH * 2);
    TASK_CHECK(after - before == 2); /* initial node page + grown parse stack */

    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);
    TASK_CHECK(test_malloc_active_count() == 0);
    return 0;
}

/* ======================================================================
 * Group: compatibility — all container tag widths and mixed wire types
 * ====================================================================== */

static int case_compatibility_container_tag_widths(void) {
    uint8_t buf[131072];

    /* array16 (0xdc) root with 16 elements; element 0 is an array16 (0xdc)
     * at depth 2 holding 16 leaves. */
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)buf, sizeof(buf));
    mpack_start_array(&w, 16);
    mpack_start_array(&w, 16);
    for (int i = 0; i < 16; ++i)
        mpack_write_u32(&w, (uint32_t)i);
    mpack_finish_array(&w);
    for (int i = 1; i < 16; ++i)
        mpack_write_u32(&w, (uint32_t)i);
    mpack_finish_array(&w);
    size_t n16 = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(buf[0] == 0xdc && buf[1] == 0x00 && buf[2] == 0x10);
    TASK_CHECK(buf[3] == 0xdc);

    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)buf, n16);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 2) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    mpack_node_t root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_array_length(root) == 16);
    mpack_node_t inner = mpack_node_array_at(root, 0);
    TASK_CHECK(mpack_node_type(inner) == mpack_type_array);
    TASK_CHECK(mpack_node_array_length(inner) == 16);
    for (size_t i = 0; i < 16; ++i)
        TASK_CHECK(mpack_node_u64(mpack_node_array_at(inner, i)) == (uint64_t)i);
    for (size_t i = 1; i < 16; ++i)
        TASK_CHECK(mpack_node_u64(mpack_node_array_at(root, i)) == (uint64_t)i);
    TASK_CHECK(mpack_tree_size(&t) == n16);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    mpack_tree_init_data(&t, (const char*)buf, n16);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big); /* depth-2 array16 */
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* map16 (0xde) root with 16 pairs; value of key 0 is a map16 at depth 2. */
    mpack_writer_init(&w, (char*)buf, sizeof(buf));
    mpack_start_map(&w, 16);
    for (int i = 0; i < 16; ++i) {
        mpack_write_u32(&w, (uint32_t)i);
        if (i == 0) {
            mpack_start_map(&w, 16);
            for (int j = 0; j < 16; ++j) {
                mpack_write_u32(&w, (uint32_t)j);
                mpack_write_u32(&w, (uint32_t)(j + 100));
            }
            mpack_finish_map(&w);
        } else {
            mpack_write_u32(&w, (uint32_t)(i + 1000));
        }
    }
    mpack_finish_map(&w);
    size_t m16 = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(buf[0] == 0xde && buf[1] == 0x00 && buf[2] == 0x10);

    mpack_tree_init_data(&t, (const char*)buf, m16);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 2) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_map_count(root) == 16);
    TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(root, 0)) == 0);
    mpack_node_t inner_map = mpack_node_map_value_at(root, 0);
    TASK_CHECK(mpack_node_map_count(inner_map) == 16);
    for (size_t j = 0; j < 16; ++j) {
        TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(inner_map, j)) == (uint64_t)j);
        TASK_CHECK(mpack_node_u64(mpack_node_map_value_at(inner_map, j)) == (uint64_t)(j + 100));
    }
    TASK_CHECK(mpack_node_u64(mpack_node_map_key_at(root, 5)) == 5);
    TASK_CHECK(mpack_node_u64(mpack_node_map_value_at(root, 5)) == 1005);
    TASK_CHECK(mpack_tree_size(&t) == m16);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    mpack_tree_init_data(&t, (const char*)buf, m16);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big); /* depth-2 map16 */
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* array32 (0xdd): a shallow but very wide root exercises the 32-bit
     * length header path while staying at depth 1. */
    mpack_writer_init(&w, (char*)buf, sizeof(buf));
    mpack_start_array(&w, 65536);
    for (int i = 0; i < 65536; ++i)
        mpack_write_bool(&w, true);
    mpack_finish_array(&w);
    size_t n32 = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(buf[0] == 0xdd);
    TASK_CHECK(n32 == 5 + 65536);

    mpack_tree_init_data(&t, (const char*)buf, n32);
    mpack_tree_set_limits(&t, SIZE_MAX, SIZE_MAX);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    root = mpack_tree_root(&t);
    TASK_CHECK(mpack_node_array_length(root) == 65536);
    TASK_CHECK(mpack_node_type(mpack_node_array_at(root, 0)) == mpack_type_bool);
    TASK_CHECK(mpack_node_bool(mpack_node_array_at(root, 0)) == true);
    TASK_CHECK(mpack_node_bool(mpack_node_array_at(root, 65535)) == true);
    TASK_CHECK(mpack_tree_size(&t) == n32);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    return 0;
}

static int case_compatibility_mixed_payload(void) {
    uint8_t buf[4096];
    static const char long40[] = "0123456789012345678901234567890123456789";

    /* A recording-style record mixing map/array containers with nil, bool,
     * fixstr and a 40-byte string (encoded as str8 0xd9). Max depth 4. */
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)buf, sizeof(buf));
    mpack_start_map(&w, 3);
    mpack_write_cstr(&w, "a");
    mpack_write_nil(&w);
    mpack_write_cstr(&w, "b");
    mpack_write_bool(&w, true);
    mpack_write_cstr(&w, "c");
    mpack_start_array(&w, 2);
    mpack_write_cstr(&w, "hello");
    mpack_start_map(&w, 1);
    mpack_write_cstr(&w, "d");
    mpack_start_array(&w, 1);
    mpack_write_cstr(&w, long40);
    mpack_finish_array(&w);
    mpack_finish_map(&w);
    mpack_finish_array(&w);
    mpack_finish_map(&w);
    size_t n = mpack_writer_buffer_used(&w);
    TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
    TASK_CHECK(memchr(buf, 0xd9, n) != NULL); /* str8 wire form present */

    /* Data parse exactly at the annotated depth. */
    mpack_tree_t t;
    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 4) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
    TASK_CHECK(check_mixed_root(mpack_tree_root(&t)) == 0);
    TASK_CHECK(mpack_tree_size(&t) == n);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

    /* One layer too shallow: the depth-4 array holding the long string is
     * rejected with too_big. */
    mpack_tree_init_data(&t, (const char*)buf, n);
    TASK_CHECK(mpack_tree_set_depth_limit(&t, 3) == true);
    mpack_tree_parse(&t);
    TASK_CHECK(mpack_tree_error(&t) == mpack_error_too_big);
    TASK_CHECK(mpack_tree_destroy(&t) == mpack_error_too_big);

    /* Streaming try_parse with leading zero reads and 1-byte short reads. */
    chunk_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.data = buf;
    ch.len = n;
    ch.step = 1;
    ch.script = SCH_ZERO2;
    ch.script_len = sizeof(SCH_ZERO2) / sizeof(SCH_ZERO2[0]);

    mpack_tree_t st;
    mpack_tree_init_stream(&st, chunk_read, &ch, 1024, 1024);
    TASK_CHECK(mpack_tree_set_depth_limit(&st, 4) == true);

    probe_t p;
    TASK_CHECK(drive_try(&st, &p) == 0);
    TASK_CHECK(p.completed);
    TASK_CHECK(mpack_tree_error(&st) == mpack_ok);
    TASK_CHECK(p.tree_size == n);
    TASK_CHECK(check_mixed_root(mpack_tree_root(&st)) == 0);
    TASK_CHECK(mpack_tree_destroy(&st) == mpack_ok);

    return 0;
}

/* ======================================================================
 * Registration: exactly the three groups the review driver runs.
 * ====================================================================== */

const struct task_case task_cases[] = {
    { "normal",       "seeded_model_writer_roundtrip",          case_normal_seeded_model },
    { "normal",       "chunk_schedule_equivalence",             case_normal_schedule_equivalence },
    { "normal",       "multi_message_depth_reset",             case_normal_multi_message_reset },
    { "boundary",     "empty_container_at_limit_layer",         case_boundary_empty_at_limit },
    { "boundary",     "shallow_wide_hits_node_and_byte_limits", case_boundary_wide_shallow_limits },
    { "boundary",     "legal_boundary_then_shallower_message",  case_boundary_boundary_then_shallower },
    { "boundary",     "mid_message_limit_change_refused",       case_boundary_mid_change_refused },
    { "boundary",     "rejected_container_no_stack_growth",      case_boundary_rejected_container_no_stack_growth },
    { "compatibility","container_tag_width_depth",              case_compatibility_container_tag_widths },
    { "compatibility","mixed_payload_str8_stream",             case_compatibility_mixed_payload },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
