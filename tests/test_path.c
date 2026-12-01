/*
 * tests/test_path.c - tests for the fd_path static branch analyzer.
 *
 * Low-free-bit inputs are cross-checked against an independent, small
 * brute-force enumeration driven by a concrete interpreter; separate
 * cases exercise fully free 64-bit registers that cannot be enumerated.
 */
#include "fadec.h"
#include "fd_path.h"
#include "../task_support/check.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Machine-code emitter with label-based rel8 fixups.                 */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t b[256];
    size_t n;
} Emit;

typedef struct { size_t rel_off; int label; } Fixup;

static size_t labels[24];
static Fixup fixups[64];
static size_t nfix;

/* The label/fixup tables are file-scope, so reset them before every
 * fragment to keep tests independent. */
static void emit_reset(void) { nfix = 0; }

static void eb(Emit *e, uint8_t x) { e->b[e->n++] = x; }
static void L(Emit *e, int id) { labels[id] = e->n; }
static void jcc8(Emit *e, int cc, int label) {
    eb(e, (uint8_t)(0x70 + cc));
    fixups[nfix++] = (Fixup){e->n, label};
    eb(e, 0);
}
static void jmp8(Emit *e, int label) {
    eb(e, 0xeb);
    fixups[nfix++] = (Fixup){e->n, label};
    eb(e, 0);
}
static void apply_fixups(Emit *e) {
    for (size_t i = 0; i < nfix; i++) {
        int64_t rel = (int64_t)labels[fixups[i].label] -
                      (int64_t)(fixups[i].rel_off + 1);
        e->b[fixups[i].rel_off] = (uint8_t)(int8_t)rel;
    }
    nfix = 0;
}
static void ret(Emit *e) { eb(e, 0xc3); }
static void nop(Emit *e) { eb(e, 0x90); }

/* ALU op enum shared by the two emitters. */
enum { OP_ADD, OP_ADC, OP_SUB, OP_SBB, OP_CMP, OP_AND, OP_OR, OP_XOR,
       OP_TEST };

static void alu_rr(Emit *e, int op, unsigned w, unsigned d, unsigned s) {
    static const uint8_t base[9] = {0x01, 0x11, 0x29, 0x19, 0x39,
                                    0x21, 0x09, 0x31, 0x85};
    int rexw = (w == 3), rexr = (s >= 8), rexb = (d >= 8);
    if (rexw || rexr || rexb)
        eb(e, (uint8_t)(0x40 | (rexw << 3) | (rexr << 2) | rexb));
    if (w == 1) eb(e, 0x66);
    eb(e, base[op]);
    eb(e, (uint8_t)(0xc0 | ((s & 7) << 3) | (d & 7)));
}
/* 83 /digit: ADD0 OR1 ADC2 SBB3 AND4 SUB5 XOR6 CMP7. */
static void alu_ri8(Emit *e, int op, unsigned w, unsigned d, int8_t imm) {
    static const uint8_t digit[8] = {0, 2, 5, 3, 7, 4, 1, 6};
    int rexw = (w == 3), rexb = (d >= 8);
    if (rexw || rexb) eb(e, (uint8_t)(0x40 | (rexw << 3) | rexb));
    if (w == 1) eb(e, 0x66);
    eb(e, 0x83);
    eb(e, (uint8_t)(0xc0 | (digit[op] << 3) | (d & 7)));
    eb(e, (uint8_t)imm);
}
static void mov_rr(Emit *e, unsigned w, unsigned d, unsigned s) {
    int rexw = (w == 3), rexr = (s >= 8), rexb = (d >= 8);
    if (rexw || rexr || rexb)
        eb(e, (uint8_t)(0x40 | (rexw << 3) | (rexr << 2) | rexb));
    if (w == 1) eb(e, 0x66);
    eb(e, 0x89);
    eb(e, (uint8_t)(0xc0 | ((s & 7) << 3) | (d & 7)));
}
static void mov_ri(Emit *e, unsigned w, unsigned d, uint64_t imm) {
    int rexb = (d >= 8);
    if (w == 3) {
        eb(e, (uint8_t)(0x48 | rexb));
        eb(e, (uint8_t)(0xb8 + (d & 7)));
        for (int i = 0; i < 8; i++) eb(e, (uint8_t)(imm >> (8 * i)));
        return;
    }
    if (rexb) eb(e, (uint8_t)(0x40 | rexb));
    if (w == 1) eb(e, 0x66);
    if (w == 0) { eb(e, (uint8_t)(0xb0 + (d & 7))); eb(e, (uint8_t)imm); return; }
    eb(e, (uint8_t)(0xb8 + (d & 7)));
    int nb = w == 1 ? 2 : 4;
    for (int i = 0; i < nb; i++) eb(e, (uint8_t)(imm >> (8 * i)));
}
static void movzx(Emit *e, unsigned dw, unsigned d, unsigned sw, unsigned s) {
    int rexw = (dw == 3), rexr = (d >= 8), rexb = (s >= 8);
    if (rexw || rexr || rexb)
        eb(e, (uint8_t)(0x40 | (rexw << 3) | (rexr << 2) | rexb));
    if (dw == 1) eb(e, 0x66);
    eb(e, 0x0f);
    eb(e, sw == 0 ? 0xb6 : 0xb7);
    eb(e, (uint8_t)(0xc0 | ((d & 7) << 3) | (s & 7)));
}
static void inc_dec(Emit *e, int inc, unsigned w, unsigned d) {
    int rexw = (w == 3), rexb = (d >= 8);
    if (rexw || rexb) eb(e, (uint8_t)(0x40 | (rexw << 3) | rexb));
    if (w == 1) eb(e, 0x66);
    eb(e, 0xff);
    eb(e, (uint8_t)(((inc ? 0 : 1) << 3) | (d & 7) | 0xc0));
}
static void setcc(Emit *e, int cc, unsigned d) {
    if (d >= 8) eb(e, 0x41);
    eb(e, 0x0f);
    eb(e, (uint8_t)(0x90 + cc));
    eb(e, (uint8_t)(0xc0 | (d & 7)));
}
static void cmov(Emit *e, int cc, unsigned w, unsigned d, unsigned s) {
    int rexw = (w == 3), rexr = (s >= 8), rexb = (d >= 8);
    if (rexw || rexr || rexb)
        eb(e, (uint8_t)(0x40 | (rexw << 3) | (rexr << 2) | rexb));
    if (w == 1) eb(e, 0x66);
    eb(e, 0x0f);
    eb(e, (uint8_t)(0x40 + cc));
    eb(e, (uint8_t)(0xc0 | ((s & 7) << 3) | (d & 7)));
}
static void clc(Emit *e) { eb(e, 0xf8); }
static void stc(Emit *e) { eb(e, 0xf9); }
static void cmc(Emit *e) { eb(e, 0xf5); }
static void lahf(Emit *e) { eb(e, 0x9f); }
static void sahf(Emit *e) { eb(e, 0x9e); }

