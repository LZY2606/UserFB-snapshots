/*
 * Copyright (C) 2026 libass contributors
 *
 * This file is part of libass.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * Contextual {\zbr} line wrapping.
 *
 * The planner works on the parsed GlyphInfo backbone of one event
 * (one root glyph per decoded logical character, with the style snapshot
 * taken during the real per-frame parse, including \t animations).
 *
 * For every hard segment (split at explicit \N) it builds the ordered
 * table of legal break candidates: standalone {\zbr} markers and maximal
 * runs of ASCII spaces.  Zbr markers that fall inside a HarfBuzz shaping
 * cluster (combining marks, ligatures, ...) are removed after a whole
 * segment cluster probe.
 *
 * Every candidate line interval is shaped independently through the real
 * ASS_Shaper/HarfBuzz path (each distinct interval at most once per event).
 * A DAG shortest-path DP then minimizes the tuple
 *     (line count, sum of (W - L)^2, lexicographic break sequence)
 * with the rule that an over-wide interval is admissible only when it is a
 * single indivisible cell between adjacent table boundaries.
 *
 * The selected lines' own shaped GlyphInfo chains are transferred into
 * state->text_info.glyphs and the ordinary retrieve/trim/measure/reorder/
 * align/render pipeline consumes them unchanged.  All planning temporaries
 * are released before returning; only the transferred chains survive and
 * are owned by TextInfo until ass_shaper_cleanup() frees them.
 */

#include "config.h"
#include "ass_compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <stdint.h>

#include "ass_render.h"
#include "ass_shaper.h"
#include "ass_utils.h"
#include "ass_context_wrap.h"

/* ------------------------------------------------------------------ */
/* Public toggle                                                       */
/* ------------------------------------------------------------------ */

void ass_set_contextual_wrap_enabled(ASS_Renderer *renderer, int enabled)
{
    if (!renderer)
        return;
    int on = enabled != 0;
    if (renderer->contextual_wrap_enabled != on) {
        renderer->contextual_wrap_enabled = on;
        /* Invalidate per-event collision layout cached by render_id. */
        renderer->render_id++;
    }
}

/* ------------------------------------------------------------------ */
/* Marker list (fed from ass_parse.c)                                  */
/* ------------------------------------------------------------------ */

void ass_cw_parse_begin(RenderContext *state)
{
    if (state)
        state->cw_n_markers = 0;
}

void ass_cw_note_marker(RenderContext *state, int nested)
{
    if (!state || nested)
        return;
    if (state->cw_n_markers >= state->cw_cap_markers) {
        int cap = state->cw_cap_markers ? state->cw_cap_markers * 2 : 16;
        int *p = realloc(state->cw_markers, (size_t) cap * sizeof(*p));
        if (!p)
            return; /* OOM: markers stay incomplete -> event falls back */
        state->cw_markers = p;
        state->cw_cap_markers = cap;
    }
    state->cw_markers[state->cw_n_markers++] = state->text_info.length;
}

void ass_cw_markers_free(RenderContext *state)
{
    if (!state)
        return;
    free(state->cw_markers);
    state->cw_markers = NULL;
    state->cw_n_markers = 0;
    state->cw_cap_markers = 0;
}

/* ------------------------------------------------------------------ */
/* Introspection snapshot                                              */
/* ------------------------------------------------------------------ */

const AssCwDebug *ass_cw_debug_get(ASS_Renderer *renderer)
{
    return renderer ? renderer->cw_debug : NULL;
}

void ass_cw_renderer_done(ASS_Renderer *renderer)
{
    if (!renderer || !renderer->cw_debug)
        return;
    free(renderer->cw_debug->intervals);
    free(renderer->cw_debug);
    renderer->cw_debug = NULL;
}

static AssCwDebug *cw_debug_ensure(ASS_Renderer *r)
{
    if (!r->cw_debug) {
        r->cw_debug = calloc(1, sizeof(AssCwDebug));
        if (!r->cw_debug)
            return NULL;
    }
    free(r->cw_debug->intervals);
    memset(r->cw_debug, 0, sizeof(*r->cw_debug));
    return r->cw_debug;
}

