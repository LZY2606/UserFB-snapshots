/*
 * Copyright (c) 2026 Nicholas Fraser and the MPack authors
 *
 * Task verification fixture for the opt-in mpack_tree_t nesting depth limit
 * mpack_tree_set_depth_limit().
 *
 * This file is built by task_checks/run.sh (as part of task_review/run.sh)
 * together with task_review/driver.c, which supplies main(). It only
 * registers cases in the "normal", "boundary" and "compatibility" groups via
 * task_cases[] / task_case_count. All content assertions go through
 * TASK_CHECK() / task_check() from task_review/check.h.
 *
 * The fixed-seed model below generates independent depth-annotated array and
 * map trees in C, encodes them with the ordinary mpack writer, and feeds the
 * bytes to the tree parser through scripted chunk/zero-read callbacks so the
 * same message can be compared across delivery schedules.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include "mpack/mpack.h"

#include "../task_review/check.h"

/*
 * Assertion helper for bool-returning check helpers. It records through the
 * same task_check() counter as TASK_CHECK() and unwinds the helper on failure.
 */
#define CK(cond) do { \
    if (!task_check(!!(cond), #cond, __FILE__, __LINE__)) return false; \
} while (0)

/* ------------------------------------------------------------------------- */
/* Deterministic fixed-seed model                                             */
/* ------------------------------------------------------------------------- */

#define MODEL_SEED 0x5EED1234u
#define MODEL_STRINGS 8

static const char* const model_strings[MODEL_STRINGS] = {
    "a", "bb", "ccc", "depth", "map", "array", "seed", "x"
};

enum model_kind_t {
    MODEL_U = 0,
    MODEL_I = 1,
    MODEL_STR = 2,
    MODEL_ARRAY = 3,
    MODEL_MAP = 4
};

typedef struct model_node_t {
    int kind;
    size_t depth; /* container depth from the root (root container = 1); 0 for scalars */
    uint64_t u;
    int64_t i;
    const char* str;
    struct model_node_t** kids; /* array elements, or map values */
    const char** keys;         /* map keys (same count as kids) */
    size_t n;
} model_node_t;

#define MODEL_NODE_POOL 512
#define MODEL_PTR_POOL 1024
#define MODEL_KEY_POOL 256

static model_node_t model_nodes[MODEL_NODE_POOL];
static model_node_t* model_ptrs[MODEL_PTR_POOL];
static const char* model_keys[MODEL_KEY_POOL];
static size_t model_nnodes;
static size_t model_nptrs;
static size_t model_nkeys;
static uint32_t model_rng_state;

static uint32_t model_rand(void) {
    /* xorshift32: small, fast and fully deterministic for the fixed seed. */
    uint32_t x = model_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    model_rng_state = x;
    return x;
}

static void model_reset(uint32_t seed) {
    model_rng_state = seed;
    model_nnodes = 0;
    model_nptrs = 0;
    model_nkeys = 0;
}

static model_node_t* model_alloc(int kind) {
    model_node_t* n = &model_nodes[model_nnodes++];
    memset(n, 0, sizeof(*n));
    n->kind = kind;
    return n;
}

static model_node_t** model_alloc_kids(size_t n) {
    model_node_t** p = &model_ptrs[model_nptrs];
    model_nptrs += n;
    return p;
}

static const char** model_alloc_keys(size_t n) {
    const char** p = &model_keys[model_nkeys];
    model_nkeys += n;
    return p;
}

static const char* model_random_key(void) {
    return model_strings[model_rand() % MODEL_STRINGS];
}

/* Generates a small random subtree whose root container sits at depth d. */
static model_node_t* model_gen_bush(size_t d, size_t max_d) {
    uint32_t r = model_rand();
    bool make_container = (d < max_d) && ((r & 1u) == 0);
    if (!make_container) {
        model_node_t* n = model_alloc((model_rand() & 1u) ? MODEL_U : MODEL_I);
        if (n->kind == MODEL_U)
            n->u = model_rand() % 1000u; /* compact unsigned -> mpack_type_uint */
        else
            /* Strictly negative so the compact writer emits a signed
             * (negative fixint / int8/16) tag -> mpack_type_int. */
            n->i = -1 - (int64_t)(model_rand() % 1000u);
        return n;
    }

    int kind = (model_rand() & 1u) ? MODEL_ARRAY : MODEL_MAP;
    model_node_t* c = model_alloc(kind);
    c->depth = d;
    c->n = model_rand() % 3u; /* width 0..2, so empty containers occur */
    c->kids = model_alloc_kids(c->n);
    if (kind == MODEL_MAP)
        c->keys = model_alloc_keys(c->n);
    for (size_t k = 0; k < c->n; ++k) {
        if (kind == MODEL_MAP)
            c->keys[k] = model_random_key();
        c->kids[k] = model_gen_bush(d + 1, max_d);
    }
    return c;
}

/*
 * Builds a depth-annotated root of the given kind with a guaranteed spine of
 * D map/array levels whose deepest node is an EMPTY container at exactly
 * depth D. The root may carry one extra random shallow child, so the fixed
 * seed still exercises bushy structure. The spine is child 0, i.e. the first
 * depth-D container encountered in parse order.
 */
static model_node_t* model_gen_spine(int root_kind, size_t D) {
    model_node_t* root = model_alloc(root_kind);
    root->depth = 1;

    size_t extra = model_rand() % 2u; /* 0 or 1 extra root child */
    root->n = 1 + extra;
    root->kids = model_alloc_kids(root->n);
    if (root_kind == MODEL_MAP)
        root->keys = model_alloc_keys(root->n);
    if (root_kind == MODEL_MAP)
        root->keys[0] = model_random_key();

    model_node_t* parent = root;
    for (size_t d = 2; d <= D; ++d) {
        bool last = (d == D);
        int kind = (model_rand() & 1u) ? MODEL_ARRAY : MODEL_MAP;
        model_node_t* c = model_alloc(kind);
        c->depth = d;
        if (last) {
            /* The limit-level empty container: counts as one level. */
            c->n = 0;
            c->kids = NULL;
            c->keys = NULL;
        } else {
            c->n = 1;
            c->kids = model_alloc_kids(1);
            if (kind == MODEL_MAP) {
                c->keys = model_alloc_keys(1);
                c->keys[0] = model_random_key();
            }
        }
        parent->kids[0] = c;
        parent = c;
    }

    if (extra) {
        model_node_t* side = model_gen_bush(2, 3);
        root->kids[1] = side;
        if (root_kind == MODEL_MAP)
            root->keys[1] = model_random_key();
    }
    return root;
}

static size_t model_max_depth(const model_node_t* n) {
    if (n->kind == MODEL_ARRAY || n->kind == MODEL_MAP) {
        size_t best = n->depth;
        for (size_t k = 0; k < n->n; ++k) {
            size_t d = model_max_depth(n->kids[k]);
            if (d > best) best = d;
        }
        return best;
    }
    return 0;
}

/* Verifies every annotated depth matches the actual nesting path. */
static bool model_check_depths(const model_node_t* n, size_t expected) {
    if (n->kind == MODEL_ARRAY || n->kind == MODEL_MAP) {
        CK(n->depth == expected);
        for (size_t k = 0; k < n->n; ++k)
            if (!model_check_depths(n->kids[k], expected + 1))
                return false;
    } else {
        CK(n->depth == 0);
    }
    return true;
}

static void model_encode(mpack_writer_t* w, const model_node_t* n) {
    switch (n->kind) {
    case MODEL_U:
        mpack_write_u64(w, n->u);
        break;
    case MODEL_I:
        mpack_write_i64(w, n->i);
        break;
    case MODEL_STR:
        mpack_write_cstr(w, n->str);
        break;
    case MODEL_ARRAY:
        mpack_start_array(w, (uint32_t)n->n);
        for (size_t k = 0; k < n->n; ++k)
            model_encode(w, n->kids[k]);
        mpack_finish_array(w);
        break;
    case MODEL_MAP:
        mpack_start_map(w, (uint32_t)n->n);
        for (size_t k = 0; k < n->n; ++k) {
            mpack_write_cstr(w, n->keys[k]);
            model_encode(w, n->kids[k]);
        }
        mpack_finish_map(w);
        break;
    }
}

static size_t encode_model(const model_node_t* m, unsigned char* buf, size_t cap) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)buf, cap);
    model_encode(&w, m);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Compares a parsed MPack node tree against the independent C model. */
