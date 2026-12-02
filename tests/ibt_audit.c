/*
 * tests/ibt_audit.c
 *
 * Read-only regression for x86-64 Indirect Branch Tracking (IBT) entry
 * protection in relocatable ELF objects.
 *
 * The build manifest lists, for every function that must carry indirect
 * call-entry protection:
 *   - an object number (index into the object table, which maps to a path),
 *   - a section number (the ELF section the function lives in),
 *   - a symbol name.
 *
 * For every manifest entry this check independently verifies, using only
 * static file reads:
 *   1. the object carries a GNU property note (NT_GNU_PROPERTY_TYPE_0) whose
 *      GNU_PROPERTY_X86_FEATURE_1_AND item has the IBT bit set;
 *   2. the instruction at the manifest entry (symbol value interpreted as a
 *      section-relative offset, never a file offset) is ENDBR64, recognized
 *      through diStorm's production decomposition path as the structured
 *      opcode I_ENDBR64 (not by matching raw bytes here).
 *
 * Only little-endian x86-64 ET_REL objects are accepted. Objects are never
 * executed and no CPU/OS CET support is queried. Symbols outside the manifest
 * are never searched for. Two manifest aliases landing on the same address
 * share the decoded first-instruction evidence but always produce separate
 * verdicts keyed by manifest id.
 *
 * Fixtures:
 *   - two plain arithmetic objects produced with the local gcc/clang toolchain
 *     (branch protection enabled / disabled), cross-targeted to x86-64 ELF
 *     when the host toolchain is not x86-64 Linux;
 *   - one hand-built ELF64 ET_REL "builder" sample with distinct executable
 *     sections, same-named functions in different sections and aliases at
 *     one address, plus builder variants for the declaration/entry absence
 *     cross conditions and unresolvable sources.
 *
 * Registration follows task_support/README.md: task_cases / task_case_count
 * with the required groups declarations, entries and unresolved. The shared
 * driver in task_support/driver.c supplies main().
 */

#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE 1

#include "task_support/check.h"
#include "distorm.h"
#include "mnemonics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* ELF64 / GNU property constants                                      */
/* ------------------------------------------------------------------ */

#define IBT_ELFCLASS64        2
#define IBT_ELFDATA2LSB       1
#define IBT_ET_REL            1
#define IBT_EM_X86_64         62
#define IBT_EM_AARCH64        183

#define IBT_SHT_SYMTAB        2
#define IBT_SHT_STRTAB        3
#define IBT_SHT_NOTE          7
#define IBT_SHT_PROGBITS      1

#define IBT_SHF_WRITE          0x1ULL
#define IBT_SHF_ALLOC         0x2ULL
#define IBT_SHF_EXECINSTR     0x4ULL

#define IBT_NT_GNU_PROPERTY_TYPE_0            5u
#define IBT_GNU_PROPERTY_X86_FEATURE_1_AND    0xc0000002u
#define IBT_GNU_PROPERTY_X86_FEATURE_1_IBT    0x1u
#define IBT_GNU_PROPERTY_X86_FEATURE_1_SHSTK  0x2u

#define IBT_TMPL_PREFIX       "ibt-audit-XXXXXX"

/* Classification reported per manifest entry. */
enum ibt_class {
    IBT_C_OK = 0,              /* IBT property bit and ENDBR64 entry both confirmed */
    IBT_C_DECL_MISSING,        /* no IBT bit in the GNU property */
    IBT_C_ENTRY_MISSING,       /* listed entry's first instruction is not ENDBR64 */
    IBT_C_SECTION_NOT_EXEC,    /* the listed section is not executable */
    IBT_C_UNRESOLVED           /* source insufficient to confirm any half */
};

static const char *ibt_class_name(enum ibt_class c)
{
    switch (c) {
        case IBT_C_OK:               return "OK";
        case IBT_C_DECL_MISSING:     return "DECL_MISSING";
        case IBT_C_ENTRY_MISSING:    return "ENTRY_MISSING";
        case IBT_C_SECTION_NOT_EXEC: return "SECTION_NOT_EXEC";
        case IBT_C_UNRESOLVED:       return "UNRESOLVED";
    }
    return "UNKNOWN";
}

/* ------------------------------------------------------------------ */
/* Bounded little-endian readers and whole-file read                   */
/* ------------------------------------------------------------------ */

static int ibt_rd(const uint8_t *b, size_t n, size_t off, unsigned width, uint64_t *out)
{
    uint64_t v = 0;
    unsigned i;
    if (width == 0 || width > 8 || off > n || width > n - off)
        return -1;
    for (i = 0; i < width; ++i)
        v |= (uint64_t)b[off + i] << (8 * i);
    *out = v;
    return 0;
}

static uint32_t ibt_rd32(const uint8_t *b, size_t n, size_t off)
{
    uint64_t v;
    return ibt_rd(b, n, off, 4, &v) ? 0u : (uint32_t)v;
}

static uint16_t ibt_rd16(const uint8_t *b, size_t n, size_t off)
{
    uint64_t v;
    return ibt_rd(b, n, off, 2, &v) ? 0u : (uint16_t)v;
}

static uint64_t ibt_rd64(const uint8_t *b, size_t n, size_t off)
{
    uint64_t v;
    return ibt_rd(b, n, off, 8, &v) ? 0ull : v;
}

/* Reads a file fully into a malloc'd buffer. Returns 0 on success. */
static int ibt_read_all(const char *path, uint8_t **out, size_t *out_len)
{
    FILE *f;
    long sz;
    uint8_t *buf;
    size_t got;

    f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        return -1;
    }
    buf[sz] = 0;
    *out = buf;
    *out_len = (size_t)sz;
    return 0;
}

