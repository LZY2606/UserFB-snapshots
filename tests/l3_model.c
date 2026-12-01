/* Independent Layer III spectral-path model for the contract tests.
 *
 * This file deliberately does NOT include minimp3.h and never calls the
 * production bit reader, scalefactor decoder or stereo processor. It has its
 * own MSB-first bit cursor, its own scalefactor partition planner and its own
 * double-precision quarter-power dequantization. Only the scalefactor band
 * width tables are reused as format constants.
 */
#include "l3_model.h"
#include <math.h>
#include <string.h>

const uint8_t l3m_scf_long[8][23] = {
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 12,12,12,12,12,12,16,20,24,28,32,40,48,56,64,76,90,2,2,2,2,2,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,18,22,26,32,38,46,54,62,70,76,36,0 },
    { 6,6,6,6,6,6,8,10,12,14,16,20,24,28,32,38,46,52,60,68,58,54,0 },
    { 4,4,4,4,4,4,6,6,8,8,10,12,16,20,24,28,34,42,50,54,76,158,0 },
    { 4,4,4,4,4,4,6,6,6,8,10,12,16,18,22,28,34,40,46,54,54,192,0 },
    { 4,4,4,4,4,4,6,6,8,10,12,16,20,24,30,38,46,56,68,84,102,26,0 }
};

const uint8_t l3m_scf_short[8][40] = {
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 8,8,8,8,8,8,8,8,8,12,12,12,16,16,16,20,20,20,24,24,24,28,28,28,36,36,36,2,2,2,2,2,2,2,2,2,26,26,26,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,6,6,6,8,8,8,10,10,10,14,14,14,18,18,18,26,26,26,32,32,32,42,42,42,18,18,18,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,32,32,32,44,44,44,12,12,12,0 },
    { 4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,24,24,24,30,30,30,40,40,40,18,18,18,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,10,10,10,12,12,12,14,14,14,18,18,18,22,22,22,30,30,30,56,56,56,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,6,6,6,10,10,10,12,12,12,14,14,14,16,16,16,20,20,20,26,26,26,66,66,66,0 },
    { 4,4,4,4,4,4,4,4,4,4,4,4,6,6,6,8,8,8,12,12,12,16,16,16,20,20,20,26,26,26,34,34,34,42,42,42,12,12,12,0 }
};

/* scalefactor partition counts per block shape; indexed [row][set*4+i] where
   row = !!n_short + !n_long and the set offset comes from the MPEG-2 loop */
static const uint8_t g_parts[3][28] = {
    { 6,5,5, 5,6,5,5,5,6,5, 7,3,11,10,0,0, 7, 7, 7,0, 6, 6,6,3, 8, 8,5,0 },
    { 8,9,6,12,6,9,9,9,6,9,12,6,15,18,0,0, 6,15,12,0, 6,12,9,6, 6,18,9,0 },
    { 9,9,6,12,9,9,9,9,9,9,12,6,18,18,0,0,12,12,12,0,12, 9,9,6,15,12,9,0 }
};
static const uint8_t g_mod[24] = { 5,5,4,4,5,5,4,1,4,3,1,1,5,6,6,1,4,4,4,1,4,3,1,1 };
static const uint8_t g_scfc[16] = { 0,1,2,3,12,5,6,7,9,10,11,13,14,15,18,19 };
static const uint8_t g_preamp[10] = { 1,1,1,1,2,2,3,3,3,2 };
static const double g_pan[14] = {
    0,1,0.21132487,0.78867513,0.36602540,0.63397460,0.5,0.5,
    0.63397460,0.36602540,0.78867513,0.21132487,1,0
};

uint32_t l3m_get_bits(const uint8_t *buf, long *pos, int n)
{
    uint32_t v = 0;
    long p = *pos;
    while (n-- > 0)
    {
        v = (v << 1) | (uint32_t)((buf[p >> 3] >> (7 - (p & 7))) & 1);
        p++;
    }
    *pos = p;
    return v;
}

