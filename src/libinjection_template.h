/*
 * libinjection_template.h
 *
 * Trusted-template compile and bind checking.
 *
 * This module is a complement to, not a replacement for, the libinjection
 * SQLi heuristics (libinjection_sqli).  The caller supplies the trusted
 * skeleton of a query as byte fragments and declares typed value slots
 * between them.  At bind time the actual byte stream is run through the
 * *existing* libinjection tokenizer (libinjection_sqli_tokenize and its
 * parse_string_core / comment / number rules) and checked, byte by byte,
 * to decide whether every bound value stayed in the lexical position the
 * template allowed.
 *
 * Scope and non-goals:
 *   - Bytes and lexical structure only.  No database is ever contacted.
 *   - A LI_TPL_HOLD result means the lexical structure of the trusted
 *     template was preserved.  It does NOT mean every query with that
 *     structure is semantically safe (business ranges, privileges, etc.
 *     are out of scope).
 *   - The original tokenize / fold / fingerprint / libinjection_sqli
 *     interfaces are untouched.
 *
 * All byte inputs are pointer/length pairs: they may contain NUL bytes and
 * do not need to be NUL terminated.  A successful li_template_compile copies
 * everything it needs; the caller may free or reuse the input fragments
 * immediately afterwards.  li_template_bind results never alias the bound
 * input buffers.  A template may be bound repeatedly, concurrently only in
 * the sense that separate templates never share state; each call uses only
 * stack-local working storage besides the immutable template object.
 */

#ifndef LIBINJECTION_TEMPLATE_H
#define LIBINJECTION_TEMPLATE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum number of slots in one template (n in 1..LI_TEMPLATE_MAX_SLOTS). */
#define LI_TEMPLATE_MAX_SLOTS 64

/* Maximum combined byte length of one compiled or bound stream. */
#define LI_TEMPLATE_MAX_TOTAL (1024u * 1024u)

/* Dialects.  Only the existing libinjection dialects, in the no-simulated
 * outer-quote mode (FLAG_QUOTE_NONE), are accepted. */
typedef enum li_dialect {
    LI_DIALECT_INVALID = 0,
    LI_DIALECT_ANSI = 1,   /* FLAG_QUOTE_NONE | FLAG_SQL_ANSI  */
    LI_DIALECT_MYSQL = 2   /* FLAG_QUOTE_NONE | FLAG_SQL_MYSQL */
} li_dialect;

/* Slot types.  A TEXT slot lives inside an ordinary single-quoted string
 * whose opening and closing quotes come from trusted fragments.  A NUMBER
 * slot must by itself form exactly one libinjection number ('1') token. */
typedef enum li_slot_type {
    LI_SLOT_TEXT = 1,
    LI_SLOT_NUMBER = 2
} li_slot_type;

/* Result status.
 *   LI_TPL_HOLD    : structure preserved, no violation recorded
 *   LI_TPL_ESCAPE  : a bound value changed lexical structure, or a trusted
 *                    anchor changed role; violation describes the first
 *                    offending byte
 *   LI_TPL_ERROR   : bad arguments or allocation failure; the template is
 *                    left usable for further binds
 */
typedef enum li_template_status {
    LI_TPL_HOLD = 0,
    LI_TPL_ESCAPE = 1,
    LI_TPL_ERROR = 2
} li_template_status;

/* Where a byte came from. */
typedef enum li_origin_kind {
    LI_ORIGIN_NONE = 0,
    LI_ORIGIN_FRAGMENT = 1, /* origin_index is the fragment number 0..n   */
    LI_ORIGIN_SLOT = 2      /* origin_index is the slot number 0..n-1     */
} li_origin_kind;

/*
 * Violation reason codes.
 */
typedef enum li_violation_reason {
    LI_VR_NONE = 0,

    /* NUMBER slot was empty; position is the slot insertion point. */
    LI_VR_EMPTY_NUMBER = 1,

    /* NUMBER slot did not consist of exactly one number token: leading
     * whitespace, operators, comments, merging with a neighbour, ... */
    LI_VR_SLOT_NOT_NUMBER = 2,

    /* TEXT slot byte was not consumed as content of the string opened and
     * closed by the trusted quote pair recorded at compile time. */
    LI_VR_SLOT_NOT_TEXT = 3,

    /* A trusted byte changed lexical role (token type, white space,
     * comment content, ...). */
    LI_VR_ANCHOR_ROLE = 4,

    /* A trusted string/identifier opening or closing delimiter changed,
     * disappeared or got paired with a different delimiter. */
    LI_VR_DELIMITER_PAIR = 5,

    /* The bound stream leaves a string, identifier quote or block
     * comment unclosed. */
    LI_VR_UNCLOSED = 6
} li_violation_reason;