/* Lightweight check used while selecting a compiler candidate. */
static int ibt_peek_x86_64_rel(const char *path)
{
    FILE *f;
    uint8_t h[64];
    size_t r;
    uint16_t e_type, e_machine;

    f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    r = fread(h, 1, sizeof(h), f);
    fclose(f);
    if (r < sizeof(h) || memcmp(h, "\x7f""ELF", 4) != 0)
        return -1;
    if (h[4] != IBT_ELFCLASS64 || h[5] != IBT_ELFDATA2LSB)
        return -1;
    e_type = (uint16_t)(h[16] | (h[17] << 8));
    e_machine = (uint16_t)(h[18] | (h[19] << 8));
    return (e_type == IBT_ET_REL && e_machine == IBT_EM_X86_64) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Minimal ELF64 ET_REL reader                                         */
/* ------------------------------------------------------------------ */

struct ibt_section {
    uint32_t name_off;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t off;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entsize;
};

struct ibt_elf {
    uint8_t *data;
    size_t size;
    int supported;          /* ELF64, little-endian, ET_REL, EM_X86_64 */
    int headers_ok;         /* all section headers were within the file */
    uint16_t shstrndx;
    struct ibt_section *sec;
    size_t nsec;
    int property_ibt;        /* an IBT bit was found in a GNU property note */
};

static void ibt_elf_free(struct ibt_elf *e)
{
    if (e == NULL)
        return;
    free(e->sec);
    free(e->data);
    memset(e, 0, sizeof(*e));
}

/* Returns a pointer/length into the file buffer for a section's bytes. */
static int ibt_section_bytes(const struct ibt_elf *e, const struct ibt_section *s,
                             const uint8_t **ptr, size_t *len)
{
    if (s->off > e->size || s->size > e->size - (size_t)s->off)
        return -1;
    *ptr = e->data + (size_t)s->off;
    *len = (size_t)s->size;
    return 0;
}

/* NUL-terminated section name from the section-header string table. */
static const char *ibt_section_name(const struct ibt_elf *e, const struct ibt_section *s)
{
    const struct ibt_section *shstr;
    const uint8_t *p;
    size_t len, i;

    if (e->shstrndx >= e->nsec)
        return "";
    shstr = &e->sec[e->shstrndx];
    if (ibt_section_bytes(e, shstr, &p, &len) != 0)
        return "";
    if (s->name_off >= len)
        return "";
    for (i = s->name_off; i < len; ++i) {
        if (p[i] == 0)
            return (const char *)(p + s->name_off);
    }
    return "";
}

/* NUL-terminated symbol name from a symbol-table's linked string table. */
static const char *ibt_string_name(const struct ibt_elf *e, const struct ibt_section *strsec,
                                   uint32_t name_off)
{
    const uint8_t *p;
    size_t len, i;

    if (ibt_section_bytes(e, strsec, &p, &len) != 0)
        return "";
    if (name_off >= len)
        return "";
    for (i = name_off; i < len; ++i) {
        if (p[i] == 0)
            return (const char *)(p + name_off);
    }
    return "";
}

/*
 * Walk the GNU property descriptor as a sequence of
 *   uint32 pr_type; uint32 pr_datasz; uint8 pr_data[pr_datasz];
 * entries, each padded to a 4-byte boundary. Only the X86 feature AND item
 * with the IBT bit set counts as a declaration.
 */
static void ibt_parse_property_items(const uint8_t *p, size_t n, int *found_ibt)
{
    size_t pos = 0;

    while (pos + 8 <= n) {
        uint32_t pr_type = ibt_rd32(p, n, pos);
        uint32_t pr_datasz = ibt_rd32(p, n, pos + 4);
        size_t data_off = pos + 8;

        if ((uint64_t)pr_datasz > n - data_off)
            break; /* malformed item length */

        if (pr_type == IBT_GNU_PROPERTY_X86_FEATURE_1_AND &&
            pr_datasz >= 4 && (p[data_off] & IBT_GNU_PROPERTY_X86_FEATURE_1_IBT)) {
            *found_ibt = 1;
        }

        pos = data_off + (size_t)pr_datasz;
        pos = (pos + 3u) & ~(size_t)3u; /* align next property item to 4 */
    }
}

/* Parse all GNU property notes of the object. */
static void ibt_scan_gnu_properties(struct ibt_elf *e)
{
    size_t i;

    for (i = 0; i < e->nsec; ++i) {
        const struct ibt_section *s = &e->sec[i];
        const char *name = ibt_section_name(e, s);
        const uint8_t *p;
        size_t n, pos;

        if (strcmp(name, ".note.gnu.property") != 0 && strcmp(name, ".gnu.property") != 0)
            continue;
        if (ibt_section_bytes(e, s, &p, &n) != 0)
            continue;

        /* Walk ELF notes: namesz/descsz/type (12 bytes) + name + desc. */
        pos = 0;
        while (pos + 12 <= n) {
            uint32_t namesz = ibt_rd32(p, n, pos);
            uint32_t descsz = ibt_rd32(p, n, pos + 4);
            uint32_t ntype = ibt_rd32(p, n, pos + 8);
            size_t name_area = ((size_t)namesz + 3u) & ~(size_t)3u;
            size_t desc_off = pos + 12 + name_area;

            if (desc_off > n || (uint64_t)descsz > n - desc_off)
                break; /* truncated note */

            if (ntype == IBT_NT_GNU_PROPERTY_TYPE_0 && namesz >= 4 &&
                pos + 16 <= n &&
                p[pos + 12] == 'G' && p[pos + 13] == 'N' &&
                p[pos + 14] == 'U' && p[pos + 15] == 0) {
                ibt_parse_property_items(p + desc_off, (size_t)descsz, &e->property_ibt);
            }

            pos = desc_off + (((size_t)descsz + 3u) & ~(size_t)3u);
        }
    }
}

/* Loads and structurally parses one object. File-read failure returns -1;
 * an unrecognized/truncated file returns 0 with supported/headers_ok clear. */
static int ibt_elf_load(const char *path, struct ibt_elf *e)
{
    uint64_t shoff, shentsize, shnum, shstrndx;
    size_t i;

    memset(e, 0, sizeof(*e));
    if (ibt_read_all(path, &e->data, &e->size) != 0)
        return -1;

    if (e->size < 64 || memcmp(e->data, "\x7f""ELF", 4) != 0)
        return 0;

    e->supported = (e->data[4] == IBT_ELFCLASS64 &&
                    e->data[5] == IBT_ELFDATA2LSB &&
                    ibt_rd16(e->data, e->size, 16) == IBT_ET_REL &&
                    ibt_rd16(e->data, e->size, 18) == IBT_EM_X86_64);

    shoff = ibt_rd64(e->data, e->size, 40);
    shentsize = ibt_rd16(e->data, e->size, 58);
    shnum = ibt_rd16(e->data, e->size, 60);
    shstrndx = ibt_rd16(e->data, e->size, 62);
    e->shstrndx = (uint16_t)shstrndx;

    if (shentsize < 64 || shoff > e->size ||
        (uint64_t)shnum * shentsize > e->size - (size_t)shoff) {
        e->headers_ok = 0;
        return 0;
    }
    e->headers_ok = 1;
    e->nsec = (size_t)shnum;
    e->sec = (struct ibt_section *)calloc(e->nsec ? e->nsec : 1, sizeof(struct ibt_section));
    if (e->sec == NULL) {
        e->headers_ok = 0;
        e->nsec = 0;
        return 0;
    }

    for (i = 0; i < e->nsec; ++i) {
        size_t o = (size_t)shoff + i * (size_t)shentsize;
        struct ibt_section *s = &e->sec[i];
        uint64_t v;

        if (ibt_rd(e->data, e->size, o + 0, 4, &v) != 0) { e->headers_ok = 0; break; }
        s->name_off = (uint32_t)v;
        if (ibt_rd(e->data, e->size, o + 4, 4, &v) != 0) { e->headers_ok = 0; break; }
        s->type = (uint32_t)v;
        if (ibt_rd(e->data, e->size, o + 8, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->flags = v;
        if (ibt_rd(e->data, e->size, o + 16, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->addr = v;
        if (ibt_rd(e->data, e->size, o + 24, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->off = v;
        if (ibt_rd(e->data, e->size, o + 32, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->size = v;
        if (ibt_rd(e->data, e->size, o + 40, 4, &v) != 0) { e->headers_ok = 0; break; }
        s->link = (uint32_t)v;
        if (ibt_rd(e->data, e->size, o + 44, 4, &v) != 0) { e->headers_ok = 0; break; }
        s->info = (uint32_t)v;
        if (ibt_rd(e->data, e->size, o + 48, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->align = v;
        if (ibt_rd(e->data, e->size, o + 56, 8, &v) != 0) { e->headers_ok = 0; break; }
        s->entsize = v;
    }

    if (e->headers_ok)
        ibt_scan_gnu_properties(e);
    return 0;
}

/*
 * Resolve a manifest symbol to its section-relative value. The section number
 * is part of the key, so identical symbol names living in different sections
 * are resolved independently. Only the named manifest symbol is looked up;
 * no other symbols are enumerated for reporting.
 */
static int ibt_resolve_symbol(const struct ibt_elf *e, uint32_t secno,
                              const char *want, uint64_t *value)
{
    size_t i, j;

    if (!e->headers_ok || secno >= e->nsec || want == NULL)
        return -1;

    for (i = 0; i < e->nsec; ++i) {
        const struct ibt_section *symtab = &e->sec[i];
        const struct ibt_section *strtab;
        size_t count;

        if (symtab->type != IBT_SHT_SYMTAB && symtab->type != 11 /* SHT_DYNSYM */)
            continue;
        if (symtab->link >= e->nsec)
            continue;
        if (symtab->entsize != 0 && symtab->entsize != 24)
            continue;
        strtab = &e->sec[symtab->link];
        count = (size_t)(symtab->size / 24u);

        for (j = 0; j < count; ++j) {
            size_t o = (size_t)symtab->off + j * 24u;
            uint32_t st_name;
            uint16_t st_shndx;
            uint64_t st_value;
            const char *name;

            if (o + 24 > e->size)
                return -1;
            st_name = ibt_rd32(e->data, e->size, o + 0);
            st_shndx = ibt_rd16(e->data, e->size, o + 6);
            st_value = ibt_rd64(e->data, e->size, o + 8);

            if ((uint32_t)st_shndx != secno)
                continue;
            name = ibt_string_name(e, strtab, st_name);
            if (name != NULL && strcmp(name, want) == 0) {
                *value = st_value;
                return 0;
            }
        }
    }
    return -1;
}

static int ibt_sec_index_by_name(const struct ibt_elf *e, const char *name)
{
    size_t i;
    if (!e->headers_ok)
        return -1;
    for (i = 0; i < e->nsec; ++i) {
        if (strcmp(ibt_section_name(e, &e->sec[i]), name) == 0)
            return (int)i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* diStorm production decomposition entry check                        */
/* ------------------------------------------------------------------ */

/*
 * Decode the first instruction at the manifest entry using diStorm's
 * production decompose path in 64-bit mode. Returns:
 *   1  - first instruction is the structured I_ENDBR64 identity (size 4);
 *   0  - first instruction decoded but is not ENDBR64;
 *  -1  - source/decode insufficient to decide.
 * The decode window is bounded: the first instruction is always within the
 * first 15 bytes and ENDBR64 is 4 bytes.
 */
static int ibt_entry_is_endbr64(const struct ibt_elf *e, uint32_t secno,
                                uint64_t value, uint16_t *first_opcode)
{
    const struct ibt_section *s;
    const uint8_t *base;
    size_t slen, off, avail, win;
    _CodeInfo ci;
    _DInst di[4];
    unsigned used = 0;

    if (secno >= e->nsec)
        return -1;
    s = &e->sec[secno];
    if (!(s->flags & IBT_SHF_EXECINSTR))
        return -1;
    if (ibt_section_bytes(e, s, &base, &slen) != 0)
        return -1;
    if (value > slen)
        return -1;

    off = (size_t)value; /* section-relative offset, NOT a file offset */
    avail = slen - off;
    win = avail > 64u ? 64u : avail;
    if (win == 0)
        return -1;

    memset(&ci, 0, sizeof(ci));
    ci.code = base + off;
    ci.codeLen = (int)win;
    ci.dt = Decode64Bits;
    (void)distorm_decompose(&ci, di, 4, &used);

    if (used < 1)
        return -1;
    if (di[0].flags == FLAG_NOT_DECODABLE) {
        if (first_opcode != NULL)
            *first_opcode = 0xffffu;
        return 0;
    }
    if (first_opcode != NULL)
        *first_opcode = di[0].opcode;
    return (di[0].opcode == I_ENDBR64 && di[0].size == 4) ? 1 : 0;
}

/* Text-path mnemonic of the first instruction at an entry (for the
 * regression that the legacy text entry keeps working and now renders
 * ENDBR64). Returns 0 on success. */
static int ibt_entry_text_mnemonic(const struct ibt_elf *e, uint32_t secno,
                                   uint64_t value, char *out, size_t out_len)
{
    const struct ibt_section *s;
    const uint8_t *base;
    size_t slen, off, avail, win;
    _DecodedInst ti[4];
    unsigned used = 0;

    if (out_len == 0)
        return -1;
    out[0] = 0;
    if (secno >= e->nsec)
        return -1;
    s = &e->sec[secno];
    if (ibt_section_bytes(e, s, &base, &slen) != 0 || value > slen)
        return -1;
    off = (size_t)value;
    avail = slen - off;
    win = avail > 64u ? 64u : avail;

    (void)distorm_decode(0, base + off, (int)win, Decode64Bits, ti, 4, &used);
    if (used < 1)
        return -1;
    strncpy(out, (const char *)ti[0].mnemonic.p, out_len - 1u);
    out[out_len - 1u] = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Manifest-driven audit                                                */
/* ------------------------------------------------------------------ */

struct ibt_object_ref {
    uint32_t id;
    const char *path;
};

struct ibt_manifest_entry {
    uint32_t id;          /* manifest number (business identity) */
    uint32_t object_id;   /* object number into ibt_object_ref table */
    uint32_t section;     /* section number */
    const char *symbol;   /* symbol name */
};

struct ibt_verdict {
    uint32_t id;
    uint32_t object_id;
    uint32_t section;
    const char *symbol;
    int source_ok;
    int section_exec;
    int property_ibt;
    int entry_endbr64;
    int evidence_hit;     /* first-instruction evidence reused from an alias */
    uint16_t first_opcode;
    enum ibt_class cls;
};

struct ibt_summary {
    unsigned checked;
    unsigned ok;
    unsigned decl_missing;
    unsigned entry_missing;
    unsigned section_not_exec;
    unsigned unresolved;
    unsigned distinct_evidence; /* distinct (object,section,address) decodes */
};

struct ibt_loaded_object {
    uint32_t id;
    struct ibt_elf elf;
    int readable;
};

struct ibt_evidence {
    uint32_t object_id;
    uint32_t section;
    uint64_t offset;
    int endbr;
    uint16_t opcode;
};

/*
 * Runs the read-only audit over a manifest. Every manifest entry gets one
 * verdict (aliases keep separate ids). First-instruction evidence is cached
 * per (object, section, section-relative offset), so aliases at one address
 * share the diStorm result while retaining two business identities.
 */
static int ibt_audit_run(const struct ibt_object_ref *objs, unsigned nobj,
                         const struct ibt_manifest_entry *ents, unsigned nent,
                         struct ibt_verdict *vs, unsigned vcap,
                         struct ibt_summary *sum)
{
    struct ibt_loaded_object *los;
    struct ibt_evidence *evs;
    unsigned i, j, nev = 0;

    if (sum == NULL || vs == NULL || nent > vcap)
        return -1;
    memset(sum, 0, sizeof(*sum));

    los = (struct ibt_loaded_object *)calloc(nobj ? nobj : 1, sizeof(*los));
    evs = (struct ibt_evidence *)calloc(nent ? nent : 1, sizeof(*evs));
    if (los == NULL || evs == NULL) {
        free(los);
        free(evs);
        return -1;
    }

    for (i = 0; i < nobj; ++i) {
        los[i].id = objs[i].id;
        if (ibt_elf_load(objs[i].path, &los[i].elf) == 0)
            los[i].readable = 1;
    }

    for (i = 0; i < nent; ++i) {
        const struct ibt_manifest_entry *e = &ents[i];
        struct ibt_verdict *v = &vs[i];
        struct ibt_loaded_object *lo = NULL;
        struct ibt_evidence *hit = NULL;
        uint64_t value = 0;
        int r;

        memset(v, 0, sizeof(*v));
        v->id = e->id;
        v->object_id = e->object_id;
        v->section = e->section;
        v->symbol = e->symbol;
        v->first_opcode = 0xffffu;
        sum->checked++;

        for (j = 0; j < nobj; ++j) {
            if (los[j].id == e->object_id) {
                lo = &los[j];
                break;
            }
        }

        if (lo == NULL || !lo->readable || !lo->elf.supported) {
            v->cls = IBT_C_UNRESOLVED;
            sum->unresolved++;
            continue;
        }

        v->property_ibt = lo->elf.property_ibt;

        if (e->section >= lo->elf.nsec || !lo->elf.headers_ok) {
            v->cls = IBT_C_UNRESOLVED;
            sum->unresolved++;
            continue;
        }

        v->section_exec = (lo->elf.sec[e->section].flags & IBT_SHF_EXECINSTR) != 0;
        if (!v->section_exec) {
            v->source_ok = 1;
            v->cls = IBT_C_SECTION_NOT_EXEC;
            sum->section_not_exec++;
            continue;
        }

        if (ibt_resolve_symbol(&lo->elf, e->section, e->symbol, &value) != 0) {
            v->cls = IBT_C_UNRESOLVED;
            sum->unresolved++;
            continue;
        }
        v->source_ok = 1;

        for (j = 0; j < nev; ++j) {
            if (evs[j].object_id == e->object_id &&
                evs[j].section == e->section &&
                evs[j].offset == value) {
                hit = &evs[j];
                break;
            }
        }

        if (hit != NULL) {
            v->evidence_hit = 1;
            v->entry_endbr64 = hit->endbr;
            v->first_opcode = hit->opcode;
        } else {
            uint16_t op = 0xffffu;
            r = ibt_entry_is_endbr64(&lo->elf, e->section, value, &op);
            v->first_opcode = op;
            if (nev < nent) {
                evs[nev].object_id = e->object_id;
                evs[nev].section = e->section;
                evs[nev].offset = value;
                evs[nev].opcode = op;
                evs[nev].endbr = (r == 1);
                nev++;
                sum->distinct_evidence = nev;
            }
            if (r < 0) {
                v->cls = IBT_C_UNRESOLVED;
                sum->unresolved++;
                continue;
            }
            v->entry_endbr64 = (r == 1);
        }

        if (v->property_ibt && v->entry_endbr64) {
            v->cls = IBT_C_OK;
            sum->ok++;
        } else if (!v->property_ibt) {
            /* Declaration half is absent (whether or not the entry is right). */
            v->cls = IBT_C_DECL_MISSING;
            sum->decl_missing++;
        } else {
            /* Declaration present and confirmed, but the entry lacks ENDBR64. */
            v->cls = IBT_C_ENTRY_MISSING;
            sum->entry_missing++;
        }
    }

    for (i = 0; i < nobj; ++i)
        ibt_elf_free(&los[i].elf);
    free(los);
    free(evs);
    return 0;
}

/*
 * Audit report: only the manifest name, checked counts and per-entry
 * manifest id + classification. No bytes, mnemonics or code fragments.
 */
static void ibt_report_print(const char *manifest, const struct ibt_summary *s,
                            const struct ibt_verdict *vs, unsigned n)
{
    unsigned i;
    printf("IBT_AUDIT manifest=%s checked=%u ok=%u decl_missing=%u "
           "entry_missing=%u section_not_exec=%u unresolved=%u distinct_evidence=%u\n",
           manifest, s->checked, s->ok, s->decl_missing, s->entry_missing,
           s->section_not_exec, s->unresolved, s->distinct_evidence);
    for (i = 0; i < n; ++i)
        printf("IBT_RESULT id=%u class=%s\n", vs[i].id, ibt_class_name(vs[i].cls));
}

/* ------------------------------------------------------------------ */
/* Small dependency-free ELF64 ET_REL builder (the "builder" sample)    */
/* ------------------------------------------------------------------ */

struct ibt_wbuf {
    uint8_t *p;
    size_t len;
    size_t cap;
};

static void wb_init(struct ibt_wbuf *b)
{
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

static void wb_free(struct ibt_wbuf *b)
{
    free(b->p);
    wb_init(b);
}

static int wb_reserve(struct ibt_wbuf *b, size_t extra)
{
    if (b->len + extra <= b->cap)
        return 0;
    {
        size_t cap = b->cap ? b->cap : 256;
        uint8_t *np;
        while (cap < b->len + extra)
            cap *= 2;
        np = (uint8_t *)realloc(b->p, cap);
        if (np == NULL)
            return -1;
        b->p = np;
        b->cap = cap;
    }
    return 0;
}

static void wb_put(struct ibt_wbuf *b, const void *data, size_t n)
{
    if (n == 0)
        return;
    if (wb_reserve(b, n) != 0)
        return;
    memcpy(b->p + b->len, data, n);
    b->len += n;
}

static void wb_u8(struct ibt_wbuf *b, uint8_t v) { wb_put(b, &v, 1); }

static void wb_u16(struct ibt_wbuf *b, uint16_t v)
{
    uint8_t t[2] = { (uint8_t)(v & 0xff), (uint8_t)((v >> 8) & 0xff) };
    wb_put(b, t, 2);
}

static void wb_u32(struct ibt_wbuf *b, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)(v & 0xff), (uint8_t)((v >> 8) & 0xff),
                     (uint8_t)((v >> 16) & 0xff), (uint8_t)((v >> 24) & 0xff) };
    wb_put(b, t, 4);
}

static void wb_u64(struct ibt_wbuf *b, uint64_t v)
{
    uint8_t t[8];
    unsigned i;
    for (i = 0; i < 8; ++i)
        t[i] = (uint8_t)((v >> (8 * i)) & 0xff);
    wb_put(b, t, 8);
}

static void wb_zeros(struct ibt_wbuf *b, size_t n)
{
    static const uint8_t zero[64] = {0};
    while (n > 0) {
        size_t k = n > sizeof(zero) ? sizeof(zero) : n;
        wb_put(b, zero, k);
        n -= k;
    }
}

static void wb_align(struct ibt_wbuf *b, size_t a)
{
    while (b->len % a != 0)
        wb_u8(b, 0);
}

enum ibt_builder_mode {
    IBT_BLD_FULL = 0,       /* property(IBT+alignment item), ENDBR entries, all sections/aliases */
    IBT_BLD_NO_PROP,        /* ENDBR entries but no GNU property section at all */
    IBT_BLD_PROP_NO_IBT,    /* property present but only SHSTK bit (no IBT) */
    IBT_BLD_NO_ENTRY,       /* IBT property present but entries are plain arithmetic */
    IBT_BLD_BAD_MACHINE     /* FULL layout but e_machine = EM_AARCH64 */
};

struct bsec {
    const char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t align;
    uint32_t name_off;
    uint32_t link;
    uint32_t info;
    uint64_t off;
    uint64_t entsize;
    struct ibt_wbuf data;
};

static int bsec_add(struct bsec *secs, unsigned *nsec, const char *name,
                     uint32_t type, uint64_t flags, uint64_t align)
{
    struct bsec *s = &secs[*nsec];
    memset(s, 0, sizeof(*s));
    s->name = name;
    s->type = type;
    s->flags = flags;
    s->align = align ? align : 1;
    wb_init(&s->data);
    (*nsec)++;
    return (int)(*nsec - 1);
}

static void wb_elf_sym(struct ibt_wbuf *b, uint32_t name_off, uint8_t info,
                       uint16_t shndx, uint64_t value, uint64_t size)
{
    wb_u32(b, name_off);          /* st_name */
    wb_u8(b, info);               /* st_info: STB_GLOBAL << 4 | STT_FUNC/OBJECT */
    wb_u8(b, 0);                  /* st_other */
    wb_u16(b, shndx);             /* st_shndx */
    wb_u64(b, value);             /* st_value (section-relative) */
    wb_u64(b, size);              /* st_size */
}

/* Explicit little-endian writers for the assembled ELF image. */
static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    unsigned i;
    for (i = 0; i < 8; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Builds the hand-made builder sample. Returns 0 on success. */
static int ibt_builder_write(const char *path, enum ibt_builder_mode mode)
{
    struct bsec secs[10];
    unsigned nsec = 0;
    int alpha_idx, beta_idx, data_idx, prop_idx = -1, shstr_idx, strtab_idx, symtab_idx;
    struct ibt_wbuf shstr;
    struct ibt_wbuf strtab;
    struct ibt_wbuf note;
    struct ibt_wbuf file;
    uint64_t cursor, shoff, total;
    unsigned i;
    FILE *f;
    int have_prop = (mode != IBT_BLD_NO_PROP);
    int have_endbr = (mode != IBT_BLD_NO_ENTRY);
    uint16_t machine = (mode == IBT_BLD_BAD_MACHINE) ? IBT_EM_AARCH64 : IBT_EM_X86_64;

    static const uint8_t code_a_endbr[] = {
        0xf3, 0x0f, 0x1e, 0xfa,             /* ENDBR64 */
        0x8d, 0x04, 0x37,                   /* LEA EAX, [RDI+RSI] */
        0xc3                                /* RET */
    };
    static const uint8_t code_a_plain[] = {
        0x8d, 0x04, 0x37, 0xc3              /* LEA EAX, [RDI+RSI]; RET */
    };
    static const uint8_t code_b_endbr[] = {
        0xf3, 0x0f, 0x1e, 0xfa,             /* ENDBR64 */
        0x89, 0xf8,                         /* MOV EAX, EDI */
        0x03, 0xc6,                         /* ADD EAX, ESI */
        0xc3                                /* RET */
    };
    static const uint8_t code_b_plain[] = {
        0x89, 0xf8, 0x03, 0xc6, 0xc3        /* MOV EAX, EDI; ADD EAX, ESI; RET */
    };
    static const uint8_t rodata[] = { 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00 };

    wb_init(&shstr);
    wb_init(&strtab);
    wb_init(&note);
    wb_init(&file);

    /* [0] null section. */
    bsec_add(secs, &nsec, "", 0, 0, 1);

    alpha_idx = bsec_add(secs, &nsec, ".text.alpha", IBT_SHT_PROGBITS,
                         IBT_SHF_ALLOC | IBT_SHF_EXECINSTR, 16);
    wb_put(&secs[alpha_idx].data,
           have_endbr ? code_a_endbr : code_a_plain,
           have_endbr ? sizeof(code_a_endbr) : sizeof(code_a_plain));

    beta_idx = bsec_add(secs, &nsec, ".text.beta", IBT_SHT_PROGBITS,
                        IBT_SHF_ALLOC | IBT_SHF_EXECINSTR, 16);
    wb_put(&secs[beta_idx].data,
           have_endbr ? code_b_endbr : code_b_plain,
           have_endbr ? sizeof(code_b_endbr) : sizeof(code_b_plain));

    data_idx = bsec_add(secs, &nsec, ".rodata.const", IBT_SHT_PROGBITS,
                        IBT_SHF_ALLOC, 8);
    wb_put(&secs[data_idx].data, rodata, sizeof(rodata));

    if (have_prop) {
        /* Descriptor: optionally a 1-byte property item followed by padding
         * to prove item alignment/length handling, then the X86 feature AND
         * item carrying either IBT (0x1) or SHSTK-only (0x2). */
        if (mode == IBT_BLD_FULL || mode == IBT_BLD_BAD_MACHINE) {
            wb_u32(&note, 0xdead0001u);      /* unknown dummy property type */
            wb_u32(&note, 1);                /* pr_datasz */
            wb_u8(&note, 0xab);             /* one data byte */
            wb_align(&note, 4);             /* pad next item to 4 */
        }
        wb_u32(&note, IBT_GNU_PROPERTY_X86_FEATURE_1_AND);
        wb_u32(&note, 4);
        wb_u32(&note, (mode == IBT_BLD_PROP_NO_IBT)
                          ? IBT_GNU_PROPERTY_X86_FEATURE_1_SHSTK
                          : IBT_GNU_PROPERTY_X86_FEATURE_1_IBT);

        prop_idx = bsec_add(secs, &nsec, ".note.gnu.property", IBT_SHT_NOTE,
                            IBT_SHF_ALLOC, 8);
        /* Note header: namesz=4 ("GNU\0"), descsz=note length, type=5. */
        {
            struct ibt_wbuf nh;
            wb_init(&nh);
            wb_u32(&nh, 4);
            wb_u32(&nh, (uint32_t)note.len);
            wb_u32(&nh, IBT_NT_GNU_PROPERTY_TYPE_0);
            wb_put(&nh, "GNU\0", 4);
            wb_put(&nh, note.p, note.len);
            wb_free(&secs[prop_idx].data);
            secs[prop_idx].data = nh; /* transfer */
        }
    }

    shstr_idx = bsec_add(secs, &nsec, ".shstrtab", IBT_SHT_STRTAB, 0, 1);
    strtab_idx = bsec_add(secs, &nsec, ".strtab", IBT_SHT_STRTAB, 0, 1);
    symtab_idx = bsec_add(secs, &nsec, ".symtab", IBT_SHT_SYMTAB, 0, 8);
    secs[symtab_idx].link = (uint32_t)strtab_idx;
    secs[symtab_idx].info = 1; /* one local symbol (the null entry) */
    secs[symtab_idx].entsize = 24;

    /* Build the section-name string table and record sh_name offsets. */
    for (i = 0; i < nsec; ++i) {
        secs[i].name_off = (uint32_t)shstr.len;
        wb_put(&shstr, secs[i].name ? secs[i].name : "",
               strlen(secs[i].name ? secs[i].name : ""));
        wb_u8(&shstr, 0);
    }
    secs[shstr_idx].data = shstr; /* transfer */

    /* Build the symbol string table (names reused for duplicate/alias syms). */
    wb_u8(&strtab, 0);
    {
        uint32_t off_alpha = (uint32_t)strtab.len;
        wb_put(&strtab, "builder_alpha\0", 14);
        uint32_t off_alias1 = (uint32_t)strtab.len;
        wb_put(&strtab, "builder_alias_one\0", 19);
        uint32_t off_alias2 = (uint32_t)strtab.len;
        wb_put(&strtab, "builder_alias_two\0", 19);
        uint32_t off_dup = (uint32_t)strtab.len;
        wb_put(&strtab, "builder_dup\0", 12);
        uint32_t off_data = (uint32_t)strtab.len;
        wb_put(&strtab, "builder_data_val\0", 17);

        /* Null symbol first (24 zero bytes). */
        wb_zeros(&secs[symtab_idx].data, 24);
        /* Global FUNC symbols (st_info 0x12), all at section offset 0. */
        wb_elf_sym(&secs[symtab_idx].data, off_alpha, 0x12, (uint16_t)alpha_idx,
                   0, (uint64_t)(have_endbr ? sizeof(code_a_endbr) : sizeof(code_a_plain)));
        wb_elf_sym(&secs[symtab_idx].data, off_alias1, 0x12, (uint16_t)alpha_idx,
                   0, (uint64_t)(have_endbr ? sizeof(code_a_endbr) : sizeof(code_a_plain)));
        wb_elf_sym(&secs[symtab_idx].data, off_alias2, 0x12, (uint16_t)alpha_idx,
                   0, (uint64_t)(have_endbr ? sizeof(code_a_endbr) : sizeof(code_a_plain)));
        /* Same name "builder_dup" in two different sections. */
        wb_elf_sym(&secs[symtab_idx].data, off_dup, 0x12, (uint16_t)alpha_idx,
                   0, (uint64_t)(have_endbr ? sizeof(code_a_endbr) : sizeof(code_a_plain)));
        wb_elf_sym(&secs[symtab_idx].data, off_dup, 0x12, (uint16_t)beta_idx,
                   0, (uint64_t)(have_endbr ? sizeof(code_b_endbr) : sizeof(code_b_plain)));
        /* Global OBJECT symbol in the non-executable section. */
        wb_elf_sym(&secs[symtab_idx].data, off_data, 0x11, (uint16_t)data_idx,
                   0, sizeof(rodata));
    }
    secs[strtab_idx].data = strtab; /* transfer */

    /* Assign file offsets, respecting each section's alignment. */
    cursor = 64;
    for (i = 0; i < nsec; ++i) {
        if (secs[i].data.len == 0) {
            secs[i].off = 0;
            continue;
        }
        cursor = (cursor + secs[i].align - 1) & ~(secs[i].align - 1);
        secs[i].off = cursor;
        cursor += secs[i].data.len;
    }
    shoff = (cursor + 7) & ~(uint64_t)7u;
    total = shoff + (uint64_t)nsec * 64u;

    if (wb_reserve(&file, (size_t)total) != 0)
        return -1;
    file.len = (size_t)total;
    memset(file.p, 0, total);

    /* ELF64 header (all fields written little-endian). */
    {
        uint8_t *h = file.p;
        memcpy(h, "\x7f""ELF", 4);
        h[4] = IBT_ELFCLASS64;
        h[5] = IBT_ELFDATA2LSB;
        h[6] = 1; /* EV_CURRENT */
        h[7] = 0; /* ELFOSABI_NONE */
        /* e_ident[8..15] stay zero from calloc. */
        put_le16(h + 16, IBT_ET_REL);                 /* e_type */
        put_le16(h + 18, machine);                    /* e_machine */
        put_le32(h + 20, 1);                         /* e_version */
        /* e_entry @24 = 0, e_phoff @32 = 0. */
        put_le64(h + 40, shoff);                     /* e_shoff */
        /* e_flags @48 = 0. */
        put_le16(h + 52, 64);                        /* e_ehsize */
        /* e_phentsize @54 = 0, e_phnum @56 = 0. */
        put_le16(h + 58, 64);                        /* e_shentsize */
        put_le16(h + 60, (uint16_t)nsec);            /* e_shnum */
        put_le16(h + 62, (uint16_t)shstr_idx);       /* e_shstrndx */
    }

    /* Section data. */
    for (i = 0; i < nsec; ++i) {
        if (secs[i].data.len != 0)
            memcpy(file.p + (size_t)secs[i].off, secs[i].data.p, secs[i].data.len);
    }

    /* Section header table. */
    for (i = 0; i < nsec; ++i) {
        uint8_t *sh = file.p + (size_t)shoff + i * 64u;
        put_le32(sh + 0, secs[i].name_off);   /* sh_name */
        put_le32(sh + 4, secs[i].type);       /* sh_type */
        put_le64(sh + 8, secs[i].flags);     /* sh_flags */
        put_le64(sh + 16, 0);                /* sh_addr */
        put_le64(sh + 24, secs[i].off);       /* sh_offset */
        put_le64(sh + 32, secs[i].data.len);  /* sh_size */
        put_le32(sh + 40, secs[i].link);       /* sh_link */
        put_le32(sh + 44, secs[i].info);       /* sh_info */
        put_le64(sh + 48, secs[i].align);      /* sh_addralign */
        put_le64(sh + 56, secs[i].entsize);   /* sh_entsize */
    }

    f = fopen(path, "wb");
    if (f == NULL) {
        wb_free(&file);
        return -1;
    }
    if (fwrite(file.p, 1, file.len, f) != file.len) {
        fclose(f);
        wb_free(&file);
        return -1;
    }
    fclose(f);

    for (i = 0; i < nsec; ++i)
        wb_free(&secs[i].data);
    wb_free(&note);
    wb_free(&file);
    /* shstr/strtab buffers were transferred into secs[] and freed there. */
    return 0;
}

static int ibt_copy_prefix(const char *src, const char *dst, size_t limit)
{
    uint8_t *buf;
    size_t n;
    FILE *out;

    if (ibt_read_all(src, &buf, &n) != 0)
        return -1;
    if (n > limit)
        n = limit;
    out = fopen(dst, "wb");
    if (out == NULL) {
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, n, out) != n) {
        fclose(out);
        free(buf);
        return -1;
    }
    fclose(out);
    free(buf);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Temporary fixture directory and compiler-generated arithmetic objs  */
/* ------------------------------------------------------------------ */

struct ibt_fixtures {
    char dir[512];
    int ready;
    int cc_on_built;
    int cc_off_built;
    char arith_src[600];
    char cc_on[600];
    char cc_off[600];
    char full[600];
    char no_prop[600];
    char prop_no_ibt[600];
    char no_entry[600];
    char bad_machine[600];
    char garbage[600];
    char trunc[600];
    char missing[600];
};

static struct ibt_fixtures g_fx;

static int ibt_remove_tree(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *de;

    if (d == NULL)
        return -1;
    while ((de = readdir(d)) != NULL) {
        char child[1024];
        struct stat st;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
        if (stat(child, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            (void)ibt_remove_tree(child);
        else
            (void)unlink(child);
    }
    closedir(d);
    return rmdir(path);
}

static void ibt_fixtures_cleanup(void)
{
    if (g_fx.dir[0] != 0) {
        (void)ibt_remove_tree(g_fx.dir);
        g_fx.dir[0] = 0;
    }
    g_fx.ready = 0;
}

static void ibt_fixtures_atexit(void)
{
    ibt_fixtures_cleanup();
}

/*
 * Compiles the plain arithmetic source into a little-endian x86-64 ET_REL
 * using whichever local gcc/clang invocation can produce one. The first
 * candidates cross-target from a non-x86-64 host (e.g. Apple clang on
 * arm64 macOS); later candidates cover a native x86-64 Linux toolchain.
 * The output is validated as the exact supported ELF shape.
 */
static int ibt_compile_arith(const char *src, const char *out, int want_ibt)
{
    static const char *ccs[] = { "cc", "clang", "gcc" };
    static const char *targets[] = {
        "-target x86_64-linux-gnu",
        "-target x86_64-pc-linux-gnu",
        "-target x86_64-elf",
        ""
    };
    static const char *prots_on[] = { "-fcf-protection=branch", "-fcf-protection=full", NULL };
    static const char *prots_off[] = { "-fcf-protection=none", "", NULL };
    const char **prots = want_ibt ? prots_on : prots_off;
    char cmd[2048];
    unsigned c, t, p;

    for (c = 0; c < sizeof(ccs) / sizeof(ccs[0]); ++c) {
        for (t = 0; t < sizeof(targets) / sizeof(targets[0]); ++t) {
            for (p = 0; prots[p] != NULL; ++p) {
                snprintf(cmd, sizeof(cmd),
                         "%s -std=c99 -O2 %s %s -c \"%s\" -o \"%s\" >/dev/null 2>&1",
                         ccs[c], prots[p], targets[t], src, out);
                (void)system(cmd);
                if (ibt_peek_x86_64_rel(out) == 0)
                    return 0;
            }
        }
    }
    return -1;
}

static int ibt_fixtures_init(void)
{
    char tmpl[700];
    const char *tmpbase;
    FILE *f;
    static const char arith[] =
        "int ibt_fixture_add(int a, int b) { return a + b; }\n"
        "int ibt_fixture_mul(int a, int b) { return a * b; }\n"
        "int ibt_fixture_mix(int a, int b) { int s = a + b; int p = a * b; return s + p; }\n";
    static const char garbage[] =
        "IBT-AUDIT-GARBAGE-NOT-ELF64-X86-64-REL-FIXTURE\n"
        "IBT-AUDIT-GARBAGE-NOT-ELF64-X86-64-REL-FIXTURE\n";

    if (g_fx.ready)
        return 0;

    tmpbase = getenv("TMPDIR");
    if (tmpbase == NULL || tmpbase[0] == 0)
        tmpbase = "/tmp";
    snprintf(tmpl, sizeof(tmpl), "%s/%s", tmpbase, IBT_TMPL_PREFIX);
    if (mkdtemp(tmpl) == NULL)
        return -1;
    snprintf(g_fx.dir, sizeof(g_fx.dir), "%s", tmpl);
    atexit(ibt_fixtures_atexit);

    snprintf(g_fx.arith_src, sizeof(g_fx.arith_src), "%s/arith.c", g_fx.dir);
    f = fopen(g_fx.arith_src, "wb");
    if (f == NULL)
        return -1;
    if (fwrite(arith, 1, strlen(arith), f) != strlen(arith)) {
        fclose(f);
        return -1;
    }
    fclose(f);

    snprintf(g_fx.cc_on, sizeof(g_fx.cc_on), "%s/arith-on.o", g_fx.dir);
    snprintf(g_fx.cc_off, sizeof(g_fx.cc_off), "%s/arith-off.o", g_fx.dir);
    g_fx.cc_on_built = (ibt_compile_arith(g_fx.arith_src, g_fx.cc_on, 1) == 0);
    g_fx.cc_off_built = (ibt_compile_arith(g_fx.arith_src, g_fx.cc_off, 0) == 0);

    snprintf(g_fx.full, sizeof(g_fx.full), "%s/sample-full.o", g_fx.dir);
    snprintf(g_fx.no_prop, sizeof(g_fx.no_prop), "%s/sample-no-prop.o", g_fx.dir);
    snprintf(g_fx.prop_no_ibt, sizeof(g_fx.prop_no_ibt), "%s/sample-prop-no-ibt.o", g_fx.dir);
    snprintf(g_fx.no_entry, sizeof(g_fx.no_entry), "%s/sample-no-entry.o", g_fx.dir);
    snprintf(g_fx.bad_machine, sizeof(g_fx.bad_machine), "%s/sample-bad-machine.o", g_fx.dir);
    snprintf(g_fx.garbage, sizeof(g_fx.garbage), "%s/garbage.o", g_fx.dir);
    snprintf(g_fx.trunc, sizeof(g_fx.trunc), "%s/truncated.o", g_fx.dir);
    snprintf(g_fx.missing, sizeof(g_fx.missing), "%s/does-not-exist.o", g_fx.dir);

    if (ibt_builder_write(g_fx.full, IBT_BLD_FULL) != 0 ||
        ibt_builder_write(g_fx.no_prop, IBT_BLD_NO_PROP) != 0 ||
        ibt_builder_write(g_fx.prop_no_ibt, IBT_BLD_PROP_NO_IBT) != 0 ||
        ibt_builder_write(g_fx.no_entry, IBT_BLD_NO_ENTRY) != 0 ||
        ibt_builder_write(g_fx.bad_machine, IBT_BLD_BAD_MACHINE) != 0)
        return -1;

    f = fopen(g_fx.garbage, "wb");
    if (f == NULL)
        return -1;
    (void)fwrite(garbage, 1, strlen(garbage), f);
    fclose(f);

    if (ibt_copy_prefix(g_fx.full, g_fx.trunc, 96) != 0)
        return -1;

    g_fx.ready = 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Test cases                                                          */
/* ------------------------------------------------------------------ */

/* ---- group: declarations ------------------------------------------ */

static int case_decl_compiler_on(void)
{
    struct ibt_elf e;
    int text_sec;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[2];
    struct ibt_verdict vs[2];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }
    TASK_CHECK(g_fx.cc_on_built);

    /* Direct parser observation of the real compiler output. */
    TASK_CHECK(ibt_elf_load(g_fx.cc_on, &e) == 0);
    text_sec = ibt_sec_index_by_name(&e, ".text");
    TASK_CHECK(text_sec >= 0);
    TASK_CHECK(e.supported);
    TASK_CHECK(e.property_ibt);
    ibt_elf_free(&e);

    objs[0].id = 1;
    objs[0].path = g_fx.cc_on;
    ents[0].id = 101; ents[0].object_id = 1; ents[0].section = (uint32_t)text_sec;
    ents[0].symbol = "ibt_fixture_add";
    ents[1].id = 102; ents[1].object_id = 1; ents[1].section = (uint32_t)text_sec;
    ents[1].symbol = "ibt_fixture_mul";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 2, vs, 2, &sum) == 0);
    ibt_report_print("compiler-on-branch-protection", &sum, vs, 2);

    TASK_CHECK(sum.checked == 2);
    TASK_CHECK(vs[0].property_ibt && vs[1].property_ibt);
    TASK_CHECK(vs[0].cls == IBT_C_OK && vs[1].cls == IBT_C_OK);
    TASK_CHECK(sum.ok == 2 && sum.decl_missing == 0 && sum.entry_missing == 0);
    return 0;
}

static int case_decl_compiler_off(void)
{
    struct ibt_elf e;
    int text_sec;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[2];
    struct ibt_verdict vs[2];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }
    TASK_CHECK(g_fx.cc_off_built);

    TASK_CHECK(ibt_elf_load(g_fx.cc_off, &e) == 0);
    text_sec = ibt_sec_index_by_name(&e, ".text");
    TASK_CHECK(text_sec >= 0);
    TASK_CHECK(e.supported);
    TASK_CHECK(!e.property_ibt); /* protection disabled: no IBT declaration */
    ibt_elf_free(&e);

    objs[0].id = 1;
    objs[0].path = g_fx.cc_off;
    ents[0].id = 111; ents[0].object_id = 1; ents[0].section = (uint32_t)text_sec;
    ents[0].symbol = "ibt_fixture_add";
    ents[1].id = 112; ents[1].object_id = 1; ents[1].section = (uint32_t)text_sec;
    ents[1].symbol = "ibt_fixture_mul";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 2, vs, 2, &sum) == 0);
    ibt_report_print("compiler-off-branch-protection", &sum, vs, 2);

    TASK_CHECK(sum.checked == 2);
    TASK_CHECK(!vs[0].property_ibt && !vs[1].property_ibt);
    /* Independent entry-side observation of the negative build option. */
    TASK_CHECK(!vs[0].entry_endbr64 && !vs[1].entry_endbr64);
    TASK_CHECK(vs[0].cls == IBT_C_DECL_MISSING && vs[1].cls == IBT_C_DECL_MISSING);
    TASK_CHECK(sum.decl_missing == 2 && sum.ok == 0);
    return 0;
}

static int case_decl_builder_alignment(void)
{
    struct ibt_elf e;
    int alpha;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[1];
    struct ibt_verdict vs[1];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.full, &e) == 0);
    alpha = ibt_sec_index_by_name(&e, ".text.alpha");
    TASK_CHECK(alpha >= 0);
    /* The note contains a 1-byte item plus 3 padding bytes before the IBT
     * item; the aligned/length-aware walk must still find the IBT bit. */
    TASK_CHECK(e.property_ibt);
    ibt_elf_free(&e);

    objs[0].id = 2;
    objs[0].path = g_fx.full;
    ents[0].id = 301; ents[0].object_id = 2; ents[0].section = (uint32_t)alpha;
    ents[0].symbol = "builder_alias_one";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 1, vs, 1, &sum) == 0);
    ibt_report_print("builder-property-alignment", &sum, vs, 1);

    TASK_CHECK(vs[0].source_ok && vs[0].section_exec);
    TASK_CHECK(vs[0].property_ibt);
    TASK_CHECK(vs[0].entry_endbr64);
    TASK_CHECK(vs[0].cls == IBT_C_OK);
    TASK_CHECK(sum.ok == 1);
    return 0;
}

static int case_decl_builder_without_ibt_bit(void)
{
    struct ibt_elf e;
    int alpha;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[1];
    struct ibt_verdict vs[1];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.prop_no_ibt, &e) == 0);
    alpha = ibt_sec_index_by_name(&e, ".text.alpha");
    TASK_CHECK(alpha >= 0);
    TASK_CHECK(!e.property_ibt); /* note + AND item exist, but only SHSTK bit */
    ibt_elf_free(&e);

    objs[0].id = 3;
    objs[0].path = g_fx.prop_no_ibt;
    ents[0].id = 302; ents[0].object_id = 3; ents[0].section = (uint32_t)alpha;
    ents[0].symbol = "builder_alias_one";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 1, vs, 1, &sum) == 0);
    ibt_report_print("builder-property-without-ibt-bit", &sum, vs, 1);

    /* Cross condition: the entry DOES carry ENDBR64, the declaration does
     * not carry the IBT bit -> declaration failure wins the reason. */
    TASK_CHECK(vs[0].entry_endbr64 == 1);
    TASK_CHECK(vs[0].property_ibt == 0);
    TASK_CHECK(vs[0].cls == IBT_C_DECL_MISSING);
    TASK_CHECK(sum.decl_missing == 1);
    return 0;
}

/* ---- group: entries ------------------------------------------------ */

/* Directly exercises diStorm's production decomposition and text paths on
 * the ENDBR encodings and on an ordinary arithmetic control. This pins the
 * structured opcode identity added to the library. */
static int case_entry_distorm_identity(void)
{
    static const uint8_t endbr64_bytes[] = { 0xf3, 0x0f, 0x1e, 0xfa, 0xc3 };
    static const uint8_t endbr32_bytes[] = { 0xf3, 0x0f, 0x1e, 0xfb, 0xc3 };
    static const uint8_t arith_bytes[]   = { 0x8d, 0x04, 0x37, 0xc3 };

    _CodeInfo ci;
    _DInst di[4];
    _DecodedInst ti[4];
    unsigned used = 0, tused = 0;

    TASK_CHECK(I_ENDBR64 != I_UNDEFINED);
    TASK_CHECK(I_ENDBR32 != I_UNDEFINED);
    TASK_CHECK(strcmp((const char *)GET_MNEMONIC_NAME(I_ENDBR64), "ENDBR64") == 0);
    TASK_CHECK(strcmp((const char *)GET_MNEMONIC_NAME(I_ENDBR32), "ENDBR32") == 0);

    /* ENDBR64 through the production decompose path in 64-bit mode. */
    memset(&ci, 0, sizeof(ci));
    ci.code = endbr64_bytes;
    ci.codeLen = (int)sizeof(endbr64_bytes);
    ci.dt = Decode64Bits;
    TASK_CHECK(distorm_decompose(&ci, di, 4, &used) == DECRES_SUCCESS);
    TASK_CHECK(used >= 1);
    TASK_CHECK(di[0].flags != FLAG_NOT_DECODABLE);
    TASK_CHECK(di[0].opcode == I_ENDBR64);
    TASK_CHECK(di[0].size == 4);

    /* Same identity flows through the legacy text entry. */
    TASK_CHECK(distorm_decode(0, endbr64_bytes, (int)sizeof(endbr64_bytes),
                              Decode64Bits, ti, 4, &tused) == DECRES_SUCCESS);
    TASK_CHECK(tused >= 1);
    TASK_CHECK(strcmp((const char *)ti[0].mnemonic.p, "ENDBR64") == 0);
    TASK_CHECK(ti[0].size == 4);

    /* ENDBR32 in 32-bit mode gets its own structured identity. */
    used = 0;
    memset(&ci, 0, sizeof(ci));
    ci.code = endbr32_bytes;
    ci.codeLen = (int)sizeof(endbr32_bytes);
    ci.dt = Decode32Bits;
    TASK_CHECK(distorm_decompose(&ci, di, 4, &used) == DECRES_SUCCESS);
    TASK_CHECK(used >= 1);
    TASK_CHECK(di[0].opcode == I_ENDBR32);
    TASK_CHECK(di[0].size == 4);
    tused = 0;
    TASK_CHECK(distorm_decode(0, endbr32_bytes, (int)sizeof(endbr32_bytes),
                              Decode32Bits, ti, 4, &tused) == DECRES_SUCCESS);
    TASK_CHECK(tused >= 1);
    TASK_CHECK(strcmp((const char *)ti[0].mnemonic.p, "ENDBR32") == 0);

    /* Ordinary arithmetic still decomposes/formats as before (control). */
    used = 0;
    memset(&ci, 0, sizeof(ci));
    ci.code = arith_bytes;
    ci.codeLen = (int)sizeof(arith_bytes);
    ci.dt = Decode64Bits;
    TASK_CHECK(distorm_decompose(&ci, di, 4, &used) == DECRES_SUCCESS);
    TASK_CHECK(used >= 1);
    TASK_CHECK(di[0].opcode == I_LEA);
    TASK_CHECK(di[0].opcode != I_ENDBR64);
    tused = 0;
    TASK_CHECK(distorm_decode(0, arith_bytes, (int)sizeof(arith_bytes),
                              Decode64Bits, ti, 4, &tused) == DECRES_SUCCESS);
    TASK_CHECK(tused >= 1);
    TASK_CHECK(strncmp((const char *)ti[0].mnemonic.p, "LEA", 3) == 0);
    return 0;
}

static int case_entry_compiler_on(void)
{
    struct ibt_elf e;
    int text_sec;
    char mn[64];
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[2];
    struct ibt_verdict vs[2];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }
    TASK_CHECK(g_fx.cc_on_built);

    TASK_CHECK(ibt_elf_load(g_fx.cc_on, &e) == 0);
    text_sec = ibt_sec_index_by_name(&e, ".text");
    TASK_CHECK(text_sec >= 0);

    /* Text path on the real compiler-generated entry bytes. */
    TASK_CHECK(ibt_entry_text_mnemonic(&e, (uint32_t)text_sec, 0, mn, sizeof(mn)) == 0);
    TASK_CHECK(strcmp(mn, "ENDBR64") == 0);
    ibt_elf_free(&e);

    objs[0].id = 1;
    objs[0].path = g_fx.cc_on;
    ents[0].id = 401; ents[0].object_id = 1; ents[0].section = (uint32_t)text_sec;
    ents[0].symbol = "ibt_fixture_add";
    ents[1].id = 402; ents[1].object_id = 1; ents[1].section = (uint32_t)text_sec;
    ents[1].symbol = "ibt_fixture_mul";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 2, vs, 2, &sum) == 0);
    ibt_report_print("compiler-on-entry-endbr64", &sum, vs, 2);

    TASK_CHECK(vs[0].entry_endbr64 && vs[1].entry_endbr64);
    TASK_CHECK(vs[0].first_opcode == I_ENDBR64 && vs[1].first_opcode == I_ENDBR64);
    TASK_CHECK(vs[0].cls == IBT_C_OK && vs[1].cls == IBT_C_OK);
    TASK_CHECK(sum.ok == 2);
    return 0;
}