void l3m_put_bits(uint8_t *buf, long *pos, uint32_t v, int n)
{
    long p = *pos;
    while (n-- > 0)
    {
        if ((v >> n) & 1u)
            buf[p >> 3] |= (uint8_t)(1u << (7 - (p & 7)));
        p++;
    }
    *pos = p;
}

int l3m_ngranules(const l3m_frame_t *f)
{
    return f->version == L3M_MPEG1 ? 2 : 1;
}

int l3m_nchannels(const l3m_frame_t *f)
{
    return f->mode == 3 ? 1 : 2;
}

int l3m_bitrate_kbps(const l3m_frame_t *f)
{
    static const int m1[15] = { 0,32,40,48,56,64,80,96,112,128,160,192,224,256,320 };
    static const int m2[15] = { 0,8,16,24,32,40,48,56,64,80,96,112,128,144,160 };
    if (f->bitrate_index < 1 || f->bitrate_index > 14)
        return 0;
    return (f->version == L3M_MPEG1 ? m1 : m2)[f->bitrate_index];
}

int l3m_sample_rate_hz(const l3m_frame_t *f)
{
    static const int hz[3] = { 44100, 48000, 32000 };
    int r = hz[f->sr_field & 3];
    if (f->version != L3M_MPEG1)
        r >>= 1;
    if (f->version == L3M_MPEG25)
        r >>= 1;
    return r;
}

int l3m_frame_bytes(const l3m_frame_t *f)
{
    int samples = f->version == L3M_MPEG1 ? 1152 : 576;
    return samples*l3m_bitrate_kbps(f)*125/l3m_sample_rate_hz(f) + (f->padding ? 1 : 0);
}

int l3m_side_info_bits(const l3m_frame_t *f)
{
    int nch = l3m_nchannels(f), ngr = l3m_ngranules(f), igr, ch, bits;
    int mpeg1 = f->version == L3M_MPEG1;
    bits = mpeg1 ? 9 + 7 + ngr*nch : 8 + nch;
    for (igr = 0; igr < ngr; igr++)
    {
        for (ch = 0; ch < nch; ch++)
        {
            const l3m_gr_t *g = &f->gr[igr][ch];
            bits += 12 + 9 + 8 + (mpeg1 ? 4 : 9) + 1;
            bits += g->block_type ? 2 + 1 + 10 + 9 : 15 + 4 + 3;
            bits += (mpeg1 ? 1 : 0) + 1 + 1;
        }
    }
    return bits;
}

static int sr_index(const l3m_frame_t *f)
{
    int idx = f->sr_field + ((f->version == L3M_MPEG1) + (f->version != L3M_MPEG25))*3;
    return idx - (idx != 0);
}

const uint8_t *l3m_sfbtab(const l3m_frame_t *f, int igr, int ch, int *n_long, int *n_short)
{
    const l3m_gr_t *g = &f->gr[igr][ch];
    if (g->block_type == L3M_SHORT)
    {
        *n_long = 0;
        *n_short = 39;
        return l3m_scf_short[sr_index(f)];
    }
    *n_long = 22;
    *n_short = 0;
    return l3m_scf_long[sr_index(f)];
}

void l3m_scf_plan(const l3m_frame_t *f, int igr, int ch, int size[4], int count[4])
{
    int n_long = 0, n_short = 0, row, i;
    const uint8_t *base;
    const l3m_gr_t *g = &f->gr[igr][ch];
    l3m_sfbtab(f, igr, ch, &n_long, &n_short);
    row = !!n_short + !n_long;
    if (f->version == L3M_MPEG1)
    {
        int part = g_scfc[g->scalefac_compress & 15];
        size[1] = size[0] = (uint8_t)(part >> 2);
        size[3] = size[2] = (uint8_t)(part & 3);
        base = g_parts[row];
    } else
    {
        int ist = (f->mode_ext & 1) && ch;
        int sfc = g->scalefac_compress >> ist;
        int k, modprod = 1;
        for (k = ist*3*4; sfc >= 0; sfc -= modprod, k += 4)
        {
            for (modprod = 1, i = 3; i >= 0; i--)
            {
                size[i] = (uint8_t)(sfc/modprod % g_mod[k + i]);
                modprod *= g_mod[k + i];
            }
        }
        base = g_parts[row] + k;
    }
    for (i = 0; i < 4; i++)
        count[i] = base[i];
}