static bool model_compare(mpack_node_t got, const model_node_t* exp) {
    switch (exp->kind) {
    case MODEL_U:
        CK(mpack_node_type(got) == mpack_type_uint);
        CK(mpack_node_u64(got) == exp->u);
        return true;
    case MODEL_I:
        CK(mpack_node_type(got) == mpack_type_int);
        CK(mpack_node_i64(got) == exp->i);
        return true;
    case MODEL_STR: {
        size_t len = strlen(exp->str);
        CK(mpack_node_type(got) == mpack_type_str);
        CK(mpack_node_strlen(got) == len);
        CK(memcmp(mpack_node_str(got), exp->str, len) == 0);
        return true;
    }
    case MODEL_ARRAY:
        CK(mpack_node_type(got) == mpack_type_array);
        CK(mpack_node_array_length(got) == exp->n);
        for (size_t k = 0; k < exp->n; ++k)
            if (!model_compare(mpack_node_array_at(got, k), exp->kids[k]))
                return false;
        return true;
    case MODEL_MAP:
        CK(mpack_node_type(got) == mpack_type_map);
        CK(mpack_node_map_count(got) == exp->n);
        for (size_t k = 0; k < exp->n; ++k) {
            mpack_node_t key = mpack_node_map_key_at(got, k);
            size_t len = strlen(exp->keys[k]);
            CK(mpack_node_type(key) == mpack_type_str);
            CK(mpack_node_strlen(key) == len);
            CK(memcmp(mpack_node_str(key), exp->keys[k], len) == 0);
            if (!model_compare(mpack_node_map_value_at(got, k), exp->kids[k]))
                return false;
        }
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Writer-built deterministic messages (every sample uses the real writer)   */
/* ------------------------------------------------------------------------- */

#define MESSAGE_CAP 8192

/*
 * Encodes a chain of `depth` single-child array containers. When
 * empty_deepest is true the deepest array is empty (a limit-level empty
 * container); otherwise the deepest array holds the scalar 7.
 */
static size_t build_array_chain(unsigned char* out, size_t cap, size_t depth,
                                bool empty_deepest) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    for (size_t i = 0; i + 1 < depth; ++i)
        mpack_start_array(&w, 1);
    if (empty_deepest) {
        mpack_start_array(&w, 0);
        mpack_finish_array(&w);
    } else {
        mpack_start_array(&w, 1);
        mpack_write_i32(&w, 7);
        mpack_finish_array(&w);
    }
    for (size_t i = 0; i + 1 < depth; ++i)
        mpack_finish_array(&w);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Same as build_array_chain but each level is a one-pair map {"k": next}. */
static size_t build_map_chain(unsigned char* out, size_t cap, size_t depth,
                              bool empty_deepest) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    for (size_t i = 0; i + 1 < depth; ++i) {
        mpack_start_map(&w, 1);
        mpack_write_cstr(&w, "k");
    }
    if (empty_deepest) {
        mpack_start_map(&w, 0);
        mpack_finish_map(&w);
    } else {
        mpack_start_map(&w, 1);
        mpack_write_cstr(&w, "k");
        mpack_write_i32(&w, 7);
        mpack_finish_map(&w);
    }
    for (size_t i = 0; i + 1 < depth; ++i)
        mpack_finish_map(&w);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Alternating array/map chain; parity of level index decides the type. */
static size_t build_mixed_chain(unsigned char* out, size_t cap, size_t depth,
                                bool empty_deepest) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    for (size_t i = 0; i + 1 < depth; ++i) {
        if ((i & 1u) != 0) {
            mpack_start_map(&w, 1);
            mpack_write_cstr(&w, "k");
        } else {
            mpack_start_array(&w, 1);
        }
    }
    bool deepest_is_map = ((depth - 1) & 1u) != 0;
    if (empty_deepest) {
        if (deepest_is_map) {
            mpack_start_map(&w, 0);
            mpack_finish_map(&w);
        } else {
            mpack_start_array(&w, 0);
            mpack_finish_array(&w);
        }
    } else if (deepest_is_map) {
        mpack_start_map(&w, 1);
        mpack_write_cstr(&w, "k");
        mpack_write_i32(&w, 7);
        mpack_finish_map(&w);
    } else {
        mpack_start_array(&w, 1);
        mpack_write_i32(&w, 7);
        mpack_finish_array(&w);
    }
    for (size_t i = 0; i + 1 < depth; ++i) {
        if ((i & 1u) != 0)
            mpack_finish_map(&w);
        else
            mpack_finish_array(&w);
    }
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Shallow but wide root array of `count` scalar children (node-limit probe). */
static size_t build_wide_array(unsigned char* out, size_t cap, size_t count) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    mpack_start_array(&w, (uint32_t)count);
    for (size_t i = 0; i < count; ++i)
        mpack_write_u32(&w, (uint32_t)(i & 0xffffu));
    mpack_finish_array(&w);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Shallow but wide root map of `pairs` entries (node-limit probe). */
static size_t build_wide_map(unsigned char* out, size_t cap, size_t pairs) {
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    mpack_start_map(&w, (uint32_t)pairs);
    for (size_t i = 0; i < pairs; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "k%04zu", i);
        mpack_write_cstr(&w, key);
        mpack_write_u32(&w, (uint32_t)i);
    }
    mpack_finish_map(&w);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Root scalar string of exactly `bytes` payload bytes (byte-limit probe). */
static size_t build_long_string(unsigned char* out, size_t cap, size_t bytes) {
    static char filler[2048];
    memset(filler, 'a', sizeof(filler));
    mpack_writer_t w;
    mpack_writer_init(&w, (char*)out, cap);
    mpack_write_str(&w, filler, (uint32_t)bytes);
    size_t used = mpack_writer_buffer_used(&w);
    if (mpack_writer_destroy(&w) != mpack_ok)
        return 0;
    return used;
}

/* Structural walk for the single-child chain builders. */
static bool check_array_chain(mpack_node_t root, size_t depth, bool empty_deepest) {
    mpack_node_t cur = root;
    for (size_t d = 1; d <= depth; ++d) {
        CK(mpack_node_type(cur) == mpack_type_array);
        if (d < depth) {
            CK(mpack_node_array_length(cur) == 1);
            cur = mpack_node_array_at(cur, 0);
        } else if (empty_deepest) {
            CK(mpack_node_array_length(cur) == 0);
        } else {
            CK(mpack_node_array_length(cur) == 1);
            CK(mpack_node_i32(mpack_node_array_at(cur, 0)) == 7);
        }
    }
    return true;
}

static bool check_map_chain(mpack_node_t root, size_t depth, bool empty_deepest) {
    mpack_node_t cur = root;
    for (size_t d = 1; d <= depth; ++d) {
        CK(mpack_node_type(cur) == mpack_type_map);
        if (d < depth) {
            /* An outer level is the one-pair map {"k": next}. */
            CK(mpack_node_map_count(cur) == 1);
            mpack_node_t key = mpack_node_map_key_at(cur, 0);
            CK(mpack_node_type(key) == mpack_type_str);
            CK(mpack_node_strlen(key) == 1);
            CK(mpack_node_str(key)[0] == 'k');
            cur = mpack_node_map_value_at(cur, 0);
        } else if (empty_deepest) {
            /* The limit-level empty map counts as one depth level. */
            CK(mpack_node_map_count(cur) == 0);
        } else {
            CK(mpack_node_map_count(cur) == 1);
            mpack_node_t key = mpack_node_map_key_at(cur, 0);
            CK(mpack_node_type(key) == mpack_type_str);
            CK(mpack_node_strlen(key) == 1);
            CK(mpack_node_str(key)[0] == 'k');
            mpack_node_t v = mpack_node_map_value_at(cur, 0);
            /* The writer compacts the small positive literal 7 to a positive
             * fixnum, which the tree exposes as mpack_type_uint. */
            CK(mpack_node_type(v) == mpack_type_int ||
               mpack_node_type(v) == mpack_type_uint);
            CK(mpack_node_i32(v) == 7);
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Scripted segmented reader and parse-schedule harness                      */
/* ------------------------------------------------------------------------- */

typedef enum {
    SCHED_ALL = 0,  /* return as many bytes as requested (up to the message) */
    SCHED_STEP1,    /* one byte per read call (short reads) */
    SCHED_STEP2,
    SCHED_STEP3,
    SCHED_STEP7,
    SCHED_STALL2,   /* one byte per call, but every 2nd read returns 0 */
    SCHED_STALL3    /* two bytes per call, but every 3rd read returns 0 */
} sched_t;

typedef struct {
    const unsigned char* data;
    size_t len;
    size_t pos;
    size_t step;
    unsigned stall_mod; /* 0 disables zero reads; otherwise call % mod == 0 -> 0 */
    size_t calls;
    size_t zero_calls;
} sched_reader_t;

static size_t sched_read(mpack_tree_t* tree, char* buffer, size_t count) {
    sched_reader_t* r = (sched_reader_t*)mpack_tree_context(tree);
    r->calls++;
    if (r->stall_mod != 0 && (r->calls % r->stall_mod) == 0) {
        /* A temporary suspension: no bytes consumed, state is preserved. */
        r->zero_calls++;
        return 0;
    }
    size_t n = count;
    if (n > r->step)
        n = r->step;
    size_t avail = r->len - r->pos;
    if (n > avail)
        n = avail;
    if (n != 0)
        memcpy(buffer, r->data + r->pos, n);
    r->pos += n;
    return n;
}

static void sched_config(sched_t s, size_t* step, unsigned* stall_mod) {
    switch (s) {
    case SCHED_ALL:    *step = SIZE_MAX; *stall_mod = 0; return;
    case SCHED_STEP1:  *step = 1;        *stall_mod = 0; return;
    case SCHED_STEP2:  *step = 2;        *stall_mod = 0; return;
    case SCHED_STEP3:  *step = 3;        *stall_mod = 0; return;
    case SCHED_STEP7:  *step = 7;        *stall_mod = 0; return;
    case SCHED_STALL2: *step = 1;        *stall_mod = 2; return;
    case SCHED_STALL3: *step = 2;        *stall_mod = 3; return;
    }
    *step = SIZE_MAX;
    *stall_mod = 0;
}

typedef struct {
    bool completed;        /* a message was published (try_parse true / parse ok) */
    mpack_error_t error;  /* sticky tree error at terminal */
    mpack_error_t destroy_error;
    size_t size;           /* white-box tree.size: offset of the current tag */
    size_t api_size;       /* mpack_tree_size() at terminal */
    size_t reject_depth;   /* parser.level + 1 where a depth rejection fired */
    size_t node_count;     /* tree.node_count at terminal */
    size_t zero_reads;
    size_t read_calls;
#ifdef MPACK_MALLOC
    bool stack_owned;
    bool stack_inline;
    size_t stack_capacity;
#endif
} run_result_t;

static void snapshot_result(run_result_t* r, mpack_tree_t* tree,
                             const sched_reader_t* rd) {
    r->error = mpack_tree_error(tree);
    r->size = tree->size;
    r->api_size = mpack_tree_size(tree);
    r->reject_depth = tree->parser.level + 1;
    r->node_count = tree->node_count;
    r->zero_reads = rd->zero_calls;
    r->read_calls = rd->calls;
#ifdef MPACK_MALLOC
    r->stack_owned = tree->parser.stack_owned;
    r->stack_inline = (tree->parser.stack == tree->parser.stack_local);
    r->stack_capacity = tree->parser.stack_capacity;
#endif
}

/* Drives mpack_tree_try_parse() until a message completes or an error sticks.
 * A zero read only yields a non-error false, so we simply try again. */
static bool drive_try(mpack_tree_t* tree) {
    unsigned guard = 0;
    for (;;) {
        if (mpack_tree_try_parse(tree))
            return true;
        if (mpack_tree_error(tree) != mpack_ok)
            return false;
        if (++guard > 500000u)
            return false;
    }
}

/* Runs one message from a scripted stream under either entry point. */
static run_result_t run_scheduled(const unsigned char* msg, size_t len,
                                  size_t depth_limit, size_t max_bytes,
                                  size_t max_nodes, sched_t s, bool blocking) {
    run_result_t res;
    memset(&res, 0, sizeof(res));

    sched_reader_t rd;
    memset(&rd, 0, sizeof(rd));
    rd.data = msg;
    rd.len = len;
    sched_config(s, &rd.step, &rd.stall_mod);

    mpack_tree_t tree;
    mpack_tree_init_stream(&tree, &sched_read, &rd, max_bytes, max_nodes);
    if (!mpack_tree_set_depth_limit(&tree, depth_limit)) {
        res.error = mpack_error_bug;
        mpack_tree_destroy(&tree);
        return res;
    }

    if (blocking) {
        mpack_tree_parse(&tree);
        res.completed = (mpack_tree_error(&tree) == mpack_ok);
    } else {
        res.completed = drive_try(&tree);
    }

    snapshot_result(&res, &tree, &rd);
    res.destroy_error = mpack_tree_destroy(&tree);
    return res;
}

/* Runs one fully-buffered data message through the blocking data entry. */
static run_result_t run_data(const unsigned char* msg, size_t len, size_t depth_limit) {
    run_result_t res;
    memset(&res, 0, sizeof(res));

    mpack_tree_t tree;
    mpack_tree_init_data(&tree, (const char*)msg, len);
    if (!mpack_tree_set_depth_limit(&tree, depth_limit)) {
        res.error = mpack_error_bug;
        mpack_tree_destroy(&tree);
        return res;
    }
    mpack_tree_parse(&tree);
    res.completed = (mpack_tree_error(&tree) == mpack_ok);
    sched_reader_t none;
    memset(&none, 0, sizeof(none));
    snapshot_result(&res, &tree, &none);
    res.destroy_error = mpack_tree_destroy(&tree);
    return res;
}

typedef struct {
    run_result_t stage;
    bool structure_ok;
} model_run_t;

/* Runs a model-encoded message and compares the live tree to the model. */
static model_run_t run_model(const model_node_t* m, const unsigned char* msg,
                             size_t len, size_t depth_limit, sched_t s,
                             bool blocking) {
    model_run_t out;
    memset(&out, 0, sizeof(out));

    sched_reader_t rd;
    memset(&rd, 0, sizeof(rd));
    rd.data = msg;
    rd.len = len;
    sched_config(s, &rd.step, &rd.stall_mod);

    mpack_tree_t tree;
    mpack_tree_init_stream(&tree, &sched_read, &rd, SIZE_MAX, SIZE_MAX);
    if (!mpack_tree_set_depth_limit(&tree, depth_limit)) {
        out.stage.error = mpack_error_bug;
        mpack_tree_destroy(&tree);
        return out;
    }

    if (blocking) {
        mpack_tree_parse(&tree);
    } else {
        drive_try(&tree);
    }

    out.stage.completed = (mpack_tree_error(&tree) == mpack_ok);
    snapshot_result(&out.stage, &tree, &rd);
    if (out.stage.completed)
        out.structure_ok = model_compare(mpack_tree_root(&tree), m);
    out.stage.destroy_error = mpack_tree_destroy(&tree);
    return out;
}

/* ------------------------------------------------------------------------- */
/* Test cases: normal group                                                  */
/* ------------------------------------------------------------------------- */

static int case_normal_setter_lifecycle(void) {
    /* The default configuration is unlimited and the setter is linked. */
    {
        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)"", 0);
        TASK_CHECK(tree.max_depth == SIZE_MAX);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 0) == true);
        TASK_CHECK(tree.max_depth == 0);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 3) == true);
        TASK_CHECK(tree.max_depth == 3);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == true);
        TASK_CHECK(tree.max_depth == SIZE_MAX);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* A tree initialized directly into an error state rejects reconfiguration
     * and keeps its configuration; the error is not cleared. */
    {
        mpack_tree_t tree;
        mpack_tree_init_error(&tree, mpack_error_too_big);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_error_too_big);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 1) == false);
        TASK_CHECK(tree.max_depth == SIZE_MAX);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_error_too_big);
    }

    /* After a complete message is published the limit can be changed. */
    {
        unsigned char msg[8];
        size_t len = 0;
        {
            mpack_writer_t w;
            mpack_writer_init(&w, (char*)msg, sizeof(msg));
            mpack_write_i32(&w, 42);
            len = mpack_writer_buffer_used(&w);
            TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
        }
        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 0) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_node_i32(mpack_tree_root(&tree)) == 42);
        TASK_CHECK(tree.parser.state == mpack_tree_parse_state_parsed);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == true);
        TASK_CHECK(tree.max_depth == SIZE_MAX);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* While a half message is suspended in progress (a zero read), the
     * setter returns false and the previous limit is untouched. */
    {
        unsigned char msg[16];
        size_t len = build_array_chain(msg, sizeof(msg), 4, true);
        TASK_CHECK(len > 0);

        sched_reader_t rd;
        memset(&rd, 0, sizeof(rd));
        rd.data = msg;
        rd.len = len;
        sched_config(SCHED_STALL2, &rd.step, &rd.stall_mod);

        mpack_tree_t tree;
        mpack_tree_init_stream(&tree, &sched_read, &rd, SIZE_MAX, SIZE_MAX);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 2) == true);

        TASK_CHECK(mpack_tree_try_parse(&tree) == false);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok); /* suspended, not errored */
        TASK_CHECK(tree.parser.state == mpack_tree_parse_state_in_progress);

        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 9) == false);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 0) == false);
        TASK_CHECK(tree.max_depth == 2);

        /* Abandoning a suspended tree follows the normal destroy convention. */
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    return 0;
}