static int case_entry_compiler_off(void)
{
    struct ibt_elf e;
    int text_sec;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[2];
    struct ibt_verdict vs[2];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }
    TASK_CHECK(g_fx.cc_off_built);

    TASK_CHECK(ibt_elf_load(g_fx.cc_off, &e) == 0);
    text_sec = ibt_sec_index_by_name(&e, ".text");
    TASK_CHECK(text_sec >= 0);
    ibt_elf_free(&e);

    objs[0].id = 1;
    objs[0].path = g_fx.cc_off;
    ents[0].id = 431; ents[0].object_id = 1; ents[0].section = (uint32_t)text_sec;
    ents[0].symbol = "ibt_fixture_add";
    ents[1].id = 432; ents[1].object_id = 1; ents[1].section = (uint32_t)text_sec;
    ents[1].symbol = "ibt_fixture_mul";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 2, vs, 2, &sum) == 0);
    ibt_report_print("compiler-off-entry-without-endbr", &sum, vs, 2);

    TASK_CHECK(!vs[0].entry_endbr64 && !vs[1].entry_endbr64);
    TASK_CHECK(vs[0].first_opcode != I_ENDBR64 && vs[1].first_opcode != I_ENDBR64);
    TASK_CHECK(vs[0].first_opcode != 0xffffu && vs[1].first_opcode != 0xffffu);
    TASK_CHECK(sum.entry_missing + sum.decl_missing == 2);
    return 0;
}

