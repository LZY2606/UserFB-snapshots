/*
 * fd_path.c - Static branch feasibility analysis for register-only x86-64
 * fragments.
 *
 * The target bytes are only decoded, never executed.  All data and flag
 * relationships are kept as reduced ordered Boolean decision diagrams
 * (ROBDDs) over three kinds of Boolean variables:
 *   - entry register bits and entry arithmetic flags (constrained by the
 *     caller supplied known masks; every other bit is independent),
 *   - one fresh variable per logical instruction whose AF is undefined,
 *   - one fresh selector per control-flow join.
 * Path conditions are BDDs, so joins keep the correlations between branch
 * predicates and data; feasibility is a satisfiability test on the shared
 * graph, never an enumeration of entry values or complete paths.
 */

#include "fd_path.h"

#include <stdbool.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* ROBDD engine                                                            */
/* ----------------------------------------------------------------------- */

#define BDD_FALSE 0
#define BDD_TRUE  1

typedef struct {
    uint32_t var;
    int32_t low, high;
} BddNode;

typedef struct {
    BddNode *nodes;
    size_t node_count;   /* allocated symbolic nodes, constants excluded */
    size_t node_cap;
    size_t node_limit;

    int *unique;         /* open addressing hash table of node ids */
    size_t unique_cap, unique_used;

    int *memo_f, *memo_g, *memo_h, *memo_r;
    size_t memo_cap, memo_used;

    uint32_t sel_count;   /* join selector allocator (top ranks) */
    uint32_t var_base;    /* first entry-register variable rank */
    uint32_t nvars;       /* total distinct variable ranks */

    jmp_buf jb;
    int error;
} Bdd;

static void *bdd_xmalloc(Bdd *b, size_t sz) {
    void *p = malloc(sz);
    if (!p) {
        b->error = FD_PATH_NOMEM;
        longjmp(b->jb, FD_PATH_NOMEM);
    }
    return p;
}

static void *bdd_xrealloc(Bdd *b, void *p, size_t sz) {
    void *q = realloc(p, sz);
    if (!q) {
        b->error = FD_PATH_NOMEM;
        longjmp(b->jb, FD_PATH_NOMEM);
    }
    return q;
}

static uint32_t bdd_hash3(uint32_t var, uint32_t low, uint32_t high) {
    uint32_t h = var * 0x9e3779b1u;
    h ^= low * 0x85ebca77u + 0x27d4eb2fu;
    h ^= high * 0xc2b2ae35u + 0x165667b1u;
    return h ^ (h >> 15);
}

static void bdd_unique_grow(Bdd *b) {
    size_t newcap = b->unique_cap ? b->unique_cap * 2 : 1024;
    b->unique = bdd_xrealloc(b, b->unique, newcap * sizeof(*b->unique));
    memset(b->unique, 0, newcap * sizeof(*b->unique));
    /* Only live nodes are rehashed; slots past the high-water mark are
     * uninitialized storage. */
    for (size_t i = 2; i < b->node_count + 2; i++) {
        uint32_t h = bdd_hash3(b->nodes[i].var, (uint32_t)b->nodes[i].low,
                               (uint32_t)b->nodes[i].high) &
                     (uint32_t)(newcap - 1);
        while (b->unique[h])
            h = (h + 1) & (uint32_t)(newcap - 1);
        b->unique[h] = (int)i;
    }
    b->unique_cap = newcap;
}

static int bdd_mknode(Bdd *b, uint32_t var, int low, int high) {
    if (low == high)
        return low;
    if (b->unique_used * 10 >= b->unique_cap * 7)
        bdd_unique_grow(b);
    uint32_t mask = (uint32_t)(b->unique_cap - 1);
    uint32_t h = bdd_hash3(var, (uint32_t)low, (uint32_t)high) & mask;
    while (b->unique[h]) {
        int id = b->unique[h];
        const BddNode *n = &b->nodes[id];
        if (n->var == var && n->low == low && n->high == high)
            return id;
        h = (h + 1) & mask;
    }
    if (b->node_count >= b->node_limit) {
        b->error = FD_PATH_LIMIT;
        longjmp(b->jb, FD_PATH_LIMIT);
    }
    if (b->node_count + 2 == b->node_cap) {
        size_t ncap = b->node_cap ? b->node_cap * 2 : 256;
        b->nodes = bdd_xrealloc(b, b->nodes, ncap * sizeof(*b->nodes));
        b->node_cap = ncap;
    }
    size_t id = b->node_count + 2;
    b->nodes[id].var = var;
    b->nodes[id].low = (int32_t)low;
    b->nodes[id].high = (int32_t)high;
    b->node_count++;
    b->unique[h] = (int)id;
    b->unique_used++;
    return (int)id;
}

static uint32_t bdd_hash_ite(uint32_t f, uint32_t g, uint32_t h) {
    uint32_t x = f * 0x9e3779b1u ^ g * 0x85ebca77u ^ h * 0xc2b2ae35u;
    return x ^ (x >> 13);
}

static void bdd_memo_grow(Bdd *b) {
    size_t newcap = b->memo_cap ? b->memo_cap * 2 : 1024;
    b->memo_f = bdd_xrealloc(b, b->memo_f, newcap * sizeof(*b->memo_f));
    b->memo_g = bdd_xrealloc(b, b->memo_g, newcap * sizeof(*b->memo_g));
    b->memo_h = bdd_xrealloc(b, b->memo_h, newcap * sizeof(*b->memo_h));
    b->memo_r = bdd_xrealloc(b, b->memo_r, newcap * sizeof(*b->memo_r));
    memset(b->memo_f, 0, newcap * sizeof(*b->memo_f));
    b->memo_cap = newcap;
    b->memo_used = 0;
}

static int bdd_ite(Bdd *b, int f, int g, int h);

static int bdd_memo_lookup(Bdd *b, int f, int g, int h, int *out) {
    if (!b->memo_cap)
        return 0;
    uint32_t mask = (uint32_t)(b->memo_cap - 1);
    uint32_t x = bdd_hash_ite((uint32_t)f, (uint32_t)g, (uint32_t)h) & mask;
    while (b->memo_f[x]) {
        if (b->memo_f[x] == f && b->memo_g[x] == g &&
            b->memo_h[x] == h) {
            *out = b->memo_r[x];
            return 1;
        }
        x = (x + 1) & mask;
    }
    return 0;
}

static void bdd_memo_insert(Bdd *b, int f, int g, int h, int r) {
    if (b->memo_used * 10 >= b->memo_cap * 7)
        bdd_memo_grow(b);
    uint32_t mask = (uint32_t)(b->memo_cap - 1);
    uint32_t x = bdd_hash_ite((uint32_t)f, (uint32_t)g, (uint32_t)h) & mask;
    while (b->memo_f[x]) {
        if (b->memo_f[x] == f && b->memo_g[x] == g &&
            b->memo_h[x] == h) {
            b->memo_r[x] = r;
            return;
        }
        x = (x + 1) & mask;
    }
    b->memo_f[x] = f;
    b->memo_g[x] = g;
    b->memo_h[x] = h;
    b->memo_r[x] = r;
    b->memo_used++;
}