static int case_normal_depth_semantics(void) {
    /* Limit 0 accepts every root scalar and rejects every root container. */
    {
        unsigned char msg[32];
        size_t len;

        len = 0;
        {
            mpack_writer_t w;
            mpack_writer_init(&w, (char*)msg, sizeof(msg));
            mpack_write_i32(&w, 42);
            len = mpack_writer_buffer_used(&w);
            TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
        }
        mpack_tree_t t;
        mpack_tree_init_data(&t, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == true);
        mpack_tree_parse(&t);
        TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
        TASK_CHECK(mpack_node_i32(mpack_tree_root(&t)) == 42);
        TASK_CHECK(mpack_tree_size(&t) == len);
        TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

        len = 0;
        {
            mpack_writer_t w;
            mpack_writer_init(&w, (char*)msg, sizeof(msg));
            mpack_write_cstr(&w, "hi");
            len = mpack_writer_buffer_used(&w);
            TASK_CHECK(mpack_writer_destroy(&w) == mpack_ok);
        }
        mpack_tree_init_data(&t, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&t, 0) == true);
        mpack_tree_parse(&t);
        TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
        /* Node strings reference the message buffer with an exact length and
         * are not necessarily NUL-terminated, so compare by length. */
        mpack_node_t str_root = mpack_tree_root(&t);
        TASK_CHECK(mpack_node_type(str_root) == mpack_type_str);
        TASK_CHECK(mpack_node_strlen(str_root) == 2);
        TASK_CHECK(memcmp(mpack_node_str(str_root), "hi", 2) == 0);
        TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

        unsigned char empty_array[2];
        size_t la = build_array_chain(empty_array, sizeof(empty_array), 1, true);
        TASK_CHECK(la == 1);
        run_result_t r = run_data(empty_array, la, 0);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 1);

        unsigned char empty_map[2];
        size_t lm = build_map_chain(empty_map, sizeof(empty_map), 1, true);
        TASK_CHECK(lm == 1);
        r = run_data(empty_map, lm, 0);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 1);
    }

    /* Limit 1 accepts root containers (including empty ones) and rejects a
     * container nested one level deeper. */
    {
        unsigned char msg[32];
        size_t len = build_array_chain(msg, sizeof(msg), 1, true);
        TASK_CHECK(len == 1);
        mpack_tree_t t;
        mpack_tree_init_data(&t, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
        mpack_tree_parse(&t);
        TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
        TASK_CHECK(mpack_node_array_length(mpack_tree_root(&t)) == 0);
        TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

        len = build_map_chain(msg, sizeof(msg), 1, true);
        TASK_CHECK(len == 1);
        mpack_tree_init_data(&t, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&t, 1) == true);
        mpack_tree_parse(&t);
        TASK_CHECK(mpack_tree_error(&t) == mpack_ok);
        TASK_CHECK(mpack_node_map_count(mpack_tree_root(&t)) == 0);
        TASK_CHECK(mpack_tree_destroy(&t) == mpack_ok);

        len = build_array_chain(msg, sizeof(msg), 2, true);
        TASK_CHECK(len == 2);
        run_result_t r = run_data(msg, len, 1);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 2);
        TASK_CHECK(r.size == 1); /* rejected tag is the second byte */
    }

    /* Blocking parse and non-blocking try_parse enforce the same limit with
     * the same rejection stage, including under one-byte short reads. */
    {
        unsigned char msg[64];
        size_t len = build_mixed_chain(msg, sizeof(msg), 3, true);
        TASK_CHECK(len > 0);

        run_result_t rb = run_scheduled(msg, len, 3, SIZE_MAX, SIZE_MAX,
                                        SCHED_STEP1, true);
        TASK_CHECK(rb.completed);
        TASK_CHECK(rb.error == mpack_ok);
        TASK_CHECK(rb.destroy_error == mpack_ok);
        TASK_CHECK(rb.size == len);

        run_result_t rt = run_scheduled(msg, len, 3, SIZE_MAX, SIZE_MAX,
                                        SCHED_STEP1, false);
        TASK_CHECK(rt.completed);
        TASK_CHECK(rt.error == mpack_ok);
        TASK_CHECK(rt.size == len);

        run_result_t rbe = run_scheduled(msg, len, 2, SIZE_MAX, SIZE_MAX,
                                         SCHED_STEP1, true);
        TASK_CHECK(!rbe.completed);
        TASK_CHECK(rbe.error == mpack_error_too_big);
        TASK_CHECK(rbe.reject_depth == 3);
        TASK_CHECK(rbe.destroy_error == mpack_error_too_big);

        run_result_t rte = run_scheduled(msg, len, 2, SIZE_MAX, SIZE_MAX,
                                          SCHED_STALL2, false);
        TASK_CHECK(!rte.completed);
        TASK_CHECK(rte.error == mpack_error_too_big);
        TASK_CHECK(rte.reject_depth == 3);
        TASK_CHECK(rte.size == rbe.size);
    }

    /* The fixed node-pool entry path enforces the same limit before the
     * container's pool child storage is claimed. */
    {
        mpack_node_data_t pool[64];
        unsigned char msg[32];
        size_t len = build_array_chain(msg, sizeof(msg), 4, true);
        TASK_CHECK(len == 4);

        mpack_tree_t tree;
        mpack_tree_init_pool(&tree, (const char*)msg, len, pool,
                             sizeof(pool) / sizeof(pool[0]));
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 2) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_error_too_big);
        TASK_CHECK(tree.parser.level + 1 == 3);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_error_too_big);

        /* Reinitialize the same pool for the exact boundary limit. */
        mpack_tree_init_pool(&tree, (const char*)msg, len, pool,
                             sizeof(pool) / sizeof(pool[0]));
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 4) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 4, true));
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Test cases: boundary group                                                */
/* ------------------------------------------------------------------------- */

