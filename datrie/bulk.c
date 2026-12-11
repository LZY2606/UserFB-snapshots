/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * bulk.c - Fast bulk construction of libdatrie double-array tries
 *
 * The incremental Aoe insertion in darray.c relocates whole node sets and
 * keeps its free list sorted by linear scan, which makes shuffled batch
 * imports and large deletes super-linear.  This builder takes the complete
 * key set (after the same last-wins deduplication semantics as sequential
 * trie_store()), derives the compressed DA+tail topology from the sorted
 * keys, and assigns double-array cells with a bitset-backed first-fit
 * placement in essentially linear time.
 *
 * The emitted structures follow the exact on-disk and walk conventions of
 * the original engine:
 *   - cell 0 is the signature/count header, cell 1 the free-list header,
 *     cell 2 the root node (check == 0);
 *   - a normal node has positive BASE and children at BASE+label with
 *     CHECK[child] == parent index;
 *   - a separate (leaf) node has negative BASE = -(tail index), and its
 *     Tail block holds the remaining suffix plus the terminator;
 *   - the terminator label 0 marks a key ending at a node that also has
 *     extensions (prefix keys).
 * Therefore the result is a plain .tri file that the old library can read
 * and keep editing.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "bulk.h"
#include "alpha-map-private.h"
#include "trie-private.h"

/* Double-array header layout (see darray.c) */
#define BULK_DA_POOL_BEGIN   3   /* first usable cell index */
#define BULK_DA_FREE_HDR     1   /* free circular-list header cell */
#define BULK_DA_ROOT_CELL    2   /* fixed root index */

/*------------------------------*
 *    bitset (cell occupancy)   *
 *------------------------------*/

typedef struct {
    uint64_t *w;
    int       nwords;
} Bits;

static void
bits_init (Bits *b)
{
    b->w = NULL;
    b->nwords = 0;
}

static Bool
bits_grow (Bits *b, int nwords)
{
    uint64_t *nw;

    if (nwords <= b->nwords)
        return TRUE;
    nw = (uint64_t *) realloc (b->w, (size_t) nwords * sizeof (uint64_t));
    if (UNLIKELY (!nw))
        return FALSE;
    memset (nw + b->nwords, 0,
            (size_t) (nwords - b->nwords) * sizeof (uint64_t));
    b->w = nw;
    b->nwords = nwords;
    return TRUE;
}

static int
bits_get (const Bits *b, int idx)
{
    int w = idx >> 6;

    if (w >= b->nwords)
        return 0;
    return (int) ((b->w[w] >> (idx & 63)) & 1ULL);
}

static Bool
bits_set (Bits *b, int idx)
{
    int w = idx >> 6;

    if (w >= b->nwords && !bits_grow (b, w + 1))
        return FALSE;
    b->w[w] |= 1ULL << (idx & 63);
    return TRUE;
}

/* Return the first free (unset) bit at or after @a from. */
static int
bits_next_free (Bits *b, int from)
{
    int w, bit;
    uint64_t word;

    if (from < 0)
        from = 0;
    w = from >> 6;
    bit = from & 63;
    if (w >= b->nwords && !bits_grow (b, w + 1024))
        return -1;

    word = ~b->w[w] & (~0ULL << bit);
    for (;;) {
        if (word)
            return (w << 6) + __builtin_ctzll (word);
        ++w;
        if (w >= b->nwords && !bits_grow (b, b->nwords + 1024))
            return -1;
        word = ~b->w[w];
    }
}

/*------------------------------*
 *    mapped records            *
 *------------------------------*/

typedef struct {
    TrieChar  *kb;      /* mapped key bytes, no terminator */
    int        len;
    TrieData   data;
    int        order;   /* position in the input array (last-wins) */
} BRec;