static int bdd_ite(Bdd *b, int f, int g, int h) {
    if (f == BDD_TRUE)
        return g;
    if (f == BDD_FALSE)
        return h;
    if (g == BDD_TRUE && h == BDD_FALSE)
        return f;
    if (g == h)
        return g;
    int cached;
    if (bdd_memo_lookup(b, f, g, h, &cached))
        return cached;

    /* All fields needed below are read before any recursive call: node
     * storage may move when a child allocates. */
    const BddNode *nf = &b->nodes[f];
    const BddNode *ng = g >= 2 ? &b->nodes[g] : NULL;
    const BddNode *nh = h >= 2 ? &b->nodes[h] : NULL;
    uint32_t top = nf->var;
    if (ng && ng->var < top)
        top = ng->var;
    if (nh && nh->var < top)
        top = nh->var;
    int fl = (nf->var == top) ? nf->low : f;
    int fh = (nf->var == top) ? nf->high : f;
    int gl = (ng && ng->var == top) ? ng->low : g;
    int gh = (ng && ng->var == top) ? ng->high : g;
    int hl = (nh && nh->var == top) ? nh->low : h;
    int hh = (nh && nh->var == top) ? nh->high : h;

    int low = bdd_ite(b, fl, gl, hl);
    int high = bdd_ite(b, fh, gh, hh);
    int r = bdd_mknode(b, top, low, high);
    bdd_memo_insert(b, f, g, h, r);
    return r;
}

static inline int bdd_not(Bdd *b, int x) {
    return bdd_ite(b, x, BDD_FALSE, BDD_TRUE);
}

static inline int bdd_and(Bdd *b, int a, int c) {
    return bdd_ite(b, a, c, BDD_FALSE);
}

static inline int bdd_or(Bdd *b, int a, int c) {
    return bdd_ite(b, a, BDD_TRUE, c);
}

static inline int bdd_xor(Bdd *b, int a, int c) {
    return bdd_ite(b, a, bdd_not(b, c), c);
}

static int bdd_lit(Bdd *b, uint32_t var) {
    return bdd_mknode(b, var, BDD_FALSE, BDD_TRUE);
}

/* Join selectors are handed out from rank zero upward. */
static int bdd_new_selector(Bdd *b) {
    return bdd_lit(b, b->sel_count++);
}

/* Partial satisfying assignment; variables absent from the BDD read zero. */
static void bdd_sat(Bdd *b, int root, uint8_t *assign) {
    while (root >= 2) {
        const BddNode *n = &b->nodes[root];
        if (n->low == BDD_FALSE) {
            assign[n->var] = 1;
            root = n->high;
        } else {
            assign[n->var] = 0;
            root = n->low;
        }
    }
}

static int bdd_eval(Bdd *b, int root, const uint8_t *assign) {
    while (root >= 2) {
        const BddNode *n = &b->nodes[root];
        root = assign[n->var] ? n->high : n->low;
    }
    return root;
}

static void bdd_init(Bdd *b, size_t node_limit) {
    /* The caller has already saved the jump buffer in b->jb; do not
     * clobber it.  All other fields start zeroed. */
    b->node_limit = node_limit;
    b->node_cap = 256;
    b->nodes = bdd_xmalloc(b, b->node_cap * sizeof(*b->nodes));
    b->nodes[BDD_FALSE].var = UINT32_MAX;
    b->nodes[BDD_TRUE].var = UINT32_MAX;
}

static void bdd_free(Bdd *b) {
    free(b->nodes);
    free(b->unique);
    free(b->memo_f);
    free(b->memo_g);
    free(b->memo_h);
    free(b->memo_r);
    memset(b, 0, sizeof(*b));
}

/* ----------------------------------------------------------------------- */
/* Decoded fragment model                                                  */
/* ----------------------------------------------------------------------- */

enum {
    TK_OTHER,
    TK_JCC,
    TK_JMP,
    TK_RET,
};

typedef struct {
    FdInstr ins;
    size_t off;
    int af_var;       /* BDD variable for the free AF, -1 if none */
    int cond;         /* Jcc/SETcc/CMOVcc condition code 0..15, -1 */
    int cond_bdd;     /* Jcc condition against the pre-branch state */
    unsigned kind;
    bool is_terminal;
} Instr;

typedef struct EdgeIn {
    int pc;
    int pred;         /* block id, or -1 for the synthetic entry edge */
} EdgeIn;

typedef struct {
    size_t first, last; /* instruction indices */
    int succ[2];        /* block ids, -1 */
    EdgeIn *incoming;
    size_t nin, in_cap;
} Block;

typedef struct {
    int pc;
    int regs[16][64];
    int fl[6];
} SymState;

/*
 * Variable ranks are split into two bands.  Join selectors occupy the
 * lowest ranks so a merge is decided at the top of the diagram, keeping
 * each predecessor's subgraph intact instead of duplicating it.  Above
 * them come the entry bits (bit-major: the sixteen registers of bit 0,
 * then bit 1, ... to keep ripple chains linear), the six entry flags,
 * and finally the per-instruction free AF variables.
 */
#define ENTRY_RANK_REGS 1024
#define ENTRY_RANK_FLAGS 6
#define FIRST_AF_OFFSET (ENTRY_RANK_REGS + ENTRY_RANK_FLAGS)

static inline uint32_t reg_var(const Bdd *b, unsigned r, unsigned bit) {
    return b->var_base + (uint32_t)(bit * 16 + r);
}

static inline uint32_t flag_var(const Bdd *b, unsigned f) {
    return b->var_base + ENTRY_RANK_REGS + f;
}

static int cc_of_type(FdInstrType t) {
    switch (t) {
    case FDI_JO: case FDI_SETO: case FDI_CMOVO:       return 0;
    case FDI_JNO: case FDI_SETNO: case FDI_CMOVNO:    return 1;
    case FDI_JC: case FDI_SETC: case FDI_CMOVC:       return 2;
    case FDI_JNC: case FDI_SETNC: case FDI_CMOVNC:    return 3;
    case FDI_JZ: case FDI_SETZ: case FDI_CMOVZ:       return 4;
    case FDI_JNZ: case FDI_SETNZ: case FDI_CMOVNZ:    return 5;
    case FDI_JBE: case FDI_SETBE: case FDI_CMOVBE:    return 6;
    case FDI_JA: case FDI_SETA: case FDI_CMOVA:       return 7;
    case FDI_JS: case FDI_SETS: case FDI_CMOVS:       return 8;
    case FDI_JNS: case FDI_SETNS: case FDI_CMOVNS:    return 9;
    case FDI_JP: case FDI_SETP: case FDI_CMOVP:       return 10;
    case FDI_JNP: case FDI_SETNP: case FDI_CMOVNP:    return 11;
    case FDI_JL: case FDI_SETL: case FDI_CMOVL:       return 12;
    case FDI_JGE: case FDI_SETGE: case FDI_CMOVGE:    return 13;
    case FDI_JLE: case FDI_SETLE: case FDI_CMOVLE:    return 14;
    case FDI_JG: case FDI_SETG: case FDI_CMOVG:       return 15;
    default: return -1;
    }
}

