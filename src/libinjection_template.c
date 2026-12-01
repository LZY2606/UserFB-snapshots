/*
 * libinjection_template.c
 *
 * Implementation of the trusted-template compile/bind checker described in
 * libinjection_template.h.
 *
 * The design reuses the production tokenizer in libinjection_sqli.c
 * (libinjection_sqli_tokenize, parse_string_core, the comment and number
 * parsers) unchanged.  This file only:
 *   1. assembles placeholder / bound byte streams and remembers the
 *      provenance of every byte;
 *   2. walks the real tokenizer and records full consumption spans
 *      (token.val is truncated at 32 bytes and is never used for spans);
 *   3. compares compile-time and bind-time lexical roles byte by byte.
 *
 * No folding or fingerprinting is used here, so a structural change after
 * the fifth production token is still observed.
 */

#include "libinjection_template.h"
#include "libinjection_sqli.h"

#include <stdlib.h>
#include <string.h>

/*
 * The token type enum and CHAR_* delimiter constants live privately in
 * libinjection_sqli.c; the public ABI only exposes the characters stored
 * in stoken_t.type / str_open / str_close.  Mirror them here by value.
 */
#define T_TYPE_NUMBER '1'
#define T_TYPE_STRING 's'
#define T_TYPE_BAREWORD 'n'
#define T_TYPE_VARIABLE 'v'
#define T_TYPE_COMMENT 'c'
#define T_TYPE_EVIL 'X'
#define T_CHAR_NULL '\0'
#define T_CHAR_SINGLE '\''
#define T_CHAR_DOUBLE '"'
#define T_CHAR_TICK '`'

#define KIND_FRAGMENT LI_ORIGIN_FRAGMENT
#define KIND_SLOT LI_ORIGIN_SLOT

/* ------------------------------------------------------------------ */
/* internal types                                                      */
/* ------------------------------------------------------------------ */

/* Provenance of one assembled byte. */
struct oinfo {
    unsigned char kind;
    unsigned short idx;
    size_t off;
};

/* One lexical token as observed through the production tokenizer. */
struct atoken {
    size_t start;
    size_t end;
    int type;
    char str_open;
    char str_close;
    int pair; /* quote pair id (token serial), or -1 */

    /* delimiter provenance, valid when pair >= 0 */
    unsigned char open_kind;
    unsigned char close_kind;
    unsigned short open_idx;
    unsigned short close_idx;
    size_t open_off;
    size_t close_off;
};

/* Per-byte lexical analysis of one stream. */
struct analyzed {
    int *role;         /* LI_ROLE_* or a libinjection token type char */
    int *byte_pair;    /* quote pair id per byte, -1 otherwise */
    long *byte_serial; /* token serial per byte, -1 otherwise */
    struct atoken *toks;
    size_t ntoks;
    int unclosed_string; /* a quote runs to EOF */
    int unclosed_block;  /* a block comment runs to EOF */
    int evil;            /* the tokenizer emitted an EVIL token */
};

struct li_template {
    int dialect;
    int flags;
    size_t n_slots;
    size_t n_fragments;
    li_slot_type slot_types[LI_TEMPLATE_MAX_SLOTS];

    /* copied fragments, backed by one allocation */
    unsigned char *storage;
    li_blob frags[LI_TEMPLATE_MAX_SLOTS + 1];
    size_t frag_start[LI_TEMPLATE_MAX_SLOTS + 1];

    /* placeholder stream analysis (also holds trusted quote pairs) */
    int *ph_role;
    int *ph_pair;
    struct atoken *ph_toks;
    size_t ph_ntoks;

    /* TEXT slot -> serial of its placeholder string token, -1 otherwise */
    int slot_pair[LI_TEMPLATE_MAX_SLOTS];
};

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int is_white_byte(char ch) {
    /* mirrors char_is_white() in libinjection_sqli.c, NUL included */
    return strchr(" \t\n\v\f\r\240\000", ch) != NULL;
}

