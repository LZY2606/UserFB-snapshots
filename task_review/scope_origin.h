/*
 * task_review/scope_origin.h
 *
 * Read-only, in-memory credential scope comparison for already parsed
 * HTTP/HTTPS absolute URIs (uriparser UriUriA).
 *
 * The same absolute URI is interpreted twice:
 *
 *   1. the "plain" interpretation of the parsed text: full, case-sensitive
 *      path segments with literal "." / ".." dot segments removed, every
 *      percent-encoding retained verbatim;
 *   2. the "loader" interpretation: additionally apply uriparser's
 *      unreserved-character normalization (decode percent-encoded
 *      unreserved bytes, matching uriIsUnreserved()) and remove dot
 *      segments from the normalized result.
 *
 * A credential is returned only when both interpretations derive the same
 * origin and the same deepest directory root.  Differing conclusions are
 * reported as TASK_SCOPE_DIVERGENCE, never as an ordinary out-of-scope
 * denial.  Retained, ambiguous escapes yield TASK_SCOPE_UNKNOWN.
 *
 * The entry point never reads files, performs no network/DNS/address I/O,
 * never takes ownership of the parsed object and never mutates it, so a
 * later serialization behaves exactly as before the call.
 */

#ifndef TASK_REVIEW_SCOPE_ORIGIN_H
#define TASK_REVIEW_SCOPE_ORIGIN_H

#include <stddef.h>
#include <uriparser/Uri.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Final credential verdict. */
typedef enum TaskScopeVerdictEnum {
    TASK_SCOPE_ALLOW = 0,       /* Both interpretations agree and the root is in scope. */
    TASK_SCOPE_DENY = 1,        /* Scope is unambiguous but outside every configured root. */
    TASK_SCOPE_DIVERGENCE = 2,  /* The two interpretations derive different scopes. */
    TASK_SCOPE_UNKNOWN = 3,     /* Agreed scope still keeps ambiguous percent-escapes. */
    TASK_SCOPE_BAD_INPUT = 4    /* Rejected: scheme, host, userinfo, port or capacity. */
} TaskScopeVerdict;

/* Detailed reason for TASK_SCOPE_BAD_INPUT. */
typedef enum TaskScopeReasonEnum {
    TASK_SCOPE_R_NONE = 0,
    TASK_SCOPE_R_SCHEME,        /* Not http/https or malformed scheme range. */
    TASK_SCOPE_R_HOST,          /* Missing/empty host, IPvFuture or non-plain ASCII name. */
    TASK_SCOPE_R_USERINFO,      /* Userinfo is present. */
    TASK_SCOPE_R_PORT,          /* Empty/non-decimal/out-of-range/non-canonical port. */
    TASK_SCOPE_R_ENCODING,      /* Raw non-ASCII byte inside a path segment. */
    TASK_SCOPE_R_LIMIT          /* Benign-label capacity exceeded. */
} TaskScopeReason;

typedef enum TaskScopeHostKindEnum {
    TASK_SCOPE_HOST_NONE = 0,
    TASK_SCOPE_HOST_REGNAME,    /* Lowercased plain ASCII registered name. */
    TASK_SCOPE_HOST_IP4,        /* Four parsed octets in ip[0..3]. */
    TASK_SCOPE_HOST_IP6         /* Sixteen parsed bytes in ip[0..15]. */
} TaskScopeHostKind;

#define TASK_SCOPE_SCHEME_CAP 8
#define TASK_SCOPE_REGNAME_CAP 254
#define TASK_SCOPE_MAX_SEGMENTS 64
#define TASK_SCOPE_MAX_SEGMENT_BYTES 2048

typedef struct TaskScopeOriginStruct {
    char scheme[TASK_SCOPE_SCHEME_CAP]; /* Lowercase "http" / "https". */
    TaskScopeHostKind host_kind;
    char regname[TASK_SCOPE_REGNAME_CAP];
    unsigned char ip[16];
    int port;                           /* Always 1..65535; scheme default filled in. */
} TaskScopeOrigin;

/*
 * One interpreted scope.  All storage is caller provided (typically a stack
 * variable); the module performs no allocation and transfers no ownership.
 */