static int case_entry_builder_aliases(void)
{
    struct ibt_elf e;
    int alpha, beta;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[4];
    struct ibt_verdict vs[4];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.full, &e) == 0);
    alpha = ibt_sec_index_by_name(&e, ".text.alpha");
    beta = ibt_sec_index_by_name(&e, ".text.beta");
    TASK_CHECK(alpha >= 0 && beta >= 0 && alpha != beta);
    ibt_elf_free(&e);

    objs[0].id = 5;
    objs[0].path = g_fx.full;
    /* Two aliases at the same alpha address, plus the same name in alpha
     * and in the distinct beta section. */
    ents[0].id = 501; ents[0].object_id = 5; ents[0].section = (uint32_t)alpha;
    ents[0].symbol = "builder_alias_one";
    ents[1].id = 502; ents[1].object_id = 5; ents[1].section = (uint32_t)alpha;
    ents[1].symbol = "builder_alias_two";
    ents[2].id = 503; ents[2].object_id = 5; ents[2].section = (uint32_t)alpha;
    ents[2].symbol = "builder_dup";
    ents[3].id = 504; ents[3].object_id = 5; ents[3].section = (uint32_t)beta;
    ents[3].symbol = "builder_dup";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 4, vs, 4, &sum) == 0);
    ibt_report_print("builder-aliases-and-samename", &sum, vs, 4);

    TASK_CHECK(sum.checked == 4 && sum.ok == 4);
    TASK_CHECK(vs[0].cls == IBT_C_OK && vs[1].cls == IBT_C_OK);
    TASK_CHECK(vs[2].cls == IBT_C_OK && vs[3].cls == IBT_C_OK);
    /* Three alpha entries share one address; beta is a second evidence point. */
    TASK_CHECK(sum.distinct_evidence == 2);
    TASK_CHECK(vs[0].evidence_hit == 0);
    TASK_CHECK(vs[1].evidence_hit == 1);
    TASK_CHECK(vs[2].evidence_hit == 1);
    TASK_CHECK(vs[3].evidence_hit == 0);
    /* Two business identities preserved per manifest id and symbol. */
    TASK_CHECK(vs[0].id == 501 && vs[1].id == 502 && vs[2].id == 503 && vs[3].id == 504);
    TASK_CHECK(strcmp(vs[0].symbol, "builder_alias_one") == 0);
    TASK_CHECK(strcmp(vs[1].symbol, "builder_alias_two") == 0);
    TASK_CHECK(strcmp(vs[2].symbol, "builder_dup") == 0);
    TASK_CHECK(strcmp(vs[3].symbol, "builder_dup") == 0);
    TASK_CHECK(vs[2].section == (uint32_t)alpha && vs[3].section == (uint32_t)beta);
    TASK_CHECK(vs[2].first_opcode == I_ENDBR64 && vs[3].first_opcode == I_ENDBR64);
    return 0;
}