static bool is_supported_type(FdInstrType t) {
    switch (t) {
    case FDI_MOV:
    case FDI_MOVABS:
    case FDI_MOVZX:
    case FDI_ADD:
    case FDI_ADC:
    case FDI_SUB:
    case FDI_SBB:
    case FDI_CMP:
    case FDI_TEST:
    case FDI_AND:
    case FDI_OR:
    case FDI_XOR:
    case FDI_INC:
    case FDI_DEC:
    case FDI_CLC:
    case FDI_STC:
    case FDI_CMC:
    case FDI_LAHF:
    case FDI_SAHF:
    case FDI_NOP:
    case FDI_JMP:
    case FDI_RET:
    case FDI_JA: case FDI_JBE: case FDI_JC: case FDI_JG:
    case FDI_JGE: case FDI_JL: case FDI_JLE: case FDI_JNC:
    case FDI_JNO: case FDI_JNP: case FDI_JNS: case FDI_JNZ:
    case FDI_JO: case FDI_JP: case FDI_JS: case FDI_JZ:
    case FDI_SETA: case FDI_SETBE: case FDI_SETC: case FDI_SETG:
    case FDI_SETGE: case FDI_SETL: case FDI_SETLE: case FDI_SETNC:
    case FDI_SETNO: case FDI_SETNP: case FDI_SETNS: case FDI_SETNZ:
    case FDI_SETO: case FDI_SETP: case FDI_SETS: case FDI_SETZ:
    case FDI_CMOVA: case FDI_CMOVBE: case FDI_CMOVC: case FDI_CMOVG:
    case FDI_CMOVGE: case FDI_CMOVL: case FDI_CMOVLE: case FDI_CMOVNC:
    case FDI_CMOVNO: case FDI_CMOVNP: case FDI_CMOVNS: case FDI_CMOVNZ:
    case FDI_CMOVO: case FDI_CMOVP: case FDI_CMOVS: case FDI_CMOVZ:
        return true;
    default:
        return false;
    }
}

static bool has_memory_operand(const FdInstr *ins) {
    for (int i = 0; i < 4; i++) {
        FdOpType t = FD_OP_TYPE(ins, i);
        if (t == FD_OT_NONE)
            break;
        if (t == FD_OT_MEM || t == FD_OT_MEMBCST)
            return true;
    }
    return false;
}

/* ----------------------------------------------------------------------- */
/* Symbolic register/flag manipulation                                     */
/* ----------------------------------------------------------------------- */

static uint64_t width_mask(unsigned w) {
    if (w == 3)
        return UINT64_MAX;
    return ((uint64_t)1 << (8u << w)) - 1;
}

static void read_reg(const SymState *s, unsigned regty, unsigned reg,
                     unsigned w, int out[64]) {
    if (regty == FD_RT_GPH) {
        unsigned phys = reg - 4;
        for (unsigned i = 0; i < 8; i++)
            out[i] = s->regs[phys][8 + i];
        return;
    }
    unsigned n = 8u << w;
    for (unsigned i = 0; i < n; i++)
        out[i] = s->regs[reg][i];
}

static void write_reg(SymState *s, unsigned regty, unsigned reg, unsigned w,
                      const int in[64]) {
    if (regty == FD_RT_GPH) {
        unsigned phys = reg - 4;
        for (unsigned i = 0; i < 8; i++)
            s->regs[phys][8 + i] = in[i];
        return;
    }
    if (w == 3) {
        for (unsigned i = 0; i < 64; i++)
            s->regs[reg][i] = in[i];
    } else if (w == 2) {
        for (unsigned i = 0; i < 32; i++)
            s->regs[reg][i] = in[i];
        for (unsigned i = 32; i < 64; i++)
            s->regs[reg][i] = BDD_FALSE;
    } else if (w == 1) {
        for (unsigned i = 0; i < 16; i++)
            s->regs[reg][i] = in[i];
    } else {
        for (unsigned i = 0; i < 8; i++)
            s->regs[reg][i] = in[i];
    }
}

static int parity8(Bdd *b, const int v[8]) {
    int p = v[0];
    for (int i = 1; i < 8; i++)
        p = bdd_xor(b, p, v[i]);
    return bdd_not(b, p);
}

static int zero_flag(Bdd *b, const int *v, unsigned n) {
    int z = BDD_FALSE;
    for (unsigned i = 0; i < n; i++)
        z = bdd_or(b, z, v[i]);
    return bdd_not(b, z);
}

/* Evaluate condition code 0..15 against the six compact flag BDDs. */
static int eval_cc(Bdd *b, int cc, const int fl[6]) {
    int cf = fl[0], pf = fl[1], af = fl[2], zf = fl[3], sf = fl[4],
        of = fl[5];
    (void)af;
    switch (cc) {
    case 0: return of;
    case 1: return bdd_not(b, of);
    case 2: return cf;
    case 3: return bdd_not(b, cf);
    case 4: return zf;
    case 5: return bdd_not(b, zf);
    case 6: return bdd_or(b, cf, zf);
    case 7: return bdd_and(b, bdd_not(b, cf), bdd_not(b, zf));
    case 8: return sf;
    case 9: return bdd_not(b, sf);
    case 10: return pf;
    case 11: return bdd_not(b, pf);
    case 12: return bdd_xor(b, sf, of);
    case 13: return bdd_not(b, bdd_xor(b, sf, of));
    case 14: return bdd_or(b, zf, bdd_xor(b, sf, of));
    default: return bdd_and(b, bdd_not(b, zf),
                            bdd_not(b, bdd_xor(b, sf, of)));
    }
}

/* Ripple-carry adder over BDDs; reports carry out and the bit-3 carry. */
static void ripple_add(Bdd *b, const int *x, const int *y, int cin,
                       unsigned n, int r[64], int *carry_out,
                       int *carry_bit3) {
    int c = cin;
    for (unsigned i = 0; i < n; i++) {
        int xy = bdd_xor(b, x[i], y[i]);
        int sum = bdd_xor(b, xy, c);
        int nc = bdd_or(b, bdd_and(b, x[i], y[i]), bdd_and(b, c, xy));
        r[i] = sum;
        if (i == 3)
            *carry_bit3 = nc;
        c = nc;
    }
    *carry_out = c;
}