static void cw_publish_fallback(ASS_Renderer *r, int reason)
{
    AssCwDebug *d = cw_debug_ensure(r);
    if (d) {
        d->active = 0;
        d->fallback_reason = reason;
    }
}

/* ------------------------------------------------------------------ */
/* Planner data                                                        */
/* ------------------------------------------------------------------ */

enum {
    CW_CUT_ZBR   = 0,
    CW_CUT_SPACE = 1
};

typedef struct {
    int kind;   /* CW_CUT_* */
    int p;      /* zbr: marker index m (boundary before G[m]); space: run start a */
    int q;      /* zbr: m; space: run end b (first char after the removed run) */
    int key;    /* canonical logical breakpoint index (q for both kinds) */
    int seg;    /* hard segment index */
    int token;  /* lex ordering token: 2*key + kind */
} CwCut;

typedef struct {
    int lo, hi; /* backbone index range of the hard segment */
} CwSeg;

typedef struct CwCandidate {
    int lo, hi;          /* shaped backbone interval [lo, hi) */
    int width26;         /* trimmed advance in 26.6 (edge ASCII spaces excluded) */
    GlyphInfo *gs;       /* n = hi-lo root copies; own their next chains */
    FriBidiChar *et;     /* n codepoints */
    int committed;        /* chains transferred into TextInfo */
} CwCandidate;

typedef struct {
    int lo, hi;          /* selected line content range */
    int width26;
    int cand_idx;
    int seg;
    int hard;            /* first line of a hard segment (forced break) */
} CwLine;

typedef struct {
    RenderContext *state;
    ASS_Renderer *r;
    int W26;

    CwSeg seg[ASS_CW_MAX_CHARS + 1];
    int nseg;

    CwCut cut[ASS_CW_MAX_CUTS];
    int ncut;           /* legal cuts after cluster filtering */
    int nraw;           /* internal candidates before filtering */

    CwCandidate *cand;
    int ncand, capcand;

    CwLine line[ASS_CW_MAX_LINES];
    int nline;
    uint64_t cost;

    int chosen_token[ASS_CW_MAX_CUTS + 2];
    int nchosen;
} CwLayout;

static void cw_free_chains(GlyphInfo *gs, int n)
{
    for (int i = 0; i < n; i++) {
        GlyphInfo *info = gs + i;
        GlyphInfo *next = info->next;
        while (next) {
            GlyphInfo *dead = next;
            next = next->next;
            free(dead);
        }
        info->next = NULL;
    }
}

static void cw_layout_free(CwLayout *L)
{
    for (int i = 0; i < L->ncand; i++) {
        CwCandidate *c = &L->cand[i];
        if (!c->committed)
            cw_free_chains(c->gs, c->hi - c->lo);
        free(c->gs);
        free(c->et);
    }
    free(L->cand);
    L->cand = NULL;
    L->ncand = L->capcand = 0;
}

/*
 * Shape one candidate line interval independently.  Results are cached by
 * [lo, hi), so each distinct interval is shaped at most once per layout.
 */