static int case_boundary_exact_depth(void) {
    /* For every chain shape and depth D, a limit of D accepts the exact
     * boundary (empty deepest container included) with the exact encoded
     * size; a limit of D-1 rejects at depth D with too_big. */
    for (int shape = 0; shape < 3; ++shape) {
        for (size_t D = 1; D <= 6; ++D) {
            unsigned char msg[128];
            size_t len;
            if (shape == 0)
                len = build_array_chain(msg, sizeof(msg), D, true);
            else if (shape == 1)
                len = build_map_chain(msg, sizeof(msg), D, true);
            else
                len = build_mixed_chain(msg, sizeof(msg), D, true);
            TASK_CHECK(len > 0 && len < sizeof(msg));

            /* Exact boundary: accepted. */
            mpack_tree_t tree;
            mpack_tree_init_data(&tree, (const char*)msg, len);
            TASK_CHECK(mpack_tree_set_depth_limit(&tree, D) == true);
            mpack_tree_parse(&tree);
            TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
            TASK_CHECK(mpack_tree_size(&tree) == len);
            mpack_node_t root = mpack_tree_root(&tree);
            if (shape == 0)
                TASK_CHECK(check_array_chain(root, D, true));
            else if (shape == 1)
                TASK_CHECK(check_map_chain(root, D, true));
            else {
                /* Mixed chain: walk by the expected parity type. */
                mpack_node_t cur = root;
                for (size_t d = 1; d <= D; ++d) {
                    bool map_level = ((d - 1) & 1u) != 0;
                    TASK_CHECK(mpack_node_type(cur) ==
                               (map_level ? mpack_type_map : mpack_type_array));
                    if (d < D) {
                        if (map_level) {
                            TASK_CHECK(mpack_node_map_count(cur) == 1);
                            cur = mpack_node_map_value_at(cur, 0);
                        } else {
                            TASK_CHECK(mpack_node_array_length(cur) == 1);
                            cur = mpack_node_array_at(cur, 0);
                        }
                    } else if (map_level) {
                        TASK_CHECK(mpack_node_map_count(cur) == 0);
                    } else {
                        TASK_CHECK(mpack_node_array_length(cur) == 0);
                    }
                }
            }
            TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);

            /* One below the boundary: rejected at the depth-D tag. */
            run_result_t r = run_data(msg, len, D - 1);
            TASK_CHECK(!r.completed);
            TASK_CHECK(r.error == mpack_error_too_big);
            TASK_CHECK(r.destroy_error == mpack_error_too_big);
            TASK_CHECK(r.reject_depth == D);

            /* Exact byte offset of the rejected tag for the regular chains. */
            if (shape == 0)
                TASK_CHECK(r.size == D - 1); /* D one-byte fixarray tags */
            else if (shape == 1)
                TASK_CHECK(r.size == 3 * (D - 1)); /* 0x81 0xa1 'k' per level */
            else {
                size_t expected = 0;
                for (size_t i = 0; i + 1 < D; ++i)
                    expected += ((i & 1u) != 0) ? 3u : 1u;
                TASK_CHECK(r.size == expected);
            }
        }
    }

    /* SIZE_MAX removes the new limit: a depth-10 chain parses after a tree
     * was configured with a tight limit and then reset to SIZE_MAX. */
    {
        unsigned char deep[256];
        size_t len = build_array_chain(deep, sizeof(deep), 10, true);
        TASK_CHECK(len == 10);
        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)deep, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 3) == true);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 10, true));
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* After a boundary message is published, raising the limit and parsing
     * the next message restarts depth counting at its root. The buffer holds
     * a depth-3 boundary chain followed by a depth-10 chain. */
    {
        unsigned char first[64], second[128], combined[256];
        size_t l1 = build_array_chain(first, sizeof(first), 3, true);
        size_t l2 = build_array_chain(second, sizeof(second), 10, true);
        TASK_CHECK(l1 == 3 && l2 == 10);
        memcpy(combined, first, l1);
        memcpy(combined + l1, second, l2);

        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)combined, l1 + l2);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 3) == true);

        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l1);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 3, true));

        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l2);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 10, true));
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    return 0;
}

