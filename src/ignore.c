#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ignore.h"
#include "log.h"
#include "options.h"
#include "scandir.h"
#include "util.h"

#ifdef _WIN32
#include <shlwapi.h>
#define fnmatch(x, y, z) (!PathMatchSpec(y, x))
#else
#include <fnmatch.h>
const int fnmatch_flags = FNM_PATHNAME;
#endif

ignores *root_ignores;

/* ------------------------------------------------------------------ */
/* Aho-Corasick index for the sorted `names` patterns.                */
/*                                                                    */
/* path_ignore_search() historically loops over every plain name      */
/* pattern and calls strstr() on the (relative) path, then accepts    */
/* only when the pattern's FIRST occurrence sits at component         */
/* boundaries on both sides.  The generated monorepo root ignore file  */
/* has ~400 such patterns and the check runs for every directory       */
/* entry, making those strstr calls the hottest part of the process.  */
/* The automaton scans the subject once; the per-pattern first-       */
/* occurrence rule (including ag's quirk of only inspecting the first  */
/* strstr hit) is preserved via a per-scan seen stamp.                */
/* ------------------------------------------------------------------ */

#define NAMES_AC_ALPHABET 256

typedef struct names_ac_node {
    int next[NAMES_AC_ALPHABET]; /* trie edge id; completed DFA transition after build */
    int fail;
    int term_len; /* pattern length ending at this node, 0 for non-terminal */
} names_ac_node_t;

typedef struct names_ac {
    names_ac_node_t *nodes;
    size_t nodes_len;
    size_t nodes_cap;
    int *seen;            /* stamp per node: which scan last evaluated its first hit */
    unsigned long stamp;
} names_ac_t;

static void names_ac_free(names_ac_t *ac) {
    if (ac == NULL) {
        return;
    }
    free(ac->nodes);
    free(ac->seen);
    free(ac);
}

static names_ac_node_t *names_ac_new_node(names_ac_t *ac) {
    if (ac->nodes_len == ac->nodes_cap) {
        size_t new_cap = ac->nodes_cap ? ac->nodes_cap * 2 : 64;
        ac->nodes = ag_realloc(ac->nodes, new_cap * sizeof(names_ac_node_t));
        ac->nodes_cap = new_cap;
    }
    names_ac_node_t *node = &ac->nodes[ac->nodes_len++];
    memset(node->next, -1, sizeof(node->next));
    node->fail = 0;
    node->term_len = 0;
    return node;
}

static names_ac_t *names_ac_build(char **names, size_t names_len) {
    names_ac_t *ac = ag_calloc(1, sizeof(names_ac_t));
    names_ac_new_node(ac); /* root is node 0 */

    for (size_t pi = 0; pi < names_len; pi++) {
        const unsigned char *p = (const unsigned char *)names[pi];
        size_t len = strlen(names[pi]);
        int state = 0;
        for (size_t i = 0; i < len; i++) {
            int c = p[i];
            if (ac->nodes[state].next[c] < 0) {
                int new_id = (int)ac->nodes_len;
                names_ac_new_node(ac);
                ac->nodes[state].next[c] = new_id;
            }
            state = ac->nodes[state].next[c];
        }
        ac->nodes[state].term_len = (int)len;
    }

    ac->seen = ag_calloc(ac->nodes_len, sizeof(int));

    /* BFS: failure links + completed transition table. */
    int *queue = ag_malloc(ac->nodes_len * sizeof(int));
    size_t q_head = 0, q_tail = 0;
    for (int c = 0; c < NAMES_AC_ALPHABET; c++) {
        int child = ac->nodes[0].next[c];
        if (child < 0) {
            ac->nodes[0].next[c] = 0;
        } else {
            ac->nodes[child].fail = 0;
            queue[q_tail++] = child;
        }
    }
    while (q_head < q_tail) {
        int u = queue[q_head++];
        for (int c = 0; c < NAMES_AC_ALPHABET; c++) {
            int v = ac->nodes[u].next[c];
            if (v < 0) {
                ac->nodes[u].next[c] = ac->nodes[ac->nodes[u].fail].next[c];
            } else {
                ac->nodes[v].fail = ac->nodes[ac->nodes[u].fail].next[c];
                queue[q_tail++] = v;
            }
        }
    }
    free(queue);
    return ac;
}

