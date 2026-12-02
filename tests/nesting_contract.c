/*
  Copyright (c) 2009-2017 Dave Gamble and cJSON contributors

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

/*
 * Structured fuzzing regression for the cJSON nesting contract.
 *
 * A small standalone structural model (independent of cJSON) generates short,
 * legal JSON from a fixed seed.  Containers are counted two different ways:
 * per root-to-leaf path (path depth) and cumulatively over the whole tree, so
 * the corpus distinguishes a path-depth policy (what cJSON implements) from a
 * cumulative-container-count policy.  Serialization records the opening
 * position of every container, which is the exact position the parser must
 * report when it rejects an over-limit tree.
 *
 * Each sample is parsed through cJSON_ParseWithLengthOpts on finite views with
 * and without a trailing NUL, and through cJSON_ParseWithOpts on the
 * NUL-terminated copy.  Accepted samples are rebuilt as independent cJSON
 * trees, rendered compactly through the allocating and preallocated print
 * entries, reparsed and structurally compared.  Over-limit trees must be
 * rejected by both print entry classes.  Preallocated buffers carry two-sided
 * sentinels: failures may touch the declared work area but never outside it.
 *
 * No external input, no deep files, and no production API changes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "task_support/check.h"

#define MAX_GEN_DEPTH 14
#define MAX_NODES 256
#define MAX_CHILDREN 16
#define TEXT_CAP 6144
#define GUARD 16
#define SEED 0x13572468u
#define RNG_TARGETS 14
#define RNG_VARIANTS 2
#define CORPUS_CAP 64
#define STRING_POOL_N 8
#define SPINE_SLACK 8

enum mkind
{
    LEAF = 0,
    ARR = 1,
    OBJ = 2
};

enum leaf_type
{
    LF_NUMBER = 0,
    LF_BOOL = 1,
    LF_NULL = 2,
    LF_STRING = 3
};

enum shape
{
    SHAPE_RNG = 0,
    SHAPE_THIN = 1,
    SHAPE_WIDE = 2,
    SHAPE_FLAT = 3,
    SHAPE_THIN_OBJ = 4,
    SHAPE_WIDE_OBJ = 5
};

enum parse_entry
{
    E_LEN_BARE = 0, /* ParseWithLengthOpts, exact length, no trailing NUL  */
    E_LEN_NUL = 1,  /* ParseWithLengthOpts, length includes the trailing NUL */
    E_OPTS_NUL = 2, /* ParseWithOpts, NUL terminated, NUL required           */
    PARSE_ENTRIES = 3
};

static const char *const PARSE_ENTRY_NAME[PARSE_ENTRIES] = {
    "len_bare", "len_nul", "opts_nul"
};

struct mnode
{
    int kind;
    int depth;                 /* containers on the path down to this node  */
    int child[MAX_CHILDREN];
    int nchildren;
    int leaf_type;
    int bool_value;
    int number_value;
    int string_id;
    char key[24];
    size_t open_pos;           /* serialization position of '[' or '{'      */
};

struct open_record
{
    size_t pos;
    int depth;
    int kind;
    int node;
};

struct model
{
    int id;
    int shape;
    int target_depth;
    struct mnode nodes[MAX_NODES];
    int count;
    int root;
    int max_depth;             /* deepest container depth in the tree       */
    int min_path_depth;        /* shallowest root-to-leaf container count    */
    int total_containers;      /* cumulative container count                 */
    int has_empty;
    int has_wide;
    int has_escaped;
    int has_siblings;
    int overflow;
    char text[TEXT_CAP];
    size_t len;
    struct open_record opens[MAX_NODES];
    int nopens;
    unsigned key_counter;
};

/* ---------------- deterministic PRNG (xorshift32) ---------------- */

static unsigned rng_state;

static void rng_seed(unsigned seed)
{
    rng_state = seed ? seed : 1u;
}