static int role_is_slot_reason(int reason) {
    return reason == LI_VR_EMPTY_NUMBER || reason == LI_VR_SLOT_NOT_NUMBER ||
           reason == LI_VR_SLOT_NOT_TEXT;
}

static void violation_clear(li_template_violation *v) {
    memset(v, 0, sizeof(*v));
}

/* Keep the earliest violation; on equal offset slot constraints win over
 * trusted-anchor violations. */
static void consider(li_template_violation *best,
                     const li_template_violation *cand) {
    if (best->reason == LI_VR_NONE) {
        *best = *cand;
        return;
    }
    if (cand->offset < best->offset) {
        *best = *cand;
    } else if (cand->offset == best->offset &&
               role_is_slot_reason(cand->reason) &&
               !role_is_slot_reason(best->reason)) {
        *best = *cand;
    }
}

static int analyzed_init(struct analyzed *a, size_t len, size_t maxtok) {
    size_t n = len ? len : 1;
    a->role = (int *)malloc(n * sizeof(int));
    a->byte_pair = (int *)malloc(n * sizeof(int));
    a->byte_serial = (long *)malloc(n * sizeof(long));
    a->toks = (struct atoken *)malloc((maxtok ? maxtok : 1) *
                                      sizeof(struct atoken));
    if (!a->role || !a->byte_pair || !a->byte_serial || !a->toks) {
        free(a->role);
        free(a->byte_pair);
        free(a->byte_serial);
        free(a->toks);
        memset(a, 0, sizeof(*a));
        return -1;
    }
    memset(a->role, 0, n * sizeof(int));
    for (size_t i = 0; i < len; ++i) {
        a->byte_pair[i] = -1;
        a->byte_serial[i] = -1;
    }
    a->ntoks = 0;
    a->unclosed_string = 0;
    a->unclosed_block = 0;
    a->evil = 0;
    return 0;
}

static void analyzed_free(struct analyzed *a) {
    free(a->role);
    free(a->byte_pair);
    free(a->byte_serial);
    free(a->toks);
    memset(a, 0, sizeof(*a));
}

static int token_type_at(const struct analyzed *an, size_t off) {
    long serial = an->byte_serial[off];
    return serial < 0 ? 0 : an->toks[(size_t)serial].type;
}

static void make_violation(li_template_violation *v, size_t offset,
                           size_t slen, const struct oinfo *oi, int reason,
                           int token_type, int expected_role,
                           int actual_role) {
    v->offset = offset;
    if (offset < slen) {
        /* normal case: the byte exists and has recorded provenance */
        v->origin_kind = oi[offset].kind;
        v->origin_index = oi[offset].idx;
        v->origin_offset = oi[offset].off;
    } else {
        /* insertion point one past the end (e.g. empty final slot):
         * leave a neutral origin for the caller to override */
        v->origin_kind = LI_ORIGIN_NONE;
        v->origin_index = 0;
        v->origin_offset = 0;
    }
    v->reason = reason;
    v->token_type = token_type;
    v->expected_role = expected_role;
    v->actual_role = actual_role;
    v->open_origin_kind = v->close_origin_kind = 0;
    v->open_origin_index = v->close_origin_index = 0;
    v->open_origin_offset = v->close_origin_offset = 0;
}

static void fill_pair_refs(li_template_violation *v,
                           const struct atoken *pp) {
    v->open_origin_kind = pp->open_kind;
    v->open_origin_index = pp->open_idx;
    v->open_origin_offset = pp->open_off;
    v->close_origin_kind = pp->close_kind;
    v->close_origin_index = pp->close_idx;
    v->close_origin_offset = pp->close_off;
}

/* ------------------------------------------------------------------ */
/* Stream analysis through the production tokenizer.                   */
/*                                                                     */
/* Every emitted token gets its real consumption span; whitespace and  */
/* NUL bytes skipped inside the tokenizer loop are recorded too, so    */
/* that no input byte is without a lexical role.                       */
/* ------------------------------------------------------------------ */

