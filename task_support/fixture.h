#ifndef CLIP_FIXTURE_H
#define CLIP_FIXTURE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void fixture_u16(unsigned char *p, unsigned v) {p[0]=v; p[1]=v>>8;}
static void fixture_u32(unsigned char *p, unsigned v) {fixture_u16(p,v); fixture_u16(p+2,v>>16);}
static unsigned fixture_note(unsigned char *p,unsigned ch,unsigned note) {
    p[0]=(unsigned char)(0x81+ch);p[1]=3;p[2]=(unsigned char)note;p[3]=1;return 4;
}
/* A legal uncompressed sample-mode IT, two patterns with 8 and 4 rows.
   Byte offsets intentionally leave zero-filled gaps between components. */
static int fixture_it(const char *path) {
    unsigned char b[832]={0}; unsigned p; FILE *out; unsigned row;
    memcpy(b,"IMPM",4);memcpy(b+4,"two independent music lanes",26);
    fixture_u16(b+32,3);fixture_u16(b+36,1);fixture_u16(b+38,2);
    fixture_u16(b+40,0x214);fixture_u16(b+42,0x214);fixture_u16(b+44,1);
    b[48]=128;b[49]=48;b[50]=6;b[51]=125;b[52]=128;
    memset(b+64,32,64);b[64]=12;b[65]=52;memset(b+128,64,64);
    b[192]=0;b[193]=1;b[194]=255;
    fixture_u32(b+195,256);fixture_u32(b+199,336);fixture_u32(b+203,512);
    memcpy(b+256,"IMPS",4);b[273]=64;b[274]=17;b[275]=64;
    memcpy(b+276,"looping triangle",16);b[302]=1;
    fixture_u32(b+304,64);fixture_u32(b+308,0);fixture_u32(b+312,64);
    fixture_u32(b+316,8363);fixture_u32(b+328,768);
    p=344;
    for(row=0;row<8;row++) {
        if(row==0){p+=fixture_note(b+p,0,60);p+=fixture_note(b+p,1,67);}
        if(row==2)p+=fixture_note(b+p,0,64);
        if(row==4)p+=fixture_note(b+p,1,72);
        b[p++]=0;
    }
    fixture_u16(b+336,p-344);fixture_u16(b+338,8);
    p=520;
    for(row=0;row<4;row++) {
        if(row==0){p+=fixture_note(b+p,0,72);p+=fixture_note(b+p,1,55);}
        if(row==2)p+=fixture_note(b+p,0,76);
        b[p++]=0;
    }
    fixture_u16(b+512,p-520);fixture_u16(b+514,4);
    for(row=0;row<64;row++){int v=row<32?(int)row*6-96:288-(int)row*6;b[768+row]=(unsigned char)(signed char)v;}
    out=fopen(path,"wb");if(!out)return -1;
    if(fwrite(b,1,sizeof b,out)!=sizeof b){fclose(out);return -1;}
    return fclose(out);
}

/* ------------------------------------------------------------------ */
/* Rich clip fixture: one instrument with a volume envelope and NNA    */
/* note-off, one looping 8-bit sample, six patterns covering plain     */
/* lanes, SB pattern loops, SEx row delay, SD note delay and shared    */
/* clock/global effects. Effect bytes are the native IT/DUMB effect    */
/* ids (1=speed, 4=D volume slide, 16=P pan slide, 19=S special,       */
/* 20=T tempo, 22=G global volume, 23=W global volume slide).          */
/* ------------------------------------------------------------------ */

#define FIX_RICH_SIZE 20000

static int fx_event(unsigned char *d, int p, unsigned ch, unsigned mask,
                    int note, int inst, int volpan, int effect, int eval) {
    d[p++] = (unsigned char)(0x81 + (ch & 63));
    d[p++] = (unsigned char)mask;
    if (mask & 1) d[p++] = (unsigned char)note;
    if (mask & 2) d[p++] = (unsigned char)inst;
    if (mask & 4) d[p++] = (unsigned char)volpan;
    if (mask & 8) { d[p++] = (unsigned char)effect; d[p++] = (unsigned char)eval; }
    return p;
}

static int fx_endrow(unsigned char *d, int p) { d[p++] = 0; return p; }

static void fx_write_pattern(unsigned char *b, unsigned off, int nrows,
                             const unsigned char *data, int len) {
    fixture_u16(b + off, (unsigned)len);
    fixture_u16(b + off + 2, (unsigned)nrows);
    memcpy(b + off + 8, data, (size_t)len);
}