typedef struct TaskScopeViewStruct {
    TaskScopeOrigin origin;
    unsigned int segment_count;                 /* Includes empty marker segments. */
    unsigned int segment_off[TASK_SCOPE_MAX_SEGMENTS];
    unsigned int segment_len[TASK_SCOPE_MAX_SEGMENTS];
    char bytes[TASK_SCOPE_MAX_SEGMENT_BYTES];  /* NUL-separated segment bytes. */
    unsigned int bytes_used;
    int retained_escape;                        /* A final segment still contains '%'. */
} TaskScopeView;

/* Human-readable verdict name, for test diagnostics. */
static inline const char *task_scope_verdict_name(TaskScopeVerdict verdict) {
    switch (verdict) {
    case TASK_SCOPE_ALLOW:
        return "allow";
    case TASK_SCOPE_DENY:
        return "deny";
    case TASK_SCOPE_DIVERGENCE:
        return "divergence";
    case TASK_SCOPE_UNKNOWN:
        return "unknown";
    case TASK_SCOPE_BAD_INPUT:
        return "bad-input";
    }
    return "?";
}

/* Human-readable bad-input reason, for test diagnostics. */
static inline const char *task_scope_reason_name(TaskScopeReason reason) {
    switch (reason) {
    case TASK_SCOPE_R_NONE:
        return "none";
    case TASK_SCOPE_R_SCHEME:
        return "scheme";
    case TASK_SCOPE_R_HOST:
        return "host";
    case TASK_SCOPE_R_USERINFO:
        return "userinfo";
    case TASK_SCOPE_R_PORT:
        return "port";
    case TASK_SCOPE_R_ENCODING:
        return "encoding";
    case TASK_SCOPE_R_LIMIT:
        return "limit";
    }
    return "?";
}

static inline int task_scope_is_ascii_alpha(int c) {
    return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'));
}

static inline int task_scope_is_ascii_digit(int c) {
    return (c >= '0') && (c <= '9');
}

static inline int task_scope_is_plain_regname_byte(int c) {
    /* RFC 3986 unreserved ASCII only: ALPHA / DIGIT / "-" / "." / "_" / "~". */
    return task_scope_is_ascii_alpha(c) || task_scope_is_ascii_digit(c) || (c == '-')
            || (c == '.') || (c == '_') || (c == '~');
}

static inline int task_scope_ascii_tolower(int c) {
    if ((c >= 'A') && (c <= 'Z')) {
        return c + ('a' - 'A');
    }
    return c;
}

static inline int task_scope_hexdigit_value(int c) {
    if ((c >= '0') && (c <= '9')) {
        return c - '0';
    }
    if ((c >= 'a') && (c <= 'f')) {
        return 10 + (c - 'a');
    }
    if ((c >= 'A') && (c <= 'F')) {
        return 10 + (c - 'A');
    }
    return -1;
}

/* Mirrors src/UriNormalizeBase.c: uriIsUnreserved(). */
static inline int task_scope_is_unreserved_byte(int c) {
    return task_scope_is_plain_regname_byte(c);
}

static inline int task_scope_range_present(const UriTextRangeA *range) {
    return (range->first != NULL) && (range->afterLast != NULL)
            && (range->afterLast > range->first);
}

static inline size_t task_scope_range_len(const UriTextRangeA *range) {
    if ((range->first == NULL) || (range->afterLast == NULL)) {
        return 0;
    }
    return (size_t)(range->afterLast - range->first);
}

static inline int task_scope_origin_equals(
        const TaskScopeOrigin *a, const TaskScopeOrigin *b) {
    if (a->host_kind != b->host_kind) {
        return 0;
    }
    if (a->port != b->port) {
        return 0;
    }
    /* Scheme is already lowercased. */
    {
        const char *p = a->scheme;
        const char *q = b->scheme;
        while (*p && (*p == *q)) {
            p++;
            q++;
        }
        if (*p != *q) {
            return 0;
        }
    }
    switch (a->host_kind) {
    case TASK_SCOPE_HOST_IP4:
        return (a->ip[0] == b->ip[0]) && (a->ip[1] == b->ip[1])
                && (a->ip[2] == b->ip[2]) && (a->ip[3] == b->ip[3]);
    case TASK_SCOPE_HOST_IP6: {
        unsigned int i;
        for (i = 0; i < 16; i++) {
            if (a->ip[i] != b->ip[i]) {
                return 0;
            }
        }
        return 1;
    }
    case TASK_SCOPE_HOST_REGNAME: {
        const char *p = a->regname;
        const char *q = b->regname;
        while (*p && (*p == *q)) {
            p++;
            q++;
        }
        return *p == *q;
    }
    case TASK_SCOPE_HOST_NONE:
    default:
        return 0;
    }
}

