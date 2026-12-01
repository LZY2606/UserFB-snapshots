/*
 * template_cases.c
 *
 * Task cases for the trusted-template compile/bind checker.  All token
 * boundaries and byte offsets below are written out explicitly (they were
 * cross-checked against the production tokenizer in libinjection_sqli.c),
 * rather than derived from the checker itself.
 *
 * Registered groups: anchors, slots, origins, compat.  No main() here;
 * task_support/driver.c drives task_cases[].
 */

#include "task_support/check.h"
#include "libinjection.h"
#include "libinjection_sqli.h"
#include "libinjection_template.h"

#include <stdlib.h>
#include <string.h>

/* ---- tiny construction helpers ----------------------------------- */

static li_blob blob_lit(const char *s) {
    li_blob b;
    b.ptr = (const unsigned char *)s;
    b.len = strlen(s);
    return b;
}

static li_blob blob_mem(const unsigned char *p, size_t n) {
    li_blob b;
    b.ptr = p;
    b.len = n;
    return b;
}

/* Return 0 on success (matching the task-case return convention), 1 after
 * a failed TASK_CHECK.  Outputs the created object through *out. */
static int must_compile(li_template **out, const li_blob *frags,
                        size_t nfrags, const li_slot_type *slots,
                        size_t nslots, li_dialect dialect) {
    li_template *t = NULL;
    TASK_CHECK(li_template_compile(frags, nfrags, slots, nslots, dialect,
                                   &t) == 0);
    TASK_CHECK(t != NULL);
    *out = t;
    return 0;
}

static int must_bind(li_template_result **out, const li_template *t,
                     const li_blob *values) {
    li_template_result *r = NULL;
    TASK_CHECK(li_template_bind(t, values, &r) == 0);
    TASK_CHECK(r != NULL);
    *out = r;
    return 0;
}

/* ================================================================== */
/* anchors: trusted byte roles, delimiters, comments, closure         */
/* ================================================================== */

/* SELECT 'ab'  -- every trusted byte keeps its role, HOLD. */
static int anchors_string_holds(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("ab")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 11); /* 8 + 2 + 1 */
    TASK_CHECK(r->dialect == LI_DIALECT_ANSI);
    TASK_CHECK(r->violation.reason == LI_VR_NONE);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* A trailing backslash in the value swallows the trusted closing quote.
 * SELECT 'ab\  -> the backslash (slot offset 2, query offset 10) is causal. */
static int anchors_backslash_swallows_close(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_MYSQL) == 0);
    li_blob vals[] = {blob_lit("ab\\")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.offset == 10);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_index == 0);
    TASK_CHECK(r->violation.origin_offset == 2);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_TEXT);
    TASK_CHECK(r->violation.token_type == 's');
    /* the trusted pair the value was supposed to stay inside */
    TASK_CHECK(r->violation.open_origin_kind == LI_ORIGIN_FRAGMENT);
    TASK_CHECK(r->violation.open_origin_index == 0);
    TASK_CHECK(r->violation.open_origin_offset == 7);
    TASK_CHECK(r->violation.close_origin_kind == LI_ORIGIN_FRAGMENT);
    TASK_CHECK(r->violation.close_origin_index == 1);
    TASK_CHECK(r->violation.close_origin_offset == 0);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Unclosed block comment in the trusted skeleton is a compile error. */
static int anchors_unclosed_block_compile_error(void) {
    li_blob frags[] = {blob_lit("SELECT /* c "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = (li_template *)1;
    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_ANSI,
                                   &t) == -1);
    TASK_CHECK(t == NULL);
    return 0;
}

/* Unclosed MySQL backtick identifier in the skeleton is a compile error. */
static int anchors_unclosed_tick_compile_error(void) {
    li_blob frags[] = {blob_lit("SELECT `col"), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = (li_template *)1;
    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_MYSQL,
                                   &t) == -1);
    TASK_CHECK(t == NULL);
    return 0;
}

/* Breakout whose injected quote turns the rest into a line comment that
 * covers trusted SQL.  First offending byte is the injected quote. */
static int anchors_comment_covers_trusted(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("' AND x=1")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("a' -- ")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->length == 23);
    TASK_CHECK(r->violation.offset == 9); /* 8 trusted + injected quote */
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_index == 0);
    TASK_CHECK(r->violation.origin_offset == 1);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_TEXT);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* A double quote inside TEXT is ordinary content; structure is kept. */
