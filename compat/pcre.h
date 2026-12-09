/* Minimal PCRE1 API on top of PCRE2 (the only PCRE shipped by current Homebrew).
 * Only the calls ag makes are provided. pcre_study() JIT-compiles the pattern in
 * place and returns NULL, so pcre_free() only ever sees compiled patterns. */
#ifndef AG_PCRE_COMPAT_H
#define AG_PCRE_COMPAT_H
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

typedef pcre2_code pcre;
typedef struct pcre_extra_s pcre_extra;

#define PCRE_CASELESS PCRE2_CASELESS
#define PCRE_MULTILINE PCRE2_MULTILINE
#define PCRE_CONFIG_JIT 9
#define PCRE_STUDY_JIT_COMPILE 0x0001
#define PCRE_ERROR_NOMATCH (-1)

pcre *pcre_compile(const char *pattern, int options, const char **errptr, int *erroffset, const unsigned char *tables);
pcre_extra *pcre_study(const pcre *code, int options, const char **errptr);
int pcre_exec(const pcre *code, const pcre_extra *extra, const char *subject, int length, int startoffset, int options, int *ovector, int ovecsize);
void pcre_free(void *p);
const char *pcre_version(void);
int pcre_config(int what, void *where);
#endif