/*
 * Role codes used in li_template_violation.expected_role / actual_role.
 * Ordinary token roles are the libinjection token type characters
 * ('1' number, 'k' keyword, 'n' bareword, 'o' operator, 'f' function,
 * 'v' variable, 'c' comment, ',' ';' '.' ...); the codes below describe
 * lexical roles that have no single token type.
 */
#define LI_ROLE_WHITE         0x100
#define LI_ROLE_STRING_OPEN   0x102
#define LI_ROLE_STRING_CLOSE  0x103
#define LI_ROLE_STRING_CONTENT 0x104
#define LI_ROLE_TICK_OPEN     0x105
#define LI_ROLE_TICK_CLOSE    0x106
#define LI_ROLE_TICK_CONTENT  0x107
#define LI_ROLE_UNCONSUMED    0x108

/* A byte buffer.  ptr must be non-NULL when len > 0; len may be 0. */
typedef struct li_blob {
    const unsigned char *ptr;
    size_t len;
} li_blob;

typedef struct li_template li_template;

typedef struct li_template_violation {
    /* Offset of the first offending byte in the fully assembled query. */
    size_t offset;

    /* Provenance of that byte. */
    int origin_kind;          /* LI_ORIGIN_FRAGMENT / LI_ORIGIN_SLOT */
    size_t origin_index;      /* fragment or slot number */
    size_t origin_offset;     /* byte offset inside that source */

    int reason;               /* LI_VR_* */
    int token_type;           /* libinjection token type char, or 0 */

    /* For trusted anchor changes: the role recorded at compile time and
     * the role observed at bind time (0 when not applicable). */
    int expected_role;
    int actual_role;

    /* For string delimiter violations: the compiled trusted open/close
     * quote pair (kind + fragment number + offset inside the fragment).
     * Zeroed when not applicable. */
    int open_origin_kind;
    size_t open_origin_index;
    size_t open_origin_offset;
    int close_origin_kind;
    size_t close_origin_index;
    size_t close_origin_offset;
} li_template_violation;

typedef struct li_template_result {
    int dialect;                  /* LI_DIALECT_* */
    size_t length;                /* total assembled query length */
    int status;                   /* LI_TPL_* */
    li_template_violation violation; /* valid when status == LI_TPL_ESCAPE */
} li_template_result;

/*
 * Compile a trusted template.
 *
 *   fragments   : n_slots + 1 trusted byte fragments, fragment i sits
 *                 before slot i.
 *   n_fragments : must equal n_slots + 1.
 *   slots       : n_slots slot types, in order.
 *   n_slots     : 1..LI_TEMPLATE_MAX_SLOTS.
 *   dialect     : LI_DIALECT_ANSI or LI_DIALECT_MYSQL.
 *   out         : on success *out receives a heap template owned by the
 *                 caller; on failure *out is set to NULL.
 *
 * Every slot is temporarily replaced by one ASCII '0' byte and the whole
 * placeholder stream is tokenized with the chosen dialect.  TEXT slots
 * must land on content bytes of a closed ordinary single-quoted string
 * whose quotes are trusted bytes; NUMBER slots must alone occupy one
 * number token.  The trusted skeleton itself must not contain unclosed
 * strings, identifier quotes or block comments (a line comment running to
 * end of input counts as closed).
 *
 * Returns 0 on success, -1 on invalid arguments, oversize input, overflow
 * in length arithmetic, allocation failure, or any template placement /
 * closure error.  An invalid template never produces a compiled object.
 */
int li_template_compile(const li_blob *fragments, size_t n_fragments,
                        const li_slot_type *slots, size_t n_slots,
                        li_dialect dialect, li_template **out);

/*
 * Bind values to a compiled template and check lexical structure.
 *
 *   values : n_slots byte buffers, in slot order.  They are copied; the
 *            caller may free them as soon as the call returns.
 *   out    : always set on return (unless *out allocation itself failed);
 *            release with li_template_result_free.
 *
 * The assembled stream must be at most LI_TEMPLATE_MAX_TOTAL bytes; length
 * arithmetic is overflow checked.  Returns 0 with an LI_TPL_HOLD or
 * LI_TPL_ESCAPE result on success.  Returns -1 and sets *out to NULL on
 * bad arguments or allocation failure; after such an error the template
 * remains valid and may be bound again.
 */
int li_template_bind(const li_template *tpl, const li_blob *values,
                     li_template_result **out);

/* Free a compiled template.  NULL is accepted. */
void li_template_free(li_template *tpl);

/* Free a bind result.  NULL is accepted. */
void li_template_result_free(li_template_result *result);

#ifdef __cplusplus
}
#endif

#endif /* LIBINJECTION_TEMPLATE_H */