static int anchors_double_quote_is_content(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("a\"b")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 12);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* ================================================================== */
/* slots: TEXT / NUMBER placement constraints                         */
/* ================================================================== */

static int slots_number_holds(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("42")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 9);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Empty NUMBER: location is the insertion point (query offset 7), slot
 * offset 0. */
static int slots_empty_number(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.reason == LI_VR_EMPTY_NUMBER);
    TASK_CHECK(r->violation.offset == 7);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_index == 0);
    TASK_CHECK(r->violation.origin_offset == 0);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

static int slots_number_operator_rejected(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("7+1")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_NUMBER);
    TASK_CHECK(r->violation.offset == 7);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

static int slots_number_leading_whitespace_rejected(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit(" 7")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_NUMBER);
    TASK_CHECK(r->violation.offset == 7);
    TASK_CHECK(r->violation.origin_offset == 0);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* TEXT breakout: the injected quote is the first structure-changing byte. */
static int slots_text_injection(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("x' OR '1'='1")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.offset == 9);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_index == 0);
    TASK_CHECK(r->violation.origin_offset == 1);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_TEXT);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Two adjacent TEXT slots: a quote split across the boundary forms a
 * doubled-quote escape and is legal; a lone quote in one slot is not. */
static int slots_adjacent_text_doubled_quote(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit(""), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT, LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 3, slots, 2, LI_DIALECT_ANSI) == 0);

    {
        li_blob vals[] = {blob_lit("a'"), blob_lit("'b")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, t, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_HOLD);
        TASK_CHECK(r->length == 13);
        li_template_result_free(r);
    }
    {
        li_blob vals[] = {blob_lit("a'"), blob_lit("b")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, t, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_ESCAPE);
        TASK_CHECK(r->violation.offset == 9);
        TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
        TASK_CHECK(r->violation.origin_index == 0);
        TASK_CHECK(r->violation.origin_offset == 1);
        li_template_result_free(r);
    }

    li_template_free(t);
    return 0;
}

/* Adjacent NUMBER placeholders merge into one number token: the template
 * must be rejected at compile time, never compiled into "always holds". */
static int slots_adjacent_number_compile_error(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit(""), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER, LI_SLOT_NUMBER};
    li_template *t = (li_template *)1;
    TASK_CHECK(li_template_compile(frags, 3, slots, 2, LI_DIALECT_ANSI,
                                   &t) == -1);
    TASK_CHECK(t == NULL);
    return 0;
}

/* A NUMBER value far longer than token.val (32 bytes) is judged by its real
 * consumption span, not the truncated token value. */
static int slots_number_longer_than_token_val(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    unsigned char big[40];
    memset(big, '9', sizeof(big));
    li_blob vals[] = {blob_mem(big, sizeof(big))};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 47); /* 7 + 40 */

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

static int slots_empty_text_holds(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 9); /* SELECT '' */

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* ================================================================== */
/* origins: provenance, offsets, NUL, slices, late slot, release      */
/* ================================================================== */

/* Full provenance on a two-slot query; the injected quote is attributed to
 * slot 0 / source offset 1 at query offset 26. */
static int origins_injected_quote_provenance(void) {
    li_blob frags[] = {blob_lit("SELECT * FROM t WHERE a='"),
                       blob_lit("' AND b="), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_TEXT, LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 3, slots, 2, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("x' OR '1'='1"), blob_lit("42")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.offset == 26);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_index == 0);
    TASK_CHECK(r->violation.origin_offset == 1);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_TEXT);
    TASK_CHECK(r->violation.token_type == 's');
    TASK_CHECK(r->violation.open_origin_kind == LI_ORIGIN_FRAGMENT);
    TASK_CHECK(r->violation.open_origin_index == 0);
    TASK_CHECK(r->violation.close_origin_kind == LI_ORIGIN_FRAGMENT);
    TASK_CHECK(r->violation.close_origin_index == 1);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Embedded NUL inside TEXT stays string content. */