static unsigned rng_next(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static unsigned rng_below(unsigned bound)
{
    return bound ? (rng_next() % bound) : 0u;
}

/* Raw string contents; entries 2..7 all need legal JSON escaping. */
static const char *const STRING_POOL[STRING_POOL_N] = {
    "plain", "", "a\nb", "q\"q", "bs\\x", "t\th", "cr\rz", "\b\f"
};

/* ---------------- model construction ---------------- */

static int new_node(struct model *m, int kind, int depth)
{
    int id = m->count;
    struct mnode *node;
    if (id >= MAX_NODES)
    {
        m->overflow = 1;
        return -1;
    }
    node = &m->nodes[id];
    memset(node, 0, sizeof(*node));
    node->kind = kind;
    node->depth = depth;
    node->open_pos = (size_t)-1;
    m->count++;
    return id;
}

static void add_child(struct model *m, struct mnode *parent, int child_id)
{
    struct mnode *child;
    if (child_id < 0)
    {
        m->overflow = 1;
        return;
    }
    if (parent->nchildren >= MAX_CHILDREN)
    {
        m->overflow = 1;
        return;
    }
    child = &m->nodes[child_id];
    if (parent->kind == OBJ)
    {
        snprintf(child->key, sizeof(child->key), "k%u", m->key_counter++);
    }
    parent->child[parent->nchildren++] = child_id;
}

static int make_leaf(struct model *m, int force_string, int string_id)
{
    int id = new_node(m, LEAF, 0);
    struct mnode *node;
    unsigned roll;
    if (id < 0)
    {
        return id;
    }
    node = &m->nodes[id];
    roll = rng_below(100);
    if (force_string)
    {
        node->leaf_type = LF_STRING;
        node->string_id = string_id;
    }
    else if (roll < 35)
    {
        node->leaf_type = LF_NUMBER;
        node->number_value = (int)rng_below(1000);
    }
    else if (roll < 50)
    {
        node->leaf_type = LF_BOOL;
        node->bool_value = (int)rng_below(2);
    }
    else if (roll < 58)
    {
        node->leaf_type = LF_NULL;
    }
    else
    {
        node->leaf_type = LF_STRING;
        node->string_id = (int)rng_below(STRING_POOL_N);
    }
    if (node->leaf_type == LF_STRING && node->string_id >= 2)
    {
        m->has_escaped = 1;
    }
    return id;
}

static int make_empty_container(struct model *m, int depth)
{
    int id = new_node(m, (depth & 1) ? ARR : OBJ, depth);
    if (id >= 0)
    {
        m->has_empty = 1;
    }
    return id;
}

static int gen_value(struct model *m, int parent_depth, int target_depth);

static int gen_container(struct model *m, int depth, int target_depth)
{
    int id = new_node(m, (depth & 1) ? ARR : OBJ, depth);
    struct mnode *node;
    int i;
    if (id < 0)
    {
        return id;
    }
    node = &m->nodes[id];

    if (depth < target_depth)
    {
        /* the spine guarantees a root-to-leaf path of exactly target_depth */
        add_child(m, node, gen_container(m, depth + 1, target_depth));
        if (m->overflow)
        {
            return id;
        }
        /* optional siblings only while a node reserve remains for deeper levels */
        if (m->count + SPINE_SLACK < MAX_NODES)
        {
            int extras = (int)rng_below(2); /* short sibling branches */
            for (i = 0; (i < extras) && (m->count + SPINE_SLACK < MAX_NODES); i++)
            {
                add_child(m, node, gen_value(m, depth, target_depth));
            }
            if (!m->overflow && (rng_below(100) < 25) &&
                (m->count + 4 + SPINE_SLACK < MAX_NODES))
            {
                int wide = 2 + (int)rng_below(2); /* wide container */
                for (i = 0; i < wide; i++)
                {
                    add_child(m, node, make_leaf(m, 0, 0));
                }
                m->has_wide = 1;
            }
            if (!m->overflow && (rng_below(100) < 30) &&
                (m->count + 1 + SPINE_SLACK < MAX_NODES))
            {
                /* empty sibling container stays within the target depth */
                add_child(m, node, make_empty_container(m, depth + 1));
            }
        }
        if (node->nchildren > 1)
        {
            m->has_siblings = 1;
        }
    }
    else
    {
        int leaves = 1 + (int)rng_below(3);
        for (i = 0; i < leaves; i++)
        {
            /* deepest spine leaf always carries a string, rotating escapes */
            add_child(m, node, make_leaf(m, i == 0, (m->id + i) % STRING_POOL_N));
        }
        if (leaves > 1)
        {
            m->has_siblings = 1;
        }
    }

    if (node->nchildren == 0)
    {
        m->has_empty = 1;
    }
    return id;
}

static int gen_value(struct model *m, int parent_depth, int target_depth)
{
    if (parent_depth >= target_depth)
    {
        return make_leaf(m, 0, 0);
    }
    if ((m->count + SPINE_SLACK < MAX_NODES) && (rng_below(100) < 55))
    {
        return gen_container(m, parent_depth + 1, target_depth);
    }
    return make_leaf(m, 0, 0);
}

/* Explicit shapes for the controlled pairs. */

/* first_arr selects the parity of the depth-1 container, so both array and
 * object containers occur at every depth across the corpus. */
static int build_thin_kind(struct model *m, int depth, int target_depth,
                           int first_arr)
{
    int arr_here = ((depth - 1) % 2 == 0) ? first_arr : !first_arr;
    int id = new_node(m, arr_here ? ARR : OBJ, depth);
    struct mnode *node;
    if (id < 0)
    {
        return id;
    }
    node = &m->nodes[id];
    if (depth < target_depth)
    {
        add_child(m, node, build_thin_kind(m, depth + 1, target_depth, first_arr));
    }
    else
    {
        add_child(m, node, make_leaf(m, 1, (m->id + depth) % STRING_POOL_N));
    }
    return id;
}

static int build_thin(struct model *m, int depth, int target_depth)
{
    return build_thin_kind(m, depth, target_depth, 1);
}

static int build_wide_kind(struct model *m, int depth, int target_depth,
                           int first_arr)
{
    int arr_here = ((depth - 1) % 2 == 0) ? first_arr : !first_arr;
    int id = new_node(m, arr_here ? ARR : OBJ, depth);
    struct mnode *node;
    if (id < 0)
    {
        return id;
    }
    node = &m->nodes[id];
    if (depth < target_depth)
    {
        add_child(m, node, build_wide_kind(m, depth + 1, target_depth, first_arr));
        /* same-depth siblings add cumulative containers, not path depth */
        add_child(m, node, make_empty_container(m, depth + 1));
        add_child(m, node, make_empty_container(m, depth + 1));
        add_child(m, node, make_leaf(m, 0, 0));
        m->has_wide = 1;
        m->has_siblings = 1;
    }
    else
    {
        add_child(m, node, make_leaf(m, 1, (m->id + depth) % STRING_POOL_N));
        add_child(m, node, make_leaf(m, 0, 0));
        m->has_siblings = 1;
    }
    return id;
}

static int build_wide(struct model *m, int depth, int target_depth)
{
    return build_wide_kind(m, depth, target_depth, 1);
}

static void build_flat(struct model *m, int container_count)
{
    int id = new_node(m, ARR, 1);
    struct mnode *root;
    int i;
    if (id < 0)
    {
        return;
    }
    m->root = id;
    root = &m->nodes[id];
    for (i = 0; i < container_count - 1; i++)
    {
        add_child(m, root, make_empty_container(m, 2));
    }
    m->has_wide = 1;
}

static void model_init(struct model *m, int id, int shape, int target_depth)
{
    memset(m, 0, sizeof(*m));
    m->id = id;
    m->shape = shape;
    m->target_depth = target_depth;
    m->root = -1;
}

/* ---------------- serialization (records container open positions) ---------------- */

static void emit_char(struct model *m, char c)
{
    if (m->len < TEXT_CAP)
    {
        m->text[m->len++] = c;
    }
    else
    {
        m->overflow = 1;
    }
}

static void emit_raw(struct model *m, const char *s)
{
    while (*s)
    {
        emit_char(m, *s);
        s++;
    }
}

static void emit_json_string(struct model *m, const char *s)
{
    char escaped[8];
    emit_char(m, '"');
    for (; *s; s++)
    {
        switch (*s)
        {
            case '"':  emit_raw(m, "\\\""); break;
            case '\\': emit_raw(m, "\\\\"); break;
            case '\b': emit_raw(m, "\\b"); break;
            case '\f': emit_raw(m, "\\f"); break;
            case '\n': emit_raw(m, "\\n"); break;
            case '\r': emit_raw(m, "\\r"); break;
            case '\t': emit_raw(m, "\\t"); break;
            default:
                if ((unsigned char)*s < 32)
                {
                    snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)*s);
                    emit_raw(m, escaped);
                }
                else
                {
                    emit_char(m, *s);
                }
                break;
        }
    }
    emit_char(m, '"');
}