/* Validate scheme/host/userinfo/port and fill the shared origin. */
static inline TaskScopeVerdict task_scope_build_origin(
        const UriUriA *uri, TaskScopeOrigin *origin, TaskScopeReason *reason) {
    size_t len;
    size_t i;
    int default_port;

    /* Scheme: present, plain ASCII, case-insensitive http/https only. */
    len = task_scope_range_len(&uri->scheme);
    if ((len == 0) || (len >= sizeof(origin->scheme))) {
        *reason = TASK_SCOPE_R_SCHEME;
        return TASK_SCOPE_BAD_INPUT;
    }
    for (i = 0; i < len; i++) {
        const int c = uri->scheme.first[i];
        if (!task_scope_is_ascii_alpha(c)) {
            *reason = TASK_SCOPE_R_SCHEME;
            return TASK_SCOPE_BAD_INPUT;
        }
        origin->scheme[i] = (char)task_scope_ascii_tolower(c);
    }
    origin->scheme[len] = '\0';
    if ((strcmp(origin->scheme, "http") == 0)) {
        default_port = 80;
    } else if ((strcmp(origin->scheme, "https") == 0)) {
        default_port = 443;
    } else {
        *reason = TASK_SCOPE_R_SCHEME;
        return TASK_SCOPE_BAD_INPUT;
    }

    /* Userinfo is always rejected. */
    if (uri->userInfo.first != NULL) {
        *reason = TASK_SCOPE_R_USERINFO;
        return TASK_SCOPE_BAD_INPUT;
    }

    /* Host classification. */
    if (uri->hostData.ipFuture.first != NULL) {
        *reason = TASK_SCOPE_R_HOST; /* Unknown host type. */
        return TASK_SCOPE_BAD_INPUT;
    }
    if (uri->hostData.ip4 != NULL) {
        origin->host_kind = TASK_SCOPE_HOST_IP4;
        for (i = 0; i < 4; i++) {
            origin->ip[i] = uri->hostData.ip4->data[i];
        }
    } else if (uri->hostData.ip6 != NULL) {
        origin->host_kind = TASK_SCOPE_HOST_IP6;
        for (i = 0; i < 16; i++) {
            origin->ip[i] = uri->hostData.ip6->data[i];
        }
    } else {
        size_t host_len;
        origin->host_kind = TASK_SCOPE_HOST_REGNAME;
        if (uri->hostText.first == NULL) {
            *reason = TASK_SCOPE_R_HOST; /* No authority host at all. */
            return TASK_SCOPE_BAD_INPUT;
        }
        host_len = task_scope_range_len(&uri->hostText);
        if (host_len == 0) {
            *reason = TASK_SCOPE_R_HOST; /* Empty regname is not an ordinary name. */
            return TASK_SCOPE_BAD_INPUT;
        }
        if (host_len >= sizeof(origin->regname)) {
            *reason = TASK_SCOPE_R_HOST;
            return TASK_SCOPE_BAD_INPUT;
        }
        for (i = 0; i < host_len; i++) {
            const int c = (unsigned char)uri->hostText.first[i];
            /* Plain ASCII registered names only: no percent-escapes, no raw bytes. */
            if ((c >= 0x80) || !task_scope_is_plain_regname_byte(c)) {
                *reason = TASK_SCOPE_R_HOST;
                return TASK_SCOPE_BAD_INPUT;
            }
            origin->regname[i] = (char)task_scope_ascii_tolower(c);
        }
        origin->regname[host_len] = '\0';
    }

    /* Port: absent means scheme default; explicit must be canonical decimal 1..65535. */
    if (uri->portText.first == NULL) {
        origin->port = default_port;
    } else {
        const char *first = uri->portText.first;
        const char *after_last = uri->portText.afterLast;
        size_t port_len;
        long value = 0;
        if (after_last == NULL) {
            *reason = TASK_SCOPE_R_PORT;
            return TASK_SCOPE_BAD_INPUT;
        }
        port_len = (size_t)(after_last - first);
        if (port_len == 0) {
            *reason = TASK_SCOPE_R_PORT; /* Explicit empty port. */
            return TASK_SCOPE_BAD_INPUT;
        }
        if ((port_len > 1) && (first[0] == '0')) {
            *reason = TASK_SCOPE_R_PORT; /* Non-canonical leading zeros. */
            return TASK_SCOPE_BAD_INPUT;
        }
        for (i = 0; i < port_len; i++) {
            if (!task_scope_is_ascii_digit(first[i])) {
                *reason = TASK_SCOPE_R_PORT;
                return TASK_SCOPE_BAD_INPUT;
            }
            value = (value * 10) + (first[i] - '0');
            if (value > 65535) {
                *reason = TASK_SCOPE_R_PORT;
                return TASK_SCOPE_BAD_INPUT;
            }
        }
        if ((value < 1) || (value > 65535)) {
            *reason = TASK_SCOPE_R_PORT;
            return TASK_SCOPE_BAD_INPUT;
        }
        origin->port = (int)value;
    }

    return TASK_SCOPE_ALLOW;
}