static int case_entry_builder_missing(void)
{
    struct ibt_elf e;
    int alpha;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[1];
    struct ibt_verdict vs[1];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.no_entry, &e) == 0);
    alpha = ibt_sec_index_by_name(&e, ".text.alpha");
    TASK_CHECK(alpha >= 0);
    TASK_CHECK(e.property_ibt); /* declaration half is present */
    ibt_elf_free(&e);

    objs[0].id = 6;
    objs[0].path = g_fx.no_entry;
    ents[0].id = 511; ents[0].object_id = 6; ents[0].section = (uint32_t)alpha;
    ents[0].symbol = "builder_alias_one";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 1, vs, 1, &sum) == 0);
    ibt_report_print("cross-decl-present-entry-absent", &sum, vs, 1);

    /* Cross condition: IBT declaration present, entry has no ENDBR64. */
    TASK_CHECK(vs[0].source_ok && vs[0].section_exec);
    TASK_CHECK(vs[0].property_ibt == 1);
    TASK_CHECK(vs[0].entry_endbr64 == 0);
    TASK_CHECK(vs[0].first_opcode != I_ENDBR64);
    TASK_CHECK(vs[0].cls == IBT_C_ENTRY_MISSING);
    TASK_CHECK(sum.entry_missing == 1);
    return 0;
}