/* Effective per-granule/channel scfsi, replicating the side-info extraction
   order (granule 0 sees the shifted private bits, granule 1 the real field)
   and the short-block masking. MPEG-2 never reuses (-16). */
static void eff_scfsi(const l3m_frame_t *f, int eff[2][2])
{
    int igr, ch, nch = l3m_nchannels(f);
    if (f->version == L3M_MPEG1)
    {
        unsigned v;
        if (nch == 2)
            v = ((unsigned)f->private_bits << 8) | ((unsigned)(f->scfsi_ch[0] & 15) << 4) | (unsigned)(f->scfsi_ch[1] & 15);
        else
            v = ((unsigned)f->private_bits << 4) | (unsigned)(f->scfsi_ch[0] & 15);
        for (igr = 0; igr < 2; igr++)
        {
            for (ch = 0; ch < nch; ch++)
            {
                if (nch == 1)
                    v <<= 4;
                if (f->gr[igr][ch].block_type == L3M_SHORT)
                    v &= 0x0F0F;
                eff[igr][ch] = (int)((v >> 12) & 15);
                v <<= 4;
            }
        }
    } else
    {
        eff[0][0] = eff[0][1] = eff[1][0] = eff[1][1] = -16;
    }
}

int l3m_emit_maindata(l3m_frame_t *f, uint8_t *logical, int cap)
{
    int ngr = l3m_ngranules(f), nch = l3m_nchannels(f), igr, ch;
    int eff[2][2];
    long pos = 0;
    if (nch != 2)
        return -1;
    memset(logical, 0, (size_t)cap);
    eff_scfsi(f, eff);
    for (igr = 0; igr < ngr; igr++)
    {
        for (ch = 0; ch < nch; ch++)
        {
            l3m_gr_t *g = &f->gr[igr][ch];
            int size[4], count[4], p, k, idx = 0, i;
            int scfsi = eff[igr][ch];
            long start = pos;
            l3m_scf_plan(f, igr, ch, size, count);
            for (p = 0; p < 4 && count[p]; p++, scfsi <<= 1)
            {
                if (scfsi & 8 || !size[p])
                {
                    idx += count[p];
                    continue;
                }
                for (k = 0; k < count[p]; k++, idx++)
                {
                    if (g->scf[idx] >= (1 << size[p]))
                        return -2;
                    l3m_put_bits(logical, &pos, g->scf[idx], size[p]);
                }
            }
            /* big values, huffman table 1: (1,1)=000,(0,1)=001,(1,0)=01,(0,0)=1
               plus one sign bit per nonzero value */
            for (i = 0; i < g->big_values; i++)
            {
                int a = g->coef[2*i], b = g->coef[2*i + 1];
                if (a && b)
                {
                    l3m_put_bits(logical, &pos, 0, 3);
                    l3m_put_bits(logical, &pos, (uint32_t)(a < 0), 1);
                    l3m_put_bits(logical, &pos, (uint32_t)(b < 0), 1);
                } else if (a)
                {
                    l3m_put_bits(logical, &pos, 1, 2);
                    l3m_put_bits(logical, &pos, (uint32_t)(a < 0), 1);
                } else if (b)
                {
                    l3m_put_bits(logical, &pos, 1, 3);
                    l3m_put_bits(logical, &pos, (uint32_t)(b < 0), 1);
                } else
                {
                    l3m_put_bits(logical, &pos, 1, 1);
                }
            }
            /* count1 quadruples, table 1: 0000 + four sign bits, all nonzero */
            if (g->big_values < 288)
            {
                if (!g->count1_table || (2*g->big_values) % 4)
                    return -3;
                for (i = 2*g->big_values; i < 576; i += 4)
                {
                    int s;
                    l3m_put_bits(logical, &pos, 0, 4);
                    for (s = 0; s < 4; s++)
                    {
                        if (!g->coef[i + s])
                            return -4;
                        l3m_put_bits(logical, &pos, (uint32_t)(g->coef[i + s] < 0), 1);
                    }
                }
            }
            g->part_23 = (int)(pos - start);
            if (g->part_23 >= 4096)
                return -5;
        }
    }
    pos = (pos + 7) & ~7L;
    if (pos/8 > cap)
        return -6;
    return (int)(pos/8);
}