static void do_arith(Bdd *b, SymState *s, const Instr *it, bool subtract,
                     bool with_carry, bool write_back) {
    const FdInstr *ins = &it->ins;
    unsigned w = FD_OP_SIZELG(ins, 0);
    unsigned n = 8u << w;
    unsigned regty = FD_OP_REG_TYPE(ins, 0);
    unsigned reg = FD_OP_REG(ins, 0);

    int a[64], bb[64], x[64], y[64], r[64];
    read_reg(s, regty, reg, w, a);

    if (FD_OP_TYPE(ins, 1) == FD_OT_IMM) {
        uint64_t imm = (uint64_t)FD_OP_IMM(ins, 1) & width_mask(w);
        for (unsigned i = 0; i < n; i++)
            bb[i] = ((imm >> i) & 1) ? BDD_TRUE : BDD_FALSE;
    } else {
        read_reg(s, FD_OP_REG_TYPE(ins, 1), FD_OP_REG(ins, 1), w, bb);
    }

    int cin;
    if (subtract) {
        int bin = with_carry ? s->fl[0] : BDD_FALSE;
        cin = bdd_not(b, bin);
        for (unsigned i = 0; i < n; i++)
            y[i] = bdd_not(b, bb[i]);
    } else {
        cin = with_carry ? s->fl[0] : BDD_FALSE;
        for (unsigned i = 0; i < n; i++)
            y[i] = bb[i];
    }
    for (unsigned i = 0; i < n; i++)
        x[i] = a[i];

    int cout = BDD_FALSE, c3 = BDD_FALSE;
    ripple_add(b, x, y, cin, n, r, &cout, &c3);

    int sf = r[n - 1];
    int zf = zero_flag(b, r, n);
    int pf = parity8(b, r);
    int of = bdd_or(b,
                    bdd_and(b, bdd_and(b, x[n - 1], y[n - 1]),
                            bdd_not(b, sf)),
                    bdd_and(b, bdd_and(b, bdd_not(b, x[n - 1]),
                                       bdd_not(b, y[n - 1])), sf));
    int cf = subtract ? bdd_not(b, cout) : cout;
    int af = subtract ? bdd_not(b, c3) : c3;

    /* INC/DEC leave CF untouched. */
    if (FD_TYPE(ins) != FDI_INC && FD_TYPE(ins) != FDI_DEC)
        s->fl[0] = cf;
    s->fl[1] = pf;
    s->fl[2] = af;
    s->fl[3] = zf;
    s->fl[4] = sf;
    s->fl[5] = of;

    if (write_back)
        write_reg(s, regty, reg, w, r);
}

static void do_logic(Bdd *b, SymState *s, const Instr *it) {
    const FdInstr *ins = &it->ins;
    FdInstrType t = FD_TYPE(ins);
    unsigned w = FD_OP_SIZELG(ins, 0);
    unsigned n = 8u << w;
    unsigned regty = FD_OP_REG_TYPE(ins, 0);
    unsigned reg = FD_OP_REG(ins, 0);

    int a[64], bb[64], r[64];
    read_reg(s, regty, reg, w, a);
    if (FD_OP_TYPE(ins, 1) == FD_OT_IMM) {
        uint64_t imm = (uint64_t)FD_OP_IMM(ins, 1) & width_mask(w);
        for (unsigned i = 0; i < n; i++)
            bb[i] = ((imm >> i) & 1) ? BDD_TRUE : BDD_FALSE;
    } else {
        read_reg(s, FD_OP_REG_TYPE(ins, 1), FD_OP_REG(ins, 1), w, bb);
    }
    for (unsigned i = 0; i < n; i++) {
        switch (t) {
        case FDI_AND: r[i] = bdd_and(b, a[i], bb[i]); break;
        case FDI_OR:  r[i] = bdd_or(b, a[i], bb[i]); break;
        default:      r[i] = bdd_xor(b, a[i], bb[i]); break;
        }
    }
    s->fl[0] = BDD_FALSE;                          /* CF cleared */
    s->fl[5] = BDD_FALSE;                          /* OF cleared */
    s->fl[1] = parity8(b, r);                      /* PF */
    s->fl[3] = zero_flag(b, r, n);                 /* ZF */
    s->fl[4] = r[n - 1];                           /* SF */
    /* AF is a fresh free bit owned by this static instruction; the same
     * node is read by every consumer until the next logical op. */
    s->fl[2] = bdd_lit(b, (uint32_t)it->af_var);

    if (t != FDI_TEST)
        write_reg(s, regty, reg, w, r);
}

static void do_mov(SymState *s, const Instr *it) {
    const FdInstr *ins = &it->ins;
    unsigned w = FD_OP_SIZELG(ins, 0);
    int v[64] = {0};
    if (FD_OP_TYPE(ins, 1) == FD_OT_IMM) {
        uint64_t imm = (uint64_t)FD_OP_IMM(ins, 1) & width_mask(w);
        unsigned n = 8u << w;
        for (unsigned i = 0; i < n; i++)
            v[i] = ((imm >> i) & 1) ? BDD_TRUE : BDD_FALSE;
    } else {
        read_reg(s, FD_OP_REG_TYPE(ins, 1), FD_OP_REG(ins, 1), w, v);
    }
    write_reg(s, FD_OP_REG_TYPE(ins, 0), FD_OP_REG(ins, 0), w, v);
}

static void do_movzx(SymState *s, const Instr *it) {
    const FdInstr *ins = &it->ins;
    unsigned sw = FD_OP_SIZELG(ins, 1);
    unsigned dw = FD_OP_SIZELG(ins, 0);
    int v[64] = {0};
    read_reg(s, FD_OP_REG_TYPE(ins, 1), FD_OP_REG(ins, 1), sw, v);
    write_reg(s, FD_OP_REG_TYPE(ins, 0), FD_OP_REG(ins, 0), dw, v);
}

static void do_lahf(SymState *s) {
    /* SF:ZF:0:AF:0:PF:1:CF */
    int byte[8];
    byte[0] = s->fl[0];
    byte[1] = BDD_TRUE;
    byte[2] = s->fl[1];
    byte[3] = BDD_FALSE;
    byte[4] = s->fl[2];
    byte[5] = BDD_FALSE;
    byte[6] = s->fl[3];
    byte[7] = s->fl[4];
    write_reg(s, FD_RT_GPH, FD_REG_AH, 0, byte);
}

static void do_sahf(SymState *s) {
    int byte[8];
    read_reg(s, FD_RT_GPH, FD_REG_AH, 0, byte);
    s->fl[0] = byte[0];              /* CF */
    s->fl[1] = byte[2];              /* PF */
    s->fl[2] = byte[4];              /* AF */
    s->fl[3] = byte[6];              /* ZF */
    s->fl[4] = byte[7];              /* SF */
    /* OF is preserved. */
}

static void do_setcc(Bdd *b, SymState *s, const Instr *it) {
    int v = eval_cc(b, it->cond, s->fl);
    int byte[8] = {0};
    byte[0] = v;
    write_reg(s, FD_OP_REG_TYPE(&it->ins, 0), FD_OP_REG(&it->ins, 0), 0,
              byte);
}

static void do_cmovcc(Bdd *b, SymState *s, const Instr *it) {
    const FdInstr *ins = &it->ins;
    unsigned w = FD_OP_SIZELG(ins, 0);
    int cond = eval_cc(b, it->cond, s->fl);
    int oldv[64], src[64], merged[64];
    read_reg(s, FD_OP_REG_TYPE(ins, 0), FD_OP_REG(ins, 0), w, oldv);
    read_reg(s, FD_OP_REG_TYPE(ins, 1), FD_OP_REG(ins, 1), w, src);
    unsigned n = 8u << w;
    for (unsigned i = 0; i < n; i++)
        merged[i] = bdd_ite(b, cond, src[i], oldv[i]);
    /* A false 32-bit CMOV still clears the high 32 bits; write_reg
     * enforces the width rules. */
    write_reg(s, FD_OP_REG_TYPE(ins, 0), FD_OP_REG(ins, 0), w, merged);
}