static void serialize(struct model *m, int id)
{
    struct mnode *node = &m->nodes[id];
    int i;
    char number[24];

    if (node->kind == LEAF)
    {
        switch (node->leaf_type)
        {
            case LF_NUMBER:
                snprintf(number, sizeof(number), "%d", node->number_value);
                emit_raw(m, number);
                break;
            case LF_BOOL:
                emit_raw(m, node->bool_value ? "true" : "false");
                break;
            case LF_NULL:
                emit_raw(m, "null");
                break;
            default:
                emit_json_string(m, STRING_POOL[node->string_id]);
                break;
        }
        return;
    }

    node->open_pos = m->len;
    if (m->nopens < MAX_NODES)
    {
        m->opens[m->nopens].pos = node->open_pos;
        m->opens[m->nopens].depth = node->depth;
        m->opens[m->nopens].kind = node->kind;
        m->opens[m->nopens].node = id;
        m->nopens++;
    }
    else
    {
        m->overflow = 1;
    }

    emit_char(m, node->kind == ARR ? '[' : '{');
    for (i = 0; i < node->nchildren; i++)
    {
        int child_id = node->child[i];
        if (node->kind == OBJ)
        {
            emit_json_string(m, m->nodes[child_id].key);
            emit_char(m, ':');
        }
        serialize(m, child_id);
        if (i + 1 < node->nchildren)
        {
            emit_char(m, ',');
        }
    }
    emit_char(m, node->kind == ARR ? ']' : '}');
}

static void walk_metrics(struct model *m, int id, int seen, int *max_depth, int *min_depth)
{
    struct mnode *node = &m->nodes[id];
    int i;
    if (node->kind == LEAF)
    {
        if (seen > *max_depth) { *max_depth = seen; }
        if (*min_depth < 0 || seen < *min_depth) { *min_depth = seen; }
        return;
    }
    m->total_containers++;
    if (node->nchildren == 0)
    {
        /* empty container is itself a leaf endpoint of a path */
        if (seen + 1 > *max_depth) { *max_depth = seen + 1; }
        if (*min_depth < 0 || seen + 1 < *min_depth) { *min_depth = seen + 1; }
        return;
    }
    for (i = 0; i < node->nchildren; i++)
    {
        walk_metrics(m, node->child[i], seen + 1, max_depth, min_depth);
    }
}

static void model_finalize(struct model *m)
{
    int max_depth = 0;
    int min_depth = -1;
    if (m->overflow || m->root < 0)
    {
        return;
    }
    serialize(m, m->root);
    walk_metrics(m, m->root, 0, &max_depth, &min_depth);
    m->max_depth = max_depth;
    m->min_path_depth = min_depth < 0 ? 0 : min_depth;
}

/* ---------------- corpus ---------------- */

static struct model corpus[CORPUS_CAP];
static int corpus_n;

static struct model *corpus_slot(void)
{
    if (corpus_n >= CORPUS_CAP)
    {
        return NULL;
    }
    return &corpus[corpus_n++];
}

static void corpus_init(void)
{
    int target;
    int variant;
    int id = 0;
    struct model *m;

    if (corpus_n)
    {
        return;
    }
    rng_seed(SEED);

    /* seeded structured-fuzzing corpus: every target depth, two widths */
    for (target = 1; target <= RNG_TARGETS; target++)
    {
        for (variant = 0; variant < RNG_VARIANTS; variant++)
        {
            m = corpus_slot();
            if (m == NULL) { return; }
            model_init(m, id++, SHAPE_RNG, target);
            m->root = gen_container(m, 1, target);
            model_finalize(m);
        }
    }

    /* controlled pairs around the configured limit, both container parities */
    {
        static const int offsets[] = {-1, 0, 1};
        int i;
        for (i = 0; i < (int)(sizeof(offsets) / sizeof(offsets[0])); i++)
        {
            int depth = CJSON_NESTING_LIMIT + offsets[i];
            if (depth < 1 || depth > MAX_GEN_DEPTH) { continue; }

            m = corpus_slot();
            if (m == NULL) { return; }
            model_init(m, id++, SHAPE_THIN, depth);
            m->root = build_thin(m, 1, depth);
            model_finalize(m);

            m = corpus_slot();
            if (m == NULL) { return; }
            model_init(m, id++, SHAPE_THIN_OBJ, depth);
            m->root = build_thin_kind(m, 1, depth, 0);
            model_finalize(m);

            m = corpus_slot();
            if (m == NULL) { return; }
            model_init(m, id++, SHAPE_WIDE, depth);
            m->root = build_wide(m, 1, depth);
            model_finalize(m);

            m = corpus_slot();
            if (m == NULL) { return; }
            model_init(m, id++, SHAPE_WIDE_OBJ, depth);
            m->root = build_wide_kind(m, 1, depth, 0);
            model_finalize(m);
        }

        /* same cumulative container count as a rejected chain, but depth 2 */
        m = corpus_slot();
        if (m != NULL)
        {
            model_init(m, id++, SHAPE_FLAT, 2);
            build_flat(m, CJSON_NESTING_LIMIT + 1);
            model_finalize(m);
        }
    }
}