/* ------------------------------------------------------------------ */
/* Concrete reference interpreter.                                    */
/* ------------------------------------------------------------------ */

enum { R_CF = 1, R_PF = 2, R_AF = 4, R_ZF = 8, R_SF = 16, R_OF = 32 };

typedef struct { uint64_t r[16]; uint8_t f; } RefCpu;

static uint64_t ref_rd(const RefCpu *c, unsigned ty, unsigned reg, unsigned w) {
    uint64_t m = w == 3 ? ~0ULL : ((1ULL << (8 << w)) - 1);
    if (ty == FD_RT_GPH)
        return (c->r[reg - 4] >> 8) & 0xff;
    return c->r[reg] & m;
}
static void ref_wr(RefCpu *c, unsigned ty, unsigned reg, unsigned w,
                   uint64_t v) {
    if (ty == FD_RT_GPH) {
        c->r[reg - 4] = (c->r[reg - 4] & ~(0xffULL << 8)) | ((v & 0xff) << 8);
        return;
    }
    if (w == 3) { c->r[reg] = v; return; }
    uint64_t m = (1ULL << (8 << w)) - 1;
    v &= m;
    if (w == 2) c->r[reg] = v;
    else if (w == 1) c->r[reg] = (c->r[reg] & ~0xffffULL) | v;
    else c->r[reg] = (c->r[reg] & ~0xffULL) | v;
}
static int ref_parity(uint64_t x) {
    int p = 0;
    for (int i = 0; i < 8; i++) p ^= (int)((x >> i) & 1);
    return !p;
}
static int ref_cc(const RefCpu *c, int code) {
    int CF = c->f & 1, PF = (c->f >> 1) & 1, ZF = (c->f >> 3) & 1,
        SF = (c->f >> 4) & 1, OF = (c->f >> 5) & 1;
    switch (code) {
    case 0: return OF;  case 1: return !OF;
    case 2: return CF;  case 3: return !CF;
    case 4: return ZF;  case 5: return !ZF;
    case 6: return CF || ZF; case 7: return !CF && !ZF;
    case 8: return SF;  case 9: return !SF;
    case 10: return PF; case 11: return !PF;
    case 12: return SF ^ OF; case 13: return !(SF ^ OF);
    case 14: return ZF || (SF ^ OF);
    default: return !ZF && !(SF ^ OF);
    }
}
static int ref_cc_of(FdInstrType t) {
    switch (t) {
    case FDI_JO: case FDI_SETO: case FDI_CMOVO: return 0;
    case FDI_JNO: case FDI_SETNO: case FDI_CMOVNO: return 1;
    case FDI_JC: case FDI_SETC: case FDI_CMOVC: return 2;
    case FDI_JNC: case FDI_SETNC: case FDI_CMOVNC: return 3;
    case FDI_JZ: case FDI_SETZ: case FDI_CMOVZ: return 4;
    case FDI_JNZ: case FDI_SETNZ: case FDI_CMOVNZ: return 5;
    case FDI_JBE: case FDI_SETBE: case FDI_CMOVBE: return 6;
    case FDI_JA: case FDI_SETA: case FDI_CMOVA: return 7;
    case FDI_JS: case FDI_SETS: case FDI_CMOVS: return 8;
    case FDI_JNS: case FDI_SETNS: case FDI_CMOVNS: return 9;
    case FDI_JP: case FDI_SETP: case FDI_CMOVP: return 10;
    case FDI_JNP: case FDI_SETNP: case FDI_CMOVNP: return 11;
    case FDI_JL: case FDI_SETL: case FDI_CMOVL: return 12;
    case FDI_JGE: case FDI_SETGE: case FDI_CMOVGE: return 13;
    case FDI_JLE: case FDI_SETLE: case FDI_CMOVLE: return 14;
    case FDI_JG: case FDI_SETG: case FDI_CMOVG: return 15;
    default: return -1;
    }
}

typedef struct { size_t off; int taken; } RefDec;
typedef int (*AfFn)(size_t off, void *ctx);