/* ----------------------------------------------------------------------- */
/* Analysis context                                                        */
/* ----------------------------------------------------------------------- */

typedef struct {
    Bdd bdd;
    const uint8_t *code;
    size_t len;
    const FdPathInput *input;

    Instr *instrs;
    size_t ninstr, icap;
    int *instr_block;    /* block id owning each instruction */
    Block *blocks;
    size_t nblock, bcap;
    int *leader;              /* per byte: block id or -1 */
    bool *is_boundary;

    SymState *block_state;
    SymState entry_state;

    FdPathEdge *edges;        /* tracked for failure cleanup */
    size_t edge_count;

    size_t error_offset;
} Ctx;

static void *ctx_xmalloc(Ctx *c, size_t sz) {
    void *p = malloc(sz);
    if (!p)
        longjmp(c->bdd.jb, FD_PATH_NOMEM);
    return p;
}

static void *ctx_xrealloc(Ctx *c, void *p, size_t sz) {
    void *q = realloc(p, sz);
    if (!q)
        longjmp(c->bdd.jb, FD_PATH_NOMEM);
    return q;
}

static void *ctx_xcalloc(Ctx *c, size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p)
        longjmp(c->bdd.jb, FD_PATH_NOMEM);
    return p;
}

static void fail_at(Ctx *c, int status, size_t off) {
    c->error_offset = off;
    longjmp(c->bdd.jb, status);
}

static void push_incoming(Ctx *c, int blk, int pc, int pred) {
    Block *d = &c->blocks[blk];
    if (d->nin == d->in_cap) {
        size_t nc = d->in_cap ? d->in_cap * 2 : 4;
        d->incoming = ctx_xrealloc(c, d->incoming,
                                   nc * sizeof(*d->incoming));
        d->in_cap = nc;
    }
    d->incoming[d->nin].pc = pc;
    d->incoming[d->nin].pred = pred;
    d->nin++;
}

/* ----------------------------------------------------------------------- */
/* Decode + structural validation                                          */
/* ----------------------------------------------------------------------- */

static void classify_instr(Ctx *c, size_t ii) {
    Instr *it = &c->instrs[ii];
    FdInstr *ins = &it->ins;
    FdInstrType t = FD_TYPE(ins);

    if (has_memory_operand(ins))
        fail_at(c, FD_PATH_UNSUPPORTED, it->off);
    if (!is_supported_type(t))
        fail_at(c, FD_PATH_UNSUPPORTED, it->off);

    it->cond = cc_of_type(t);
    it->af_var = -1;

    switch (t) {
    case FDI_RET:
        if (FD_OP_TYPE(ins, 0) != FD_OT_NONE)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        it->kind = TK_RET;
        it->is_terminal = true;
        return;
    case FDI_JMP:
        if (FD_OP_TYPE(ins, 0) != FD_OT_OFF)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        it->kind = TK_JMP;
        it->is_terminal = true;
        return;
    case FDI_JA: case FDI_JBE: case FDI_JC: case FDI_JG:
    case FDI_JGE: case FDI_JL: case FDI_JLE: case FDI_JNC:
    case FDI_JNO: case FDI_JNP: case FDI_JNS: case FDI_JNZ:
    case FDI_JO: case FDI_JP: case FDI_JS: case FDI_JZ:
        if (FD_OP_TYPE(ins, 0) != FD_OT_OFF || it->cond < 0)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        it->kind = TK_JCC;
        it->is_terminal = true;
        return;
    default:
        break;
    }

    switch (t) {
    case FDI_NOP:
    case FDI_CLC:
    case FDI_STC:
    case FDI_CMC:
    case FDI_LAHF:
    case FDI_SAHF:
        return;
    case FDI_INC:
    case FDI_DEC:
        if (FD_OP_TYPE(ins, 0) != FD_OT_REG)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        return;
    case FDI_MOV:
    case FDI_MOVABS:
        if (FD_OP_TYPE(ins, 0) != FD_OT_REG ||
            (FD_OP_TYPE(ins, 1) != FD_OT_REG &&
             FD_OP_TYPE(ins, 1) != FD_OT_IMM))
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        return;
    case FDI_MOVZX:
        if (FD_OP_TYPE(ins, 0) != FD_OT_REG ||
            FD_OP_TYPE(ins, 1) != FD_OT_REG)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        return;
    case FDI_SETA: case FDI_SETBE: case FDI_SETC: case FDI_SETG:
    case FDI_SETGE: case FDI_SETL: case FDI_SETLE: case FDI_SETNC:
    case FDI_SETNO: case FDI_SETNP: case FDI_SETNS: case FDI_SETNZ:
    case FDI_SETO: case FDI_SETP: case FDI_SETS: case FDI_SETZ:
        if (FD_OP_TYPE(ins, 0) != FD_OT_REG ||
            FD_OP_SIZELG(ins, 0) != 0)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        return;
    case FDI_CMOVA: case FDI_CMOVBE: case FDI_CMOVC: case FDI_CMOVG:
    case FDI_CMOVGE: case FDI_CMOVL: case FDI_CMOVLE: case FDI_CMOVNC:
    case FDI_CMOVNO: case FDI_CMOVNP: case FDI_CMOVNS: case FDI_CMOVNZ:
    case FDI_CMOVO: case FDI_CMOVP: case FDI_CMOVS: case FDI_CMOVZ:
        if (FD_OP_TYPE(ins, 0) != FD_OT_REG ||
            FD_OP_TYPE(ins, 1) != FD_OT_REG)
            fail_at(c, FD_PATH_UNSUPPORTED, it->off);
        return;
    default:
        break;
    }

    /* Binary ALU / logical instructions. */
    if (FD_OP_TYPE(ins, 0) != FD_OT_REG ||
        (FD_OP_TYPE(ins, 1) != FD_OT_REG &&
         FD_OP_TYPE(ins, 1) != FD_OT_IMM))
        fail_at(c, FD_PATH_UNSUPPORTED, it->off);

    if (t == FDI_AND || t == FDI_OR || t == FDI_XOR || t == FDI_TEST)
        it->af_var = -2;   /* logical site; rank assigned after layout */
}

static int64_t branch_target(const Instr *it) {
    const FdInstr *ins = &it->ins;
    return (int64_t)it->off + (int64_t)FD_SIZE(ins) +
           (int64_t)FD_OP_IMM(ins, 0);
}

static void decode_partition(Ctx *c) {
    size_t off = 0;
    while (off < c->len) {
        if (c->ninstr == c->icap) {
            c->icap = c->icap ? c->icap * 2 : 32;
            c->instrs = ctx_xrealloc(c, c->instrs,
                                     c->icap * sizeof(*c->instrs));
        }
        Instr *it = &c->instrs[c->ninstr];
        memset(it, 0, sizeof(*it));
        it->af_var = -1;
        it->cond = -1;
        it->cond_bdd = -1;
        int r = fd_decode(c->code + off, c->len - off, 64, 0, &it->ins);
        if (r <= 0)
            fail_at(c, FD_PATH_DECODE, off);
        it->off = off;
        off += (size_t)r;
        c->ninstr++;
    }
}

