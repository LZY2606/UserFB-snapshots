/*
 * task_checks/target.c
 *
 * Registered credential-scope checks.  The cases use only in-memory, benign
 * ".test" authorities with directory/material labels (vault.test,
 * ledger.test with /shelf, /drawer and page/card/note materials); no file
 * is read and no address is ever contacted.
 *
 * Three groups are registered: normal, boundary and compatibility.  The
 * review driver supplies main(); this file only contributes task_cases.
 */

#include "../task_review/check.h"
#include "../task_review/scope_origin.h"

#include <string.h>
#include <uriparser/Uri.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static int parse_uri(UriUriA *uri, const char *text) {
    memset(uri, 0, sizeof(*uri));
    TASK_CHECK(uriParseSingleUriA(uri, text, NULL) == URI_SUCCESS);
    return 0;
}

/* A configured root must itself be unambiguous under the same contract. */
static int make_root(TaskScopeView *root, const char *text) {
    UriUriA uri;
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(parse_uri(&uri, text) == 0);
    TASK_CHECK(task_scope_root_build(&uri, root, &reason) == TASK_SCOPE_ALLOW);
    uriFreeUriMembersA(&uri);
    return 0;
}

static TaskScopeVerdict evaluate(const char *text, const TaskScopeView *roots,
        size_t root_count, TaskScopeReason *reason, const TaskScopeView **matched) {
    UriUriA uri;
    TaskScopeVerdict verdict;
    memset(&uri, 0, sizeof(uri));
    if (uriParseSingleUriA(&uri, text, NULL) != URI_SUCCESS) {
        if (reason != NULL) {
            *reason = TASK_SCOPE_R_NONE;
        }
        return TASK_SCOPE_BAD_INPUT;
    }
    verdict = task_scope_check(&uri, roots, root_count, reason, matched);
    uriFreeUriMembersA(&uri);
    return verdict;
}

static int serialize(const UriUriA *uri, char *out, size_t cap) {
    TASK_CHECK(cap <= 0x7fffffffU);
    TASK_CHECK(uriToStringA(out, uri, (int)cap, NULL) == URI_SUCCESS);
    return 0;
}

/* ------------------------------------------------------------------ */
/* normal group                                                       */
/* ------------------------------------------------------------------ */

/* Allow: an in-scope material, with query and fragment not contributing. */
static int run_allow_materials(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    const TaskScopeView *matched = NULL;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test/shelf/page", roots, 1, &reason, &matched)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(matched == &roots[0]);
    TASK_CHECK(reason == TASK_SCOPE_R_NONE);

    /* Query and fragment never contribute authorization. */
    TASK_CHECK(evaluate("http://vault.test/shelf/page?draft=1#mark", roots, 1, &reason,
                        NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/shelf/page?other=%2e%2f", roots, 1, &reason,
                        NULL)
            == TASK_SCOPE_ALLOW);
    return 0;
}