/*
 * Append one processed segment to the view, applying literal dot-segment
 * removal.  is_last mirrors uriparser's RemoveDotSegmentsEx(): a trailing
 * "." or ".." collapses to an empty marker segment (preserving the trailing
 * slash), whereas a non-trailing one is removed or pops the previous level.
 */
static inline TaskScopeVerdict task_scope_append_segment(TaskScopeView *view,
        const char *first, size_t len, int is_last, TaskScopeReason *reason) {
    const int is_dot = (len == 1) && (first[0] == '.');
    const int is_dot_dot = (len == 2) && (first[0] == '.') && (first[1] == '.');

    if (is_dot) {
        if (is_last) {
            /* Sole/trailing "." becomes the empty trailing-slash marker. */
            return task_scope_append_segment(view, "", 0, is_last, reason);
        }
        return TASK_SCOPE_ALLOW; /* A middle "." never contributes a level. */
    }
    if (is_dot_dot) {
        if (view->segment_count > 0) {
            /* Pop the immediately previous segment, even an empty marker. */
            const unsigned int last = view->segment_count - 1;
            view->bytes_used -= view->segment_len[last] + 1;
            view->segment_count--;
        }
        if (is_last) {
            /* A trailing ".." leaves the trailing-slash marker behind. */
            return task_scope_append_segment(view, "", 0, is_last, reason);
        }
        return TASK_SCOPE_ALLOW;
    }

    if (view->segment_count >= TASK_SCOPE_MAX_SEGMENTS) {
        *reason = TASK_SCOPE_R_LIMIT;
        return TASK_SCOPE_BAD_INPUT;
    }
    if (view->bytes_used + len + 1 > TASK_SCOPE_MAX_SEGMENT_BYTES) {
        *reason = TASK_SCOPE_R_LIMIT;
        return TASK_SCOPE_BAD_INPUT;
    }
    view->segment_off[view->segment_count] = view->bytes_used;
    view->segment_len[view->segment_count] = (unsigned int)len;
    if (len > 0) {
        memcpy(view->bytes + view->bytes_used, first, len);
    }
    view->bytes_used += (unsigned int)len;
    view->bytes[view->bytes_used] = '\0';
    view->bytes_used++;
    view->segment_count++;
    return TASK_SCOPE_ALLOW;
}

/*
 * Build one interpretation.  When decode_unreserved is non-zero the loader
 * rules apply: well-formed percent triplets of unreserved bytes are decoded
 * exactly like uriparser's FixPercentEncodingEngine(); all other triplets
 * are retained.  The parser already guarantees triplet well-formedness.
 */