static int analyze_stream(const unsigned char *s, size_t len, int flags,
                          const struct oinfo *oi, struct analyzed *a) {
    struct libinjection_sqli_state st;
    size_t consumed = 0;
    size_t cap = 16;

    if (analyzed_init(a, len, cap) != 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }

    libinjection_sqli_init(&st, (const char *)s, len, flags);

    while (libinjection_sqli_tokenize(&st)) {
        const stoken_t *tk = st.current;
        struct atoken *at;
        size_t start;
        size_t end = st.pos;
        int is_squote =
            (tk->type == T_TYPE_STRING && tk->str_open == T_CHAR_SINGLE);
        int is_dquote =
            (tk->type == T_TYPE_STRING && tk->str_open == T_CHAR_DOUBLE);
        int is_tick =
            (tk->type == T_TYPE_BAREWORD && tk->str_open == T_CHAR_TICK);
        int is_quoteish = is_squote || is_dquote || is_tick;

        if (a->ntoks == cap) {
            struct atoken *grown;
            cap *= 2;
            grown = (struct atoken *)realloc(a->toks,
                                             cap * sizeof(struct atoken));
            if (!grown) {
                analyzed_free(a);
                return -1;
            }
            a->toks = grown;
        }
        at = &a->toks[a->ntoks];
        memset(at, 0, sizeof(*at));
        at->pair = -1;
        at->type = tk->type;
        at->str_open = tk->str_open;
        at->str_close = tk->str_close;

        if (is_quoteish) {
            /* token->pos points at the first content byte */
            start = tk->pos - 1;
        } else if (tk->type == T_TYPE_VARIABLE) {
            /* a variable may wrap an inner quoted string; its span starts
             * at the '@' where this tokenizer call began */
            start = consumed;
        } else {
            start = tk->pos;
        }
        if (start < consumed) {
            start = consumed;
        }
        at->start = start;
        at->end = end;

        /* bytes skipped between tokens are whitespace (NUL included) */
        for (size_t i = consumed; i < start; ++i) {
            a->role[i] = is_white_byte((char)s[i]) ? LI_ROLE_WHITE
                                                   : LI_ROLE_UNCONSUMED;
        }

        if (is_quoteish) {
            int open_role =
                is_tick ? LI_ROLE_TICK_OPEN : LI_ROLE_STRING_OPEN;
            int close_role =
                is_tick ? LI_ROLE_TICK_CLOSE : LI_ROLE_STRING_CLOSE;
            int content_role =
                is_tick ? LI_ROLE_TICK_CONTENT : LI_ROLE_STRING_CONTENT;
            a->role[start] = open_role;
            for (size_t i = start + 1; i < end; ++i) {
                a->role[i] = content_role;
            }
            if (tk->str_close != T_CHAR_NULL && end > start) {
                a->role[end - 1] = close_role;
            } else {
                a->unclosed_string = 1;
            }

            /* pair identity is the token serial; keep delimiter origin */
            at->pair = (int)a->ntoks;
            at->open_kind = oi[start].kind;
            at->open_idx = oi[start].idx;
            at->open_off = oi[start].off;
            for (size_t i = start; i < end; ++i) {
                a->byte_pair[i] = (int)a->ntoks;
            }
            if (tk->str_close != T_CHAR_NULL && end > start) {
                at->close_kind = oi[end - 1].kind;
                at->close_idx = oi[end - 1].idx;
                at->close_off = oi[end - 1].off;
            }
        } else {
            for (size_t i = start; i < end; ++i) {
                a->role[i] = tk->type;
            }
        }

        for (size_t i = start; i < end; ++i) {
            a->byte_serial[i] = (long)a->ntoks;
        }

        if (tk->type == T_TYPE_EVIL) {
            a->evil = 1;
        }
        if (tk->type == T_TYPE_COMMENT && end - start >= 2 &&
            s[start] == '/' && s[start + 1] == '*' &&
            (end >= len || end - start < 4 || s[end - 2] != '*' ||
             s[end - 1] != '/')) {
            a->unclosed_block = 1;
        }

        consumed = end;
        a->ntoks += 1;
    }

    /* trailing whitespace */
    for (size_t i = consumed; i < len; ++i) {
        a->role[i] = is_white_byte((char)s[i]) ? LI_ROLE_WHITE
                                               : LI_ROLE_UNCONSUMED;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* stream assembly                                                     */
/* ------------------------------------------------------------------ */

struct segment {
    const unsigned char *ptr;
    size_t len;
    unsigned char kind;
    unsigned short idx;
};

/* Assemble segments into one byte stream plus provenance.  Overflow and
 * the 1 MiB ceiling are enforced here. */
static int assemble(const struct segment *segs, size_t nsegs,
                    unsigned char **out_s, struct oinfo **out_oi,
                    size_t *out_len) {
    size_t total = 0;
    unsigned char *s;
    struct oinfo *oi;
    size_t pos = 0;

    for (size_t i = 0; i < nsegs; ++i) {
        if (segs[i].len > LI_TEMPLATE_MAX_TOTAL - total) {
            return -1;
        }
        total += segs[i].len;
    }

    s = (unsigned char *)malloc(total ? total : 1);
    oi = (struct oinfo *)malloc((total ? total : 1) * sizeof(*oi));
    if (!s || !oi) {
        free(s);
        free(oi);
        return -1;
    }

    for (size_t i = 0; i < nsegs; ++i) {
        if (segs[i].len) {
            if (!segs[i].ptr) {
                free(s);
                free(oi);
                return -1;
            }
            memcpy(s + pos, segs[i].ptr, segs[i].len);
            for (size_t j = 0; j < segs[i].len; ++j) {
                oi[pos + j].kind = segs[i].kind;
                oi[pos + j].idx = segs[i].idx;
                oi[pos + j].off = j;
            }
            pos += segs[i].len;
        }
    }

    *out_s = s;
    *out_oi = oi;
    *out_len = total;
    return 0;
}

/* ------------------------------------------------------------------ */
/* compile                                                             */
/* ------------------------------------------------------------------ */

static int dialect_flags(li_dialect dialect, int *flags) {
    if (dialect == LI_DIALECT_ANSI) {
        *flags = FLAG_QUOTE_NONE | FLAG_SQL_ANSI;
        return 0;
    }
    if (dialect == LI_DIALECT_MYSQL) {
        *flags = FLAG_QUOTE_NONE | FLAG_SQL_MYSQL;
        return 0;
    }
    return -1;
}

int li_template_compile(const li_blob *fragments, size_t n_fragments,
                        const li_slot_type *slots, size_t n_slots,
                        li_dialect dialect, li_template **out) {
    struct segment segs[(LI_TEMPLATE_MAX_SLOTS + 1) + LI_TEMPLATE_MAX_SLOTS];
    unsigned char *stream = NULL;
    struct oinfo *oi = NULL;
    size_t slen = 0;
    struct analyzed an;
    int flags;
    size_t storage_len = 0;
    unsigned char placeholder = '0';
    li_template *tpl;

    if (out) {
        *out = NULL;
    }
    if (!out || !fragments || !slots || n_slots < 1 ||
        n_slots > LI_TEMPLATE_MAX_SLOTS ||
        n_fragments != n_slots + 1) {
        return -1;
    }
    if (dialect_flags(dialect, &flags) != 0) {
        return -1;
    }
    for (size_t i = 0; i < n_fragments; ++i) {
        if (fragments[i].len && !fragments[i].ptr) {
            return -1;
        }
    }
    for (size_t i = 0; i < n_slots; ++i) {
        if (slots[i] != LI_SLOT_TEXT && slots[i] != LI_SLOT_NUMBER) {
            return -1;
        }
    }

    memset(&an, 0, sizeof(an));

    tpl = (li_template *)calloc(1, sizeof(*tpl));
    if (!tpl) {
        return -1;
    }
    tpl->dialect = dialect;
    tpl->flags = flags;
    tpl->n_slots = n_slots;
    tpl->n_fragments = n_fragments;

    /* one backing allocation for the trusted fragment copies */
    for (size_t i = 0; i < n_fragments; ++i) {
        if (fragments[i].len > LI_TEMPLATE_MAX_TOTAL - storage_len) {
            goto fail;
        }
        storage_len += fragments[i].len;
    }
    tpl->storage = (unsigned char *)malloc(storage_len ? storage_len : 1);
    if (!tpl->storage) {
        goto fail;
    }
    {
        size_t p = 0;
        for (size_t i = 0; i < n_fragments; ++i) {
            tpl->frags[i].ptr = tpl->storage + p;
            tpl->frags[i].len = fragments[i].len;
            if (fragments[i].len) {
                memcpy(tpl->storage + p, fragments[i].ptr, fragments[i].len);
            }
            p += fragments[i].len;
        }
    }

    for (size_t i = 0; i < n_slots; ++i) {
        tpl->slot_types[i] = slots[i];
        tpl->slot_pair[i] = -1;
    }

    /* placeholder stream: fragment, '0', fragment, '0', ..., fragment */
    {
        size_t k = 0;
        size_t pos = 0;
        for (size_t i = 0; i < n_slots; ++i) {
            segs[k].ptr = tpl->frags[i].ptr;
            segs[k].len = tpl->frags[i].len;
            segs[k].kind = KIND_FRAGMENT;
            segs[k].idx = (unsigned short)i;
            tpl->frag_start[i] = pos;
            pos += tpl->frags[i].len;
            ++k;

            segs[k].ptr = &placeholder;
            segs[k].len = 1;
            segs[k].kind = KIND_SLOT;
            segs[k].idx = (unsigned short)i;
            pos += 1;
            ++k;
        }
        segs[k].ptr = tpl->frags[n_slots].ptr;
        segs[k].len = tpl->frags[n_slots].len;
        segs[k].kind = KIND_FRAGMENT;
        segs[k].idx = (unsigned short)n_slots;
        tpl->frag_start[n_slots] = pos;
        ++k;

        if (assemble(segs, k, &stream, &oi, &slen) != 0) {
            goto fail;
        }
    }

    if (analyze_stream(stream, slen, flags, oi, &an) != 0) {
        goto fail;
    }

    /* trusted skeleton must be fully closed and parsable */
    if (an.unclosed_string || an.unclosed_block || an.evil) {
        goto fail;
    }

    /* validate every slot against its placeholder byte */
    for (size_t slot = 0; slot < n_slots; ++slot) {
        size_t ph_pos = tpl->frag_start[slot] + tpl->frags[slot].len;
        int role = an.role[ph_pos];
        long serial = an.byte_serial[ph_pos];

        if (tpl->slot_types[slot] == LI_SLOT_TEXT) {
            const struct atoken *at;
            if (role != LI_ROLE_STRING_CONTENT || serial < 0) {
                goto fail;
            }
            at = &an.toks[(size_t)serial];
            /* ordinary single-quoted string, both delimiters trusted */
            if (at->type != T_TYPE_STRING ||
                at->str_open != T_CHAR_SINGLE ||
                at->str_close != T_CHAR_SINGLE || at->pair < 0 ||
                at->open_kind != KIND_FRAGMENT ||
                at->close_kind != KIND_FRAGMENT) {
                goto fail;
            }
            tpl->slot_pair[slot] = (int)serial;
        } else {
            const struct atoken *at;
            if (serial < 0) {
                goto fail;
            }
            at = &an.toks[(size_t)serial];
            /* the placeholder must alone occupy one number token */
            if (at->type != T_TYPE_NUMBER || at->end - at->start != 1 ||
                at->start != ph_pos) {
                goto fail;
            }
        }
    }

    /* keep the compile-time lexical picture.  byte_serial is only needed
     * during compilation, so it is freed rather than retained. */
    tpl->ph_role = an.role;
    tpl->ph_pair = an.byte_pair;
    tpl->ph_toks = an.toks;
    tpl->ph_ntoks = an.ntoks;
    an.role = NULL;
    an.byte_pair = NULL;
    an.toks = NULL;
    free(an.byte_serial);
    an.byte_serial = NULL;

    free(stream);
    free(oi);
    *out = tpl;
    return 0;

fail:
    analyzed_free(&an);
    free(stream);
    free(oi);
    li_template_free(tpl);
    return -1;
}

/* ------------------------------------------------------------------ */
/* bind                                                                */
/* ------------------------------------------------------------------ */

/* placeholder position of a trusted byte identified by fragment/offset */
static size_t ph_position(const li_template *tpl, size_t frag, size_t off) {
    return tpl->frag_start[frag] + off;
}

static int pair_matches_token(const struct atoken *pp,
                              const struct atoken *at,
                              const struct oinfo *oi) {
    size_t op = at->start;
    size_t cp = at->end - 1;
    return at->type == T_TYPE_STRING && at->str_open == T_CHAR_SINGLE &&
           at->str_close == T_CHAR_SINGLE &&
           oi[op].kind == pp->open_kind && oi[op].idx == pp->open_idx &&
           oi[op].off == pp->open_off && oi[cp].kind == pp->close_kind &&
           oi[cp].idx == pp->close_idx && oi[cp].off == pp->close_off;
}

int li_template_bind(const li_template *tpl, const li_blob *values,
                     li_template_result **out) {
    struct segment segs[(LI_TEMPLATE_MAX_SLOTS + 1) + LI_TEMPLATE_MAX_SLOTS];
    unsigned char *stream = NULL;
    struct oinfo *oi = NULL;
    size_t slen = 0;
    struct analyzed an;
    li_template_result *res;
    li_template_violation best;
    size_t slot_start[LI_TEMPLATE_MAX_SLOTS];
    size_t slot_len[LI_TEMPLATE_MAX_SLOTS];
    int saw_violation = 0;

    if (out) {
        *out = NULL;
    }
    if (!tpl || !values || !out) {
        return -1;
    }
    for (size_t i = 0; i < tpl->n_slots; ++i) {
        if (values[i].len && !values[i].ptr) {
            return -1;
        }
    }

    res = (li_template_result *)calloc(1, sizeof(*res));
    if (!res) {
        return -1;
    }
    res->dialect = tpl->dialect;
    res->status = LI_TPL_ERROR;
    violation_clear(&best);
    memset(&an, 0, sizeof(an));

    /* assemble fragment/value interleaving with provenance */
    {
        size_t k = 0;
        size_t pos = 0;
        for (size_t i = 0; i < tpl->n_slots; ++i) {
            segs[k].ptr = tpl->frags[i].ptr;
            segs[k].len = tpl->frags[i].len;
            segs[k].kind = KIND_FRAGMENT;
            segs[k].idx = (unsigned short)i;
            pos += tpl->frags[i].len;
            ++k;

            slot_start[i] = pos;
            slot_len[i] = values[i].len;
            segs[k].ptr = values[i].ptr;
            segs[k].len = values[i].len;
            segs[k].kind = KIND_SLOT;
            segs[k].idx = (unsigned short)i;
            pos += values[i].len;
            ++k;
        }
        segs[k].ptr = tpl->frags[tpl->n_slots].ptr;
        segs[k].len = tpl->frags[tpl->n_slots].len;
        segs[k].kind = KIND_FRAGMENT;
        segs[k].idx = (unsigned short)tpl->n_slots;
        ++k;

        if (assemble(segs, k, &stream, &oi, &slen) != 0) {
            free(res);
            return -1;
        }
    }
    res->length = slen;

    if (analyze_stream(stream, slen, tpl->flags, oi, &an) != 0) {
        free(stream);
        free(oi);
        free(res);
        return -1;
    }

    /* ---- slot constraints ---------------------------------------- */
    for (size_t slot = 0; slot < tpl->n_slots; ++slot) {
        size_t qs = slot_start[slot];
        size_t ql = slot_len[slot];

        if (tpl->slot_types[slot] == LI_SLOT_NUMBER) {
            if (ql == 0) {
                /* empty NUMBER: report the insertion point, slot offset 0 */
                li_template_violation v;
                make_violation(&v, qs, slen, oi, LI_VR_EMPTY_NUMBER, 0,
                               T_TYPE_NUMBER, 0);
                v.origin_kind = LI_ORIGIN_SLOT;
                v.origin_index = slot;
                v.origin_offset = 0;
                consider(&best, &v);
                saw_violation = 1;
                continue;
            }
            {
                long serial = an.byte_serial[qs];
                int ok = 0;
                if (serial >= 0) {
                    const struct atoken *at = &an.toks[(size_t)serial];
                    /* exactly one number token, covering exactly this slot */
                    ok = (at->type == T_TYPE_NUMBER && at->start == qs &&
                          at->end == qs + ql);
                }
                if (!ok) {
                    li_template_violation v;
                    make_violation(&v, qs, slen, oi, LI_VR_SLOT_NOT_NUMBER,
                                   token_type_at(&an, qs), T_TYPE_NUMBER,
                                   an.role[qs]);
                    consider(&best, &v);
                    saw_violation = 1;
                }
            }
        } else {
            const struct atoken *pp =
                &tpl->ph_toks[(size_t)tpl->slot_pair[slot]];
            size_t bad_off = (size_t)-1;

            /* first byte that is no longer ordinary string content:
             * this locates the injected quote itself */
            for (size_t j = 0; j < ql; ++j) {
                size_t off = qs + j;
                if (an.role[off] != LI_ROLE_STRING_CONTENT) {
                    bad_off = off;
                    break;
                }
            }

            if (bad_off == (size_t)-1) {
                /* every slot byte stayed content: the enclosing string
                 * must still be the same trusted quote pair.  An empty
                 * TEXT slot is allowed; if its pair vanished the anchor
                 * and pair checks below report the trusted delimiter. */
                if (ql > 0) {
                    long serial = an.byte_serial[qs];
                    if (serial < 0 ||
                        !pair_matches_token(
                            pp, &an.toks[(size_t)serial], oi)) {
                        /* e.g. a trailing backslash swallowed the trusted
                         * closing quote: the last slot byte is the cause */
                        bad_off = qs + ql - 1;
                    }
                }
            }

            if (bad_off != (size_t)-1) {
                li_template_violation v;
                make_violation(&v, bad_off, slen, oi, LI_VR_SLOT_NOT_TEXT,
                               token_type_at(&an, bad_off),
                               LI_ROLE_STRING_CONTENT, an.role[bad_off]);
                fill_pair_refs(&v, pp);
                consider(&best, &v);
                saw_violation = 1;
            }
        }
    }

    /* ---- trusted anchor byte roles -------------------------------- */
    for (size_t off = 0; off < slen; ++off) {
        if (oi[off].kind != KIND_FRAGMENT) {
            continue;
        }
        {
            size_t f = oi[off].idx;
            size_t fo = oi[off].off;
            size_t ph = ph_position(tpl, f, fo);
            int expected = tpl->ph_role[ph];
            int actual = an.role[off];

            if (expected == actual) {
                /* string content and number lengths may vary; equal role
                 * is the whole requirement for a trusted byte */
                continue;
            }

            {
                int delimish = (expected == LI_ROLE_STRING_OPEN ||
                                expected == LI_ROLE_STRING_CLOSE ||
                                expected == LI_ROLE_TICK_OPEN ||
                                expected == LI_ROLE_TICK_CLOSE ||
                                actual == LI_ROLE_STRING_OPEN ||
                                actual == LI_ROLE_STRING_CLOSE ||
                                actual == LI_ROLE_TICK_OPEN ||
                                actual == LI_ROLE_TICK_CLOSE);
                li_template_violation v;
                make_violation(&v, off, slen, oi,
                               delimish ? LI_VR_DELIMITER_PAIR
                                        : LI_VR_ANCHOR_ROLE,
                               token_type_at(&an, off), expected, actual);
                if (delimish) {
                    int pid = tpl->ph_pair[ph];
                    if (pid >= 0) {
                        fill_pair_refs(&v, &tpl->ph_toks[(size_t)pid]);
                    }
                }
                consider(&best, &v);
                saw_violation = 1;
            }
        }
    }

    /* ---- trusted quote pairs keep their partners ------------------ */
    for (size_t p = 0; p < tpl->ph_ntoks; ++p) {
        const struct atoken *pp = &tpl->ph_toks[p];
        const struct atoken *match = NULL;
        if (pp->pair < 0) {
            continue;
        }
        for (size_t t = 0; t < an.ntoks; ++t) {
            const struct atoken *at = &an.toks[t];
            size_t op = at->start;
            if (at->pair < 0 || op >= slen) {
                continue;
            }
            if (oi[op].kind == pp->open_kind &&
                oi[op].idx == pp->open_idx &&
                oi[op].off == pp->open_off) {
                match = at;
                break;
            }
        }
        if (!match) {
            /* opening delimiter lost: the anchor byte scan reports it */
            continue;
        }
        if (pair_matches_token(pp, match, oi)) {
            continue;
        }
        if (match->str_close == T_CHAR_NULL) {
            /* point at the last consumed byte of the unterminated token
             * rather than the (innocent) trusted opening quote, so an
             * earlier causal slot/anchor violation keeps priority */
            size_t last = match->end > 0 ? match->end - 1 : match->start;
            li_template_violation v;
            make_violation(&v, last, slen, oi, LI_VR_UNCLOSED, match->type, 0,
                           an.role[last]);
            fill_pair_refs(&v, pp);
            consider(&best, &v);
            saw_violation = 1;
        } else {
            /* the trusted opener paired with a different delimiter; point
             * at the rogue closing byte */
            size_t cp = match->end - 1;
            li_template_violation v;
            make_violation(&v, cp, slen, oi, LI_VR_DELIMITER_PAIR, match->type,
                           0, an.role[cp]);
            fill_pair_refs(&v, pp);
            consider(&best, &v);
            saw_violation = 1;
        }
    }

    /* ---- unclosed structures in the bound stream ----------------- */
    if (an.unclosed_string || an.unclosed_block) {
        for (size_t t = 0; t < an.ntoks; ++t) {
            const struct atoken *at = &an.toks[t];
            int bad = 0;
            if (an.unclosed_string &&
                ((at->type == T_TYPE_STRING &&
                  at->str_close == T_CHAR_NULL) ||
                 (at->type == T_TYPE_BAREWORD &&
                  at->str_open == T_CHAR_TICK &&
                  at->str_close == T_CHAR_NULL))) {
                bad = 1;
            }
            if (an.unclosed_block && at->type == T_TYPE_COMMENT &&
                at->start + 1 < slen && stream[at->start] == '/' &&
                stream[at->start + 1] == '*' &&
                (at->end >= slen || at->end - at->start < 4 ||
                 stream[at->end - 2] != '*' ||
                 stream[at->end - 1] != '/')) {
                bad = 1;
            }
            if (bad) {
                size_t off = at->start;
                if (an.unclosed_string &&
                    (at->type == T_TYPE_STRING ||
                     (at->type == T_TYPE_BAREWORD &&
                      at->str_open == T_CHAR_TICK)) &&
                    at->start < slen &&
                    oi[at->start].kind == KIND_FRAGMENT) {
                    /* trusted opener is innocent; the structure runs away
                     * to its last consumed byte */
                    off = at->end > 0 ? at->end - 1 : at->start;
                }
                {
                    li_template_violation v;
                    make_violation(&v, off, slen, oi, LI_VR_UNCLOSED, at->type, 0,
                                   an.role[off]);
                    consider(&best, &v);
                    saw_violation = 1;
                }
            }
        }
    }

    res->status = saw_violation ? LI_TPL_ESCAPE : LI_TPL_HOLD;
    res->violation = best;

    analyzed_free(&an);
    free(stream);
    free(oi);
    *out = res;
    return 0;
}

/* ------------------------------------------------------------------ */
/* destruction                                                         */
/* ------------------------------------------------------------------ */

void li_template_free(li_template *tpl) {
    if (!tpl) {
        return;
    }
    free(tpl->storage);
    free(tpl->ph_role);
    free(tpl->ph_pair);
    free(tpl->ph_toks);
    free(tpl);
}

void li_template_result_free(li_template_result *result) { free(result); }