static struct model *find_model(int shape, int target_depth)
{
    int i;
    for (i = 0; i < corpus_n; i++)
    {
        if (corpus[i].shape == shape && corpus[i].target_depth == target_depth)
        {
            return &corpus[i];
        }
    }
    return NULL;
}

/* ---------------- independent cJSON tree built from the model ---------------- */

static cJSON *build_tree(const struct model *m, int id)
{
    const struct mnode *node = &m->nodes[id];
    cJSON *item;
    int i;

    if (node->kind == LEAF)
    {
        switch (node->leaf_type)
        {
            case LF_NUMBER: return cJSON_CreateNumber((double)node->number_value);
            case LF_BOOL:   return cJSON_CreateBool(node->bool_value);
            case LF_NULL:   return cJSON_CreateNull();
            default:        return cJSON_CreateString(STRING_POOL[node->string_id]);
        }
    }

    item = (node->kind == ARR) ? cJSON_CreateArray() : cJSON_CreateObject();
    if (item == NULL)
    {
        return NULL;
    }
    for (i = 0; i < node->nchildren; i++)
    {
        cJSON *child = build_tree(m, node->child[i]);
        if (child == NULL)
        {
            cJSON_Delete(item);
            return NULL;
        }
        if (node->kind == ARR)
        {
            if (!cJSON_AddItemToArray(item, child))
            {
                cJSON_Delete(child);
                cJSON_Delete(item);
                return NULL;
            }
        }
        else
        {
            if (!cJSON_AddItemToObject(item, m->nodes[node->child[i]].key, child))
            {
                cJSON_Delete(child);
                cJSON_Delete(item);
                return NULL;
            }
        }
    }
    return item;
}

/* ---------------- coverage bookkeeping ---------------- */

struct coverage
{
    unsigned entry_attempts[PARSE_ENTRIES];
    unsigned entry_accept[PARSE_ENTRIES];
    unsigned entry_reject[PARSE_ENTRIES];
    unsigned class_accept[3];
    unsigned class_reject[3];
    int class_accept_min[3];
    int class_accept_max[3];
    int class_reject_min[3];
    int class_reject_max[3];
    int boundary_accept_seen;
    int boundary_reject_seen;
    unsigned ordinary_nonempty_success;
    int saw_empty;
    int saw_wide;
    int saw_escaped;
    int saw_siblings;
};

static struct coverage cov;

static void cov_depth(int kind, int depth, int accepted)
{
    if (accepted)
    {
        cov.class_accept[kind]++;
        if (cov.class_accept_min[kind] == 0 || depth < cov.class_accept_min[kind])
        {
            cov.class_accept_min[kind] = depth;
        }
        if (depth > cov.class_accept_max[kind])
        {
            cov.class_accept_max[kind] = depth;
        }
    }
    else
    {
        cov.class_reject[kind]++;
        if (cov.class_reject_min[kind] == 0 || depth < cov.class_reject_min[kind])
        {
            cov.class_reject_min[kind] = depth;
        }
        if (depth > cov.class_reject_max[kind])
        {
            cov.class_reject_max[kind] = depth;
        }
    }
}

static void cov_record_model(const struct model *m, int accepted)
{
    int i;
    int first_bad = -1;
    for (i = 0; i < m->nopens; i++)
    {
        if (m->opens[i].depth > CJSON_NESTING_LIMIT)
        {
            first_bad = i;
            break;
        }
    }
    for (i = 0; i < m->nopens; i++)
    {
        int depth = m->opens[i].depth;
        int kind = m->opens[i].kind;
        if (depth <= CJSON_NESTING_LIMIT)
        {
            cov_depth(kind, depth, 1);
            if (depth == CJSON_NESTING_LIMIT)
            {
                cov.boundary_accept_seen = 1;
            }
        }
        else if (i == first_bad)
        {
            cov_depth(kind, depth, 0);
            if (depth == CJSON_NESTING_LIMIT + 1)
            {
                cov.boundary_reject_seen = 1;
            }
        }
    }
    if (accepted && m->total_containers > 0 && m->nodes[m->root].nchildren > 0)
    {
        cov.ordinary_nonempty_success++;
    }
    cov.saw_empty |= m->has_empty;
    cov.saw_wide |= m->has_wide;
    cov.saw_escaped |= m->has_escaped;
    cov.saw_siblings |= m->has_siblings;
}

static int first_bad_open(const struct model *m, size_t *pos)
{
    int i;
    for (i = 0; i < m->nopens; i++)
    {
        if (m->opens[i].depth > CJSON_NESTING_LIMIT)
        {
            *pos = m->opens[i].pos;
            return i;
        }
    }
    return -1;
}

static int report_fail(int gen_id, const char *entry, const char *criterion)
{
    fprintf(stderr, "FAIL gen=%d limit=%d entry=%s criterion=%s\n",
            gen_id, (int)CJSON_NESTING_LIMIT, entry, criterion);
    return 0;
}

#define EXPECT(cond, id, entry, what) \
    TASK_CHECK((cond) || report_fail((id), (entry), (what)))

static int guards_intact(const unsigned char *guards, size_t len,
                         unsigned char pattern, int gen_id, const char *entry)
{
    size_t i;
    for (i = 0; i < len; i++)
    {
        if (guards[i] != pattern)
        {
            return report_fail(gen_id, entry, "guard_bytes");
        }
    }
    return 1;
}

/* ---------------- parsing group ---------------- */