/* Returns 0 on RET, negative on error.  Records Jcc decisions. */
static int ref_run(const uint8_t *code, size_t len, RefCpu *c, AfFn af,
                   void *afctx, RefDec *dec, size_t *ndec, size_t cap,
                   FdInstr *cache) {
    size_t pc = 0, steps = 0;
    *ndec = 0;
    while (pc < len) {
        FdInstr storage, *insp;
        int r;
        if (cache && cache[pc].size) { insp = &cache[pc]; r = insp->size; }
        else {
            r = fd_decode(code + pc, len - pc, 64, 0, &storage);
            if (r <= 0) return -1;
            insp = &storage;
            if (cache) cache[pc] = storage;
        }
        FdInstr ins = *insp;
        FdInstrType t = FD_TYPE(&ins);
        if (t == FDI_RET) return 0;
        if (t == FDI_JMP) {
            pc = (size_t)((int64_t)pc + r + FD_OP_IMM(&ins, 0));
            continue;
        }
        int ccode = ref_cc_of(t);
        if (ccode >= 0 && t >= FDI_JA && t <= FDI_JZ) {
            int v = ref_cc(c, ccode);
            if (*ndec < cap) dec[*ndec] = (RefDec){pc, v};
            (*ndec)++;
            pc = v ? (size_t)((int64_t)pc + r + FD_OP_IMM(&ins, 0))
                   : pc + (size_t)r;
            continue;
        }
        unsigned w = FD_OP_TYPE(&ins, 0) == FD_OT_REG
                         ? FD_OP_SIZELG(&ins, 0) : 0;
        unsigned n = 8u << w;
        uint64_t mask = w == 3 ? ~0ULL : ((1ULL << n) - 1);
        switch (t) {
        case FDI_NOP: break;
        case FDI_MOV:
        case FDI_MOVABS: {
            uint64_t v = FD_OP_TYPE(&ins, 1) == FD_OT_IMM
                ? (uint64_t)FD_OP_IMM(&ins, 1) & mask
                : ref_rd(c, FD_OP_REG_TYPE(&ins, 1), FD_OP_REG(&ins, 1),
                         FD_OP_SIZELG(&ins, 1));
            ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w, v);
            break;
        }
        case FDI_MOVZX: {
            uint64_t v = ref_rd(c, FD_OP_REG_TYPE(&ins, 1),
                                FD_OP_REG(&ins, 1), FD_OP_SIZELG(&ins, 1));
            ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w, v);
            break;
        }
        case FDI_ADD: case FDI_ADC: case FDI_SUB: case FDI_SBB:
        case FDI_CMP: case FDI_INC: case FDI_DEC: {
            int sub = (t == FDI_SUB || t == FDI_SBB || t == FDI_CMP ||
                       t == FDI_DEC);
            int wc = (t == FDI_ADC || t == FDI_SBB);
            uint64_t a = ref_rd(c, FD_OP_REG_TYPE(&ins, 0),
                                FD_OP_REG(&ins, 0), w);
            uint64_t b = FD_OP_TYPE(&ins, 1) == FD_OT_IMM
                ? (uint64_t)FD_OP_IMM(&ins, 1) & mask
                : ref_rd(c, FD_OP_REG_TYPE(&ins, 1), FD_OP_REG(&ins, 1), w);
            uint64_t aa = a, bb = b, cin;
            if (sub) { bb = (~b) & mask; cin = wc ? !(c->f & 1) : 1; }
            else cin = wc ? (c->f & 1) : 0;
            __uint128_t res = (__uint128_t)aa + bb + cin;
            uint64_t rr = (uint64_t)res & mask;
            unsigned cout = (unsigned)((res >> n) & 1);
            unsigned c3 =
                (unsigned)(((aa & 0xf) + (bb & 0xf) + cin) >> 4 & 1);
            uint8_t nf = 0;
            if (t == FDI_INC || t == FDI_DEC) nf |= c->f & R_CF;
            else nf |= sub ? (!cout ? R_CF : 0) : (cout ? R_CF : 0);
            if (ref_parity(rr & 0xff)) nf |= R_PF;
            if (sub ? !c3 : c3) nf |= R_AF;
            if (rr == 0) nf |= R_ZF;
            if (rr & (1ULL << (n - 1))) nf |= R_SF;
            if (((~(aa ^ bb)) & (aa ^ rr)) & (1ULL << (n - 1))) nf |= R_OF;
            c->f = nf;
            if (t != FDI_CMP)
                ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w, rr);
            break;
        }
        case FDI_AND: case FDI_OR: case FDI_XOR: case FDI_TEST: {
            int afv = af ? af(pc, afctx) : 0;
            uint64_t a = ref_rd(c, FD_OP_REG_TYPE(&ins, 0),
                                FD_OP_REG(&ins, 0), w);
            uint64_t b = FD_OP_TYPE(&ins, 1) == FD_OT_IMM
                ? (uint64_t)FD_OP_IMM(&ins, 1) & mask
                : ref_rd(c, FD_OP_REG_TYPE(&ins, 1), FD_OP_REG(&ins, 1), w);
            uint64_t rr = t == FDI_AND ? a & b : t == FDI_OR ? a | b : a ^ b;
            uint8_t nf = 0;
            if (ref_parity(rr & 0xff)) nf |= R_PF;
            if (afv) nf |= R_AF;
            if ((rr & mask) == 0) nf |= R_ZF;
            if (rr & (1ULL << (n - 1))) nf |= R_SF;
            c->f = nf;
            if (t != FDI_TEST)
                ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w, rr);
            break;
        }
        case FDI_CLC: c->f &= (uint8_t)~R_CF; break;
        case FDI_STC: c->f |= R_CF; break;
        case FDI_CMC: c->f ^= R_CF; break;
        case FDI_LAHF:
            ref_wr(c, FD_RT_GPH, FD_REG_AH, 0,
                   (uint64_t)(((c->f & R_SF) ? 0x80 : 0) |
                              ((c->f & R_ZF) ? 0x40 : 0) |
                              ((c->f & R_AF) ? 0x10 : 0) |
                              ((c->f & R_PF) ? 0x04 : 0) | 2 |
                              (c->f & R_CF)));
            break;
        case FDI_SAHF: {
            uint64_t ah = ref_rd(c, FD_RT_GPH, FD_REG_AH, 0);
            c->f = (uint8_t)((c->f & R_OF) | (ah & 1) |
                             (((ah >> 2) & 1) << 1) |
                             (((ah >> 4) & 1) << 2) |
                             (((ah >> 6) & 1) << 3) |
                             (((ah >> 7) & 1) << 4));
            break;
        }
        default:
            if (t >= FDI_SETA && t <= FDI_SETZ) {
                ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), 0,
                       (uint64_t)ref_cc(c, ccode));
            } else if (t >= FDI_CMOVA && t <= FDI_CMOVZ) {
                if (ref_cc(c, ccode))
                    ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w,
                           ref_rd(c, FD_OP_REG_TYPE(&ins, 1),
                                  FD_OP_REG(&ins, 1), w));
                else if (w == 2)
                    ref_wr(c, FD_OP_REG_TYPE(&ins, 0), FD_OP_REG(&ins, 0), w,
                           ref_rd(c, FD_OP_REG_TYPE(&ins, 0),
                                  FD_OP_REG(&ins, 0), w));
            } else {
                return -2;
            }
        }
        pc += (size_t)r;
        if (++steps > 100000) return -3;
    }
    return -4;
}