static int fixture_clip_rich(const char *path) {
    static unsigned char b[FIX_RICH_SIZE];
    unsigned char pd[1024];
    int pp, i;
    FILE *out;

    memset(b, 0, sizeof(b));
    memcpy(b, "IMPM", 4);
    memcpy(b + 4, "clip lanes rich", 15);

    fixture_u16(b + 32, 8);   /* n_orders: 7 patterns + end */
    fixture_u16(b + 34, 1);   /* n_instruments */
    fixture_u16(b + 36, 1);   /* n_samples */
    fixture_u16(b + 38, 7);   /* n_patterns */
    fixture_u16(b + 40, 0x214);
    fixture_u16(b + 42, 0x214);
    fixture_u16(b + 44, 4);   /* flags: IT_USE_INSTRUMENTS */
    fixture_u16(b + 46, 0);
    b[48] = 128;              /* global volume */
    b[49] = 48;               /* mixing volume */
    b[50] = 6;                /* initial speed */
    b[51] = 125;              /* initial tempo */
    b[52] = 32;               /* panning separation */

    for (i = 0; i < 64; i++) b[64 + i] = 32;
    b[64 + 0] = 20; b[64 + 1] = 44; b[64 + 2] = 30;
    for (i = 0; i < 64; i++) b[128 + i] = 64;

    /* Order list at 192: orders 0..6 select patterns 0..6, then end. */
    b[192] = 0; b[193] = 1; b[194] = 2; b[195] = 3;
    b[196] = 4; b[197] = 5; b[198] = 6; b[199] = 255;

    /* Pointer tables start at 200. */
    fixture_u32(b + 200, 256);    /* instrument 0 */
    fixture_u32(b + 204, 1024);   /* sample 0 */
    fixture_u32(b + 208, 4096);   /* pattern 0 plain */
    fixture_u32(b + 212, 4608);   /* pattern 1 SB loop */
    fixture_u32(b + 216, 5200);   /* pattern 2 SEx delay */
    fixture_u32(b + 220, 5800);   /* pattern 3 SD note delay */
    fixture_u32(b + 224, 6400);   /* pattern 4 shared effects */
    fixture_u32(b + 228, 7200);   /* pattern 5 NNA repeats */
    fixture_u32(b + 232, 8000);   /* pattern 6 long SD delay */

    /* ---- Instrument at 256: IMPI, volume envelope, NNA note-off ---- */
    memcpy(b + 256, "IMPI", 4);
    b[256 + 17] = 2;   /* new_note_action = NNA_NOTE_OFF */
    b[256 + 18] = 0;   /* dup_check_type = DCT_OFF */
    b[256 + 19] = 0;   /* dup_check_action */
    fixture_u16(b + 256 + 20, 0); /* fadeout */
    b[256 + 22] = 0; b[256 + 23] = 0;
    b[256 + 24] = 128; /* instrument global volume */
    b[256 + 25] = 32;  /* default pan (centre) */
    b[256 + 26] = 0; b[256 + 27] = 0;
    memcpy(b + 256 + 32, "clip env inst", 14);
    b[256 + 58] = 127; /* filter cutoff */
    b[256 + 59] = 0;   /* resonance */
    /* The note map is 120 interleaved (map_note[n], map_sample[n]) pairs
     * at instrument+64..+303: identity note mapping, every note -> sample 1. */
    for (i = 0; i < 120; i++) {
        b[256 + 64 + 2 * i] = (unsigned char)i;
        b[256 + 64 + 2 * i + 1] = 1;
    }
    /* Volume envelope at instrument+304: 4 nodes, attack/sustain/release. */
    b[256 + 304 + 0] = 1;  /* flags = IT_ENVELOPE_ON */
    b[256 + 304 + 1] = 4;  /* n_nodes */
    b[256 + 304 + 2] = 0;  /* loop start */
    b[256 + 304 + 3] = 3;  /* loop end */
    b[256 + 304 + 4] = 0; b[256 + 304 + 5] = 0;
    b[256 + 310 + 0] = 0; fixture_u16(b + 256 + 311, 0);    /* (y=0,t=0) */
    b[256 + 313 + 0] = 64; fixture_u16(b + 256 + 314, 3);   /* (y=64,t=3) */
    b[256 + 316 + 0] = 64; fixture_u16(b + 256 + 317, 14);  /* (y=64,t=14) */
    b[256 + 319 + 0] = 0; fixture_u16(b + 256 + 320, 48);    /* (y=0,t=48) */
    /* Pan/pitch envelopes stay zero (n_nodes=0 -> disabled). The reader
       consumes 82 bytes per envelope block, all zero-padded. */

    /* ---- Sample header at 1024: 8-bit looping triangle, data at 2048 ---- */
    memcpy(b + 1024, "IMPS", 4);
    b[1024 + 17] = 64;  /* global volume */
    b[1024 + 18] = 17;  /* EXISTS | LOOP (8-bit) */
    b[1024 + 19] = 64;  /* default volume */
    memcpy(b + 1024 + 20, "clip triangle", 14);
    b[1024 + 46] = 1;   /* conversion: stored signed */
    b[1024 + 47] = 0;   /* default pan */
    fixture_u32(b + 1024 + 48, 128);  /* length */
    fixture_u32(b + 1024 + 52, 0);    /* loop start */
    fixture_u32(b + 1024 + 56, 128);  /* loop end */
    fixture_u32(b + 1024 + 60, 8363); /* C5 speed */
    fixture_u32(b + 1024 + 64, 0);
    fixture_u32(b + 1024 + 68, 0);
    fixture_u32(b + 1024 + 72, 2048);  /* sample data offset */
    b[1024 + 76] = 0; b[1024 + 77] = 0; b[1024 + 78] = 0; b[1024 + 79] = 0;
    for (i = 0; i < 128; i++) {
        int v = (i < 64) ? (i * 2 - 64) : (192 - i * 2);
        b[2048 + i] = (unsigned char)(signed char)v;
    }

    /* ---- Pattern 0: plain two-lane material, 8 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 1, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 64, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 1, 0x07, 72, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 0, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 72, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 4096, 8, pd, pp);

    /* ---- Pattern 1: SB0 at row 2, SB2 at row 5, 8 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 19, 0xB0); /* SB0 */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 64, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 19, 0xB2); /* SB2 */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 4608, 8, pd, pp);

    /* ---- Pattern 2: SE2 (pattern delay 2 rows) at row 1, 6 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 19, 0xE2); /* SE2 */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 64, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 5200, 6, pd, pp);

    /* ---- Pattern 3: SD3 delayed high note at row 1, 5 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x0B, 84, 1, 0, 19, 0xD3); /* note 84 + SD3 */
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 72, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 5800, 5, pd, pp);

    /* ---- Pattern 4: shared tempo/global/volume/pan effects, 10 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 1, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 20, 100);  /* T100 tempo */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 22, 64);   /* G64 global vol */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x08, 0, 0, 0, 4, 0x40);  /* D40 ch0 vol slide */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 1, 0x08, 0, 0, 0, 23, 0x10); /* W10 global slide */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 1, 0x08, 0, 0, 0, 19, 0x88); /* S88 pan centre */
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x0B, 64, 1, 0, 19, 0xC4); /* note64 + SC4 cut */
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 1, 0x07, 72, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 6400, 10, pd, pp);

    /* ---- Pattern 5: repeated notes for envelope/NNA, 8 rows ---- */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 1, 0x07, 55, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 64, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 1, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 67, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 72, 1, 64, 0, 0);
    pp = fx_event(pd, pp, 1, 0x07, 72, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 7200, 8, pd, pp);

    /* ---- Pattern 6: long SD15 + distinctive note 96 at row 1, 5 rows ----
     * With speed 6 the 15-tick delay cannot elapse inside one master row,
     * so a clip switch at the next boundary cancels the pending note. */
    pp = 0;
    pp = fx_event(pd, pp, 0, 0x07, 60, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x0B, 96, 1, 0, 19, 0xDF); /* note 96 + SD15 */
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    pp = fx_event(pd, pp, 0, 0x07, 72, 1, 64, 0, 0);
    pp = fx_endrow(pd, pp);
    pp = fx_endrow(pd, pp);
    fx_write_pattern(b, 8000, 5, pd, pp);

    out = fopen(path, "wb");
    if (!out) return -1;
    if (fwrite(b, 1, sizeof(b), out) != sizeof(b)) { fclose(out); return -1; }
    return fclose(out);
}

/* Minimal ProTracker MOD with an M.K. marker and one empty order/pattern,
 * used only to prove duh_it_start_clips() rejects non-IT material.
 * Layout: title[20], 31 sample headers[30] (offset 20..949), song length
 * at 950, restart at 951, 128 order bytes at 952..1079, magic at 1080,
 * pattern data (64 rows * 4 channels * 4 bytes) at 1084. */
static int fixture_mod(const char *path) {
    static unsigned char m[4096];
    FILE *out;
    memset(m, 0, sizeof(m));
    m[950] = 1;        /* song length (orders used) */
    m[951] = 0;        /* restart position */
    m[952] = 0;        /* order 0 selects pattern 0 */
    memcpy(m + 1080, "M.K.", 4);
    /* Pattern data at 1084 is all zero (empty pattern). */
    out = fopen(path, "wb");
    if (!out) return -1;
    if (fwrite(m, 1, sizeof(m), out) != sizeof(m)) { fclose(out); return -1; }
    return fclose(out);
}
#endif