static int origins_embedded_nul_text(void) {
    li_blob frags[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    unsigned char val[] = {'a', 0, 'b'};
    li_blob vals[] = {blob_mem(val, sizeof(val))};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 12); /* 8 + 3 + 1 */

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Embedded NUL inside a NUMBER terminates the number token: escape at the
 * slot's first byte. */
static int origins_embedded_nul_number(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    unsigned char val[] = {'1', 0, '2'};
    li_blob vals[] = {blob_mem(val, sizeof(val))};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.offset == 7);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    TASK_CHECK(r->violation.origin_offset == 0);
    TASK_CHECK(r->violation.reason == LI_VR_SLOT_NOT_NUMBER);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* Fragments are interior, non-NUL-terminated slices of a larger buffer.
 * "SELECT 'PREFIX-data-SUFFIX'": trusted opening quote at index 7, trusted
 * closing quote at index 26. */
static int origins_non_nul_terminated_slice(void) {
    const char *big = "SELECT 'PREFIX-data-SUFFIX'";
    li_blob frags[] = {blob_mem((const unsigned char *)big, 8),
                       blob_mem((const unsigned char *)(big + 26), 1)};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    li_blob vals[] = {blob_lit("xy")};
    li_template_result *r = NULL;
    TASK_CHECK(must_bind(&r, t, vals) == 0);

    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 11);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* A TEXT slot well past the fifth production token is still fully checked
 * (the fingerprint path would have stopped at five tokens). */
static int origins_slot_after_fifth_token(void) {
    li_blob frags[] = {
        blob_lit("SELECT a FROM t WHERE a=1 AND b=2 AND c=3 AND d='"),
        blob_lit("'")};
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);

    {
        li_blob vals[] = {blob_lit("z")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, t, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_HOLD);
        TASK_CHECK(r->length == 51);
        li_template_result_free(r);
    }
    {
        li_blob vals[] = {blob_lit("z' OR '1'='1")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, t, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_ESCAPE);
        TASK_CHECK(r->violation.offset == 50);
        TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
        TASK_CHECK(r->violation.origin_offset == 1);
        li_template_result_free(r);
    }

    li_template_free(t);
    return 0;
}

/* The template owns its data: free every input buffer, then bind.  Results
 * do not alias the (also freed) bound value either. */
static int origins_inputs_released_before_bind(void) {
    unsigned char *f0 = (unsigned char *)malloc(8);
    unsigned char *f1 = (unsigned char *)malloc(1);
    unsigned char *vbuf = (unsigned char *)malloc(3);
    li_template *t;
    li_template_result *r;
    li_blob frags[2];
    li_slot_type slots[] = {LI_SLOT_TEXT};
    li_blob vals[1];
    int rc;

    TASK_CHECK(f0 && f1 && vbuf);
    memcpy(f0, "SELECT '", 8);
    memcpy(f1, "'", 1);
    frags[0] = blob_mem(f0, 8);
    frags[1] = blob_mem(f1, 1);

    rc = li_template_compile(frags, 2, slots, 1, LI_DIALECT_ANSI, &t);
    free(f0);
    free(f1);
    TASK_CHECK(rc == 0);
    TASK_CHECK(t != NULL);

    memcpy(vbuf, "abc", 3);
    vals[0] = blob_mem(vbuf, 3);
    rc = li_template_bind(t, vals, &r);
    free(vbuf);
    TASK_CHECK(rc == 0);
    TASK_CHECK(r->status == LI_TPL_HOLD);
    TASK_CHECK(r->length == 12);

    li_template_result_free(r);
    li_template_free(t);
    return 0;
}

/* ================================================================== */
/* compat: dialects, old API, interleaving, errors, limits            */
/* ================================================================== */

/* '#' on the same line as the slot: comment in MySQL, operator in ANSI. */
static int compat_hash_dialect_difference(void) {
    li_blob frags[] = {blob_lit("SELECT 1#"), blob_lit("\n")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *tm = (li_template *)1;
    li_template *ta = (li_template *)1;

    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_MYSQL,
                                   &tm) == -1);
    TASK_CHECK(tm == NULL);
    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_ANSI,
                                   &ta) == 0);
    TASK_CHECK(ta != NULL);

    {
        li_blob vals[] = {blob_lit("7")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, ta, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_HOLD);
        li_template_result_free(r);
    }

    li_template_free(ta);
    return 0;
}