/* ------------------------------------------------------------------ */
/* Brute-force feasibility over a small free-bit domain.              */
/* ------------------------------------------------------------------ */

typedef struct { unsigned reg, nbits; } FreeReg;
typedef struct { size_t off; } AfSite;
typedef struct { const AfSite *sites; size_t n; const uint8_t *vals; } AfMap;

static int enum_af(size_t off, void *ctx) {
    AfMap *m = ctx;
    for (size_t i = 0; i < m->n; i++)
        if (m->sites[i].off == off) return m->vals[i];
    return 0;
}

static int brute_feasible(const uint8_t *code, size_t len,
                          const FdPathInput *base, const FreeReg *fr,
                          size_t nfr, unsigned freeflags,
                          const AfSite *sites, size_t nsites,
                          size_t target_src, int target_taken,
                          FdInstr *cache) {
    size_t start[16], nb[16], total = 0;
    for (size_t i = 0; i < nfr; i++) {
        start[i] = total;
        nb[i] = fr[i].nbits;
        total += nb[i];
    }
    size_t flag_start = total;
    total += (size_t)__builtin_popcount(freeflags & 0x3f);
    size_t af_start = total;
    total += nsites;
    TASK_CHECK(total <= 26);
    unsigned fb[6], nfb = 0;
    for (int f = 0; f < 6; f++)
        if ((freeflags >> f) & 1) fb[nfb++] = (unsigned)f;

    for (uint64_t comb = 0; comb < (1ULL << total); comb++) {
        RefCpu c;
        memset(&c, 0, sizeof c);
        for (int r = 0; r < 16; r++)
            c.r[r] = base->value[r] & base->known_mask[r];
        for (size_t i = 0; i < nfr; i++) {
            uint64_t v = (comb >> start[i]) &
                         (nb[i] >= 64 ? ~0ULL : ((1ULL << nb[i]) - 1));
            c.r[fr[i].reg] |= v;
        }
        c.f = base->flags_value & base->flags_known;
        for (size_t i = 0; i < nfb; i++)
            if ((comb >> (flag_start + i)) & 1) c.f |= (uint8_t)(1u << fb[i]);
        uint8_t *afvals = calloc(nsites ? nsites : 1, 1);
        for (size_t i = 0; i < nsites; i++)
            afvals[i] = (uint8_t)((comb >> (af_start + i)) & 1);
        AfMap m = {sites, nsites, afvals};
        RefDec dec[64];
        size_t nd = 0;
        int rr = ref_run(code, len, &c, enum_af, &m, dec, &nd, 64, cache);
        free(afvals);
        TASK_CHECK(rr == 0);
        for (size_t i = 0; i < nd; i++)
            if (dec[i].off == target_src && dec[i].taken == target_taken)
                return 1;
    }
    return 0;
}

static size_t collect_sites(const uint8_t *code, size_t len, AfSite *sites) {
    size_t off = 0, n = 0;
    while (off < len) {
        FdInstr ins;
        int r = fd_decode(code + off, len - off, 64, 0, &ins);
        FdInstrType t = FD_TYPE(&ins);
        if (t == FDI_AND || t == FDI_OR || t == FDI_XOR || t == FDI_TEST)
            sites[n++].off = off;
        off += (size_t)r;
    }
    return n;
}

typedef struct { const FdPathWitness *w; } WMap;
static int witness_af(size_t off, void *ctx) {
    WMap *m = ctx;
    for (size_t i = 0; i < m->w->choice_count; i++)
        if (m->w->choices[i].offset == off) return m->w->choices[i].af;
    return 0;
}