static void emit_side_info(const l3m_frame_t *f, uint8_t *out)
{
    long pos = 0;
    int ngr = l3m_ngranules(f), nch = l3m_nchannels(f), igr, ch;
    int mpeg1 = f->version == L3M_MPEG1;
    if (mpeg1)
    {
        l3m_put_bits(out, &pos, (uint32_t)f->main_data_begin, 9);
        if (nch == 2)
            l3m_put_bits(out, &pos, ((uint32_t)f->private_bits << 8) | ((uint32_t)(f->scfsi_ch[0] & 15) << 4) | (uint32_t)(f->scfsi_ch[1] & 15), 11);
        else
            l3m_put_bits(out, &pos, ((uint32_t)f->private_bits << 4) | (uint32_t)(f->scfsi_ch[0] & 15), 9);
    } else
    {
        l3m_put_bits(out, &pos, ((uint32_t)f->main_data_begin << nch) | (uint32_t)f->private_bits, 8 + nch);
    }
    for (igr = 0; igr < ngr; igr++)
    {
        for (ch = 0; ch < nch; ch++)
        {
            const l3m_gr_t *g = &f->gr[igr][ch];
            l3m_put_bits(out, &pos, (uint32_t)g->part_23, 12);
            l3m_put_bits(out, &pos, (uint32_t)g->big_values, 9);
            l3m_put_bits(out, &pos, (uint32_t)g->global_gain, 8);
            l3m_put_bits(out, &pos, (uint32_t)g->scalefac_compress, mpeg1 ? 4 : 9);
            if (g->block_type)
            {
                l3m_put_bits(out, &pos, 1, 1);
                l3m_put_bits(out, &pos, (uint32_t)g->block_type, 2);
                l3m_put_bits(out, &pos, 0, 1); /* mixed_block_flag: out of scope */
                l3m_put_bits(out, &pos, (uint32_t)g->table_select[0], 5);
                l3m_put_bits(out, &pos, (uint32_t)g->table_select[1], 5);
                l3m_put_bits(out, &pos, (uint32_t)g->subblock_gain[0], 3);
                l3m_put_bits(out, &pos, (uint32_t)g->subblock_gain[1], 3);
                l3m_put_bits(out, &pos, (uint32_t)g->subblock_gain[2], 3);
            } else
            {
                l3m_put_bits(out, &pos, 0, 1);
                l3m_put_bits(out, &pos, (uint32_t)g->table_select[0], 5);
                l3m_put_bits(out, &pos, (uint32_t)g->table_select[1], 5);
                l3m_put_bits(out, &pos, (uint32_t)g->table_select[2], 5);
                l3m_put_bits(out, &pos, (uint32_t)g->region_count[0], 4);
                l3m_put_bits(out, &pos, (uint32_t)g->region_count[1], 3);
            }
            if (mpeg1)
                l3m_put_bits(out, &pos, (uint32_t)g->preflag, 1);
            l3m_put_bits(out, &pos, (uint32_t)g->scalefac_scale, 1);
            l3m_put_bits(out, &pos, (uint32_t)g->count1_table, 1);
        }
    }
}