static int case_boundary_old_limits_still_apply(void) {
    /* Shallow but wide root array: the node limit fires even though the depth
     * limit is tight-ish and never reached (root depth is 1). */
    {
        unsigned char msg[MESSAGE_CAP];
        size_t len = build_wide_array(msg, sizeof(msg), 400);
        TASK_CHECK(len > 0);
        run_result_t r = run_scheduled(msg, len, 2, SIZE_MAX, 128,
                                       SCHED_STEP1, false);
        TASK_CHECK(!r.completed);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 1); /* depth check passed for the root */
        TASK_CHECK(r.node_count == 401); /* root + 400 declared children */
#ifdef MPACK_MALLOC
        TASK_CHECK(!r.stack_owned);      /* node-limit path never pushes */
#endif
    }

    /* Shallow but wide root map: maps count key/value pairs as nodes. */
    {
        unsigned char msg[MESSAGE_CAP];
        size_t len = build_wide_map(msg, sizeof(msg), 200);
        TASK_CHECK(len > 0);
        run_result_t r = run_scheduled(msg, len, SIZE_MAX, SIZE_MAX, 100,
                                       SCHED_ALL, true);
        TASK_CHECK(!r.completed);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
        TASK_CHECK(r.node_count == 401); /* root + 200 pairs * 2 */
    }

    /* A root scalar string (depth 0, depth check never runs) still hits the
     * independent byte limit under both all-at-once and one-byte schedules. */
    {
        unsigned char msg[MESSAGE_CAP];
        size_t len = build_long_string(msg, sizeof(msg), 200);
        TASK_CHECK(len == 202); /* str8 tag + length byte + 200 payload */

        run_result_t ra = run_scheduled(msg, len, SIZE_MAX, 64, SIZE_MAX,
                                        SCHED_ALL, false);
        TASK_CHECK(!ra.completed);
        TASK_CHECK(ra.error == mpack_error_too_big);
        TASK_CHECK(ra.destroy_error == mpack_error_too_big);

        run_result_t rb = run_scheduled(msg, len, 0, 64, SIZE_MAX,
                                        SCHED_STEP1, true);
        TASK_CHECK(!rb.completed);
        TASK_CHECK(rb.error == mpack_error_too_big);
        TASK_CHECK(rb.destroy_error == mpack_error_too_big);
    }

    /* The depth limit and both old limits coexist: a wide message with all
     * three configured is still rejected with too_big by the node cap first
     * for this shallow shape. */
    {
        unsigned char msg[MESSAGE_CAP];
        size_t len = build_wide_array(msg, sizeof(msg), 500);
        TASK_CHECK(len > 0);
        run_result_t r = run_scheduled(msg, len, 4, 4096, 64,
                                      SCHED_STEP3, false);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.node_count == 501);
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
    }

    return 0;
}

