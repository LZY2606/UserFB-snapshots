/*
 * template_demo.c
 *
 * Minimal end-to-end demonstration of the trusted-template interface:
 * one compiled template is bound twice, first with an ordinary value and
 * then with a value that tries to change the lexical structure.  The exact
 * status, provenance and byte offset are checked before anything is
 * declared OK.  No database is involved.
 */

#include "libinjection_template.h"

#include <stdio.h>
#include <string.h>

#define DEMO_REQUIRE(x)                                                      \
    do {                                                                     \
        if (!(x)) {                                                          \
            fprintf(stderr, "TEMPLATE_DEMO_FAIL line %d: %s\n", __LINE__,    \
                    #x);                                                     \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static li_blob lit(const char *s) {
    li_blob b;
    b.ptr = (const unsigned char *)s;
    b.len = strlen(s);
    return b;
}

int main(void) {
    /* Trusted skeleton: SELECT id FROM users WHERE name='<slot>' AND ...
     * The opening and closing single quotes are trusted fragment bytes. */
    li_blob fragments[] = {lit("SELECT id FROM users WHERE name='"),
                           lit("' AND active=1")};
    li_slot_type slot_types[] = {LI_SLOT_TEXT};
    li_template *tpl = NULL;
    li_template_result *result = NULL;

    DEMO_REQUIRE(li_template_compile(fragments, 2, slot_types, 1,
                                     LI_DIALECT_ANSI, &tpl) == 0);
    DEMO_REQUIRE(tpl != NULL);

    /* 1) ordinary value: stays inside the trusted string -> HOLD */
    {
        li_blob values[] = {lit("alice")};
        DEMO_REQUIRE(li_template_bind(tpl, values, &result) == 0);
        DEMO_REQUIRE(result->status == LI_TPL_HOLD);
        DEMO_REQUIRE(result->length ==
                     fragments[0].len + 5 + fragments[1].len);
        DEMO_REQUIRE(result->violation.reason == LI_VR_NONE);
        li_template_result_free(result);
        result = NULL;
    }

    /* 2) structure-changing value: a quote that tries to end the string.
     *    "alice' OR '1'='1" -- the quote is slot offset 5, query offset
     *    strlen(fragment0) + 5 = 33 + 5 = 38. */
    {
        li_blob values[] = {lit("alice' OR '1'='1")};
        DEMO_REQUIRE(li_template_bind(tpl, values, &result) == 0);
        DEMO_REQUIRE(result->status == LI_TPL_ESCAPE);
        DEMO_REQUIRE(result->violation.offset == 38);
        DEMO_REQUIRE(result->violation.origin_kind == LI_ORIGIN_SLOT);
        DEMO_REQUIRE(result->violation.origin_index == 0);
        DEMO_REQUIRE(result->violation.origin_offset == 5);
        DEMO_REQUIRE(result->violation.reason == LI_VR_SLOT_NOT_TEXT);
        /* the string the value was supposed to remain inside is still the
         * same trusted open/close quote pair */
        DEMO_REQUIRE(result->violation.open_origin_kind ==
                     LI_ORIGIN_FRAGMENT);
        DEMO_REQUIRE(result->violation.open_origin_index == 0);
        DEMO_REQUIRE(result->violation.open_origin_offset == 32);
        DEMO_REQUIRE(result->violation.close_origin_kind ==
                     LI_ORIGIN_FRAGMENT);
        DEMO_REQUIRE(result->violation.close_origin_index == 1);
        DEMO_REQUIRE(result->violation.close_origin_offset == 0);
        li_template_result_free(result);
        result = NULL;
    }

    /* the same template is still usable for a clean bind */
    {
        li_blob values[] = {lit("bob")};
        DEMO_REQUIRE(li_template_bind(tpl, values, &result) == 0);
        DEMO_REQUIRE(result->status == LI_TPL_HOLD);
        li_template_result_free(result);
    }

    li_template_free(tpl);
    puts("TEMPLATE_DEMO_OK");
    return 0;
}
