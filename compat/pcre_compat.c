#include <stdio.h>
#include <stdlib.h>
#include "pcre.h"

static __thread pcre2_match_data *tls_md = NULL;
static char err_buf[256];

pcre *pcre_compile(const char *pattern, int options, const char **errptr, int *erroffset, const unsigned char *tables) {
    int errcode = 0;
    PCRE2_SIZE off = 0;
    (void)tables;
    pcre2_code *re = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED, (uint32_t)options, &errcode, &off, NULL);
    if (re == NULL) {
        pcre2_get_error_message(errcode, (PCRE2_UCHAR *)err_buf, sizeof(err_buf));
        if (errptr) *errptr = err_buf;
        if (erroffset) *erroffset = (int)off;
    }
    return re;
}

pcre_extra *pcre_study(const pcre *code, int options, const char **errptr) {
    if (errptr) *errptr = NULL;
    if (code && (options & PCRE_STUDY_JIT_COMPILE)) {
        pcre2_jit_compile((pcre2_code *)code, PCRE2_JIT_COMPLETE);
    }
    return NULL;
}

int pcre_exec(const pcre *code, const pcre_extra *extra, const char *subject, int length, int startoffset, int options, int *ovector, int ovecsize) {
    (void)extra;
    if (tls_md == NULL) {
        tls_md = pcre2_match_data_create(16, NULL);
    }
    int rc = pcre2_match(code, (PCRE2_SPTR)subject, (PCRE2_SIZE)length, (PCRE2_SIZE)startoffset, (uint32_t)options, tls_md, NULL);
    if (rc < 0) {
        return rc == PCRE2_ERROR_NOMATCH ? PCRE_ERROR_NOMATCH : rc;
    }
    if (ovector && ovecsize >= 2) {
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(tls_md);
        int pairs = ovecsize / 3;
        int i;
        for (i = 0; i < pairs && i < rc; i++) {
            ovector[2 * i] = (int)ov[2 * i];
            ovector[2 * i + 1] = (int)ov[2 * i + 1];
        }
    }
    return rc;
}

void pcre_free(void *p) {
    if (p) {
        pcre2_code_free((pcre2_code *)p);
    }
}

const char *pcre_version(void) {
    static char ver[64];
    pcre2_config(PCRE2_CONFIG_VERSION, ver);
    return ver;
}

int pcre_config(int what, void *where) {
    if (what == PCRE_CONFIG_JIT) {
        uint32_t jit = 0;
        pcre2_config(PCRE2_CONFIG_JIT, &jit);
        *(int *)where = (int)jit;
        return 0;
    }
    return -3;
}