static int check_model_parse(const struct model *m, int count_coverage)
{
    const int accepted_policy = (m->max_depth <= CJSON_NESTING_LIMIT);
    size_t bad_pos = 0;
    int has_bad = (first_bad_open(m, &bad_pos) >= 0);
    unsigned char *bare_block;
    unsigned char *nul_block;
    unsigned char *bare;
    unsigned char *nul;
    cJSON *reference;
    cJSON *parsed[PARSE_ENTRIES];
    const char *end[PARSE_ENTRIES];
    const char *policy_end;
    cJSON *policy_tree;
    int e;
    size_t i;

    EXPECT(!m->overflow, m->id, "model", "capacity");
    EXPECT(m->len > 0 && m->len < TEXT_CAP, m->id, "model", "text_size");
    EXPECT(has_bad == !accepted_policy, m->id, "model", "depth_policy_prediction");

    /* padded finite views: guard bands on both sides, never NUL inside guards */
    bare_block = (unsigned char *)malloc(GUARD + m->len + GUARD + 1);
    nul_block = (unsigned char *)malloc(GUARD + m->len + 1 + GUARD);
    EXPECT(bare_block != NULL && nul_block != NULL, m->id, "model", "alloc");
    if (bare_block == NULL || nul_block == NULL)
    {
        free(bare_block);
        free(nul_block);
        return 1;
    }
    memset(bare_block, 0xA5, GUARD + m->len + GUARD + 1);
    bare_block[GUARD + m->len + GUARD] = '\0';
    bare = bare_block + GUARD;
    memcpy(bare, m->text, m->len);

    memset(nul_block, 0x5A, GUARD + m->len + 1 + GUARD);
    nul = nul_block + GUARD;
    memcpy(nul, m->text, m->len);
    nul[m->len] = '\0';

    reference = build_tree(m, m->root);
    EXPECT(reference != NULL, m->id, "model", "reference_tree");

    end[E_LEN_BARE] = NULL;
    parsed[E_LEN_BARE] = cJSON_ParseWithLengthOpts((const char *)bare, m->len,
                                                   &end[E_LEN_BARE], 0);
    end[E_LEN_NUL] = NULL;
    parsed[E_LEN_NUL] = cJSON_ParseWithLengthOpts((const char *)nul, m->len + 1,
                                                  &end[E_LEN_NUL], 0);
    end[E_OPTS_NUL] = NULL;
    parsed[E_OPTS_NUL] = cJSON_ParseWithOpts((const char *)nul,
                                             &end[E_OPTS_NUL], 1);

    for (e = 0; e < PARSE_ENTRIES; e++)
    {
        if (accepted_policy)
        {
            EXPECT(parsed[e] != NULL, m->id, PARSE_ENTRY_NAME[e], "accept_expected");
            if (parsed[e] != NULL)
            {
                const unsigned char *base = (e == E_LEN_BARE) ? bare : nul;
                EXPECT(end[e] == (const char *)(base + m->len),
                       m->id, PARSE_ENTRY_NAME[e], "parse_end_position");
                EXPECT(reference != NULL &&
                       cJSON_Compare(reference, parsed[e], 1),
                       m->id, PARSE_ENTRY_NAME[e], "parsed_data_matches_model");
            }
        }
        else
        {
            EXPECT(parsed[e] == NULL, m->id, PARSE_ENTRY_NAME[e], "reject_expected");
            if (parsed[e] == NULL)
            {
                const unsigned char *base = (e == E_LEN_BARE) ? bare : nul;
                EXPECT(end[e] == (const char *)(base + bad_pos),
                       m->id, PARSE_ENTRY_NAME[e], "first_over_limit_container_position");
            }
        }
    }

    /* input policy mismatch: requiring NUL termination on a non-NUL view fails */
    policy_end = NULL;
    policy_tree = cJSON_ParseWithOpts((const char *)bare, &policy_end, 1);
    EXPECT(policy_tree == NULL, m->id, "opts_bare_required_nul", "nul_policy");
    if (policy_tree != NULL)
    {
        cJSON_Delete(policy_tree);
    }

    for (i = 0; i < GUARD; i++)
    {
        EXPECT(bare_block[i] == 0xA5, m->id, PARSE_ENTRY_NAME[E_LEN_BARE], "left_guard");
        EXPECT(bare_block[GUARD + m->len + i] == 0xA5,
               m->id, PARSE_ENTRY_NAME[E_LEN_BARE], "right_guard");
        EXPECT(nul_block[i] == 0x5A, m->id, "nul_view", "left_guard");
        EXPECT(nul_block[GUARD + m->len + 1 + i] == 0x5A,
               m->id, "nul_view", "right_guard");
    }

    for (e = 0; e < PARSE_ENTRIES; e++)
    {
        if (parsed[e] != NULL)
        {
            cJSON_Delete(parsed[e]);
        }
    }
    if (reference != NULL)
    {
        cJSON_Delete(reference);
    }
    free(bare_block);
    free(nul_block);

    if (count_coverage)
    {
        for (e = 0; e < PARSE_ENTRIES; e++)
        {
            cov.entry_attempts[e]++;
            if (accepted_policy) { cov.entry_accept[e]++; }
            else { cov.entry_reject[e]++; }
        }
        cov_record_model(m, accepted_policy);
    }
    return 0;
}

static int case_validate_models(void)
{
    int i;
    corpus_init();
    for (i = 0; i < corpus_n; i++)
    {
        const struct model *m = &corpus[i];
        EXPECT(!m->overflow, m->id, "model", "capacity");
        EXPECT(m->root >= 0 && m->count > 0, m->id, "model", "built");
        EXPECT(m->max_depth == m->target_depth, m->id, "model", "target_depth_reached");
        EXPECT(m->min_path_depth >= 1 && m->min_path_depth <= m->max_depth,
               m->id, "model", "path_depth_range");
        EXPECT(m->max_depth <= MAX_GEN_DEPTH, m->id, "model", "depth_cap");
        EXPECT(m->nopens == m->total_containers, m->id, "model", "open_records");
        EXPECT(m->len > 0 && m->text[m->len - 1] != '\0', m->id, "model", "finite_text");
    }
    return 0;
}

static int case_parse_rng_corpus(void)
{
    int i;
    corpus_init();
    for (i = 0; i < corpus_n; i++)
    {
        int rc = check_model_parse(&corpus[i], 1);
        if (rc)
        {
            return rc;
        }
    }
    return 0;
}