static int
rec_cmp (const void *a, const void *b)
{
    const BRec *x = (const BRec *) a;
    const BRec *y = (const BRec *) b;
    int m = x->len < y->len ? x->len : y->len;
    int c;

    c = memcmp (x->kb, y->kb, (size_t) m);
    if (c != 0)
        return c < 0 ? -1 : 1;
    if (x->len != y->len)
        return x->len < y->len ? -1 : 1;
    return 0;
}

/*------------------------------*
 *    full prefix trie          *
 *    (compact sibling chains)  *
 *------------------------------*/

typedef struct {
    int         parent;
    TrieChar    label;       /* label on the edge from parent */
    int         first_child;
    int         next_sib;
    Bool        terminal;    /* a key ends at this node */
    TrieData    term_data;   /* data of that key (may be TRIE_DATA_ERROR) */
} FNode;

typedef struct {
    FNode *a;
    int    n;
    int    cap;
} FArr;

static int
fnode_push (FArr *f, FNode node)
{
    if (f->n == f->cap) {
        int nc = f->cap ? f->cap * 2 : 256;
        FNode *na = (FNode *) realloc (f->a, (size_t) nc * sizeof (FNode));
        if (UNLIKELY (!na))
            return -1;
        f->a = na;
        f->cap = nc;
    }
    f->a[f->n] = node;
    return f->n++;
}

static int
fnode_find_child (const FArr *f, int p, TrieChar c)
{
    int ci;

    for (ci = f->a[p].first_child; ci >= 0; ci = f->a[ci].next_sib) {
        if (f->a[ci].label == c)
            return ci;
    }
    return -1;
}

static int
fnode_child_count (const FArr *f, int p)
{
    int n = 0, ci;

    for (ci = f->a[p].first_child; ci >= 0; ci = f->a[ci].next_sib)
        ++n;
    return n;
}

/*------------------------------*
 *    emitted DA skeleton        *
 *------------------------------*/

typedef struct EEdge {
    TrieChar    label;
    int         child_enode;  /* >=0: normal ENode; -1: separate leaf */
    int         sep_cell;     /* assigned DA cell of the separate node */
    int         parent_da;    /* DA index of the parent ENode */
    TrieData    data;         /* leaf data */
    TrieChar   *suffix;       /* tail bytes after the first label */
    int         suffix_len;
} EEdge;

typedef struct ENode {
    EEdge      *e;
    int         n;
    int         cap;
    int         da_index;     /* assigned DA cell index */
    int         parent_da;
    TrieIndex   base;          /* assigned BASE value */
} ENode;

typedef struct {
    ENode *a;
    int    n;
    int    cap;
} EArr;

static int
enode_push (EArr *E)
{
    if (E->n == E->cap) {
        int nc = E->cap ? E->cap * 2 : 128;
        ENode *na = (ENode *) realloc (E->a, (size_t) nc * sizeof (ENode));
        if (UNLIKELY (!na))
            return -1;
        E->a = na;
        E->cap = nc;
    }
    E->a[E->n].e = NULL;
    E->a[E->n].n = 0;
    E->a[E->n].cap = 0;
    E->a[E->n].da_index = -1;
    E->a[E->n].parent_da = -1;
    E->a[E->n].base = 0;
    return E->n++;
}

static Bool
eedge_add (EArr *E, int ei, const EEdge *ed)
{
    ENode *en = &E->a[ei];

    if (en->n == en->cap) {
        int nc = en->cap ? en->cap * 2 : 4;
        EEdge *ne = (EEdge *) realloc (en->e, (size_t) nc * sizeof (EEdge));
        if (UNLIKELY (!ne))
            return FALSE;
        en->e = ne;
        en->cap = nc;
    }
    en->e[en->n++] = *ed;
    return TRUE;
}

/*
 * Emit the DA skeleton for full-trie node @a fidx.
 * Returns the index of the corresponding ENode, or -1 on failure.
 *
 * Compression rule: a chain of unary, non-terminal full-trie nodes is
 * folded into one DA edge plus a Tail suffix when it ends at a plain key
 * leaf; when it reaches a branching/terminal-with-children decision node,
 * the chain characters are emitted as a sequence of unary DA nodes and the
 * decision node is emitted recursively.
 */