/* Replay a feasible witness and confirm it drives the reported edge. */
static int replay_edge(const uint8_t *code, size_t len,
                       const FdPathEdge *ed, FdInstr *cache) {
    RefCpu c;
    memset(&c, 0, sizeof c);
    for (int r = 0; r < 16; r++) c.r[r] = ed->witness.entry[r];
    c.f = ed->witness.entry_flags;
    WMap wm = {&ed->witness};
    RefDec dec[64];
    size_t nd = 0;
    TASK_CHECK(ref_run(code, len, &c, witness_af, &wm, dec, &nd, 64,
                       cache) == 0);
    int found = 0;
    for (size_t k = 0; k < nd; k++)
        if (dec[k].off == ed->source && dec[k].taken == ed->taken)
            found = 1;
    TASK_CHECK(found);
    return 0;
}

/*
 * Full cross-check of an analyzer report against brute force for the
 * small free domain described by fr/freeflags.  Pins every other entry
 * bit so the symbolic and enumerated domains match exactly.
 */
static int cross_check(const char *name, Emit *e, const FreeReg *fr,
                       size_t nfr, unsigned freeflags) {
    apply_fixups(e);
    const uint8_t *code = e->b;
    size_t len = e->n;

    FdPathInput in;
    memset(&in, 0, sizeof in);
    for (unsigned r = 0; r < 16; r++) {
        size_t k;
        for (k = 0; k < nfr; k++)
            if (fr[k].reg == r) break;
        if (k < nfr) {
            uint64_t low = fr[k].nbits >= 64
                               ? ~0ULL
                               : ((1ULL << fr[k].nbits) - 1);
            in.known_mask[r] = ~low;
        } else {
            in.known_mask[r] = ~0ULL;
        }
    }
    in.flags_known = (uint8_t)(~freeflags & 0x3f);

    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(code, len, &in, 1000000, &rep) == FD_PATH_OK);

    FdInstr *cache = calloc(len, sizeof(FdInstr));
    AfSite sites[32];
    size_t nsites = collect_sites(code, len, sites);

    /* Two edges per Jcc, ordered by source then taken. */
    TASK_CHECK(rep.edge_count % 2 == 0);
    for (size_t i = 1; i < rep.edge_count; i++) {
        const FdPathEdge *a = &rep.edges[i - 1], *b = &rep.edges[i];
        TASK_CHECK(a->source < b->source ||
                   (a->source == b->source && a->taken < b->taken));
    }

    for (size_t i = 0; i < rep.edge_count; i++) {
        FdPathEdge *ed = &rep.edges[i];
        TASK_CHECK(ed->taken == (i & 1));
        int ref = brute_feasible(code, len, &in, fr, nfr, freeflags, sites,
                                 nsites, ed->source, ed->taken, cache);
        TASK_CHECK(ref == ed->feasible);
        if (ed->feasible) {
            for (int r = 0; r < 16; r++)
                TASK_CHECK((ed->witness.entry[r] & in.known_mask[r]) ==
                           (in.value[r] & in.known_mask[r]));
            TASK_CHECK((ed->witness.entry_flags & in.flags_known) ==
                       (in.flags_value & in.flags_known));
            TASK_CHECK(ed->witness.choice_count <= nsites);
            TASK_CHECK(replay_edge(code, len, ed, cache) == 0);
        } else {
            TASK_CHECK(ed->witness.choices == NULL);
            TASK_CHECK(ed->witness.choice_count == 0);
        }
    }
    (void)name;
    free(cache);
    fd_path_free(&rep);
    return 0;
}

/* ================================================================== */
/* alias group                                                        */
/* ================================================================== */

static int alias_byte_views(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_ADD, 0, 0, 3);     /* add al, bl */
    movzx(&e, 2, 1, 0, 0);           /* movzx ecx, al */
    eb(&e, 0x38); eb(&e, 0xc1);      /* cmp cl, al */
    jcc8(&e, 4, 1);                  /* jz L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 4}, {3, 4}, {1, 4}};
    return cross_check("alias-byte", &e, fr, 3, 0x3f);
}

static int alias_high_byte_and_32_clear(void) {
    Emit e = {0};
    emit_reset();
    stc(&e);
    lahf(&e);                        /* AH <- flags */
    eb(&e, 0x88); eb(&e, 0xe4);      /* mov ah, ah (high-byte view) */
    movzx(&e, 2, 2, 0, 0);           /* movzx edx, al: high32 clear */
    sahf(&e);                        /* flags <- AH, OF retained */
    jcc8(&e, 2, 1);                  /* jc L1 (CF was set) */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 8}};
    return cross_check("alias-ah", &e, fr, 1, 0x3e);
}

static int alias_setcc_byte_only(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_CMP, 2, 0, 1);     /* cmp eax, ebx */
    setcc(&e, 7, 2);                 /* seta dl: only dl touched */
    movzx(&e, 2, 3, 0, 2);           /* movzx ebx, dl */
    alu_rr(&e, OP_TEST, 2, 3, 3);    /* test ebx, ebx */
    jcc8(&e, 5, 1);                  /* jnz L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 4}, {1, 4}};
    return cross_check("setcc-byte", &e, fr, 2, 0x3f);
}

static int alias_cmov_32bit_high_clears(void) {
    Emit e = {0};
    emit_reset();
    mov_rr(&e, 3, 2, 3);             /* mov rdx, rbx */
    alu_rr(&e, OP_CMP, 2, 0, 1);     /* cmp eax, ebx */
    cmov(&e, 2, 2, 2, 3);            /* cmovc ecx, edx: high32 clear */
    alu_rr(&e, OP_TEST, 2, 2, 2);    /* test ecx, ecx */
    jcc8(&e, 5, 1);                  /* jnz L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 4}, {1, 4}, {3, 4}};
    return cross_check("cmov-high-clear", &e, fr, 3, 0x3f);
}

/* ================================================================== */
/* carry group                                                        */
/* ================================================================== */