static int case_depth_vs_count_pairs(void)
{
    const int limit = CJSON_NESTING_LIMIT;
    static const int shapes[4] = {
        SHAPE_THIN, SHAPE_THIN_OBJ, SHAPE_WIDE, SHAPE_WIDE_OBJ
    };
    struct model *at[4];
    struct model *over[4];
    struct model *flat;
    size_t pos;
    int saw_array_bad = 0;
    int saw_object_bad = 0;
    int i;

    corpus_init();
    flat = find_model(SHAPE_FLAT, 2);
    EXPECT(flat != NULL, -1, "pairs", "pair_alloc");
    for (i = 0; i < 4; i++)
    {
        at[i] = find_model(shapes[i], limit);
        over[i] = find_model(shapes[i], limit + 1);
        EXPECT(at[i] != NULL && over[i] != NULL, -1, "pairs", "pair_alloc");
    }
    if (flat == NULL)
    {
        return 1;
    }
    for (i = 0; i < 4; i++)
    {
        if (at[i] == NULL || over[i] == NULL)
        {
            return 1;
        }
    }

    /* same path depth across shapes/parities, cumulative counts vary */
    for (i = 0; i < 4; i++)
    {
        EXPECT(at[i]->max_depth == limit, at[i]->id, "pairs", "same_depth");
        EXPECT(over[i]->max_depth == limit + 1, over[i]->id, "pairs", "over_depth");
        if (check_model_parse(at[i], 0) || check_model_parse(over[i], 0))
        {
            return 1;
        }
    }
    /* wide trees pack more cumulative containers than thin trees at equal depth */
    EXPECT(at[2]->total_containers > at[0]->total_containers,
           at[2]->id, "pairs", "cumulative_count_differs");
    EXPECT(at[3]->total_containers > at[1]->total_containers,
           at[3]->id, "pairs", "cumulative_count_differs");

    /* every over-limit shape is rejected exactly on its depth L+1 container */
    for (i = 0; i < 4; i++)
    {
        int bad = first_bad_open(over[i], &pos);
        EXPECT(bad >= 0, over[i]->id, "pairs", "bad_open_recorded");
        if (bad < 0)
        {
            return 1;
        }
        EXPECT(over[i]->opens[bad].depth == limit + 1,
               over[i]->id, "pairs", "reject_depth");
        saw_array_bad |= (over[i]->opens[bad].kind == ARR);
        saw_object_bad |= (over[i]->opens[bad].kind == OBJ);
    }
    /* alternating container parity: both kinds occur as the first bad one */
    EXPECT(saw_array_bad && saw_object_bad, -1, "pairs", "both_kinds_first_bad");

    /* same cumulative container count, different path depth: opposite verdict */
    EXPECT(flat->total_containers == over[0]->total_containers,
           flat->id, "pairs", "equal_cumulative_count");
    EXPECT(flat->max_depth < over[0]->max_depth, flat->id, "pairs", "depth_differs");
    EXPECT(flat->max_depth <= limit, flat->id, "pairs", "flat_accepted");
    if (check_model_parse(flat, 0))
    {
        return 1;
    }
    return 0;
}

static int case_coverage_summary(void)
{
    int e;
    int k;
    static const char *const class_name[3] = {0, "array", "object"};

    corpus_init();
    for (e = 0; e < PARSE_ENTRIES; e++)
    {
        printf("COV entry=%s attempts=%u accept=%u reject=%u\n",
               PARSE_ENTRY_NAME[e], cov.entry_attempts[e],
               cov.entry_accept[e], cov.entry_reject[e]);
        EXPECT(cov.entry_attempts[e] == (unsigned)corpus_n, -1,
               PARSE_ENTRY_NAME[e], "all_samples_covered");
        EXPECT(cov.entry_accept[e] > 0 && cov.entry_reject[e] > 0, -1,
               PARSE_ENTRY_NAME[e], "both_verdicts_covered");
    }
    for (k = ARR; k <= OBJ; k++)
    {
        printf("COV class=%s accept=%u(depth %d..%d) reject=%u(depth %d..%d)\n",
               class_name[k], cov.class_accept[k],
               cov.class_accept_min[k], cov.class_accept_max[k],
               cov.class_reject[k],
               cov.class_reject_min[k], cov.class_reject_max[k]);
        EXPECT(cov.class_accept[k] > 0 && cov.class_reject[k] > 0, -1,
               class_name[k], "both_classes_on_both_sides");
    }
    printf("COV boundary limit=%d accept_depth=%d_seen=%d reject_depth=%d_seen=%d\n",
           (int)CJSON_NESTING_LIMIT, (int)CJSON_NESTING_LIMIT,
           cov.boundary_accept_seen, (int)CJSON_NESTING_LIMIT + 1,
           cov.boundary_reject_seen);
    EXPECT(cov.boundary_accept_seen, -1, "boundary", "limit_depth_accepted");
    EXPECT(cov.boundary_reject_seen, -1, "boundary", "limit_plus_one_rejected");
    printf("COV shapes empty=%d wide=%d escaped=%d siblings=%d ordinary_nonempty_success=%u\n",
           cov.saw_empty, cov.saw_wide, cov.saw_escaped, cov.saw_siblings,
           cov.ordinary_nonempty_success);
    EXPECT(cov.saw_empty && cov.saw_wide && cov.saw_escaped && cov.saw_siblings,
           -1, "shapes", "required_shapes_present");
    EXPECT(cov.ordinary_nonempty_success > 0, -1, "shapes",
           "ordinary_nonempty_success_path");
    return 0;
}

/* ---------------- printing group ---------------- */

static cJSON *api_chain(int depth)
{
    cJSON *item = cJSON_CreateNumber(42);
    int i;
    if (item == NULL)
    {
        return NULL;
    }
    for (i = depth - 1; i >= 0; i--)
    {
        cJSON *wrap;
        if ((i + 1) & 1)
        {
            wrap = cJSON_CreateArray();
            if (wrap == NULL || !cJSON_AddItemToArray(wrap, item))
            {
                cJSON_Delete(item);
                cJSON_Delete(wrap);
                return NULL;
            }
        }
        else
        {
            wrap = cJSON_CreateObject();
            if (wrap == NULL || !cJSON_AddItemToObject(wrap, "k", item))
            {
                cJSON_Delete(item);
                cJSON_Delete(wrap);
                return NULL;
            }
        }
        item = wrap;
    }
    return item;
}