/* Exact replacement for the names[] strstr-boundary loop. The AC index is
 * cached on the (heap-owned, logically immutable-during-traversal) ig. */
static int names_ac_matches(const ignores *ig_const, const char *subject) {
    ignores *ig = (ignores *)ig_const;
    names_ac_t *ac = (names_ac_t *)ig->names_ac;
    if (ac == NULL) {
        if (ig->names_len == 0) {
            return 0;
        }
        ac = names_ac_build(ig->names, ig->names_len);
        ig->names_ac = ac;
    }

    size_t slen = strlen(subject);
    unsigned long stamp = ++ac->stamp;
    int state = 0;

    for (size_t i = 0; i < slen; i++) {
        state = ac->nodes[state].next[(unsigned char)subject[i]];

        /* Every pattern ending at position i lies on the failure chain.
         * Visit each terminal node only on its FIRST occurrence in this
         * subject (left-to-right scan), replicating strstr()'s first hit. */
        int f = state;
        while (1) {
            int plen = ac->nodes[f].term_len;
            if (plen > 0 && ac->seen[f] != (int)stamp) {
                ac->seen[f] = (int)stamp;
                size_t end = i + 1; /* exclusive end offset */
                size_t start = end - (size_t)plen;
                int start_at_boundary = (start == 0 || subject[start - 1] == '/');
                int end_at_boundary = (end == slen || subject[end] == '/');
                if (start_at_boundary && end_at_boundary) {
                    return 1;
                }
            }
            if (f == 0) {
                break;
            }
            f = ac->nodes[f].fail;
        }
    }
    return 0;
}

/* TODO: build a huge-ass list of files we want to ignore by default (build cache stuff, pyc files, etc) */

const char *evil_hardcoded_ignore_files[] = {
    ".",
    "..",
    NULL
};

/* Warning: changing the first two strings will break skip_vcs_ignores. */
const char *ignore_pattern_files[] = {
    ".ignore",
    ".gitignore",
    ".git/info/exclude",
    ".hgignore",
    NULL
};

int is_empty(ignores *ig) {
    return (ig->extensions_len + ig->names_len + ig->slash_names_len + ig->regexes_len + ig->slash_regexes_len == 0);
};

ignores *init_ignore(ignores *parent, const char *dirname, const size_t dirname_len) {
    ignores *ig = ag_malloc(sizeof(ignores));
    ig->extensions = NULL;
    ig->extensions_len = 0;
    ig->names = NULL;
    ig->names_len = 0;
    ig->slash_names = NULL;
    ig->slash_names_len = 0;
    ig->regexes = NULL;
    ig->regexes_len = 0;
    ig->invert_regexes = NULL;
    ig->invert_regexes_len = 0;
    ig->slash_regexes = NULL;
    ig->slash_regexes_len = 0;
    ig->dirname = dirname;
    ig->dirname_len = dirname_len;
    ig->names_ac = NULL;

    if (parent && is_empty(parent) && parent->parent) {
        ig->parent = parent->parent;
    } else {
        ig->parent = parent;
    }

    if (parent && parent->abs_path_len > 0) {
        ag_asprintf(&(ig->abs_path), "%s/%s", parent->abs_path, dirname);
        ig->abs_path_len = parent->abs_path_len + 1 + dirname_len;
    } else if (dirname_len == 1 && dirname[0] == '.') {
        ig->abs_path = ag_malloc(sizeof(char));
        ig->abs_path[0] = '\0';
        ig->abs_path_len = 0;
    } else {
        ag_asprintf(&(ig->abs_path), "%s", dirname);
        ig->abs_path_len = dirname_len;
    }
    return ig;
}

void cleanup_ignore(ignores *ig) {
    if (ig == NULL) {
        return;
    }
    free_strings(ig->extensions, ig->extensions_len);
    free_strings(ig->names, ig->names_len);
    free_strings(ig->slash_names, ig->slash_names_len);
    free_strings(ig->regexes, ig->regexes_len);
    free_strings(ig->invert_regexes, ig->invert_regexes_len);
    free_strings(ig->slash_regexes, ig->slash_regexes_len);
    if (ig->names_ac) {
        names_ac_free((names_ac_t *)ig->names_ac);
    }
    if (ig->abs_path) {
        free(ig->abs_path);
    }
    free(ig);
}