static int carry_chain_small(void) {
    Emit e = {0};
    emit_reset();
    stc(&e);
    alu_rr(&e, OP_ADC, 0, 0, 3);     /* adc al, bl */
    alu_rr(&e, OP_SBB, 0, 0, 3);     /* sbb al, bl */
    alu_rr(&e, OP_ADC, 0, 0, 3);     /* adc al, bl */
    jcc8(&e, 2, 1);                  /* jc L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 8}, {3, 8}};
    return cross_check("carry-chain", &e, fr, 2, 0);
}

static int carry_four_wide_regs(void) {
    /* Four fully free 64-bit registers in a carry/borrow chain; this
     * cannot be enumerated, so only witness replay is checked. */
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_ADD, 3, 0, 3);     /* add rax, rbx */
    alu_rr(&e, OP_ADC, 3, 2, 1);     /* adc rdx, rcx */
    alu_rr(&e, OP_SBB, 3, 4, 5);     /* sbb rsp, rbp */
    jcc8(&e, 2, 1);                  /* jc L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    apply_fixups(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 2);
    FdInstr *cache = calloc(e.n, sizeof(FdInstr));
    for (size_t i = 0; i < rep.edge_count; i++) {
        TASK_CHECK(rep.edges[i].feasible == 1);
        TASK_CHECK(replay_edge(e.b, e.n, &rep.edges[i], cache) == 0);
    }
    free(cache);
    fd_path_free(&rep);
    return 0;
}

/* ================================================================== */
/* flags group                                                        */
/* ================================================================== */

static int flags_inc_preserves_cf(void) {
    Emit e = {0};
    emit_reset();
    stc(&e);
    inc_dec(&e, 1, 1, 0);            /* inc ax: CF stays set */
    inc_dec(&e, 0, 1, 1);            /* dec cx: CF stays set */
    alu_rr(&e, OP_CMP, 1, 0, 1);     /* cmp ax, cx */
    jcc8(&e, 3, 1);                  /* jnc L1: never (CF=1) */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 4}, {1, 4}};
    return cross_check("inc-cf", &e, fr, 2, 0);
}

static int flags_clc_stc_cmc(void) {
    Emit e = {0};
    emit_reset();
    stc(&e);
    cmc(&e);                         /* CF 1 -> 0 */
    clc(&e);                         /* CF 0 */
    cmc(&e);                         /* CF 0 -> 1 */
    jcc8(&e, 2, 1);                  /* jc L1: always */
    ret(&e);
    L(&e, 1); ret(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 2);
    TASK_CHECK(rep.edges[0].feasible == 0);  /* fallthrough impossible */
    TASK_CHECK(rep.edges[1].feasible == 1);  /* taken always */
    fd_path_free(&rep);
    return 0;
}

static int flags_lahf_sahf_and_free_af(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_TEST, 3, 0, 0);    /* test rax,rax: free AF f1 */
    lahf(&e);
    eb(&e, 0x88); eb(&e, 0xe1);      /* mov cl, ah */
    sahf(&e);                        /* AF restored from AH == f1 */
    lahf(&e);                        /* AH bit4 == f1 again */
    eb(&e, 0x80); eb(&e, 0xe1); eb(&e, 0x10); /* and cl, 0x10 (free AF f2) */
    eb(&e, 0x80); eb(&e, 0xe4); eb(&e, 0x10); /* and ah, 0x10 (free AF f3) */
    eb(&e, 0x38); eb(&e, 0xe1);      /* cmp cl, ah: equal regardless */
    jcc8(&e, 4, 1);                  /* jz L1: always */
    ret(&e);
    L(&e, 1); ret(&e);
    apply_fixups(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 2);
    TASK_CHECK(rep.edges[0].feasible == 0);
    TASK_CHECK(rep.edges[1].feasible == 1);
    /* Three logical sites: TEST, AND cl, AND ah, each with its own AF. */
    AfSite sites[8];
    size_t nsites = collect_sites(e.b, e.n, sites);
    TASK_CHECK(nsites == 3);
    const FdPathWitness *w = &rep.edges[1].witness;
    TASK_CHECK(w->choice_count == nsites);
    for (size_t i = 0; i < nsites; i++)
        TASK_CHECK(w->choices[i].offset == sites[i].off);
    FdInstr *cache = calloc(e.n, sizeof(FdInstr));
    TASK_CHECK(replay_edge(e.b, e.n, &rep.edges[1], cache) == 0);
    free(cache);
    fd_path_free(&rep);
    return 0;
}

/* ================================================================== */
/* joins group                                                        */
/* ================================================================== */