static inline TaskScopeVerdict task_scope_build_path(const UriUriA *uri,
        TaskScopeView *view, int decode_unreserved, TaskScopeReason *reason) {
    const UriPathSegmentA *seg;
    for (seg = uri->pathHead; seg != NULL; seg = seg->next) {
        const char *read = seg->text.first;
        const char *after_last = seg->text.afterLast;
        char decoded[TASK_SCOPE_MAX_SEGMENT_BYTES];
        size_t len = 0;
        size_t i;

        if ((read == NULL) || (after_last == NULL)) {
            read = "";
            after_last = read;
        }
        for (i = 0; i < (size_t)(after_last - read);) {
            const char c = read[i];
            if ((c == '%') && decode_unreserved && ((i + 2) < (size_t)(after_last - read))) {
                const int hi = task_scope_hexdigit_value((unsigned char)read[i + 1]);
                const int lo = task_scope_hexdigit_value((unsigned char)read[i + 2]);
                const int code = (hi < 0 || lo < 0) ? -1 : (16 * hi) + lo;
                if ((code >= 0) && task_scope_is_unreserved_byte(code)) {
                    if (len >= sizeof(decoded)) {
                        *reason = TASK_SCOPE_R_LIMIT;
                        return TASK_SCOPE_BAD_INPUT;
                    }
                    decoded[len++] = (char)code;
                    i += 3;
                    continue;
                }
            }
            if ((unsigned char)c >= 0x80) {
                *reason = TASK_SCOPE_R_ENCODING;
                return TASK_SCOPE_BAD_INPUT;
            }
            if (len >= sizeof(decoded)) {
                *reason = TASK_SCOPE_R_LIMIT;
                return TASK_SCOPE_BAD_INPUT;
            }
            decoded[len++] = c;
            i++;
        }
        {
            TaskScopeVerdict verdict = task_scope_append_segment(
                    view, decoded, len, (seg->next == NULL), reason);
            if (verdict != TASK_SCOPE_ALLOW) {
                return verdict;
            }
        }
    }

    /* Record retained escapes on the final, dot-reduced segments. */
    view->retained_escape = 0;
    {
        unsigned int i;
        for (i = 0; i < view->segment_count; i++) {
            const char *p = view->bytes + view->segment_off[i];
            const char *end = p + view->segment_len[i];
            while (p < end) {
                if (*p == '%') {
                    view->retained_escape = 1;
                    break;
                }
                p++;
            }
            if (view->retained_escape) {
                break;
            }
        }
    }
    return TASK_SCOPE_ALLOW;
}

static inline int task_scope_views_equal(const TaskScopeView *a, const TaskScopeView *b) {
    unsigned int i;
    if (!task_scope_origin_equals(&a->origin, &b->origin)) {
        return 0;
    }
    if (a->segment_count != b->segment_count) {
        return 0;
    }
    for (i = 0; i < a->segment_count; i++) {
        if (a->segment_len[i] != b->segment_len[i]) {
            return 0;
        }
        if (memcmp(a->bytes + a->segment_off[i], b->bytes + b->segment_off[i],
                    a->segment_len[i])
                != 0) {
            return 0;
        }
    }
    return 1;
}

/*
 * Compute both interpretations of a parsed URI.
 *
 * On TASK_SCOPE_BAD_INPUT the views are not usable.  Otherwise both views
 * are fully populated, including when the verdict is DIVERGENCE or UNKNOWN,
 * so callers can inspect why the two readings differ.  The URI itself is
 * only read through const access.
 */
static inline TaskScopeVerdict task_scope_build(const UriUriA *uri, TaskScopeView *plain,
        TaskScopeView *loader, TaskScopeReason *reason) {
    TaskScopeVerdict verdict;
    if ((uri == NULL) || (plain == NULL) || (loader == NULL) || (reason == NULL)) {
        return TASK_SCOPE_BAD_INPUT;
    }
    *reason = TASK_SCOPE_R_NONE;
    memset(plain, 0, sizeof(*plain));
    memset(loader, 0, sizeof(*loader));

    verdict = task_scope_build_origin(uri, &plain->origin, reason);
    if (verdict != TASK_SCOPE_ALLOW) {
        return verdict;
    }
    loader->origin = plain->origin;

    verdict = task_scope_build_path(uri, plain, 0, reason);
    if (verdict != TASK_SCOPE_ALLOW) {
        return verdict;
    }
    verdict = task_scope_build_path(uri, loader, 1, reason);
    if (verdict != TASK_SCOPE_ALLOW) {
        return verdict;
    }

    if (!task_scope_views_equal(plain, loader)) {
        return TASK_SCOPE_DIVERGENCE;
    }
    if (plain->retained_escape) {
        return TASK_SCOPE_UNKNOWN;
    }
    return TASK_SCOPE_ALLOW;
}