void add_ignore_pattern(ignores *ig, const char *pattern) {
    int i;
    int pattern_len;

    /* Strip off the leading dot so that matches are more likely. */
    if (strncmp(pattern, "./", 2) == 0) {
        pattern++;
    }

    /* Kill trailing whitespace */
    for (pattern_len = strlen(pattern); pattern_len > 0; pattern_len--) {
        if (!isspace(pattern[pattern_len - 1])) {
            break;
        }
    }

    if (pattern_len == 0) {
        log_debug("Pattern is empty. Not adding any ignores.");
        return;
    }

    char ***patterns_p;
    size_t *patterns_len;
    if (is_fnmatch(pattern)) {
        if (pattern[0] == '*' && pattern[1] == '.' && strchr(pattern + 2, '.') && !is_fnmatch(pattern + 2)) {
            patterns_p = &(ig->extensions);
            patterns_len = &(ig->extensions_len);
            pattern += 2;
            pattern_len -= 2;
        } else if (pattern[0] == '/') {
            patterns_p = &(ig->slash_regexes);
            patterns_len = &(ig->slash_regexes_len);
            pattern++;
            pattern_len--;
        } else if (pattern[0] == '!') {
            patterns_p = &(ig->invert_regexes);
            patterns_len = &(ig->invert_regexes_len);
            pattern++;
            pattern_len--;
        } else {
            patterns_p = &(ig->regexes);
            patterns_len = &(ig->regexes_len);
        }
    } else {
        if (pattern[0] == '/') {
            patterns_p = &(ig->slash_names);
            patterns_len = &(ig->slash_names_len);
            pattern++;
            pattern_len--;
        } else {
            patterns_p = &(ig->names);
            patterns_len = &(ig->names_len);
        }
    }

    ++*patterns_len;

    char **patterns;

    /* a balanced binary tree is best for performance, but I'm lazy */
    *patterns_p = patterns = ag_realloc(*patterns_p, (*patterns_len) * sizeof(char *));
    /* TODO: de-dupe these patterns */
    for (i = *patterns_len - 1; i > 0; i--) {
        if (strcmp(pattern, patterns[i - 1]) > 0) {
            break;
        }
        patterns[i] = patterns[i - 1];
    }
    patterns[i] = ag_strndup(pattern, pattern_len);
    log_debug("added ignore pattern %s to %s", pattern,
              ig == root_ignores ? "root ignores" : ig->abs_path);
}

/* For loading git/hg ignore patterns */
void load_ignore_patterns(ignores *ig, const char *path) {
    FILE *fp = NULL;
    fp = fopen(path, "r");
    if (fp == NULL) {
        log_debug("Skipping ignore file %s: not readable", path);
        return;
    }
    log_debug("Loading ignore file %s.", path);

    char *line = NULL;
    ssize_t line_len = 0;
    size_t line_cap = 0;

    while ((line_len = getline(&line, &line_cap, fp)) > 0) {
        if (line_len == 0 || line[0] == '\n' || line[0] == '#') {
            continue;
        }
        if (line[line_len - 1] == '\n') {
            line[line_len - 1] = '\0'; /* kill the \n */
        }
        add_ignore_pattern(ig, line);
    }

    free(line);
    fclose(fp);
}

/* Fast equivalent of fnmatch(pattern, subject, FNM_PATHNAME) for the common
 * ignore-pattern shapes that contain nothing but '*' wildcards and literal
 * bytes. The call sites that use this pass a directory entry basename (no '/'),
 * so the FNM_PATHNAME rule that forbids '*' from crossing '/' cannot bite.
 * Returns 1/0 for a match/no-match, or -1 when the pattern uses constructs
 * ('?', '[', '\\') that must go through libc fnmatch to preserve exact
 * semantics. Byte-wise comparison is equivalent for '*'-only patterns even in
 * a multibyte locale, because no wildcard counts characters. */