static int case_boundary_reject_before_stack_growth(void) {
    /*
     * With the default malloc build the parser keeps an inline parsing stack
     * of MPACK_NODE_INITIAL_DEPTH (8) levels. The push for a NON-EMPTY
     * container at depth 8 is exactly the first push that grows the stack to
     * a heap allocation (the growth test is "level + 1 == capacity").
     *
     * The probe is an 8-deep array chain whose depth-8 container holds one
     * scalar, so its push would take the growth branch. With max_depth=7 the
     * depth-8 container is rejected at the top of
     * mpack_tree_parse_children(), before child storage allocation,
     * reserve/fill and push_stack(); the stack must stay the inline local
     * array. Reading the parser's stack state is the white-box equivalent of
     * the repository's counting allocator test interface
     * (test_malloc_total_count-style accounting): stack_owned becomes true
     * only if the rejected container had already grown the stack.
     */
    unsigned char msg[64];
    size_t len = build_array_chain(msg, sizeof(msg), 8, false);
    TASK_CHECK(len == 9); /* eight 0x91 tags plus the 0x07 leaf */

    {
        run_result_t r = run_data(msg, len, 7);
        TASK_CHECK(!r.completed);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 8);
        TASK_CHECK(r.size == 7); /* rejected depth-8 tag sits at offset 7 */
#ifdef MPACK_MALLOC
        TASK_CHECK(r.stack_owned == false);
        TASK_CHECK(r.stack_inline == true);
        TASK_CHECK(r.stack_capacity == MPACK_NODE_INITIAL_DEPTH);
#endif
    }

    /* The same guarantee holds through the streaming non-blocking entry with
     * short reads and zero-read suspensions. */
    {
        run_result_t r1 = run_scheduled(msg, len, 7, SIZE_MAX, SIZE_MAX,
                                        SCHED_STEP1, false);
        TASK_CHECK(r1.error == mpack_error_too_big);
        TASK_CHECK(r1.reject_depth == 8);
#ifdef MPACK_MALLOC
        TASK_CHECK(r1.stack_owned == false);
        TASK_CHECK(r1.stack_inline == true);
        TASK_CHECK(r1.stack_capacity == MPACK_NODE_INITIAL_DEPTH);
#endif
        TASK_CHECK(r1.destroy_error == mpack_error_too_big);

        run_result_t r2 = run_scheduled(msg, len, 7, SIZE_MAX, SIZE_MAX,
                                        SCHED_STALL2, false);
        TASK_CHECK(r2.error == mpack_error_too_big);
        TASK_CHECK(r2.reject_depth == 8);
        TASK_CHECK(r2.zero_reads > 0); /* the schedule actually suspended */
#ifdef MPACK_MALLOC
        TASK_CHECK(r2.stack_owned == false);
        TASK_CHECK(r2.stack_inline == true);
        TASK_CHECK(r2.stack_capacity == MPACK_NODE_INITIAL_DEPTH);
#endif
        TASK_CHECK(r2.destroy_error == mpack_error_too_big);
    }

    /* Control: with the depth limit removed the same chain is fully legal,
     * the depth-8 push grows the inline stack to double capacity, and the
     * tree structure round-trips. */
    {
        mpack_tree_t tree;
        mpack_tree_init_data(&tree, (const char*)msg, len);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == true);
        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == len);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 8, false));