int l3m_build_frame(l3m_frame_t *f, const uint8_t *logical, int logical_bytes,
                    const uint8_t *lend, int lend_len, uint8_t *out, int cap)
{
    int fb = l3m_frame_bytes(f);
    int side = l3m_side_info_bits(f)/8;
    int area = fb - 4 - side;
    int own = logical_bytes - f->main_data_begin;
    int garbage = area - own - lend_len;
    int j;
    if (l3m_nchannels(f) != 2)
        return -1;
    if (l3m_side_info_bits(f) % 8)
        return -2;
    if (own < 0 || garbage < 0 || fb > cap || area < 0)
        return -3;
    if (garbage + lend_len > 511)
        return -4;
    if (lend_len && garbage < 1)
        return -5; /* a borrow with no garbage gap could not catch a wrong offset */
    out[0] = 0xFF;
    out[1] = (uint8_t)(f->version == L3M_MPEG1 ? 0xFB : f->version == L3M_MPEG2 ? 0xF3 : 0xE3);
    out[2] = (uint8_t)((f->bitrate_index << 4) | (f->sr_field << 2) | (f->padding << 1));
    out[3] = (uint8_t)((f->mode << 6) | (f->mode_ext << 4));
    memset(out + 4, 0, (size_t)(fb - 4));
    emit_side_info(f, out + 4);
    memcpy(out + 4 + side, logical + f->main_data_begin, (size_t)own);
    for (j = 0; j < garbage; j++)
        out[4 + side + own + j] = (uint8_t)(lend_len ? (lend[j % lend_len] ^ 0xA5) : 0xA5);
    memcpy(out + 4 + side + own + garbage, lend, (size_t)lend_len);
    return fb;
}

int l3m_build_stream(l3m_frame_t *frames, int n, uint8_t *out, int cap,
                     uint8_t *logical, int *logical_len)
{
    int i, off = 0;
    for (i = 0; i < n; i++)
    {
        logical_len[i] = l3m_emit_maindata(&frames[i], logical + (size_t)i*L3M_LOGICAL_MAX, L3M_LOGICAL_MAX);
        if (logical_len[i] < 0)
            return -1;
    }
    for (i = 0; i < n; i++)
    {
        const uint8_t *lend = NULL;
        int lend_len = 0, r;
        if (i + 1 < n)
        {
            lend = logical + (size_t)(i + 1)*L3M_LOGICAL_MAX;
            lend_len = frames[i + 1].main_data_begin;
            if (lend_len > logical_len[i + 1])
                return -2;
        }
        r = l3m_build_frame(&frames[i], logical + (size_t)i*L3M_LOGICAL_MAX, logical_len[i],
                            lend, lend_len, out + off, cap - off);
        if (r < 0)
            return -10 + r;
        off += r;
    }
    return off;
}

static void add_ev(l3m_model_t *m, int igr, int ch, int kind, long pos, int nbits, int value)
{
    l3m_ev_t *e;
    if (m->n_ev >= (int)(sizeof m->ev/sizeof m->ev[0]))
        return;
    e = &m->ev[m->n_ev++];
    e->igr = igr;
    e->ch = ch;
    e->kind = kind;
    e->pos = pos;
    e->nbits = nbits;
    e->value = value;
}