static int fast_glob_star(const char *pattern, const char *subject) {
    const char *p = pattern;
    const char *s = subject;
    const char *star_p = NULL;
    const char *star_s = NULL;

    if (strchr(subject, '/') != NULL) {
        return -1;
    }
    for (const char *q = pattern; *q; q++) {
        if (*q == '?' || *q == '[' || *q == ']' || *q == '\\') {
            return -1;
        }
    }

    while (*s != '\0') {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p != '\0' && *p == *s) {
            p++;
            s++;
        } else if (star_p != NULL) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') {
        p++;
    }
    return *p == '\0' ? 1 : 0;
}

/* fnmatch() with the process-wide flags, using the tight fast matcher for the
 * plain '*'-only patterns that dominate generated ignore files. */
static int ignore_fnmatch(const char *pattern, const char *subject) {
    int fast = fast_glob_star(pattern, subject);
    if (fast >= 0) {
        return fast;
    }
    return fnmatch(pattern, subject, fnmatch_flags) == 0 ? 1 : 0;
}

static int ackmate_dir_match(const char *dir_name) {
    if (opts.ackmate_dir_filter == NULL) {
        return 0;
    }
    /* we just care about the match, not where the matches are */
    return pcre_exec(opts.ackmate_dir_filter, NULL, dir_name, strlen(dir_name), 0, 0, NULL, 0);
}

/* Reusable scratch for the "path/filename" join that path_ignore_search()
 * builds on every entry. The filter runs on the single traversal thread and
 * the joined string is only used synchronously, so one growable thread-local
 * buffer replaces the per-call vasprintf/malloc/free. The byte layout is kept
 * identical to the old ag_asprintf("%s/%s", path[0]=='.' ? path+1 : path,
 * filename), including the doubled leading slash when path is "./...". */
static __thread char *ignore_join_buf;
static __thread size_t ignore_join_cap;

static const char *ignore_join_path(const char *path, const char *filename) {
    const char *dir = (path[0] == '.') ? path + 1 : path;
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(filename);
    size_t need = dir_len + 1 + name_len + 1;

    if (need > ignore_join_cap) {
        size_t new_cap = ignore_join_cap ? ignore_join_cap : 256;
        while (new_cap < need) {
            new_cap *= 2;
        }
        ignore_join_buf = ag_realloc(ignore_join_buf, new_cap);
        ignore_join_cap = new_cap;
    }

    char *p = ignore_join_buf;
    memcpy(p, dir, dir_len);
    p[dir_len] = '/';
    memcpy(p + dir_len + 1, filename, name_len);
    p[dir_len + 1 + name_len] = '\0';
    return ignore_join_buf;
}