static int joins_diamond_correlation(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_CMP, 3, 0, 3);     /* cmp rax, rbx */
    jcc8(&e, 2, 2);                  /* jb L2 */
    mov_ri(&e, 2, 2, 1);             /* mov edx, 1 */
    jmp8(&e, 3);
    L(&e, 2); mov_ri(&e, 2, 2, 2);   /* mov edx, 2 */
    L(&e, 3); alu_ri8(&e, OP_CMP, 2, 2, -1); /* cmp edx, 1 */
    jcc8(&e, 4, 4);                  /* jz L4 */
    ret(&e);
    L(&e, 4); ret(&e);
    FreeReg fr[] = {{0, 4}, {3, 4}};
    return cross_check("diamond", &e, fr, 2, 0x3f);
}

static int joins_nested(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_CMP, 2, 0, 1);     /* cmp eax, ebx */
    jcc8(&e, 4, 2);                  /* jz L2 */
    mov_ri(&e, 2, 2, 10);
    jmp8(&e, 3);
    L(&e, 2); mov_ri(&e, 2, 2, 20);
    L(&e, 3); alu_ri8(&e, OP_CMP, 2, 3, -1); /* cmp ecx, 1 */
    jcc8(&e, 4, 5);                  /* jz L5 */
    mov_ri(&e, 2, 2, 30);
    jmp8(&e, 6);
    L(&e, 5); mov_ri(&e, 2, 2, 40);
    L(&e, 6); alu_ri8(&e, OP_CMP, 2, 2, 20); /* cmp edx, 20 */
    jcc8(&e, 6, 7);                  /* jbe L7 */
    ret(&e);
    L(&e, 7); ret(&e);
    FreeReg fr[] = {{0, 3}, {1, 3}, {3, 3}};
    return cross_check("nested", &e, fr, 3, 0x3f);
}

static int joins_unreachable_and_order(void) {
    Emit e = {0};
    emit_reset();
    jmp8(&e, 2);                     /* jmp L2 */
    L(&e, 1); jcc8(&e, 4, 3);        /* unreachable jz L3 */
    L(&e, 3); ret(&e);
    L(&e, 2); ret(&e);
    apply_fixups(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 2);
    TASK_CHECK(rep.edges[0].source == 2 && rep.edges[0].taken == 0);
    TASK_CHECK(rep.edges[1].source == 2 && rep.edges[1].taken == 1);
    TASK_CHECK(rep.edges[0].feasible == 0);
    TASK_CHECK(rep.edges[1].feasible == 0);
    TASK_CHECK(rep.edges[0].witness.choices == NULL);
    fd_path_free(&rep);
    return 0;
}

static int joins_backward_acyclic_order(void) {
    Emit e = {0};
    emit_reset();
    jmp8(&e, 5);                     /* jmp L_b (->5) */
    L(&e, 2); jcc8(&e, 4, 8);        /* L_a: jz L_c (->8) */
    ret(&e);                         /* offset 4 */
    L(&e, 5); jcc8(&e, 5, 2);        /* L_b: jnz back to L_a (->2) */
    nop(&e);                         /* offset 7 */
    L(&e, 8); ret(&e);
    apply_fixups(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 4);
    TASK_CHECK(rep.edges[0].source == 2 && rep.edges[0].taken == 0);
    TASK_CHECK(rep.edges[1].source == 2 && rep.edges[1].taken == 1);
    TASK_CHECK(rep.edges[2].source == 5 && rep.edges[2].taken == 0);
    TASK_CHECK(rep.edges[3].source == 5 && rep.edges[3].taken == 1);
    FdInstr *cache = calloc(e.n, sizeof(FdInstr));
    for (size_t i = 0; i < rep.edge_count; i++)
        if (rep.edges[i].feasible)
            TASK_CHECK(replay_edge(e.b, e.n, &rep.edges[i], cache) == 0);
    free(cache);
    fd_path_free(&rep);
    return 0;
}

/* ================================================================== */
/* witness group                                                      */
/* ================================================================== */

static int witness_replay_with_af_choices(void) {
    Emit e = {0};
    emit_reset();
    alu_rr(&e, OP_XOR, 3, 0, 1);     /* xor rax, rbx (free AF) */
    alu_rr(&e, OP_AND, 3, 2, 3);     /* and rdx, rbx (free AF) */
    alu_rr(&e, OP_CMP, 3, 0, 2);     /* cmp rax, rdx */
    jcc8(&e, 14, 1);                 /* jle L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    FreeReg fr[] = {{0, 3}, {1, 3}, {2, 3}, {3, 3}};
    return cross_check("witness-af", &e, fr, 4, 0x3f);
}

static int witness_known_mask_satisfaction(void) {
    Emit e = {0};
    emit_reset();
    mov_ri(&e, 2, 0, 0);             /* eax known-ish baseline */
    alu_rr(&e, OP_ADD, 2, 0, 1);     /* add eax, ebx */
    jcc8(&e, 6, 1);                  /* jbe L1 */
    ret(&e);
    L(&e, 1); ret(&e);
    apply_fixups(&e);
    FdPathInput in;
    memset(&in, 0, sizeof in);
    in.value[0] = 0x100;
    in.known_mask[0] = 0xffffff00u;  /* high 24 bits of low dword fixed */
    in.flags_known = R_OF;           /* OF known 0; rest free */
    in.flags_value = 0;
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(e.b, e.n, &in, 1000000, &rep) == FD_PATH_OK);
    FdInstr *cache = calloc(e.n, sizeof(FdInstr));
    for (size_t i = 0; i < rep.edge_count; i++) {
        const FdPathEdge *ed = &rep.edges[i];
        if (!ed->feasible) continue;
        TASK_CHECK((ed->witness.entry[0] & in.known_mask[0]) ==
                   (in.value[0] & in.known_mask[0]));
        TASK_CHECK((ed->witness.entry_flags & in.flags_known) ==
                   (in.flags_value & in.flags_known));
        TASK_CHECK(replay_edge(e.b, e.n, ed, cache) == 0);
    }
    free(cache);
    fd_path_free(&rep);
    return 0;
}