static CwCandidate *cw_candidate(CwLayout *L, int lo, int hi)
{
    for (int i = 0; i < L->ncand; i++) {
        if (L->cand[i].lo == lo && L->cand[i].hi == hi)
            return &L->cand[i];
    }

    if (L->ncand >= L->capcand) {
        int cap = L->capcand ? L->capcand * 2 : 32;
        CwCandidate *p = realloc(L->cand, (size_t) cap * sizeof(*p));
        if (!p)
            return NULL;
        L->cand = p;
        L->capcand = cap;
    }

    int n = hi - lo;
    CwCandidate *c = &L->cand[L->ncand++];
    memset(c, 0, sizeof(*c));
    c->lo = lo;
    c->hi = hi;

    c->gs = calloc((size_t) n ? (size_t) n : 1, sizeof(GlyphInfo));
    c->et = calloc((size_t) n ? (size_t) n : 1, sizeof(FriBidiChar));
    if (!c->gs || !c->et) {
        free(c->gs);
        free(c->et);
        L->ncand--;
        return NULL;
    }

    GlyphInfo *G = L->state->text_info.glyphs;
    for (int i = 0; i < n; i++) {
        c->gs[i] = G[lo + i];
        c->gs[i].next = NULL;   /* backbone roots carry no chains yet */
        c->et[i] = c->gs[i].symbol;
    }

    TextInfo ti;
    memset(&ti, 0, sizeof(ti));
    ti.glyphs = c->gs;
    ti.event_text = c->et;
    ti.length = n;

    ass_shaper_find_runs(L->state->shaper, L->r, c->gs, n);
    if (!ass_shaper_shape(L->state->shaper, &ti)) {
        cw_free_chains(c->gs, n);
        free(c->gs);
        free(c->et);
        L->ncand--;
        return NULL;
    }

    /*
     * L is the completed shaping advance in the same 26.6 coordinate
     * space the legacy wrapping compares against max_text_width.  ASCII
     * spaces at the line's own ends are not counted (they are trimmed
     * during layout just like the legacy edge whitespace).  The per-root
     * letter-spacing addition mirrors retrieve_glyphs().
     */
    int tlo = lo, thi = hi;
    while (tlo < thi && G[tlo].symbol == ' ')
        tlo++;
    while (thi > tlo && G[thi - 1].symbol == ' ')
        thi--;

    int64_t w = 0;
    for (int i = tlo - lo; i < thi - lo; i++) {
        /* Cluster-tail roots (combined into a head cluster by HarfBuzz)
         * are skipped by the downstream layout; only cluster heads
         * contribute their advance and per-root letter spacing. */
        if (c->gs[i].skip)
            continue;
        w += c->gs[i].cluster_advance.x;
        w += c->gs[i].hspacing_scaled;
        if (w > INT32_MAX || w < INT32_MIN)
            return NULL; /* pathological metric: refuse rather than wrap */
    }
    c->width26 = (int) w;
    return c;
}

static int cw_square_cost(int W26, int width26, uint64_t *out)
{
    __int128 d = (__int128) W26 - width26;
    __int128 sq = d * d;
    if (sq < 0 || sq > (__int128) UINT64_MAX)
        return 0;
    *out = (uint64_t) sq;
    return 1;
}

static int cw_cut_cmp(const void *a, const void *b)
{
    const CwCut *x = a, *y = b;
    if (x->key != y->key)
        return x->key < y->key ? -1 : 1;
    if (x->kind != y->kind)
        return x->kind < y->kind ? -1 : 1; /* zbr (0) before space (1) */
    if (x->p != y->p)
        return x->p < y->p ? -1 : 1;
    if (x->q != y->q)
        return x->q < y->q ? -1 : 1;
    return 0;
}

/*
 * Solve one hard segment.  Builds the cursor DAG over the segment's legal
 * cuts, runs the tuple DP, appends the selected lines to L.line and the
 * chosen break tokens to L.chosen_token.  Returns 1 on success, 0 on
 * failure (allocation / shaping / cost overflow).
 */