static cJSON *api_wide_chain(int depth)
{
    cJSON *item = cJSON_CreateNumber(42);
    cJSON *extra;
    int i;
    if (item == NULL)
    {
        return NULL;
    }
    for (i = depth - 1; i >= 0; i--)
    {
        cJSON *wrap = ((i + 1) & 1) ? cJSON_CreateArray() : cJSON_CreateObject();
        if (wrap == NULL)
        {
            cJSON_Delete(item);
            return NULL;
        }
        extra = cJSON_CreateNull();
        if (extra == NULL)
        {
            cJSON_Delete(item);
            cJSON_Delete(wrap);
            return NULL;
        }
        if (((i + 1) & 1))
        {
            if (!cJSON_AddItemToArray(wrap, item) || !cJSON_AddItemToArray(wrap, extra))
            {
                cJSON_Delete(item); cJSON_Delete(extra); cJSON_Delete(wrap);
                return NULL;
            }
        }
        else
        {
            if (!cJSON_AddItemToObject(wrap, "k", item) ||
                !cJSON_AddItemToObject(wrap, "z", extra))
            {
                cJSON_Delete(item); cJSON_Delete(extra); cJSON_Delete(wrap);
                return NULL;
            }
        }
        item = wrap;
    }
    return item;
}

static int case_compact_roundtrip(void)
{
    int i;
    corpus_init();
    for (i = 0; i < corpus_n; i++)
    {
        const struct model *m = &corpus[i];
        cJSON *tree;
        cJSON *re_alloc;
        cJSON *re_pre;
        char *printed;
        unsigned char *block;
        unsigned char *work;
        int rc;

        if (m->max_depth > CJSON_NESTING_LIMIT)
        {
            continue;
        }

        tree = build_tree(m, m->root);
        EXPECT(tree != NULL, m->id, "print", "reference_tree");
        if (tree == NULL)
        {
            return 1;
        }

        printed = cJSON_PrintUnformatted(tree);
        EXPECT(printed != NULL, m->id, "print_unformatted", "allocating_print");
        if (printed == NULL)
        {
            cJSON_Delete(tree);
            return 1;
        }
        EXPECT(strcmp(printed, m->text) == 0, m->id,
               "print_unformatted", "compact_text_matches_model");

        block = (unsigned char *)malloc(GUARD + TEXT_CAP + GUARD);
        EXPECT(block != NULL, m->id, "print_preallocated", "alloc");
        if (block == NULL)
        {
            cJSON_free(printed);
            cJSON_Delete(tree);
            return 1;
        }
        memset(block, 0x3C, GUARD + TEXT_CAP + GUARD);
        work = block + GUARD;
        rc = cJSON_PrintPreallocated(tree, (char *)work, TEXT_CAP, 0);
        EXPECT(rc, m->id, "print_preallocated", "preallocated_print");
        EXPECT(strcmp((const char *)work, printed) == 0, m->id,
               "print_preallocated", "two_print_entries_agree");
        EXPECT(guards_intact(block, GUARD, 0x3C, m->id, "print_preallocated") &&
               guards_intact(work + TEXT_CAP, GUARD, 0x3C, m->id,
                             "print_preallocated"),
               m->id, "print_preallocated", "sentinels");

        re_alloc = cJSON_ParseWithOpts(printed, NULL, 1);
        re_pre = cJSON_ParseWithLengthOpts((const char *)work,
                                           strlen((const char *)work) + 1, NULL, 0);
        EXPECT(re_alloc != NULL && cJSON_Compare(tree, re_alloc, 1),
               m->id, "print_unformatted", "reparse_structure");
        EXPECT(re_pre != NULL && cJSON_Compare(tree, re_pre, 1),
               m->id, "print_preallocated", "reparse_structure");

        if (re_alloc != NULL) { cJSON_Delete(re_alloc); }
        if (re_pre != NULL) { cJSON_Delete(re_pre); }
        free(block);
        cJSON_free(printed);
        cJSON_Delete(tree);
    }
    return 0;
}

static int case_over_limit_print_reject(void)
{
    int depths[2];
    int i;
    depths[0] = CJSON_NESTING_LIMIT + 1;
    depths[1] = CJSON_NESTING_LIMIT + 2;

    for (i = 0; i < 2; i++)
    {
        cJSON *chain = api_chain(depths[i]);
        cJSON *wide = api_wide_chain(depths[i]);
        unsigned char *block;
        unsigned char *work;
        int rc;
        char *formatted;
        char *compact;

        EXPECT(chain != NULL && wide != NULL, depths[i], "print", "deep_tree_build");
        if (chain == NULL || wide == NULL)
        {
            cJSON_Delete(chain);
            cJSON_Delete(wide);
            return 1;
        }

        /* allocating print entry class: formatted and compact must refuse */
        formatted = cJSON_Print(chain);
        compact = cJSON_PrintUnformatted(chain);
        EXPECT(formatted == NULL && compact == NULL, depths[i],
               "print_alloc_chain", "over_limit_rejected");
        cJSON_free(formatted);
        cJSON_free(compact);
        formatted = cJSON_Print(wide);
        compact = cJSON_PrintUnformatted(wide);
        EXPECT(formatted == NULL && compact == NULL, depths[i],
               "print_alloc_wide", "over_limit_rejected");
        cJSON_free(formatted);
        cJSON_free(compact);

        /* preallocated print entry class: refusal without out-of-range writes */
        block = (unsigned char *)malloc(GUARD + TEXT_CAP + GUARD);
        EXPECT(block != NULL, depths[i], "print_preallocated", "alloc");
        if (block == NULL)
        {
            cJSON_Delete(chain);
            cJSON_Delete(wide);
            return 1;
        }
        memset(block, 0x69, GUARD + TEXT_CAP + GUARD);
        work = block + GUARD;
        rc = cJSON_PrintPreallocated(chain, (char *)work, TEXT_CAP, 0);
        EXPECT(!rc, depths[i], "print_preallocated_chain", "over_limit_rejected");
        EXPECT(guards_intact(block, GUARD, 0x69, depths[i],
                             "print_preallocated_chain") &&
               guards_intact(work + TEXT_CAP, GUARD, 0x69, depths[i],
                             "print_preallocated_chain"),
               depths[i], "print_preallocated_chain", "sentinels");
        rc = cJSON_PrintPreallocated(wide, (char *)work, TEXT_CAP, 1);
        EXPECT(!rc, depths[i], "print_preallocated_wide", "over_limit_rejected");
        EXPECT(guards_intact(block, GUARD, 0x69, depths[i],
                             "print_preallocated_wide") &&
               guards_intact(work + TEXT_CAP, GUARD, 0x69, depths[i],
                             "print_preallocated_wide"),
               depths[i], "print_preallocated_wide", "sentinels");

        free(block);
        cJSON_Delete(chain);
        cJSON_Delete(wide);
    }
    return 0;
}