static int
emit_skeleton (EArr *E, const FArr *F, int fidx)
{
    int ei;
    const FNode *X;
    int cy;

    ei = enode_push (E);
    if (ei < 0)
        return -1;
    X = &F->a[fidx];

    /* Key ending exactly at this node (prefix key): terminator edge 0
     * leads to a separate node with an empty tail. */
    if (X->terminal) {
        EEdge ed;

        memset (&ed, 0, sizeof ed);
        ed.label = TRIE_CHAR_TERM;
        ed.child_enode = -1;
        ed.sep_cell = -1;
        ed.parent_da = -1;
        ed.data = X->term_data;
        ed.suffix = NULL;
        ed.suffix_len = 0;
        if (!eedge_add (E, ei, &ed))
            return -1;
    }

    for (cy = X->first_child; cy >= 0; cy = F->a[cy].next_sib) {
        TrieChar *chain = NULL;
        int       clen = 0, ccap = 0;
        int       cur = cy;
        int       end_leaf;
        int       prev, i;

        for (;;) {
            TrieChar lc = F->a[cur].label;

            if (clen == ccap) {
                int nc = ccap ? ccap * 2 : 16;
                TrieChar *ncbuf = (TrieChar *) realloc (chain,
                                                        (size_t) nc);
                if (UNLIKELY (!ncbuf)) {
                    free (chain);
                    return -1;
                }
                chain = ncbuf;
                ccap = nc;
            }
            chain[clen++] = lc;

            if (F->a[cur].terminal ||
                fnode_child_count (F, cur) != 1)
                break;
            cur = F->a[cur].first_child;
        }

        end_leaf = (F->a[cur].terminal &&
                    fnode_child_count (F, cur) == 0);

        if (end_leaf) {
            /* Case A: one DA edge for chain[0]; the rest is the tail. */
            EEdge ed;

            memset (&ed, 0, sizeof ed);
            ed.label = chain[0];
            ed.child_enode = -1;
            ed.sep_cell = -1;
            ed.parent_da = -1;
            ed.data = F->a[cur].term_data;
            ed.suffix_len = clen - 1;
            if (ed.suffix_len > 0) {
                ed.suffix = (TrieChar *) malloc ((size_t) ed.suffix_len);
                if (UNLIKELY (!ed.suffix)) {
                    free (chain);
                    return -1;
                }
                memcpy (ed.suffix, chain + 1, (size_t) ed.suffix_len);
            } else {
                ed.suffix = NULL;
            }
            if (!eedge_add (E, ei, &ed)) {
                free (ed.suffix);
                free (chain);
                return -1;
            }
        } else {
            /* Case B: expand the chain into unary DA nodes, then emit the
             * decision node itself. */
            prev = ei;
            for (i = 0; i < clen; i++) {
                int target;
                EEdge ed;

                if (i == clen - 1) {
                    target = emit_skeleton (E, F, cur);
                    if (target < 0) {
                        free (chain);
                        return -1;
                    }
                } else {
                    target = enode_push (E);
                    if (target < 0) {
                        free (chain);
                        return -1;
                    }
                }

                memset (&ed, 0, sizeof ed);
                ed.label = chain[i];
                ed.child_enode = target;
                ed.sep_cell = -1;
                ed.parent_da = -1;
                ed.data = TRIE_DATA_ERROR;
                ed.suffix = NULL;
                ed.suffix_len = 0;
                if (!eedge_add (E, prev, &ed)) {
                    free (chain);
                    return -1;
                }
                prev = target;
            }
        }

        free (chain);
    }

    return ei;
}

/*------------------------------*
 *    cell placement            *
 *------------------------------*/