static int cw_solve_segment(CwLayout *L, int si)
{
    const CwSeg *seg = &L->seg[si];
    int lo = seg->lo, hi = seg->hi;

    CwCut cuts[ASS_CW_MAX_CUTS];
    int K = 0;
    for (int i = 0; i < L->ncut; i++) {
        if (L->cut[i].seg == si)
            cuts[K++] = L->cut[i];
    }
    qsort(cuts, (size_t) K, sizeof(CwCut), cw_cut_cmp);

    /*
     * Node graph: node 0 = segment start (cursor lo); nodes 1..K are the
     * sorted cuts (node i corresponds to cuts[i-1], cursor at its q);
     * node K+1 = segment end (cursor hi).  An edge u->v is one candidate
     * line [cursor[u], Rp) where Rp is cuts[v-1].p for a cut target or
     * hi for the end target; landing cursor is the target node's cursor.
     */
    int NN = K + 2;
    int cursor[ASS_CW_MAX_CUTS + 2];
    cursor[0] = lo;
    for (int i = 0; i < K; i++)
        cursor[i + 1] = cuts[i].q;
    cursor[K + 1] = hi;

    typedef struct {
        int valid;
        int lines;
        uint64_t cost;
        int nseq;
        int seq[ASS_CW_MAX_CUTS];   /* tokens of chosen cuts, in order */
        int pred;
    } Dp;
    Dp dp[ASS_CW_MAX_CUTS + 2];
    memset(dp, 0, sizeof(dp));
    dp[0].valid = 1;

    for (int v = 1; v < NN; v++) {
        for (int u = 0; u < v; u++) {
            if (!dp[u].valid)
                continue;

            int Lp = cursor[u];
            int Rp;
            int target_cut = -1; /* local cut index when v is a cut node */
            if (v == K + 1) {
                Rp = hi;
            } else {
                target_cut = v - 1;
                Rp = cuts[target_cut].p;
            }
            if (Rp <= Lp)
                continue; /* every line must advance logical position */

            CwCandidate *cand = cw_candidate(L, Lp, Rp);
            if (!cand)
                return 0;

            int w = cand->width26;
            int feasible = (w <= L->W26);

            if (!feasible) {
                /* Over-wide interval: admissible only for a single
                 * indivisible cell between adjacent legal boundaries,
                 * i.e. no other candidate break lies strictly inside. */
                int atomic = 1;
                for (int k = 0; k < K; k++) {
                    const CwCut *ck = &cuts[k];
                    if (v != K + 1 && k == target_cut)
                        continue;
                    if (u > 0 && u <= K && k == u - 1)
                        continue; /* source boundary */
                    if (ck->kind == CW_CUT_ZBR) {
                        if (Lp < ck->p && ck->p < Rp) {
                            atomic = 0;
                            break;
                        }
                    } else {
                        if (ck->p >= Lp && ck->q <= Rp) {
                            atomic = 0;
                            break;
                        }
                    }
                }
                if (!atomic)
                    continue; /* never merge units into an over-wide line */
            }

            uint64_t ecost;
            if (!cw_square_cost(L->W26, w, &ecost))
                return 0; /* cost overflow -> caller falls back */
            uint64_t newcost;
            if (__builtin_add_overflow(dp[u].cost, ecost, &newcost))
                return 0;
            int newlines = dp[u].lines + 1;

            int seq[ASS_CW_MAX_CUTS];
            int nseq = dp[u].nseq;
            memcpy(seq, dp[u].seq, (size_t) nseq * sizeof(*seq));
            if (v != K + 1) {
                if (nseq >= ASS_CW_MAX_CUTS)
                    return 0;
                seq[nseq++] = cuts[target_cut].token;
            }

            int better = 0;
            if (!dp[v].valid) {
                better = 1;
            } else if (newlines != dp[v].lines) {
                better = newlines < dp[v].lines;
            } else if (newcost != dp[v].cost) {
                better = newcost < dp[v].cost;
            } else {
                int cmp = 0;
                int n = nseq < dp[v].nseq ? nseq : dp[v].nseq;
                for (int i = 0; i < n; i++) {
                    if (seq[i] != dp[v].seq[i]) {
                        cmp = seq[i] < dp[v].seq[i] ? -1 : 1;
                        break;
                    }
                }
                if (!cmp)
                    cmp = nseq < dp[v].nseq ? -1
                        : nseq > dp[v].nseq ? 1 : 0;
                better = cmp < 0;
            }

            if (better) {
                dp[v].valid = 1;
                dp[v].lines = newlines;
                dp[v].cost = newcost;
                dp[v].nseq = nseq;
                memcpy(dp[v].seq, seq, (size_t) nseq * sizeof(*seq));
                dp[v].pred = u;
            }
        }
    }

    if (!dp[K + 1].valid)
        return 0;

    if (__builtin_add_overflow(L->cost, dp[K + 1].cost, &L->cost))
        return 0;

    for (int i = 0; i < dp[K + 1].nseq; i++) {
        if (L->nchosen >= ASS_CW_MAX_CUTS + 2)
            return 0;
        L->chosen_token[L->nchosen++] = dp[K + 1].seq[i];
    }

    /* Reconstruct the node chain (end -> start) and emit lines in order. */
    int chain[ASS_CW_MAX_CUTS + 2];
    int nchain = 0;
    for (int v = K + 1;; v = dp[v].pred) {
        chain[nchain++] = v;
        if (v == 0)
            break;
    }
    for (int ci = nchain - 1; ci > 0; ci--) {
        int a = chain[ci];       /* source node */
        int b = chain[ci - 1];   /* target node */
        int Lp = cursor[a];
        int Rp, target_cut = -1;
        if (b == K + 1) {
            Rp = hi;
        } else {
            target_cut = b - 1;
            Rp = cuts[target_cut].p;
        }

        CwCandidate *cand = cw_candidate(L, Lp, Rp);
        if (!cand)
            return 0;
        int cand_idx = -1;
        for (int i = 0; i < L->ncand; i++) {
            if (L->cand[i].lo == Lp && L->cand[i].hi == Rp) {
                cand_idx = i;
                break;
            }
        }
        if (cand_idx < 0 || L->nline >= ASS_CW_MAX_LINES)
            return 0;

        CwLine *ln = &L->line[L->nline++];
        ln->lo = Lp;
        ln->hi = Rp;
        ln->width26 = cand->width26;
        ln->cand_idx = cand_idx;
        ln->seg = si;
        ln->hard = (Lp == lo); /* first line of this hard segment */
    }

    return 1;
}