/* ---------------- bounds group ---------------- */

static int case_preallocated_sentinels(void)
{
    struct model *shallow = find_model(SHAPE_RNG, 2);
    cJSON *tree;
    unsigned char *block;
    unsigned char *work;
    int rc;
    const int work_len = 4; /* deliberately too small for the rendered text */

    corpus_init();
    EXPECT(shallow != NULL, -1, "bounds", "shallow_model");
    if (shallow == NULL)
    {
        return 1;
    }
    tree = build_tree(shallow, shallow->root);
    EXPECT(tree != NULL, shallow->id, "bounds", "reference_tree");
    if (tree == NULL)
    {
        return 1;
    }

    block = (unsigned char *)malloc(GUARD + (size_t)work_len + GUARD);
    EXPECT(block != NULL, shallow->id, "bounds", "alloc");
    if (block == NULL)
    {
        cJSON_Delete(tree);
        return 1;
    }
    memset(block, 0x7B, GUARD + (size_t)work_len + GUARD);
    work = block + GUARD;

    /* capacity failure: in-range work area may be reused, outside stays put */
    rc = cJSON_PrintPreallocated(tree, (char *)work, work_len, 0);
    EXPECT(!rc, shallow->id, "print_preallocated_tight", "capacity_failure");
    EXPECT(guards_intact(block, GUARD, 0x7B, shallow->id,
                         "print_preallocated_tight") &&
           guards_intact(work + work_len, GUARD, 0x7B, shallow->id,
                         "print_preallocated_tight"),
           shallow->id, "print_preallocated_tight", "sentinels");

    /* a large enough buffer succeeds and still never crosses the range */
    free(block);
    block = (unsigned char *)malloc(GUARD + TEXT_CAP + GUARD);
    EXPECT(block != NULL, shallow->id, "bounds", "alloc");
    if (block == NULL)
    {
        cJSON_Delete(tree);
        return 1;
    }
    memset(block, 0x7B, GUARD + TEXT_CAP + GUARD);
    work = block + GUARD;
    rc = cJSON_PrintPreallocated(tree, (char *)work, TEXT_CAP, 0);
    EXPECT(rc, shallow->id, "print_preallocated_roomy", "success");
    EXPECT(strcmp((const char *)work, shallow->text) == 0, shallow->id,
           "print_preallocated_roomy", "compact_text_matches_model");
    EXPECT(guards_intact(block, GUARD, 0x7B, shallow->id,
                         "print_preallocated_roomy") &&
           guards_intact(work + TEXT_CAP, GUARD, 0x7B, shallow->id,
                         "print_preallocated_roomy"),
           shallow->id, "print_preallocated_roomy", "sentinels");

    free(block);
    cJSON_Delete(tree);
    return 0;
}

static int case_finite_view_guards(void)
{
    /*
     * Re-run the boundary samples through every parse entry on guarded finite
     * views and assert the ordinary-depth, non-empty success path exists plus
     * the exact-limit accept and over-limit reject positions.
     */
    struct model *at_limit = find_model(SHAPE_THIN, CJSON_NESTING_LIMIT);
    struct model *over_limit = find_model(SHAPE_THIN, CJSON_NESTING_LIMIT + 1);
    struct model *ordinary = find_model(SHAPE_RNG, 2);
    size_t bad_pos = 0;

    corpus_init();
    EXPECT(at_limit != NULL && over_limit != NULL && ordinary != NULL,
           -1, "bounds", "boundary_models");
    if (at_limit == NULL || over_limit == NULL || ordinary == NULL)
    {
        return 1;
    }
    EXPECT(at_limit->max_depth == CJSON_NESTING_LIMIT, at_limit->id,
           "bounds", "exact_limit_sample");
    EXPECT(over_limit->max_depth == CJSON_NESTING_LIMIT + 1, over_limit->id,
           "bounds", "over_limit_sample");
    EXPECT(first_bad_open(over_limit, &bad_pos) >= 0, over_limit->id,
           "bounds", "over_limit_position_recorded");
    EXPECT(ordinary->total_containers > 0 &&
           ordinary->nodes[ordinary->root].nchildren > 0,
           ordinary->id, "bounds", "ordinary_nonempty");

    if (check_model_parse(at_limit, 0) || check_model_parse(over_limit, 0) ||
        check_model_parse(ordinary, 0))
    {
        return 1;
    }
    return 0;
}

/* ---------------- registration ---------------- */

const struct task_case task_cases[] = {
    {"parsing",  "model_integrity",          case_validate_models},
    {"parsing",  "rng_corpus_contract",      case_parse_rng_corpus},
    {"parsing",  "depth_vs_count_pairs",     case_depth_vs_count_pairs},
    {"parsing",  "coverage_summary",         case_coverage_summary},
    {"printing", "compact_roundtrip",        case_compact_roundtrip},
    {"printing", "over_limit_print_reject",  case_over_limit_print_reject},
    {"bounds",   "finite_view_guards",       case_finite_view_guards},
    {"bounds",   "preallocated_sentinels",   case_preallocated_sentinels}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