/* Out of scope, including adjacent-directory prefix confusion. */
static int run_deny_adjacent(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test/other/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_DENY);
    /* Segment-wise matching must not be fooled by a textual prefix. */
    TASK_CHECK(evaluate("http://vault.test/shelf-copy/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_DENY);
    TASK_CHECK(evaluate("http://vault.test/shelfx/card", roots, 1, &reason, NULL)
            == TASK_SCOPE_DENY);
    TASK_CHECK(reason == TASK_SCOPE_R_NONE);
    return 0;
}

/* Explicit ports, scheme defaults and port-based denial. */
static int run_explicit_ports(void) {
    TaskScopeView roots[2];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "https://ledger.test:8443/drawer/") == 0);
    TASK_CHECK(make_root(&roots[1], "http://vault.test:80/shelf/") == 0);

    TASK_CHECK(evaluate("https://ledger.test:8443/drawer/card", roots, 2, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    /* Same host, different explicit port is a different authority. */
    TASK_CHECK(evaluate("https://ledger.test:9443/drawer/card", roots, 2, &reason, NULL)
            == TASK_SCOPE_DENY);
    /* An undeclared port fills in the scheme default and equals root :80. */
    TASK_CHECK(evaluate("http://vault.test/shelf/note", roots, 2, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test:8080/shelf/note", roots, 2, &reason, NULL)
            == TASK_SCOPE_DENY);
    return 0;
}

/* Two independently parsed URI objects with different authorities. */
static int run_two_authority_objects(void) {
    static const char *root_text = "http://vault.test:8080/shelf/";
    TaskScopeView roots[1];
    UriUriA object_a;
    UriUriA object_b;
    TaskScopeReason reason_a = TASK_SCOPE_R_NONE;
    TaskScopeReason reason_b = TASK_SCOPE_R_NONE;
    const TaskScopeView *matched = NULL;

    TASK_CHECK(make_root(roots, root_text) == 0);
    TASK_CHECK(parse_uri(&object_a, "http://vault.test:8080/shelf/page") == 0);
    TASK_CHECK(parse_uri(&object_b, "http://ledger.test:8080/shelf/page") == 0);

    /* The two parsed objects coexist and are evaluated separately. */
    TASK_CHECK(task_scope_check(&object_a, roots, 1, &reason_a, &matched)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(matched == &roots[0]);
    TASK_CHECK(task_scope_check(&object_b, roots, 1, &reason_b, &matched)
            == TASK_SCOPE_DENY);
    TASK_CHECK(matched == NULL);

    /* Each object owns its own storage and is released independently. */
    uriFreeUriMembersA(&object_a);
    uriFreeUriMembersA(&object_b);
    return 0;
}

/* A retained, ambiguous escape is unknown, not allowed or merely denied. */
static int run_unknown_escape(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test/shelf/page%2fmark", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/shelf/page%2Fmark", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/shelf/page%3amark", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    return 0;
}

/* A failed comparison leaves the parsed object intact and releasable. */
static int run_release_after_failure(void) {
    TaskScopeView roots[1];
    UriUriA divergent;
    UriUriA rejected;
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    char before[256];
    char after[256];

    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(parse_uri(&divergent, "http://vault.test/a/%2e/b") == 0);
    TASK_CHECK(serialize(&divergent, before, sizeof(before)) == 0);
    TASK_CHECK(task_scope_check(&divergent, roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    /* Failure neither mutates nor consumes the parsed object. */
    TASK_CHECK(serialize(&divergent, after, sizeof(after)) == 0);
    TASK_CHECK(strcmp(before, after) == 0);
    uriFreeUriMembersA(&divergent);

    TASK_CHECK(parse_uri(&rejected, "http://user@vault.test/shelf/page") == 0);
    TASK_CHECK(serialize(&rejected, before, sizeof(before)) == 0);
    TASK_CHECK(task_scope_check(&rejected, roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_USERINFO);
    TASK_CHECK(serialize(&rejected, after, sizeof(after)) == 0);
    TASK_CHECK(strcmp(before, after) == 0);
    uriFreeUriMembersA(&rejected);
    return 0;
}

/* ------------------------------------------------------------------ */
/* boundary group                                                     */
/* ------------------------------------------------------------------ */

/* An empty path is the origin root, which contains every same-origin path. */
static int run_empty_path_root(void) {
    TaskScopeView roots[2];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test") == 0);
    TASK_CHECK(make_root(&roots[1], "http://vault.test/") == 0);
    TASK_CHECK(roots[0].segment_count == 0);

    TASK_CHECK(evaluate("http://vault.test/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/", roots, 2, &reason, NULL) == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test", roots, 2, &reason, NULL) == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://other.test/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_DENY);
    return 0;
}

/* Literal dot segments are removed while staying inside or leaving scope. */
static int run_dot_segments(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test/shelf/../shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/shelf/.", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/shelf/drawer/./card", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    /* Traversal absorbed at the authority root lands outside /shelf. */
    TASK_CHECK(evaluate("http://vault.test/shelf/../../attic/page", roots, 1, &reason,
                        NULL)
            == TASK_SCOPE_DENY);
    return 0;
}

/* Decimal port boundaries 1..65535 and the rejected explicit forms. */
static int run_port_boundaries(void) {
    TaskScopeView roots[2];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test:1/shelf/") == 0);
    TASK_CHECK(make_root(&roots[1], "http://vault.test:65535/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test:1/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test:65535/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_ALLOW);

    TASK_CHECK(evaluate("http://vault.test:0/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_PORT);
    TASK_CHECK(evaluate("http://vault.test:65536/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_PORT);
    TASK_CHECK(evaluate("http://vault.test:/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_PORT);
    TASK_CHECK(evaluate("http://vault.test:0080/shelf/page", roots, 2, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_PORT);

    /* A non-decimal port is rejected by the parser before any credential check. */
    {
        UriUriA unparseable;
        memset(&unparseable, 0, sizeof(unparseable));
        TASK_CHECK(uriParseSingleUriA(&unparseable, "http://vault.test:abc/shelf", NULL)
                != URI_SUCCESS);
    }
    return 0;
}

/* Host kinds: ASCII case folding, IPv4 octets and IPv6 bytes. */
static int run_host_kinds(void) {
    TaskScopeView roots[3];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "HTTP://VAULT.TEST/shelf/") == 0);
    TASK_CHECK(make_root(&roots[1], "http://192.0.2.10/shelf/") == 0);
    TASK_CHECK(make_root(&roots[2], "http://[2001:db8::1]/shelf/") == 0);

    /* Scheme and registered name compare ASCII case-insensitively. */
    TASK_CHECK(evaluate("http://vault.test/shelf/page", roots, 3, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.other/shelf/page", roots, 3, &reason, NULL)
            == TASK_SCOPE_DENY);

    /* IPv4 compares parsed octets, not spelling. */
    TASK_CHECK(evaluate("http://192.0.2.10/shelf/page", roots, 3, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://192.0.2.11/shelf/page", roots, 3, &reason, NULL)
            == TASK_SCOPE_DENY);

    /* IPv6 compares the sixteen parsed bytes. */
    TASK_CHECK(evaluate("http://[2001:db8:0:0:0:0:0:1]/shelf/page", roots, 3, &reason,
                        NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://[2001:db8::2]/shelf/page", roots, 3, &reason, NULL)
            == TASK_SCOPE_DENY);
    return 0;
}

/* Rejected authorities and schemes, all still released cleanly. */
static int run_rejected_inputs(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://user@vault.test/shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_USERINFO);
    TASK_CHECK(evaluate("http://[v1.fe80::1]/shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_HOST);
    TASK_CHECK(evaluate("http://vau%6ct.test/shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_HOST);
    TASK_CHECK(evaluate("http:///shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_HOST);
    TASK_CHECK(evaluate("ftp://vault.test/shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_SCHEME);
    TASK_CHECK(evaluate("/shelf/page", roots, 1, &reason, NULL) == TASK_SCOPE_BAD_INPUT);
    TASK_CHECK(reason == TASK_SCOPE_R_SCHEME);
    return 0;
}

/* Overlapping roots resolve to the longest (most specific) match. */
static int run_longest_root(void) {
    TaskScopeView roots[2];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    const TaskScopeView *matched = NULL;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);
    TASK_CHECK(make_root(&roots[1], "http://vault.test/shelf/drawer/") == 0);
    TASK_CHECK(task_scope_named_count(&roots[0]) == 1);
    TASK_CHECK(task_scope_named_count(&roots[1]) == 2);

    TASK_CHECK(evaluate("http://vault.test/shelf/drawer/card", roots, 2, &reason, &matched)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(matched == &roots[1]);
    TASK_CHECK(evaluate("http://vault.test/shelf/note", roots, 2, &reason, &matched)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(matched == &roots[0]);
    return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility group: the two interpretations explicitly            */
/* ------------------------------------------------------------------ */

/* Decoding an unreserved escape changes the literal segment. */
static int run_divergence_unreserved(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/") == 0);

    TASK_CHECK(evaluate("http://vault.test/a/%7eb", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    TASK_CHECK(evaluate("http://vault.test/a/%7Eb", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    TASK_CHECK(evaluate("http://vault.test/a/%41%62", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    TASK_CHECK(evaluate("http://vault.test/a/b%41/c", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    /* Divergence must never be flattened into an ordinary out-of-scope deny. */
    TASK_CHECK(evaluate("http://other.test/a/%7eb", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    return 0;
}

/* An encoded dot segment only exists under the loader interpretation. */
static int run_divergence_encoded_dot(void) {
    TaskScopeView roots[1];
    TaskScopeView plain;
    TaskScopeView loader;
    UriUriA uri;
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/") == 0);

    TASK_CHECK(evaluate("http://vault.test/a/%2e/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);
    TASK_CHECK(evaluate("http://vault.test/a/%2E/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_DIVERGENCE);

    TASK_CHECK(parse_uri(&uri, "http://vault.test/a/%2e%2e/b") == 0);
    TASK_CHECK(task_scope_build(&uri, &plain, &loader, &reason) == TASK_SCOPE_DIVERGENCE);
    /* Plain keeps three literal segments; the loader pops one via "..". */
    TASK_CHECK(plain.segment_count == 3);
    TASK_CHECK(loader.segment_count == 1);
    TASK_CHECK(loader.segment_len[0] == 1);
    TASK_CHECK(loader.bytes[loader.segment_off[0]] == 'b');
    uriFreeUriMembersA(&uri);
    return 0;
}

/* Ambiguous escapes retained by both sides yield unknown, never a guess. */
static int run_unknown_ambiguous(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/") == 0);

    TASK_CHECK(evaluate("http://vault.test/a/%2f/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/a/%2F/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/a/%3a/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/a/%25/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    TASK_CHECK(evaluate("http://vault.test/a/%0a/b", roots, 1, &reason, NULL)
            == TASK_SCOPE_UNKNOWN);
    return 0;
}

/* When both readings agree and no escape remains, the credential is allowed. */
static int run_both_sides_agree(void) {
    TaskScopeView roots[1];
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);

    TASK_CHECK(evaluate("http://vault.test/shelf/drawer/../page", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/shelf/page", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    TASK_CHECK(evaluate("http://vault.test/shelf/-._~/note", roots, 1, &reason, NULL)
            == TASK_SCOPE_ALLOW);
    /* Escapes confined to the query or fragment do not create ambiguity. */
    TASK_CHECK(evaluate("http://vault.test/shelf/page?x=%2e%2f#y=%41", roots, 1, &reason,
                        NULL)
            == TASK_SCOPE_ALLOW);
    return 0;
}

/* A scope root that is itself ambiguous cannot be configured. */
static int run_root_rejects_ambiguity(void) {
    UriUriA unknown_root;
    UriUriA divergent_root;
    TaskScopeView root;
    TaskScopeReason reason = TASK_SCOPE_R_NONE;

    TASK_CHECK(parse_uri(&unknown_root, "http://vault.test/a/%2f/") == 0);
    TASK_CHECK(task_scope_root_build(&unknown_root, &root, &reason)
            == TASK_SCOPE_UNKNOWN);
    uriFreeUriMembersA(&unknown_root);

    TASK_CHECK(parse_uri(&divergent_root, "http://vault.test/a%2eb/") == 0);
    TASK_CHECK(task_scope_root_build(&divergent_root, &root, &reason)
            == TASK_SCOPE_DIVERGENCE);
    uriFreeUriMembersA(&divergent_root);
    return 0;
}

/* Borrowed and self-owned parsed objects give identical, non-destructive results. */
static int run_owned_and_unchanged(void) {
    static const char *text = "http://vault.test/shelf/page?draft=1#mark";
    TaskScopeView roots[1];
    UriUriA uri;
    TaskScopeReason reason = TASK_SCOPE_R_NONE;
    char before[256];
    char after[256];

    TASK_CHECK(make_root(&roots[0], "http://vault.test/shelf/") == 0);
    TASK_CHECK(parse_uri(&uri, text) == 0);
    TASK_CHECK(uri.owner == URI_FALSE);
    TASK_CHECK(serialize(&uri, before, sizeof(before)) == 0);

    TASK_CHECK(task_scope_check(&uri, roots, 1, &reason, NULL) == TASK_SCOPE_ALLOW);
    TASK_CHECK(serialize(&uri, after, sizeof(after)) == 0);
    TASK_CHECK(strcmp(before, after) == 0);

    /* Promote the object to own its storage and re-check. */
    TASK_CHECK(uriMakeOwnerA(&uri) == URI_SUCCESS);
    TASK_CHECK(uri.owner == URI_TRUE);
    TASK_CHECK(task_scope_check(&uri, roots, 1, &reason, NULL) == TASK_SCOPE_ALLOW);
    TASK_CHECK(serialize(&uri, after, sizeof(after)) == 0);
    TASK_CHECK(strcmp(before, after) == 0);

    uriFreeUriMembersA(&uri);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    /* normal */
    {"normal", "allow.vault.test", run_allow_materials},
    {"normal", "deny-adjacent.vault.test", run_deny_adjacent},
    {"normal", "explicit-ports.ledger.test", run_explicit_ports},
    {"normal", "two-authority.vault-ledger.test", run_two_authority_objects},
    {"normal", "unknown-escape.vault.test", run_unknown_escape},
    {"normal", "release-after-failure.vault.test", run_release_after_failure},

    /* boundary */
    {"boundary", "empty-path-root.vault.test", run_empty_path_root},
    {"boundary", "dot-segments.vault.test", run_dot_segments},
    {"boundary", "port-boundaries.vault.test", run_port_boundaries},
    {"boundary", "host-kinds.vault.test", run_host_kinds},
    {"boundary", "rejected-inputs.vault.test", run_rejected_inputs},
    {"boundary", "longest-root.vault.test", run_longest_root},

    /* compatibility */
    {"compatibility", "divergence-unreserved.vault.test", run_divergence_unreserved},
    {"compatibility", "divergence-encoded-dot.vault.test", run_divergence_encoded_dot},
    {"compatibility", "unknown-ambiguous.vault.test", run_unknown_ambiguous},
    {"compatibility", "both-sides-agree.vault.test", run_both_sides_agree},
    {"compatibility", "root-rejects-ambiguity.vault.test", run_root_rejects_ambiguity},
    {"compatibility", "owned-and-unchanged.vault.test", run_owned_and_unchanged},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