/* ------------------------------------------------------------------ */
/* Main entry                                                          */
/* ------------------------------------------------------------------ */

int ass_context_wrap_apply(RenderContext *state, double max_text_width)
{
    ASS_Renderer *r = state->renderer;
    TextInfo *ti = &state->text_info;
    GlyphInfo *G = ti->glyphs;
    int N = ti->length;

    if (!r->contextual_wrap_enabled)
        return 0;

    CwLayout L;
    memset(&L, 0, sizeof(L));
    L.state = state;
    L.r = r;

    int fallback = 0;

    if (r->settings.shaper != ASS_SHAPING_COMPLEX)
        fallback = ASS_CW_FALLBACK_SHAPER;
    else if (!state->event || !state->event->Text || N <= 0)
        fallback = ASS_CW_FALLBACK_NO_MARKER;
    else if (N > ASS_CW_MAX_CHARS)
        fallback = ASS_CW_FALLBACK_TOO_MANY_CHARS;
    else if (state->cw_n_markers <= 0)
        fallback = ASS_CW_FALLBACK_NO_MARKER;
    else if (!isfinite(max_text_width))
        fallback = ASS_CW_FALLBACK_BAD_WIDTH;
    else {
        double w26 = floor(64.0 * max_text_width + 0.5);
        if (w26 < (double) INT32_MIN || w26 > (double) INT32_MAX)
            fallback = ASS_CW_FALLBACK_BAD_WIDTH;
        else
            L.W26 = (int) w26;
    }

    if (!fallback) {
        for (int i = 0; i < N; i++) {
            unsigned s = G[i].symbol;
            if ((s >= 0x202A && s <= 0x202E) ||
                (s >= 0x2066 && s <= 0x2069)) {
                fallback = ASS_CW_FALLBACK_BIDI_CONTROL;
                break;
            }
            if (G[i].drawing_text.str) {
                fallback = ASS_CW_FALLBACK_DRAWING;
                break;
            }
            if (G[i].effect_type != EF_NONE) {
                fallback = ASS_CW_FALLBACK_KARAOKE;
                break;
            }
            if (G[i].font && G[i].font->desc.vertical) {
                fallback = ASS_CW_FALLBACK_VERTICAL;
                break;
            }
        }
    }

    if (!fallback && (state->evt_type & (EVENT_HSCROLL | EVENT_VSCROLL)))
        fallback = ASS_CW_FALLBACK_SCROLL;

    if (!fallback) {
        for (int i = 0; i < state->cw_n_markers; i++) {
            int m = state->cw_markers[i];
            if (m < 0 || m > N) {
                fallback = ASS_CW_FALLBACK_NO_MARKER;
                break;
            }
        }
    }

    if (fallback) {
        cw_publish_fallback(r, fallback);
        cw_layout_free(&L);
        return 0;
    }

    /* Split into hard segments at explicit \N glyphs (symbol == '\n'). */
    int start = 0;
    for (int i = 0; i < N; i++) {
        if (G[i].symbol == '\n') {
            if (L.nseg >= ASS_CW_MAX_CHARS + 1) {
                fallback = ASS_CW_FALLBACK_TOO_MANY_CHARS;
                break;
            }
            L.seg[L.nseg].lo = start;
            L.seg[L.nseg].hi = i;
            L.nseg++;
            start = i + 1;
        }
    }
    if (!fallback) {
        if (L.nseg >= ASS_CW_MAX_CHARS + 1)
            fallback = ASS_CW_FALLBACK_TOO_MANY_CHARS;
        else {
            L.seg[L.nseg].lo = start;
            L.seg[L.nseg].hi = N;
            L.nseg++;
        }
    }
    if (!fallback) {
        for (int s = 0; s < L.nseg; s++) {
            if (L.seg[s].lo >= L.seg[s].hi) {
                /* Empty/blank hard segment: keep the legacy empty-line
                 * rules for the whole event. */
                fallback = ASS_CW_FALLBACK_EMPTY_SEGMENT;
                break;
            }
        }
    }

    /* Build the raw internal candidate table. */
    if (!fallback) {
        for (int s = 0; s < L.nseg && !fallback; s++) {
            int lo = L.seg[s].lo, hi = L.seg[s].hi;

            for (int mi = 0; mi < state->cw_n_markers; mi++) {
                int m = state->cw_markers[mi];
                if (m <= lo || m >= hi)
                    continue; /* edge / outside markers do not split */
                int exists = 0;
                for (int k = 0; k < L.ncut; k++) {
                    if (L.cut[k].seg == s && L.cut[k].kind == CW_CUT_ZBR &&
                        L.cut[k].p == m) {
                        exists = 1;
                        break;
                    }
                }
                if (exists)
                    continue; /* adjacent identical-position markers */
                if (L.nraw >= ASS_CW_MAX_CUTS || L.ncut >= ASS_CW_MAX_CUTS) {
                    fallback = ASS_CW_FALLBACK_TOO_MANY_CUTS;
                    break;
                }
                CwCut *c = &L.cut[L.ncut++];
                memset(c, 0, sizeof(*c));
                c->kind = CW_CUT_ZBR;
                c->p = c->q = c->key = m;
                c->seg = s;
                c->token = 2 * m + CW_CUT_ZBR;
                L.nraw++;
            }

            for (int i = lo; i < hi; ) {
                if (G[i].symbol != ' ') {
                    i++;
                    continue;
                }
                int a = i;
                while (i < hi && G[i].symbol == ' ')
                    i++;
                int b = i;
                /* A run touching a segment edge is line-head/tail
                 * whitespace handled by trimming, not an internal break. */
                if (a <= lo || b >= hi)
                    continue;
                if (L.nraw >= ASS_CW_MAX_CUTS || L.ncut >= ASS_CW_MAX_CUTS) {
                    fallback = ASS_CW_FALLBACK_TOO_MANY_CUTS;
                    break;
                }
                CwCut *c = &L.cut[L.ncut++];
                memset(c, 0, sizeof(*c));
                c->kind = CW_CUT_SPACE;
                c->p = a;
                c->q = b;
                c->key = b;
                c->seg = s;
                c->token = 2 * b + CW_CUT_SPACE;
                L.nraw++;
            }
        }
    }

    /* Cluster probe per hard segment: shape the whole segment with markers
     * ignored (markers are not characters), then drop zbr candidates whose
     * following logical character is not a HarfBuzz cluster head. */
    if (!fallback) {
        for (int s = 0; s < L.nseg && !fallback; s++) {
            int lo = L.seg[s].lo, hi = L.seg[s].hi;
            CwCandidate *probe = cw_candidate(&L, lo, hi);
            if (!probe) {
                fallback = ASS_CW_FALLBACK_SHAPE;
                break;
            }
            for (int k = 0; k < L.ncut; k++) {
                CwCut *c = &L.cut[k];
                if (c->seg != s || c->kind != CW_CUT_ZBR)
                    continue;
                int local = c->p - lo;
                if (local < 0 || local >= hi - lo || probe->gs[local].skip) {
                    /* Marker inside a shaping cluster (combining mark,
                     * ligature, ...): remove this candidate. */
                    c->kind = -1;
                }
            }
            /* Compact out filtered cuts. */
            int w = 0;
            for (int k = 0; k < L.ncut; k++) {
                if (L.cut[k].kind != -1)
                    L.cut[w++] = L.cut[k];
            }
            L.ncut = w;
        }
    }

    /* Solve every hard segment independently (objectives are additive and
     * hard boundaries are fixed). */
    if (!fallback) {
        for (int s = 0; s < L.nseg; s++) {
            if (!cw_solve_segment(&L, s)) {
                fallback = ASS_CW_FALLBACK_SHAPE;
                break;
            }
        }
    }

    /* Refresh FriBidi levels for the full backbone array BEFORE mutating
     * G, so a failure here leaves the pristine parse array for legacy. */
    if (!fallback && !ass_shaper_compute_bidi(state->shaper, ti))
        fallback = ASS_CW_FALLBACK_ALLOC;

    if (fallback) {
        cw_publish_fallback(r, fallback);
        cw_layout_free(&L);
        return 0;
    }

    /* ---------------------------------------------------------------- */
    /* Commit: transfer the selected lines' independent shaped glyphs    */
    /* into the backbone TextInfo and install line breaks.              */
    /* ---------------------------------------------------------------- */
    if (ti->max_lines < L.nline) {
        int nl = ti->max_lines ? ti->max_lines : 64;
        while (nl < L.nline)
            nl *= 2;
        LineInfo *np = realloc(ti->lines, (size_t) nl * sizeof(*np));
        if (!np) {
            cw_publish_fallback(r, ASS_CW_FALLBACK_ALLOC);
            cw_layout_free(&L);
            return 0;
        }
        ti->lines = np;
        ti->max_lines = nl;
    }
    ti->n_lines = L.nline;

    for (int i = 0; i < N; i++)
        G[i].linebreak = 0;

    for (int j = 0; j < L.nline; j++) {
        CwLine *ln = &L.line[j];
        CwCandidate *c = &L.cand[ln->cand_idx];
        int n = ln->hi - ln->lo;
        for (int k = 0; k < n; k++)
            G[ln->lo + k] = c->gs[k]; /* transfers the cluster chains */
        c->committed = 1;

        if (j > 0)
            G[ln->lo].linebreak = ln->hard ? 2 : 1;
    }

    /* Publish the plain-integer introspection snapshot. */
    AssCwDebug *d = cw_debug_ensure(r);
    if (d) {
        d->active = 1;
        d->fallback_reason = 0;
        d->n_chars = N;
        d->W26 = L.W26;
        d->n_segments = L.nseg;
        d->n_cuts_raw = L.nraw;
        d->n_cuts_legal = L.ncut;
        d->n_lines = L.nline;
        d->cost = L.cost;
        d->n_intervals = L.ncand;
        if (L.ncand) {
            d->intervals = malloc((size_t) L.ncand * sizeof(*d->intervals));
            if (d->intervals) {
                for (int i = 0; i < L.ncand; i++) {
                    d->intervals[i].lo = L.cand[i].lo;
                    d->intervals[i].hi = L.cand[i].hi;
                    d->intervals[i].width26 = L.cand[i].width26;
                }
            } else {
                d->n_intervals = 0;
            }
        }
        int nc = 0;
        for (int i = 0; i < L.nchosen && nc < ASS_CW_MAX_CUTS + 2; i++) {
            int tok = L.chosen_token[i];
            d->chosen[nc] = tok / 2;
            d->chosen_kind[nc] = tok & 1;
            nc++;
        }
        d->n_chosen = nc;
        for (int j = 0; j < L.nline && j < ASS_CW_MAX_LINES; j++) {
            d->line_lo[j] = L.line[j].lo;
            d->line_hi[j] = L.line[j].hi;
            d->line_width[j] = L.line[j].width26;
        }
    }

    cw_layout_free(&L); /* frees uncommitted candidates; transferred chains stay in G */
    return 1;
}