static void build_blocks(Ctx *c) {
    c->leader = ctx_xmalloc(c, c->len * sizeof(*c->leader));
    c->is_boundary = ctx_xmalloc(c, c->len * sizeof(*c->is_boundary));
    memset(c->leader, -1, c->len * sizeof(*c->leader));
    memset(c->is_boundary, 0, c->len * sizeof(*c->is_boundary));
    c->leader[0] = 0;

    /* Mark leaders: entry, the instruction following any terminator (a
     * fresh block even when unreachable), and every jump target. */
    for (size_t i = 0; i < c->ninstr; i++) {
        Instr *it = &c->instrs[i];
        size_t next = it->off + FD_SIZE(&it->ins);
        if (it->is_terminal) {
            if (next < c->len)
                c->leader[next] = 0;
            if (it->kind == TK_JCC || it->kind == TK_JMP) {
                int64_t t = branch_target(it);
                if (t < 0 || (uint64_t)t >= c->len)
                    fail_at(c, FD_PATH_INVALID, it->off);
                c->leader[(size_t)t] = 0;
            }
        } else if (next >= c->len) {
            fail_at(c, FD_PATH_INVALID, it->off);
        }
    }

    /* Every leader must coincide with an instruction boundary. */
    for (size_t i = 0; i < c->ninstr; i++)
        c->is_boundary[c->instrs[i].off] = true;
    for (size_t b = 0; b < c->len; b++) {
        if (c->leader[b] == 0 && !c->is_boundary[b])
            fail_at(c, FD_PATH_INVALID, b);
    }

    /* Create blocks, replacing leader markers with block ids. */
    c->instr_block = ctx_xmalloc(c, c->ninstr * sizeof(*c->instr_block));
    size_t bi = 0;
    for (size_t i = 0; i < c->ninstr; i++) {
        Instr *it = &c->instrs[i];
        if (c->leader[it->off] == 0) {
            if (c->nblock == c->bcap) {
                c->bcap = c->bcap ? c->bcap * 2 : 16;
                c->blocks = ctx_xrealloc(c, c->blocks,
                                         c->bcap * sizeof(*c->blocks));
            }
            Block *blk = &c->blocks[c->nblock];
            memset(blk, 0, sizeof(*blk));
            blk->succ[0] = blk->succ[1] = -1;
            blk->first = blk->last = i;
            c->leader[it->off] = (int)c->nblock;
            bi = c->nblock;
            c->nblock++;
        }
        c->blocks[bi].last = i;
        c->instr_block[i] = (int)bi;
    }

    /* Resolve successors. */
    for (size_t k = 0; k < c->nblock; k++) {
        Block *blk = &c->blocks[k];
        Instr *last = &c->instrs[blk->last];
        size_t next = last->off + FD_SIZE(&last->ins);
        if (last->kind == TK_JCC) {
            blk->succ[0] = c->leader[next];
            blk->succ[1] = c->leader[(size_t)branch_target(last)];
            if (blk->succ[0] < 0 || blk->succ[1] < 0)
                fail_at(c, FD_PATH_INVALID, last->off);
        } else if (last->kind == TK_JMP) {
            blk->succ[0] = c->leader[(size_t)branch_target(last)];
            if (blk->succ[0] < 0)
                fail_at(c, FD_PATH_INVALID, last->off);
        } else if (last->kind == TK_RET) {
            blk->succ[0] = blk->succ[1] = -1;
        } else {
            /* Ordinary fallthrough into the next leader. */
            if (next >= c->len || c->leader[next] < 0)
                fail_at(c, FD_PATH_INVALID, last->off);
            blk->succ[0] = c->leader[next];
        }
    }
}

static void dfs_acyclic(Ctx *c, int b, uint8_t *color, size_t *back_off) {
    color[b] = 1;
    for (int j = 0; j < 2; j++) {
        int s = c->blocks[b].succ[j];
        if (s < 0)
            continue;
        if (color[s] == 1) {
            *back_off = c->instrs[c->blocks[b].last].off;
            return;
        }
        if (color[s] == 0)
            dfs_acyclic(c, s, color, back_off);
        if (*back_off != SIZE_MAX)
            return;
    }
    color[b] = 2;
}

static void dfs_topo(Ctx *c, int b, uint8_t *seen, int *order,
                     size_t *n) {
    seen[b] = 1;
    for (int j = 0; j < 2; j++) {
        int s = c->blocks[b].succ[j];
        if (s >= 0 && !seen[s])
            dfs_topo(c, s, seen, order, n);
    }
    order[(*n)++] = b;
}

/* ----------------------------------------------------------------------- */
/* Symbolic execution                                                      */
/* ----------------------------------------------------------------------- */

static SymState make_entry_state(Ctx *c) {
    Bdd *b = &c->bdd;
    SymState s;
    memset(&s, 0, sizeof(s));
    s.pc = BDD_TRUE;
    for (unsigned r = 0; r < 16; r++) {
        for (unsigned bit = 0; bit < 64; bit++) {
            if ((c->input->known_mask[r] >> bit) & 1) {
                s.regs[r][bit] =
                    ((c->input->value[r] >> bit) & 1) ? BDD_TRUE : BDD_FALSE;
            } else {
                s.regs[r][bit] = bdd_lit(b, reg_var(b, r, bit));
            }
        }
    }
    for (unsigned f = 0; f < 6; f++) {
        if ((c->input->flags_known >> f) & 1) {
            s.fl[f] = ((c->input->flags_value >> f) & 1) ? BDD_TRUE
                                                          : BDD_FALSE;
        } else {
            s.fl[f] = bdd_lit(b, flag_var(b, f));
        }
    }
    return s;
}