typedef struct {
    TrieChar lab;
    int      edge_pos;
} LabelOrder;

static int
label_order_cmp (const void *a, const void *b)
{
    TrieChar x = ((const LabelOrder *) a)->lab;
    TrieChar y = ((const LabelOrder *) b)->lab;

    if (x < y) return -1;
    if (x > y) return 1;
    return 0;
}

/*------------------------------*
 *    public builder            *
 *------------------------------*/

Bool
bulk_build (const AlphaMap      *am,
            const TrieBulkEntry *entries,
            int                   n,
            DArray              **out_da,
            Tail                **out_tail)
{
    BRec    *recs = NULL;
    BRec    *uniq = NULL;
    int      nr = 0, K = 0;
    FArr     F = { NULL, 0, 0 };
    EArr     E = { NULL, 0, 0 };
    Bits     bits;
    DArray  *da = NULL;
    Tail    *tail = NULL;
    int      i, j, run_i;
    int      ncells, max_cell = BULK_DA_ROOT_CELL;

    bits_init (&bits);

    if (n <= 0 || !entries) {
        *out_da = da_new ();
        *out_tail = tail_new ();
        return (*out_da && *out_tail);
    }

    /*---- map every record to packed TrieChar bytes ----*/
    recs = (BRec *) malloc ((size_t) n * sizeof (BRec));
    if (UNLIKELY (!recs))
        return FALSE;

    for (i = 0; i < n; i++) {
        const AlphaChar *key = entries[i].key;
        int L = 0, k;
        TrieChar *kb;

        if (!key)
            continue;
        while (key[L] != 0)
            ++L;

        kb = (TrieChar *) malloc ((size_t) (L ? L : 1));
        if (UNLIKELY (!kb)) {
            goto cleanup_recs;
        }
        for (k = 0; k < L; k++) {
            TrieIndex tc = alpha_map_char_to_trie (am, key[k]);

            if (tc == TRIE_INDEX_MAX)
                break;
            kb[k] = (TrieChar) tc;
        }
        if (k < L) {
            free (kb);
            continue;   /* unmappable character: same as failed store */
        }

        recs[nr].kb = kb;
        recs[nr].len = L;
        recs[nr].data = entries[i].data;
        recs[nr].order = i;
        ++nr;
    }

    if (nr == 0) {
        free (recs);
        *out_da = da_new ();
        *out_tail = tail_new ();
        return (*out_da && *out_tail);
    }

    /*---- sort by mapped byte string, dedup last-order wins ----*/
    qsort (recs, (size_t) nr, sizeof (BRec), rec_cmp);

    uniq = (BRec *) malloc ((size_t) nr * sizeof (BRec));
    if (UNLIKELY (!uniq)) {
        goto cleanup_recs;
    }

    for (run_i = 0; run_i < nr;) {
        int run_j = run_i + 1;
        int best = run_i;
        int t;

        while (run_j < nr &&
               recs[run_j].len == recs[run_i].len &&
               memcmp (recs[run_j].kb, recs[run_i].kb,
                       (size_t) recs[run_i].len) == 0)
            ++run_j;

        for (t = run_i + 1; t < run_j; t++) {
            if (recs[t].order > recs[best].order)
                best = t;
        }
        for (t = run_i; t < run_j; t++) {
            if (t != best)
                free (recs[t].kb);
        }
        uniq[K++] = recs[best];
        run_i = run_j;
    }
    free (recs);
    recs = NULL;

    /*---- build the full prefix trie ----*/
    if (fnode_push (&F, (FNode) { -1, TRIE_CHAR_TERM, -1, -1, FALSE,
                                  TRIE_DATA_ERROR }) < 0) {
        goto cleanup_uniq;
    }

    for (i = 0; i < K; i++) {
        int cur = 0;
        int k;

        for (k = 0; k < uniq[i].len; k++) {
            TrieChar c = uniq[i].kb[k];
            int ch = fnode_find_child (&F, cur, c);

            if (ch < 0) {
                FNode nd;

                nd.parent = cur;
                nd.label = c;
                nd.first_child = -1;
                nd.next_sib = F.a[cur].first_child;
                nd.terminal = FALSE;
                nd.term_data = TRIE_DATA_ERROR;
                ch = fnode_push (&F, nd);
                if (ch < 0) {
                    goto cleanup_etree;
                }
                F.a[cur].first_child = ch;
            }
            cur = ch;
        }
        F.a[cur].terminal = TRUE;
        F.a[cur].term_data = uniq[i].data;
    }

    /*---- emit the compressed DA skeleton ----*/
    if (emit_skeleton (&E, &F, 0) < 0) {
        goto cleanup_etree;
    }
    E.a[0].da_index = BULK_DA_ROOT_CELL;
    E.a[0].parent_da = 0;

    /*---- bitset of occupied target cells; reserve header cells ----*/
    if (!bits_set (&bits, 0) || !bits_set (&bits, BULK_DA_FREE_HDR) ||
        !bits_set (&bits, BULK_DA_ROOT_CELL)) {
        goto cleanup_etree;
    }
    max_cell = BULK_DA_ROOT_CELL;

    /*---- assign BASE/cell indices top-down ----*/
    for (i = 0; i < E.n; i++) {
        ENode *en = &E.a[i];
        LabelOrder *ord;
        int ne = en->n;
        int cmin, anchor;
        int pass;

        if (i == 0)
            en->da_index = BULK_DA_ROOT_CELL;   /* root cell 2 */

        ord = (LabelOrder *) malloc ((size_t) (ne ? ne : 1)
                                     * sizeof (LabelOrder));
        if (UNLIKELY (!ord)) {
            goto cleanup_etree;
        }
        for (j = 0; j < ne; j++) {
            ord[j].lab = en->e[j].label;
            ord[j].edge_pos = j;
        }
        qsort (ord, (size_t) ne, sizeof (LabelOrder), label_order_cmp);

        cmin = ne ? ord[0].lab : 0;
        anchor = BULK_DA_POOL_BEGIN;
        if (anchor < cmin + 1)
            anchor = cmin + 1;   /* keep BASE >= 1 */

        en->base = -1;
        for (pass = 0; pass < 100000000; pass++) {
            int a2;
            int B;
            Bool fits = TRUE;

            a2 = bits_next_free (&bits, anchor);
            if (a2 < 0) {
                free (ord);
                goto cleanup_etree;
            }
            anchor = a2;
            B = anchor - cmin;
            if (B < 1) {
                anchor++;
                continue;
            }
            for (j = 0; j < ne; j++) {
                int slot = B + ord[j].lab;

                if (bits_get (&bits, slot)) {
                    fits = FALSE;
                    break;
                }
            }
            if (fits) {
                en->base = (TrieIndex) B;
                break;
            }
            anchor++;
        }

        if (en->base < 0) {
            free (ord);
            goto cleanup_etree;
        }

        /* commit the placement (iterate in sorted label order) */
        for (j = 0; j < ne; j++) {
            EEdge *ed = &en->e[ord[j].edge_pos];
            int slot = en->base + ed->label;

            if (!bits_set (&bits, slot)) {
                free (ord);
                goto cleanup_etree;
            }
            if (slot > max_cell)
                max_cell = slot;
            ed->parent_da = en->da_index;
            if (ed->child_enode >= 0) {
                E.a[ed->child_enode].da_index = slot;
                E.a[ed->child_enode].parent_da = en->da_index;
            } else {
                ed->sep_cell = slot;
            }
        }
        free (ord);
    }

    ncells = max_cell + 1;

    /*---- materialize DArray ----*/
    da = da_new ();
    if (UNLIKELY (!da)) {
        goto cleanup_etree;
    }
    if (!da_bulk_resize (da, ncells)) {
        goto cleanup_da;
    }

    /* header cell 0: signature stays DA_SIGNATURE from da_new; count */
    da_set_check (da, 0, ncells);

    /* root node cell 2 */
    da_set_base (da, BULK_DA_ROOT_CELL, E.a[0].base);
    da_set_check (da, BULK_DA_ROOT_CELL, 0);

    /* normal ENode cells */
    for (i = 1; i < E.n; i++) {
        da_set_base (da, E.a[i].da_index, E.a[i].base);
        da_set_check (da, E.a[i].da_index, E.a[i].parent_da);
    }

    /* free list over unused cells, kept sorted by index (same circular
     * doubly-linked convention as da_extend_pool/da_free_cell) */
    {
        int first = -1, last = -1, prev = BULK_DA_FREE_HDR;
        int f;

        for (f = BULK_DA_POOL_BEGIN; f < ncells; f++) {
            if (bits_get (&bits, f))
                continue;
            if (first < 0)
                first = f;
            da_set_base (da, f, -prev);
            if (last >= 0)
                da_set_check (da, last, -f);
            last = f;
            prev = f;
        }
        if (first < 0) {
            da_set_base (da, BULK_DA_FREE_HDR, -1);
            da_set_check (da, BULK_DA_FREE_HDR, -1);
        } else {
            da_set_check (da, BULK_DA_FREE_HDR, -first);
            da_set_base (da, BULK_DA_FREE_HDR, -last);
            da_set_check (da, last, -BULK_DA_FREE_HDR);
        }
    }

    /*---- materialize Tail blocks and wire separate nodes ----*/
    tail = tail_new ();
    if (UNLIKELY (!tail)) {
        goto cleanup_da;
    }

    for (i = 0; i < E.n; i++) {
        ENode *en = &E.a[i];

        for (j = 0; j < en->n; j++) {
            EEdge *ed = &en->e[j];
            TrieChar *buf;
            TrieIndex ti;

            if (ed->child_enode >= 0)
                continue;

            buf = (TrieChar *) malloc ((size_t) ed->suffix_len + 1);
            if (UNLIKELY (!buf)) {
                goto cleanup_tail;
            }
            if (ed->suffix_len > 0)
                memcpy (buf, ed->suffix, (size_t) ed->suffix_len);
            buf[ed->suffix_len] = TRIE_CHAR_TERM;

            ti = tail_add_suffix (tail, buf);
            free (buf);
            if (ti == TRIE_INDEX_ERROR) {
                goto cleanup_tail;
            }
            tail_set_data (tail, ti, ed->data);

            da_set_base (da, ed->sep_cell, -ti);
            da_set_check (da, ed->sep_cell, ed->parent_da);
        }
    }

    /*---- success: hand over ----*/
    *out_da = da;
    *out_tail = tail;

    /* free build-time structures (DA/Tail own their serialized data) */
    for (i = 0; i < E.n; i++) {
        for (j = 0; j < E.a[i].n; j++)
            free (E.a[i].e[j].suffix);
        free (E.a[i].e);
    }
    free (E.a);
    free (F.a);
    for (i = 0; i < K; i++)
        free (uniq[i].kb);
    free (uniq);
    free (bits.w);
    return TRUE;

cleanup_tail:
    tail_free (tail);
cleanup_da:
    da_free (da);
cleanup_etree:
    for (i = 0; i < E.n; i++) {
        for (j = 0; j < E.a[i].n; j++)
            free (E.a[i].e[j].suffix);
        free (E.a[i].e);
    }
    free (E.a);
    free (F.a);
cleanup_uniq:
    if (uniq) {
        for (i = 0; i < K; i++)
            free (uniq[i].kb);
        free (uniq);
    }
cleanup_recs:
    if (recs) {
        for (i = 0; i < nr; i++)
            free (recs[i].kb);
        free (recs);
    }
    free (bits.w);
    return FALSE;
}