#ifdef MPACK_MALLOC
        TASK_CHECK(tree.parser.stack_owned == true);
        TASK_CHECK(tree.parser.stack_capacity >= MPACK_NODE_INITIAL_DEPTH * 2);
        TASK_CHECK(tree.parser.stack != tree.parser.stack_local);
#endif
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* The empty limit-level container at the same threshold is rejected by
     * the depth rule as well (empty containers count as a level), even
     * though an empty container would itself need no stack frame. */
    {
        unsigned char empty[64];
        size_t elen = build_array_chain(empty, sizeof(empty), 8, true);
        TASK_CHECK(elen == 8);
        run_result_t r = run_data(empty, elen, 7);
        TASK_CHECK(r.error == mpack_error_too_big);
        TASK_CHECK(r.reject_depth == 8);
        TASK_CHECK(r.size == 7);
#ifdef MPACK_MALLOC
        TASK_CHECK(r.stack_owned == false);
#endif
        TASK_CHECK(r.destroy_error == mpack_error_too_big);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Test cases: compatibility group                                           */
/* ------------------------------------------------------------------------- */

static int case_compatibility_fixed_seed_model(void) {
    model_reset(MODEL_SEED);

    enum { MODEL_COUNT = 4, MODEL_CAP = 4096 };
    static unsigned char encoded[MODEL_COUNT][MODEL_CAP];
    model_node_t* roots[MODEL_COUNT];
    size_t depths[MODEL_COUNT];
    size_t lens[MODEL_COUNT];

    /* Fixed seed yields two array-rooted and two map-rooted annotated trees
     * with guaranteed empty limit-level containers at depths 3,4,5,3. */
    for (int i = 0; i < MODEL_COUNT; ++i) {
        size_t D = (size_t)(3 + (i % 3));
        int root_kind = (i & 1) ? MODEL_MAP : MODEL_ARRAY;
        roots[i] = model_gen_spine(root_kind, D);
        depths[i] = model_max_depth(roots[i]);
        TASK_CHECK(depths[i] == D);
        TASK_CHECK(model_check_depths(roots[i], 1));
        lens[i] = encode_model(roots[i], encoded[i], MODEL_CAP);
        TASK_CHECK(lens[i] > 0 && lens[i] < MODEL_CAP);
    }

    const sched_t schedules[] = {
        SCHED_ALL, SCHED_STEP1, SCHED_STEP2, SCHED_STEP3,
        SCHED_STEP7, SCHED_STALL2, SCHED_STALL3
    };
    const size_t sched_count = sizeof(schedules) / sizeof(schedules[0]);

    for (int i = 0; i < MODEL_COUNT; ++i) {
        size_t D = depths[i];

        /* Legal at the exact annotated boundary: every delivery schedule
         * reaches the same complete tree with the same exact message size
         * and a structure identical to the independent C model. */
        for (size_t s = 0; s < sched_count; ++s) {
            model_run_t mr = run_model(roots[i], encoded[i], lens[i], D,
                                        schedules[s], false);
            TASK_CHECK(mr.stage.completed);
            TASK_CHECK(mr.stage.error == mpack_ok);
            TASK_CHECK(mr.stage.destroy_error == mpack_ok);
            TASK_CHECK(mr.stage.size == lens[i]);
            TASK_CHECK(mr.stage.api_size == lens[i]);
            TASK_CHECK(mr.structure_ok);

            /* Blocking entry with the non-stalling short-read schedules. */
            if (schedules[s] != SCHED_STALL2 && schedules[s] != SCHED_STALL3) {
                model_run_t mb = run_model(roots[i], encoded[i], lens[i], D,
                                           schedules[s], true);
                TASK_CHECK(mb.stage.completed);
                TASK_CHECK(mb.stage.error == mpack_ok);
                TASK_CHECK(mb.stage.size == lens[i]);
                TASK_CHECK(mb.structure_ok);
                TASK_CHECK(mb.stage.destroy_error == mpack_ok);
            }
        }

        /* One below the boundary: every schedule rejects at the same first
         * stage (the guaranteed depth-D empty spine container), with the same
         * sticky too_big error and the same tag offset. */
        run_result_t ref;
        memset(&ref, 0, sizeof(ref));
        bool have_ref = false;
        for (size_t s = 0; s < sched_count; ++s) {
            model_run_t mr = run_model(roots[i], encoded[i], lens[i], D - 1,
                                        schedules[s], false);
            TASK_CHECK(!mr.stage.completed);
            TASK_CHECK(mr.stage.error == mpack_error_too_big);
            TASK_CHECK(mr.stage.destroy_error == mpack_error_too_big);
            TASK_CHECK(mr.stage.reject_depth == D);
            TASK_CHECK(mr.structure_ok == false); /* no published tree */
            if (!have_ref) {
                ref = mr.stage;
                have_ref = true;
            } else {
                TASK_CHECK(mr.stage.reject_depth == ref.reject_depth);
                TASK_CHECK(mr.stage.size == ref.size);
            }

            if (schedules[s] != SCHED_STALL2 && schedules[s] != SCHED_STALL3) {
                model_run_t mb = run_model(roots[i], encoded[i], lens[i], D - 1,
                                           schedules[s], true);
                TASK_CHECK(!mb.stage.completed);
                TASK_CHECK(mb.stage.error == mpack_error_too_big);
                TASK_CHECK(mb.stage.reject_depth == D);
                TASK_CHECK(mb.stage.size == ref.size);
                TASK_CHECK(mb.stage.destroy_error == mpack_error_too_big);
            }
        }
        TASK_CHECK(have_ref);
    }

    return 0;
}

static int case_compatibility_boundary_sequence_and_reconfigure(void) {
    /* Part A: a message exactly at the depth boundary (depth 4, deepest empty)
     * immediately followed in the same stream by a shallower depth-1 message.
     * Zero-read/short-read delivery must publish both, restarting depth
     * counting at each root, with exact sizes and structures. */
    {
        unsigned char first[64], second[64], combined[128];
        size_t l1 = build_array_chain(first, sizeof(first), 4, true);
        size_t l2 = build_array_chain(second, sizeof(second), 1, false);
        TASK_CHECK(l1 == 4); /* four one-byte tags: 0x91 x3 + 0x90 */
        TASK_CHECK(l2 == 2); /* 0x91 0x07 */
        memcpy(combined, first, l1);
        memcpy(combined + l1, second, l2);

        sched_reader_t rd;
        memset(&rd, 0, sizeof(rd));
        rd.data = combined;
        rd.len = l1 + l2;
        sched_config(SCHED_STALL2, &rd.step, &rd.stall_mod);

        mpack_tree_t tree;
        mpack_tree_init_stream(&tree, &sched_read, &rd, SIZE_MAX, SIZE_MAX);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 4) == true);

        TASK_CHECK(drive_try(&tree));
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l1);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 4, true));

        TASK_CHECK(drive_try(&tree));
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l2);
        TASK_CHECK(check_array_chain(mpack_tree_root(&tree), 1, false));
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* The same sequence through the blocking entry with one-byte short reads
     * and repeated mpack_tree_parse() calls. */
    {
        unsigned char first[64], second[64], combined[128];
        size_t l1 = build_map_chain(first, sizeof(first), 3, true);
        size_t l2 = build_map_chain(second, sizeof(second), 1, false);
        TASK_CHECK(l1 > 0 && l2 > 0);
        memcpy(combined, first, l1);
        memcpy(combined + l1, second, l2);

        sched_reader_t rd;
        memset(&rd, 0, sizeof(rd));
        rd.data = combined;
        rd.len = l1 + l2;
        sched_config(SCHED_STEP1, &rd.step, &rd.stall_mod);

        mpack_tree_t tree;
        mpack_tree_init_stream(&tree, &sched_read, &rd, SIZE_MAX, SIZE_MAX);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 3) == true);

        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l1);
        TASK_CHECK(check_map_chain(mpack_tree_root(&tree), 3, true));

        mpack_tree_parse(&tree);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_ok);
        TASK_CHECK(mpack_tree_size(&tree) == l2);
        TASK_CHECK(check_map_chain(mpack_tree_root(&tree), 1, false));
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_ok);
    }

    /* Part B: changing the depth limit while a half message is suspended must
     * fail and leave the old configuration in effect; resuming then rejects
     * at the old limit, and the errored tree refuses further reconfiguration. */
    {
        unsigned char msg[64];
        size_t len = build_array_chain(msg, sizeof(msg), 5, true);
        TASK_CHECK(len == 5);

        sched_reader_t rd;
        memset(&rd, 0, sizeof(rd));
        rd.data = msg;
        rd.len = len;
        sched_config(SCHED_STALL2, &rd.step, &rd.stall_mod);

        mpack_tree_t tree;
        mpack_tree_init_stream(&tree, &sched_read, &rd, SIZE_MAX, SIZE_MAX);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, 2) == true);

        bool observed_suspension = false;
        for (int i = 0; i < 10000; ++i) {
            if (mpack_tree_try_parse(&tree))
                break;
            if (mpack_tree_error(&tree) != mpack_ok)
                break;
            observed_suspension = true;
            TASK_CHECK(tree.parser.state == mpack_tree_parse_state_in_progress);
            TASK_CHECK(mpack_tree_set_depth_limit(&tree, 99) == false);
            TASK_CHECK(mpack_tree_set_depth_limit(&tree, 0) == false);
            TASK_CHECK(tree.max_depth == 2);
            break; /* reconfigure attempt happens at the first suspension */
        }
        TASK_CHECK(observed_suspension);

        TASK_CHECK(drive_try(&tree) == false);
        TASK_CHECK(mpack_tree_error(&tree) == mpack_error_too_big);
        TASK_CHECK(tree.parser.level + 1 == 3); /* old limit 2 rejects depth 3 */
        TASK_CHECK(tree.max_depth == 2);
        TASK_CHECK(mpack_tree_set_depth_limit(&tree, SIZE_MAX) == false);
        TASK_CHECK(tree.max_depth == 2);
        TASK_CHECK(mpack_tree_destroy(&tree) == mpack_error_too_big);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Case registration (no main; task_review/driver.c provides it)             */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "normal",       "setter_lifecycle",                 case_normal_setter_lifecycle },
    { "normal",       "depth_semantics_and_entries",      case_normal_depth_semantics },
    { "boundary",     "exact_depth_and_empty_containers", case_boundary_exact_depth },
    { "boundary",     "byte_and_node_limits_independent", case_boundary_old_limits_still_apply },
    { "boundary",     "reject_before_stack_growth",       case_boundary_reject_before_stack_growth },
    { "compatibility", "fixed_seed_model_schedules",      case_compatibility_fixed_seed_model },
    { "compatibility", "boundary_sequence_and_reconfigure", case_compatibility_boundary_sequence_and_reconfigure },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