static void exec_instr(Ctx *c, SymState *s, const Instr *it) {
    Bdd *b = &c->bdd;
    const FdInstr *ins = &it->ins;
    switch (FD_TYPE(ins)) {
    case FDI_NOP:
        break;
    case FDI_MOV:
    case FDI_MOVABS:
        do_mov(s, it);
        break;
    case FDI_MOVZX:
        do_movzx(s, it);
        break;
    case FDI_ADD:
        do_arith(b, s, it, false, false, true);
        break;
    case FDI_ADC:
        do_arith(b, s, it, false, true, true);
        break;
    case FDI_SUB:
        do_arith(b, s, it, true, false, true);
        break;
    case FDI_SBB:
        do_arith(b, s, it, true, true, true);
        break;
    case FDI_CMP:
        do_arith(b, s, it, true, false, false);
        break;
    case FDI_INC:
        do_arith(b, s, it, false, false, true);
        break;
    case FDI_DEC:
        do_arith(b, s, it, true, false, true);
        break;
    case FDI_AND:
    case FDI_OR:
    case FDI_XOR:
    case FDI_TEST:
        do_logic(b, s, it);
        break;
    case FDI_CLC:
        s->fl[0] = BDD_FALSE;
        break;
    case FDI_STC:
        s->fl[0] = BDD_TRUE;
        break;
    case FDI_CMC:
        s->fl[0] = bdd_not(b, s->fl[0]);
        break;
    case FDI_LAHF:
        do_lahf(s);
        break;
    case FDI_SAHF:
        do_sahf(s);
        break;
    case FDI_SETA: case FDI_SETBE: case FDI_SETC: case FDI_SETG:
    case FDI_SETGE: case FDI_SETL: case FDI_SETLE: case FDI_SETNC:
    case FDI_SETNO: case FDI_SETNP: case FDI_SETNS: case FDI_SETNZ:
    case FDI_SETO: case FDI_SETP: case FDI_SETS: case FDI_SETZ:
        do_setcc(b, s, it);
        break;
    case FDI_CMOVA: case FDI_CMOVBE: case FDI_CMOVC: case FDI_CMOVG:
    case FDI_CMOVGE: case FDI_CMOVL: case FDI_CMOVLE: case FDI_CMOVNC:
    case FDI_CMOVNO: case FDI_CMOVNP: case FDI_CMOVNS: case FDI_CMOVNZ:
    case FDI_CMOVO: case FDI_CMOVP: case FDI_CMOVS: case FDI_CMOVZ:
        do_cmovcc(b, s, it);
        break;
    default:
        break;
    }
}

/* Merge every incoming edge of a block.  Guards are mutually exclusive
 * path conditions; fresh selector variables keep predecessor data tied to
 * the guard that selected it. */
static SymState merge_state(Ctx *c, int blk) {
    Bdd *b = &c->bdd;
    Block *d = &c->blocks[blk];
    SymState out;
    if (d->nin == 0) {
        memset(&out, 0, sizeof(out));
        return out;
    }

    const EdgeIn *e0 = &d->incoming[0];
    out = (e0->pred < 0) ? c->entry_state : c->block_state[e0->pred];
    out.pc = e0->pc;

    for (size_t j = 1; j < d->nin; j++) {
        const EdgeIn *ej = &d->incoming[j];
        const SymState *sj =
            (ej->pred < 0) ? &c->entry_state : &c->block_state[ej->pred];
        int sel = bdd_new_selector(b);
        int guard = bdd_and(b, sel, ej->pc);
        int rest = bdd_and(b, bdd_not(b, sel), out.pc);
        int mpc = bdd_or(b, guard, rest);
        for (unsigned r = 0; r < 16; r++) {
            for (unsigned bit = 0; bit < 64; bit++)
                out.regs[r][bit] =
                    bdd_ite(b, sel, sj->regs[r][bit], out.regs[r][bit]);
        }
        for (unsigned f = 0; f < 6; f++)
            out.fl[f] = bdd_ite(b, sel, sj->fl[f], out.fl[f]);
        out.pc = mpc;
    }
    return out;
}

static void analyze(Ctx *c) {
    size_t n = c->nblock;
    uint8_t *seen = ctx_xcalloc(c, n, sizeof(*seen));
    int *order = ctx_xmalloc(c, n * sizeof(*order));
    size_t nord = 0;
    dfs_topo(c, 0, seen, order, &nord);

    /* Reverse postorder: every reachable predecessor runs first. */
    int *full_order = ctx_xmalloc(c, c->nblock * sizeof(*full_order));
    size_t nfull = 0;
    for (size_t i = nord; i > 0; i--)
        full_order[nfull++] = order[i - 1];
    for (size_t k = 0; k < c->nblock; k++) {
        if (!seen[k])
            full_order[nfull++] = (int)k;
    }

    c->block_state = ctx_xmalloc(c, n * sizeof(*c->block_state));
    c->entry_state = make_entry_state(c);
    push_incoming(c, 0, BDD_TRUE, -1);

    for (size_t oi = 0; oi < nfull; oi++) {
        int bi = full_order[oi];
        Block *blk = &c->blocks[bi];
        SymState s = merge_state(c, bi);

        for (size_t ii = blk->first; ii <= blk->last; ii++) {
            Instr *it = &c->instrs[ii];
            if (it->kind == TK_JCC)
                it->cond_bdd = eval_cc(&c->bdd, it->cond, s.fl);
            exec_instr(c, &s, it);
        }
        c->block_state[bi] = s;

        Instr *last = &c->instrs[blk->last];
        if (last->kind == TK_JCC) {
            int cond = last->cond_bdd;
            int take = bdd_and(&c->bdd, s.pc, cond);
            int fall = bdd_and(&c->bdd, s.pc, bdd_not(&c->bdd, cond));
            push_incoming(c, blk->succ[0], fall, bi);
            push_incoming(c, blk->succ[1], take, bi);
        } else if (last->kind == TK_JMP) {
            push_incoming(c, blk->succ[0], s.pc, bi);
        } else if (blk->succ[0] >= 0) {
            /* Sequential fallthrough into the next block. */
            push_incoming(c, blk->succ[0], s.pc, bi);
        }
    }

    free(seen);
    free(order);
    free(full_order);
}

/* ----------------------------------------------------------------------- */
/* Witness construction                                                    */
/* ----------------------------------------------------------------------- */

static FdPathChoice *build_witness(Ctx *c, int edge_pc, int src_block,
                                   int taken_side, size_t *nch_out) {
    Bdd *b = &c->bdd;
    uint8_t *assign = ctx_xcalloc(c, b->nvars, sizeof(*assign));
    bdd_sat(b, edge_pc, assign);

    for (unsigned r = 0; r < 16; r++) {
        uint64_t v = 0;
        for (unsigned bit = 0; bit < 64; bit++) {
            if (assign[reg_var(b, r, bit)])
                v |= (uint64_t)1 << bit;
        }
        /* Known entry bits were constants, not variables; restore them. */
        v = (v & ~c->input->known_mask[r]) |
            (c->input->value[r] & c->input->known_mask[r]);
        c->edges[c->edge_count].witness.entry[r] = v;
    }
    uint8_t fv = 0;
    for (unsigned f = 0; f < 6; f++) {
        if (assign[flag_var(b, f)])
            fv |= (uint8_t)(1u << f);
    }
    fv = (uint8_t)((fv & ~c->input->flags_known) |
                   (c->input->flags_value & c->input->flags_known));
    c->edges[c->edge_count].witness.entry_flags = fv;

    size_t cap = c->ninstr + 1;
    FdPathChoice *ch = ctx_xmalloc(c, cap * sizeof(*ch));
    size_t nch = 0;

    /* Replay the selected route through the CFG to collect AF choices in
     * execution order.  Block successors (not raw instructions) drive the
     * walk, including ordinary fallthrough blocks. */
    int bi = 0;
    for (;;) {
        Block *blk = &c->blocks[bi];
        bool done = false;
        for (size_t ii = blk->first; ii <= blk->last; ii++) {
            Instr *it = &c->instrs[ii];
            if (it->af_var >= 0) {
                ch[nch].offset = it->off;
                ch[nch].af = (uint8_t)assign[it->af_var];
                nch++;
            }
            if (it->kind == TK_JCC) {
                int v = bdd_eval(b, it->cond_bdd, assign);
                if (bi == src_block) {
                    /* The edge path condition pins this direction. */
                    if (v != taken_side)
                        longjmp(b->jb, FD_PATH_NOMEM);
                    done = true;
                    break;
                }
            }
        }
        if (done)
            break;

        Instr *last = &c->instrs[blk->last];
        int next_blk;
        if (last->kind == TK_JCC) {
            int v = bdd_eval(b, last->cond_bdd, assign);
            next_blk = blk->succ[v ? 1 : 0];
        } else if (last->kind == TK_JMP) {
            next_blk = blk->succ[0];
        } else if (blk->succ[0] >= 0) {
            /* Ordinary fallthrough into the next block. */
            next_blk = blk->succ[0];
        } else {
            /* RET reached without passing src_block: the edge path
             * condition cannot be satisfied by this assignment. */
            longjmp(b->jb, FD_PATH_NOMEM);
        }
        bi = next_blk;
    }

    free(assign);
    *nch_out = nch;
    return ch;
}