/*
 * Build a configured scope root under the same contract.  A root whose two
 * interpretations disagree, that keeps ambiguous escapes or that fails
 * validation cannot be configured: the offending verdict is returned and
 * the view is left zeroed.
 */
static inline TaskScopeVerdict task_scope_root_build(const UriUriA *root_uri,
        TaskScopeView *root, TaskScopeReason *reason) {
    TaskScopeView plain;
    TaskScopeView loader;
    TaskScopeVerdict verdict = task_scope_build(root_uri, &plain, &loader, reason);
    if (verdict != TASK_SCOPE_ALLOW) {
        if (root != NULL) {
            memset(root, 0, sizeof(*root));
        }
        return verdict;
    }
    *root = plain; /* Both interpretations are identical here. */
    return TASK_SCOPE_ALLOW;
}

/* Number of named (non-empty) directory segments in a view. */
static inline unsigned int task_scope_named_count(const TaskScopeView *view) {
    unsigned int i;
    unsigned int count = 0;
    for (i = 0; i < view->segment_count; i++) {
        if (view->segment_len[i] != 0) {
            count++;
        }
    }
    return count;
}

/*
 * Decide whether object_view's deepest directory root contains root_view
 * segment-wise.  Empty marker segments carry no directory level, so string
 * prefix tricks such as "shelf" versus "shelf-copy" cannot pass.
 */
static inline int task_scope_root_contains(
        const TaskScopeView *root, const TaskScopeView *object) {
    unsigned int r = 0;
    unsigned int o = 0;
    if (!task_scope_origin_equals(&root->origin, &object->origin)) {
        return 0;
    }
    while (r < root->segment_count) {
        const char *rseg;
        size_t rlen;
        /* Skip empty markers on both sides in lockstep. */
        while ((r < root->segment_count) && (root->segment_len[r] == 0)) {
            r++;
        }
        if (r >= root->segment_count) {
            break;
        }
        while ((o < object->segment_count) && (object->segment_len[o] == 0)) {
            o++;
        }
        if (o >= object->segment_count) {
            return 0; /* Object directory is shallower than the root. */
        }
        rseg = root->bytes + root->segment_off[r];
        rlen = root->segment_len[r];
        if ((rlen != object->segment_len[o])
                || (memcmp(rseg, object->bytes + object->segment_off[o], rlen) != 0)) {
            return 0;
        }
        r++;
        o++;
    }
    return 1;
}

/*
 * Read-only credential entry point.
 *
 * The parsed URI is evaluated under both interpretations against the
 * configured roots.  Overlapping same-origin roots resolve to the longest
 * (most specific) matching root.  Query and fragment never contribute:
 * uriparser exposes them outside the path and they are not read here.
 *
 * matched_root, when non-NULL, receives the authorizing root on ALLOW.
 */
static inline TaskScopeVerdict task_scope_check(const UriUriA *uri,
        const TaskScopeView *roots, size_t root_count, TaskScopeReason *reason,
        const TaskScopeView **matched_root) {
    TaskScopeView plain;
    TaskScopeView loader;
    TaskScopeVerdict verdict;
    size_t i;
    const TaskScopeView *best = NULL;
    unsigned int best_named = 0;

    if (matched_root != NULL) {
        *matched_root = NULL;
    }
    verdict = task_scope_build(uri, &plain, &loader, reason);
    if (verdict != TASK_SCOPE_ALLOW) {
        return verdict; /* BAD_INPUT, DIVERGENCE or UNKNOWN fail closed. */
    }

    for (i = 0; i < root_count; i++) {
        const TaskScopeView *candidate = &roots[i];
        unsigned int named;
        if (!task_scope_root_contains(candidate, &plain)) {
            continue;
        }
        named = task_scope_named_count(candidate);
        if ((best == NULL) || (named > best_named)) {
            best = candidate;
            best_named = named;
        }
    }

    if (best == NULL) {
        return TASK_SCOPE_DENY;
    }
    if (matched_root != NULL) {
        *matched_root = best;
    }
    return TASK_SCOPE_ALLOW;
}

#ifdef __cplusplus
}
#endif

#endif /* TASK_REVIEW_SCOPE_ORIGIN_H */