/* This is the hottest code in Ag. 10-15% of all execution time is spent here */
static int path_ignore_search(const ignores *ig, const char *path, const char *filename) {
    char *temp;
    int temp_start_pos;
    size_t i;
    int match_pos;

    match_pos = binary_search(filename, ig->names, 0, ig->names_len);
    if (match_pos >= 0) {
        log_debug("file %s ignored because name matches static pattern %s", filename, ig->names[match_pos]);
        return 1;
    }

    temp = (char *)ignore_join_path(path, filename);
    //ig->abs_path has its leading slash stripped, so we have to strip the leading slash
    //of temp as well
    temp_start_pos = (temp[0] == '/') ? 1 : 0;

    if (strncmp(temp + temp_start_pos, ig->abs_path, ig->abs_path_len) == 0) {
        char *slash_filename = temp + temp_start_pos + ig->abs_path_len;
        if (slash_filename[0] == '/') {
            slash_filename++;
        }
        match_pos = binary_search(slash_filename, ig->names, 0, ig->names_len);
        if (match_pos >= 0) {
            log_debug("file %s ignored because name matches static pattern %s", temp, ig->names[match_pos]);
            /* temp points at the thread-local join scratch; do not free */
            return 1;
        }

        match_pos = binary_search(slash_filename, ig->slash_names, 0, ig->slash_names_len);
        if (match_pos >= 0) {
            log_debug("file %s ignored because name matches slash static pattern %s", slash_filename, ig->slash_names[match_pos]);
            /* temp points at the thread-local join scratch; do not free */
            return 1;
        }

        if (names_ac_matches(ig, slash_filename)) {
            log_debug("file %s ignored because path somewhere matches a static name pattern", slash_filename);
            /* temp points at the thread-local join scratch; do not free */
            return 1;
        }

        for (i = 0; i < ig->slash_regexes_len; i++) {
            if (ignore_fnmatch(ig->slash_regexes[i], slash_filename)) {
                log_debug("file %s ignored because name matches slash regex pattern %s", slash_filename, ig->slash_regexes[i]);
                /* temp points at the thread-local join scratch; do not free */
                return 1;
            }
            log_debug("pattern %s doesn't match slash file %s", ig->slash_regexes[i], slash_filename);
        }
    }

    for (i = 0; i < ig->invert_regexes_len; i++) {
        if (ignore_fnmatch(ig->invert_regexes[i], filename)) {
            log_debug("file %s not ignored because name matches regex pattern !%s", filename, ig->invert_regexes[i]);
            /* temp points at the thread-local join scratch; do not free */
            return 0;
        }
        log_debug("pattern !%s doesn't match file %s", ig->invert_regexes[i], filename);
    }

    for (i = 0; i < ig->regexes_len; i++) {
        if (ignore_fnmatch(ig->regexes[i], filename)) {
            log_debug("file %s ignored because name matches regex pattern %s", filename, ig->regexes[i]);
            /* temp points at the thread-local join scratch; do not free */
            return 1;
        }
        log_debug("pattern %s doesn't match file %s", ig->regexes[i], filename);
    }

    return ackmate_dir_match(temp);
}

/* This function is REALLY HOT. It gets called for every file */
int filename_filter(const char *path, const struct dirent *dir, void *baton) {
    const char *filename = dir->d_name;
    if (!opts.search_hidden_files && filename[0] == '.') {
        return 0;
    }

    size_t i;
    for (i = 0; evil_hardcoded_ignore_files[i] != NULL; i++) {
        if (strcmp(filename, evil_hardcoded_ignore_files[i]) == 0) {
            return 0;
        }
    }

    if (!opts.follow_symlinks && is_symlink(path, dir)) {
        log_debug("File %s ignored becaused it's a symlink", dir->d_name);
        return 0;
    }

    if (is_named_pipe(path, dir)) {
        log_debug("%s ignored because it's a named pipe or socket", path);
        return 0;
    }

    if (opts.search_all_files && !opts.path_to_ignore) {
        return 1;
    }

    scandir_baton_t *scandir_baton = (scandir_baton_t *)baton;
    const char *path_start = scandir_baton->path_start;

    const char *extension = strchr(filename, '.');
    if (extension) {
        if (extension[1]) {
            // The dot is not the last character, extension starts at the next one
            ++extension;
        } else {
            // No extension
            extension = NULL;
        }
    }

#ifdef HAVE_DIRENT_DNAMLEN
    size_t filename_len = dir->d_namlen;
#else
    size_t filename_len = 0;
#endif

    if (strncmp(filename, "./", 2) == 0) {
#ifndef HAVE_DIRENT_DNAMLEN
        filename_len = strlen(filename);
#endif
        filename++;
        filename_len--;
    }

    const ignores *ig = scandir_baton->ig;

    while (ig != NULL) {
        if (extension) {
            int match_pos = binary_search(extension, ig->extensions, 0, ig->extensions_len);
            if (match_pos >= 0) {
                log_debug("file %s ignored because name matches extension %s", filename, ig->extensions[match_pos]);
                return 0;
            }
        }

        if (path_ignore_search(ig, path_start, filename)) {
            return 0;
        }

        if (is_directory(path, dir)) {
#ifndef HAVE_DIRENT_DNAMLEN
            if (!filename_len) {
                filename_len = strlen(filename);
            }
#endif
            if (filename[filename_len - 1] != '/') {
                char *slash_name;
                ag_asprintf(&slash_name, "%s/", filename);
                int rv = path_ignore_search(ig, path_start, slash_name);
                free(slash_name);
                if (rv) {
                    return 0;
                }
            }
        }
        ig = ig->parent;
    }

    log_debug("%s not ignored", filename);
    return 1;
}