/* ----------------------------------------------------------------------- */
/* Public entry point                                                      */
/* ----------------------------------------------------------------------- */

static void ctx_free(Ctx *c) {
    free(c->instrs);
    free(c->instr_block);
    if (c->blocks) {
        for (size_t k = 0; k < c->nblock; k++)
            free(c->blocks[k].incoming);
        free(c->blocks);
    }
    free(c->leader);
    free(c->is_boundary);
    free(c->block_state);
    if (c->edges) {
        for (size_t i = 0; i < c->edge_count; i++)
            free(c->edges[i].witness.choices);
        free(c->edges);
    }
    bdd_free(&c->bdd);
}

FdPathStatus fd_path_analyze(const uint8_t *code, size_t len,
                             const FdPathInput *input, size_t node_limit,
                             FdPathReport *report) {
    if (!code || len == 0 || !input || !report || node_limit == 0)
        return FD_PATH_INVALID;
    if (input->flags_known & ~0x3fu || input->flags_value & ~0x3fu) {
        /* Argument errors carry no byte position. */
        memset(report, 0, sizeof(*report));
        report->error_offset = SIZE_MAX;
        return FD_PATH_INVALID;
    }

    Ctx c;
    memset(&c, 0, sizeof(c));
    c.error_offset = SIZE_MAX;
    c.code = code;
    c.len = len;
    c.input = input;

    int status = setjmp(c.bdd.jb);
    if (status != 0) {
        size_t off = c.error_offset;
        ctx_free(&c);
        memset(report, 0, sizeof(*report));
        report->error_offset = off;
        return (FdPathStatus)status;
    }

    bdd_init(&c.bdd, node_limit);

    /* Phase 1: full linear decode; unreachable instructions are covered. */
    decode_partition(&c);

    /* Classify instruction kinds and mark logical (free-AF) sites, but do
     * not allocate BDD variables yet: the selector band width depends on
     * the final join structure. */
    for (size_t i = 0; i < c.ninstr; i++)
        classify_instr(&c, i);

    /* Phase 2: blocks, boundary checks, successors, acyclicity. */
    build_blocks(&c);

    size_t back_off = SIZE_MAX;
    uint8_t *color = ctx_xcalloc(&c, c.nblock, sizeof(*color));
    dfs_acyclic(&c, 0, color, &back_off);
    free(color);
    if (back_off != SIZE_MAX)
        fail_at(&c, FD_PATH_UNSUPPORTED, back_off);

    /* One selector per incoming edge beyond the first at every join.  The
     * incoming arrays are populated only during symbolic execution, so
     * count predecessor edges structurally from the successor lists. */
    size_t *pred_count = ctx_xcalloc(&c, c.nblock, sizeof(*pred_count));
    pred_count[0] = 1; /* synthetic entry edge */
    for (size_t k = 0; k < c.nblock; k++) {
        for (int j = 0; j < 2; j++) {
            int s = c.blocks[k].succ[j];
            if (s >= 0)
                pred_count[s]++;
        }
    }
    uint32_t nselectors = 0;
    for (size_t k = 0; k < c.nblock; k++) {
        if (pred_count[k] > 1)
            nselectors += (uint32_t)pred_count[k] - 1;
    }
    free(pred_count);
    c.bdd.sel_count = 0;
    c.bdd.var_base = nselectors;

    /* Assign free-AF ranks above the entry band. */
    uint32_t afk = 0;
    for (size_t i = 0; i < c.ninstr; i++) {
        if (c.instrs[i].af_var == -2)
            c.instrs[i].af_var =
                (int)(c.bdd.var_base + FIRST_AF_OFFSET + afk++);
    }
    c.bdd.nvars = c.bdd.var_base + FIRST_AF_OFFSET + afk;

    /* Phase 3: shared symbolic execution. */
    analyze(&c);

    /* Phase 4: emit one taken and one fallthrough edge per Jcc site. */
    size_t njcc = 0;
    for (size_t i = 0; i < c.ninstr; i++) {
        if (c.instrs[i].kind == TK_JCC)
            njcc++;
    }
    c.edges = ctx_xmalloc(&c, (2 * njcc + 1) * sizeof(*c.edges));

    /* Iterate Jcc sites by source offset so report order holds even when
     * an acyclic branch jumps backwards. */
    for (size_t i = 0; i < c.ninstr; i++) {
        Instr *last = &c.instrs[i];
        if (last->kind != TK_JCC)
            continue;
        int k = c.instr_block[i];
        int cond = last->cond_bdd;
        int take = bdd_and(&c.bdd, c.block_state[k].pc, cond);
        int fall = bdd_and(&c.bdd, c.block_state[k].pc,
                           bdd_not(&c.bdd, cond));
        size_t fall_dst = last->off + FD_SIZE(&last->ins);
        size_t take_dst = (size_t)branch_target(last);
        int pcs[2] = {fall, take};
        size_t dsts[2] = {fall_dst, take_dst};
        for (int side = 0; side < 2; side++) {
            FdPathEdge *e = &c.edges[c.edge_count];
            memset(e, 0, sizeof(*e));
            e->source = last->off;
            e->destination = dsts[side];
            e->taken = (uint8_t)side;
            e->feasible = 0;
            if (pcs[side] != BDD_FALSE) {
                e->feasible = 1;
                size_t nch;
                e->witness.choices =
                    build_witness(&c, pcs[side], k, side, &nch);
                e->witness.choice_count = nch;
            }
            c.edge_count++;
        }
    }

    /* Hand ownership of the edge array to the report. */
    FdPathEdge *edges = c.edges;
    size_t edge_count = c.edge_count;
    c.edges = NULL;
    c.edge_count = 0;
    ctx_free(&c);

    report->edges = edges;
    report->edge_count = edge_count;
    report->error_offset = SIZE_MAX;
    return FD_PATH_OK;
}

void fd_path_free(FdPathReport *report) {
    if (!report)
        return;
    if (report->edges) {
        for (size_t i = 0; i < report->edge_count; i++)
            free(report->edges[i].witness.choices);
        free(report->edges);
    }
    memset(report, 0, sizeof(*report));
}