/* ================================================================== */
/* limits group                                                       */
/* ================================================================== */

static int limits_budget_empties_report(void) {
    uint8_t code[] = {0x01, 0xd8, 0x74, 0x01, 0xc3, 0xc3}; /* add; jz; ret; ret */
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(code, sizeof code, &in, 3, &rep) ==
               FD_PATH_LIMIT);
    TASK_CHECK(rep.edges == NULL && rep.edge_count == 0);
    fd_path_free(&rep);
    /* A generous budget on the same fragment succeeds. */
    TASK_CHECK(fd_path_analyze(code, sizeof code, &in, 1000000, &rep) ==
               FD_PATH_OK);
    TASK_CHECK(rep.edge_count == 2);
    fd_path_free(&rep);
    return 0;
}

static int limits_unsupported_and_invalid(void) {
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};

    uint8_t memop[] = {0x01, 0x18, 0xc3};      /* add [rax], ebx */
    TASK_CHECK(fd_path_analyze(memop, sizeof memop, &in, 1000000, &rep) ==
               FD_PATH_UNSUPPORTED);
    TASK_CHECK(rep.edges == NULL);
    fd_path_free(&rep);

    uint8_t callop[] = {0xe8, 0, 0, 0, 0, 0xc3};
    TASK_CHECK(fd_path_analyze(callop, sizeof callop, &in, 1000000, &rep) ==
               FD_PATH_UNSUPPORTED);
    fd_path_free(&rep);

    uint8_t cyc[] = {0xeb, 0xfe};              /* jmp self */
    TASK_CHECK(fd_path_analyze(cyc, sizeof cyc, &in, 1000000, &rep) ==
               FD_PATH_UNSUPPORTED);
    fd_path_free(&rep);

    uint8_t oor[] = {0xeb, 0x10, 0xc3};        /* jump out of range */
    TASK_CHECK(fd_path_analyze(oor, sizeof oor, &in, 1000000, &rep) ==
               FD_PATH_INVALID);
    fd_path_free(&rep);

    /* jmp +1 lands at offset 3, inside the 3-byte NOP starting at 2. */
    uint8_t mid[] = {0xeb, 0x01, 0x0f, 0x1f, 0xc0};
    TASK_CHECK(fd_path_analyze(mid, sizeof mid, &in, 1000000, &rep) ==
               FD_PATH_INVALID);
    fd_path_free(&rep);

    uint8_t bad[] = {0x0f};                    /* truncated decode */
    TASK_CHECK(fd_path_analyze(bad, sizeof bad, &in, 1000000, &rep) ==
               FD_PATH_DECODE);
    fd_path_free(&rep);

    uint8_t ok[] = {0xc3};
    TASK_CHECK(fd_path_analyze(NULL, 1, &in, 1, &rep) == FD_PATH_INVALID);
    TASK_CHECK(fd_path_analyze(ok, 0, &in, 1, &rep) == FD_PATH_INVALID);
    TASK_CHECK(fd_path_analyze(ok, sizeof ok, &in, 0, &rep) ==
               FD_PATH_INVALID);
    TASK_CHECK(fd_path_analyze(ok, sizeof ok, NULL, 1, &rep) ==
               FD_PATH_INVALID);
    FdPathInput bad_flags = in;
    bad_flags.flags_known = 0x80;
    TASK_CHECK(fd_path_analyze(ok, sizeof ok, &bad_flags, 1, &rep) ==
               FD_PATH_INVALID);
    TASK_CHECK(rep.error_offset == SIZE_MAX);
    return 0;
}

static int limits_ret_with_imm_rejected(void) {
    uint8_t code[] = {0xc2, 0x08, 0x00};        /* RET 8: not a plain RET */
    FdPathInput in;
    memset(&in, 0, sizeof in);
    FdPathReport rep = {0};
    TASK_CHECK(fd_path_analyze(code, sizeof code, &in, 1000000, &rep) ==
               FD_PATH_UNSUPPORTED);
    fd_path_free(&rep);
    return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"alias", "byte-views", alias_byte_views},
    {"alias", "high-byte-32clear", alias_high_byte_and_32_clear},
    {"alias", "setcc-byte-only", alias_setcc_byte_only},
    {"alias", "cmov-32bit-high-clears", alias_cmov_32bit_high_clears},

    {"carry", "chain-small", carry_chain_small},
    {"carry", "four-wide-regs", carry_four_wide_regs},

    {"flags", "inc-preserves-cf", flags_inc_preserves_cf},
    {"flags", "clc-stc-cmc", flags_clc_stc_cmc},
    {"flags", "lahf-sahf-free-af", flags_lahf_sahf_and_free_af},

    {"joins", "diamond", joins_diamond_correlation},
    {"joins", "nested", joins_nested},
    {"joins", "unreachable-order", joins_unreachable_and_order},
    {"joins", "backward-order", joins_backward_acyclic_order},

    {"witness", "replay-af", witness_replay_with_af_choices},
    {"witness", "known-mask", witness_known_mask_satisfaction},

    {"limits", "budget", limits_budget_empties_report},
    {"limits", "unsupported-invalid", limits_unsupported_and_invalid},
    {"limits", "ret-imm", limits_ret_with_imm_rejected},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