/* '--' followed by a non-space: comment in ANSI, two operators in MySQL. */
static int compat_dash_dash_dialect_difference(void) {
    li_blob frags[] = {blob_lit("SELECT 1--"), blob_lit("\n")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *tm = NULL;
    li_template *ta = (li_template *)1;

    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_MYSQL,
                                   &tm) == 0);
    TASK_CHECK(tm != NULL);
    TASK_CHECK(li_template_compile(frags, 2, slots, 1, LI_DIALECT_ANSI,
                                   &ta) == -1);
    TASK_CHECK(ta == NULL);

    {
        li_blob vals[] = {blob_lit("7")};
        li_template_result *r = NULL;
        TASK_CHECK(must_bind(&r, tm, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_HOLD);
        li_template_result_free(r);
    }

    li_template_free(tm);
    return 0;
}

/* Two templates bound alternately must not share state. */
static int compat_interleaved_templates(void) {
    li_blob fa[] = {blob_lit("SELECT "), blob_lit("")};
    li_blob fb[] = {blob_lit("SELECT '"), blob_lit("'")};
    li_slot_type sa[] = {LI_SLOT_NUMBER};
    li_slot_type sb[] = {LI_SLOT_TEXT};
    li_template *ta = NULL;
    TASK_CHECK(must_compile(&ta, fa, 2, sa, 1, LI_DIALECT_ANSI) == 0);
    li_template *tb = NULL;
    TASK_CHECK(must_compile(&tb, fb, 2, sb, 1, LI_DIALECT_MYSQL) == 0);
    li_template_result *r;

    TASK_CHECK(must_bind(&r, ta, (li_blob[]){blob_lit("5")}) == 0);
    TASK_CHECK(r->status == LI_TPL_HOLD && r->dialect == LI_DIALECT_ANSI);
    li_template_result_free(r);

    TASK_CHECK(must_bind(&r, tb, (li_blob[]){blob_lit("q")}) == 0);
    TASK_CHECK(r->status == LI_TPL_HOLD && r->dialect == LI_DIALECT_MYSQL);
    li_template_result_free(r);

    TASK_CHECK(must_bind(&r, ta, (li_blob[]){blob_lit("1 OR 1")}) == 0);
    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    li_template_result_free(r);

    TASK_CHECK(must_bind(&r, tb, (li_blob[]){blob_lit("q' OR '1")}) == 0);
    TASK_CHECK(r->status == LI_TPL_ESCAPE);
    TASK_CHECK(r->violation.origin_kind == LI_ORIGIN_SLOT);
    li_template_result_free(r);

    /* the first template is still usable and unaffected */
    TASK_CHECK(must_bind(&r, ta, (li_blob[]){blob_lit("5")}) == 0);
    TASK_CHECK(r->status == LI_TPL_HOLD);
    li_template_result_free(r);

    li_template_free(ta);
    li_template_free(tb);
    return 0;
}

/* An oversize bind is an error and leaves the template reusable. */
static int compat_error_then_rebind(void) {
    li_blob frags[] = {blob_lit("SELECT "), blob_lit("")};
    li_slot_type slots[] = {LI_SLOT_NUMBER};
    li_template *t = NULL;
    TASK_CHECK(must_compile(&t, frags, 2, slots, 1, LI_DIALECT_ANSI) == 0);
    size_t big_len = LI_TEMPLATE_MAX_TOTAL + 1;
    unsigned char *big = (unsigned char *)malloc(big_len);
    li_template_result *r = (li_template_result *)1;
    int rc;

    TASK_CHECK(big != NULL);
    memset(big, '9', big_len);
    rc = li_template_bind(t, (li_blob[]){blob_mem(big, big_len)}, &r);
    free(big);
    TASK_CHECK(rc == -1);
    TASK_CHECK(r == NULL);

    /* bad arguments are errors too, and the template survives */
    TASK_CHECK(li_template_bind(t, NULL, &r) == -1);
    TASK_CHECK(r == NULL);

    TASK_CHECK(must_bind(&r, t, (li_blob[]){blob_lit("42")}) == 0);
    TASK_CHECK(r->status == LI_TPL_HOLD);
    li_template_result_free(r);

    li_template_free(t);
    return 0;
}