void l3m_model_frame(const l3m_frame_t *f, const uint8_t *logical, l3m_model_t *m)
{
    int ngr = l3m_ngranules(f), nch = l3m_nchannels(f), igr, ch, i, k;
    int eff[2][2];
    int mpeg1 = f->version == L3M_MPEG1;
    int h3 = (f->mode << 6) | (f->mode_ext << 4);
    int i_stereo = (h3 & 0x10) != 0;
    int ms_stereo = (h3 & 0xE0) == 0x60;
    uint8_t ist_state[2][40];
    long cursor = 0;
    memset(m, 0, sizeof *m);
    memset(ist_state, 0, sizeof ist_state);
    eff_scfsi(f, eff);
    m->n_gr = ngr;
    m->n_ch = nch;
    for (igr = 0; igr < ngr; igr++)
    {
        double pre[2][576], post[2][576];
        for (ch = 0; ch < nch; ch++)
        {
            const l3m_gr_t *g = &f->gr[igr][ch];
            l3m_ch_model_t *cm = &m->gc[igr][ch];
            int size[4], count[4], n_long = 0, n_short = 0, idx = 0, p, scfsi, scf_shift;
            const uint8_t *sfb;
            uint8_t adj[40];
            int gain_exp, preflag, b, pos2;
            long start = cursor;
            l3m_scf_plan(f, igr, ch, size, count);
            sfb = l3m_sfbtab(f, igr, ch, &n_long, &n_short);
            scfsi = eff[igr][ch];
            for (p = 0; p < 4 && count[p]; p++, scfsi <<= 1)
            {
                int cnt = count[p];
                if (scfsi & 8)
                {
                    memcpy(cm->iscf + idx, ist_state[ch] + idx, (size_t)cnt);
                    add_ev(m, igr, ch, L3M_EV_REUSE, p, cnt, 0);
                } else if (!size[p])
                {
                    memset(cm->iscf + idx, 0, (size_t)cnt);
                    memset(ist_state[ch] + idx, 0, (size_t)cnt);
                    add_ev(m, igr, ch, L3M_EV_ZERO, p, cnt, 0);
                } else
                {
                    for (k = 0; k < cnt; k++)
                    {
                        long bp = cursor;
                        int v = (int)l3m_get_bits(logical, &cursor, size[p]);
                        int max_scf = (scfsi < 0) ? (1 << size[p]) - 1 : -1;
                        add_ev(m, igr, ch, L3M_EV_READ, bp, size[p], v);
                        ist_state[ch][idx + k] = (uint8_t)(v == max_scf ? 255 : v);
                        cm->iscf[idx + k] = (uint8_t)v;
                    }
                }
                idx += cnt;
            }
            cm->iscf[idx] = cm->iscf[idx + 1] = cm->iscf[idx + 2] = 0;
            cm->iscf_n = idx + 3;
            memcpy(cm->ist, ist_state[ch], sizeof cm->ist);
            /* integer adjustments, then the quarter-power dequantization */
            memcpy(adj, cm->iscf, sizeof adj);
            scf_shift = g->scalefac_scale + 1;
            if (n_short)
            {
                int sh = 3 - scf_shift;
                for (i = 0; i < n_short; i += 3)
                {
                    adj[n_long + i + 0] = (uint8_t)(adj[n_long + i + 0] + (g->subblock_gain[0] << sh));
                    adj[n_long + i + 1] = (uint8_t)(adj[n_long + i + 1] + (g->subblock_gain[1] << sh));
                    adj[n_long + i + 2] = (uint8_t)(adj[n_long + i + 2] + (g->subblock_gain[2] << sh));
                }
            } else
            {
                preflag = mpeg1 ? g->preflag : (g->scalefac_compress >= 500);
                if (preflag)
                {
                    for (i = 0; i < 10; i++)
                        adj[11 + i] = (uint8_t)(adj[11 + i] + g_preamp[i]);
                }
            }
            gain_exp = g->global_gain - 214 - (ms_stereo ? 2 : 0);
            cm->nbands = n_long + n_short;
            for (i = 0; i < cm->nbands; i++)
                cm->scf[i] = pow(2.0, 0.25*(double)(gain_exp - ((int)adj[i] << scf_shift)));
            cursor = start + g->part_23;
            pos2 = 0;
            for (b = 0; b < cm->nbands; b++)
            {
                for (k = 0; k < sfb[b]; k++, pos2++)
                    pre[ch][pos2] = (double)g->coef[pos2]*cm->scf[b];
            }
            for (; pos2 < 576; pos2++)
                pre[ch][pos2] = 0.0;
        }
        if (nch == 1)
        {
            memcpy(post[0], pre[0], sizeof post[0]);
        } else if (!i_stereo)
        {
            if (ms_stereo)
            {
                for (i = 0; i < 576; i++)
                {
                    post[0][i] = pre[0][i] + pre[1][i];
                    post[1][i] = pre[0][i] - pre[1][i];
                }
            } else
            {
                memcpy(post[0], pre[0], sizeof post[0]);
                memcpy(post[1], pre[1], sizeof post[1]);
            }
        } else
        {
            /* intensity stereo: independently find the last nonzero band per
               window inside the right channel, then apply the top-band
               inheritance and the per-band position law */
            int n_long = 0, n_short = 0, n_sfb, max_blocks, max_band[3] = { -1,-1,-1 }, b, pos2 = 0;
            const uint8_t *sfb = l3m_sfbtab(f, igr, 0, &n_long, &n_short);
            int max_pos = mpeg1 ? 7 : 64;
            int mpeg2_sh = f->gr[igr][1].scalefac_compress & 1;
            n_sfb = n_long + n_short;
            max_blocks = n_short ? 3 : 1;
            for (b = 0; b < n_sfb; b++)
            {
                for (k = 0; k < sfb[b]; k += 2)
                {
                    if (pre[1][pos2 + k] != 0.0 || pre[1][pos2 + k + 1] != 0.0)
                    {
                        max_band[b % 3] = b;
                        break;
                    }
                }
                pos2 += sfb[b];
            }
            if (n_long)
            {
                int mx = max_band[0];
                if (max_band[1] > mx) mx = max_band[1];
                if (max_band[2] > mx) mx = max_band[2];
                max_band[0] = max_band[1] = max_band[2] = mx;
            }
            for (i = 0; i < max_blocks; i++)
            {
                int def = mpeg1 ? 3 : 0;
                int itop = n_sfb - max_blocks + i, prev = itop - max_blocks;
                ist_state[1][itop] = (uint8_t)(max_band[i] >= prev ? def : ist_state[1][prev]);
            }
            pos2 = 0;
            for (b = 0; b < n_sfb; b++)
            {
                int w = sfb[b];
                if (b > max_band[b % 3] && ist_state[1][b] < max_pos)
                {
                    int ipos = ist_state[1][b];
                    double kl, kr, s = ms_stereo ? 1.4142135623730951 : 1.0;
                    if (mpeg1)
                    {
                        kl = g_pan[2*ipos];
                        kr = g_pan[2*ipos + 1];
                    } else
                    {
                        kr = pow(2.0, -0.25*(double)(((ipos + 1) >> 1) << mpeg2_sh));
                        kl = 1.0;
                        if (ipos & 1)
                        {
                            kl = kr;
                            kr = 1.0;
                        }
                    }
                    for (k = 0; k < w; k++)
                    {
                        post[0][pos2 + k] = pre[0][pos2 + k]*kl*s;
                        post[1][pos2 + k] = pre[0][pos2 + k]*kr*s;
                    }
                } else if (ms_stereo)
                {
                    for (k = 0; k < w; k++)
                    {
                        double a = pre[0][pos2 + k], bb = pre[1][pos2 + k];
                        post[0][pos2 + k] = a + bb;
                        post[1][pos2 + k] = a - bb;
                    }
                } else
                {
                    for (k = 0; k < w; k++)
                    {
                        post[0][pos2 + k] = pre[0][pos2 + k];
                        post[1][pos2 + k] = pre[1][pos2 + k];
                    }
                }
                pos2 += w;
            }
        }
        for (ch = 0; ch < nch; ch++)
            memcpy(m->gc[igr][ch].coef, post[ch], sizeof post[ch]);
    }
}