/* ---- group: unresolved -------------------------------------------- */

static int case_unresolved_section_not_exec(void)
{
    struct ibt_elf e;
    int data_sec;
    struct ibt_object_ref objs[1];
    struct ibt_manifest_entry ents[1];
    struct ibt_verdict vs[1];
    struct ibt_summary sum;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.full, &e) == 0);
    data_sec = ibt_sec_index_by_name(&e, ".rodata.const");
    TASK_CHECK(data_sec >= 0);
    TASK_CHECK((e.sec[data_sec].flags & IBT_SHF_EXECINSTR) == 0);
    ibt_elf_free(&e);

    objs[0].id = 7;
    objs[0].path = g_fx.full;
    ents[0].id = 601; ents[0].object_id = 7; ents[0].section = (uint32_t)data_sec;
    ents[0].symbol = "builder_data_val";

    TASK_CHECK(ibt_audit_run(objs, 1, ents, 1, vs, 1, &sum) == 0);
    ibt_report_print("referenced-section-not-executable", &sum, vs, 1);

    TASK_CHECK(vs[0].source_ok == 1);
    TASK_CHECK(vs[0].section_exec == 0);
    TASK_CHECK(vs[0].cls == IBT_C_SECTION_NOT_EXEC);
    TASK_CHECK(sum.section_not_exec == 1);
    return 0;
}