/* 64 isolated NUMBER slots compile and bind; 65 is rejected up front. */
static int compat_slot_limits(void) {
    enum { N = LI_TEMPLATE_MAX_SLOTS };
    li_blob frags[N + 2];
    li_slot_type slots[N + 1];
    li_blob vals[N + 1];
    li_template *t;
    size_t i;

    for (i = 0; i < N; ++i) {
        slots[i] = LI_SLOT_NUMBER;
        vals[i] = blob_lit("1");
    }
    frags[0] = blob_lit("SELECT ");
    for (i = 1; i <= N; ++i) {
        frags[i] = blob_lit(", ");
    }
    /* last fragment closes the list */
    frags[N] = blob_lit("");

    {
        li_template *t64 = NULL;
        li_template_result *r = NULL;
        TASK_CHECK(must_compile(&t64, frags, N + 1, slots, N,
                                LI_DIALECT_ANSI) == 0);
        TASK_CHECK(must_bind(&r, t64, vals) == 0);
        TASK_CHECK(r->status == LI_TPL_HOLD);
        li_template_result_free(r);
        li_template_free(t64);
    }

    /* one slot beyond the cap must be a compile error */
    slots[N] = LI_SLOT_NUMBER;
    t = (li_template *)1;
    TASK_CHECK(li_template_compile(frags, N + 2, slots, N + 1,
                                   LI_DIALECT_ANSI, &t) == -1);
    TASK_CHECK(t == NULL);
    return 0;
}

/* The original SQLi heuristic interface is untouched. */
static int compat_legacy_sqli_interface(void) {
    char fp[8];
    struct libinjection_sqli_state st;
    int count = 0;
    int comments = 0;

    TASK_CHECK(libinjection_sqli("1 OR 1=1", 8, fp) == 1);
    TASK_CHECK(strcmp(fp, "1&1") == 0);
    TASK_CHECK(libinjection_sqli("hello world", 11, fp) == 0);
    TASK_CHECK(fp[0] == 0);

    libinjection_sqli_init(&st, "1#x\n2", 5,
                           FLAG_QUOTE_NONE | FLAG_SQL_MYSQL);
    while (libinjection_sqli_tokenize(&st)) {
        ++count;
        if (st.current->type == 'c') {
            ++comments;
        }
    }
    TASK_CHECK(count == 3 && comments == 1);
    return 0;
}

/* ---- registry ----------------------------------------------------- */

const struct task_case task_cases[] = {
    /* anchors */
    {"anchors", "string_holds", anchors_string_holds},
    {"anchors", "backslash_swallows_close", anchors_backslash_swallows_close},
    {"anchors", "unclosed_block_compile_error",
     anchors_unclosed_block_compile_error},
    {"anchors", "unclosed_tick_compile_error",
     anchors_unclosed_tick_compile_error},
    {"anchors", "comment_covers_trusted", anchors_comment_covers_trusted},
    {"anchors", "double_quote_is_content", anchors_double_quote_is_content},

    /* slots */
    {"slots", "number_holds", slots_number_holds},
    {"slots", "empty_number", slots_empty_number},
    {"slots", "number_operator_rejected", slots_number_operator_rejected},
    {"slots", "number_leading_whitespace_rejected",
     slots_number_leading_whitespace_rejected},
    {"slots", "text_injection", slots_text_injection},
    {"slots", "adjacent_text_doubled_quote",
     slots_adjacent_text_doubled_quote},
    {"slots", "adjacent_number_compile_error",
     slots_adjacent_number_compile_error},
    {"slots", "number_longer_than_token_val",
     slots_number_longer_than_token_val},
    {"slots", "empty_text_holds", slots_empty_text_holds},

    /* origins */
    {"origins", "injected_quote_provenance",
     origins_injected_quote_provenance},
    {"origins", "embedded_nul_text", origins_embedded_nul_text},
    {"origins", "embedded_nul_number", origins_embedded_nul_number},
    {"origins", "non_nul_terminated_slice",
     origins_non_nul_terminated_slice},
    {"origins", "slot_after_fifth_token", origins_slot_after_fifth_token},
    {"origins", "inputs_released_before_bind",
     origins_inputs_released_before_bind},

    /* compat */
    {"compat", "hash_dialect_difference", compat_hash_dialect_difference},
    {"compat", "dash_dash_dialect_difference",
     compat_dash_dash_dialect_difference},
    {"compat", "interleaved_templates", compat_interleaved_templates},
    {"compat", "error_then_rebind", compat_error_then_rebind},
    {"compat", "slot_limits", compat_slot_limits},
    {"compat", "legacy_sqli_interface", compat_legacy_sqli_interface},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