static int case_unresolved_sources(void)
{
    struct ibt_elf e;
    int alpha;
    struct ibt_object_ref objs[6];
    struct ibt_manifest_entry ents[6];
    struct ibt_verdict vs[6];
    struct ibt_summary sum;
    unsigned i;

    if (ibt_fixtures_init() != 0) {
        TASK_CHECK(0);
        return 1;
    }

    TASK_CHECK(ibt_elf_load(g_fx.full, &e) == 0);
    alpha = ibt_sec_index_by_name(&e, ".text.alpha");
    TASK_CHECK(alpha >= 0);
    ibt_elf_free(&e);

    /* Object table: garbage bytes, truncated ELF, missing path, the good
     * builder object used with a bad section / missing symbol, and a wrong
     * machine ELF. */
    objs[0].id = 1; objs[0].path = g_fx.garbage;
    objs[1].id = 2; objs[1].path = g_fx.trunc;
    objs[2].id = 3; objs[2].path = g_fx.missing;
    objs[3].id = 4; objs[3].path = g_fx.full;
    objs[4].id = 5; objs[4].path = g_fx.full;
    objs[5].id = 6; objs[5].path = g_fx.bad_machine;

    ents[0].id = 701; ents[0].object_id = 1; ents[0].section = 0;
    ents[0].symbol = "anything";
    ents[1].id = 702; ents[1].object_id = 2; ents[1].section = 0;
    ents[1].symbol = "anything";
    ents[2].id = 703; ents[2].object_id = 3; ents[2].section = 0;
    ents[2].symbol = "anything";
    ents[3].id = 704; ents[3].object_id = 4; ents[3].section = 999;
    ents[3].symbol = "builder_alpha";
    ents[4].id = 705; ents[4].object_id = 5; ents[4].section = (uint32_t)alpha;
    ents[4].symbol = "symbol_not_in_manifest_or_object";
    ents[5].id = 706; ents[5].object_id = 6; ents[5].section = (uint32_t)alpha;
    ents[5].symbol = "builder_alias_one";

    TASK_CHECK(ibt_audit_run(objs, 6, ents, 6, vs, 6, &sum) == 0);
    ibt_report_print("insufficient-sources", &sum, vs, 6);

    TASK_CHECK(sum.checked == 6);
    for (i = 0; i < 6; ++i) {
        TASK_CHECK(vs[i].cls == IBT_C_UNRESOLVED);
        TASK_CHECK(vs[i].source_ok == 0);
    }
    TASK_CHECK(sum.unresolved == 6);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration (task_support/README.md)                               */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "declarations", "compiler_on_ibt_declaration",          case_decl_compiler_on },
    { "declarations", "compiler_off_declaration_absent",      case_decl_compiler_off },
    { "declarations", "builder_property_alignment_ibt",      case_decl_builder_alignment },
    { "declarations", "builder_property_without_ibt_bit",      case_decl_builder_without_ibt_bit },
    { "entries",      "distorm_structured_endbr_identity",     case_entry_distorm_identity },
    { "entries",      "compiler_on_entry_endbr64",            case_entry_compiler_on },
    { "entries",      "compiler_off_entry_without_endbr",     case_entry_compiler_off },
    { "entries",      "builder_aliases_share_evidence",       case_entry_builder_aliases },
    { "entries",      "builder_decl_present_entry_missing",   case_entry_builder_missing },
    { "unresolved",   "referenced_section_not_executable",    case_unresolved_section_not_exec },
    { "unresolved",   "insufficient_sources_classified",        case_unresolved_sources }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
