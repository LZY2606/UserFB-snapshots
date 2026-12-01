#ifndef TASK_IT_FIXTURE_H
#define TASK_IT_FIXTURE_H
/* A normal signed, uncompressed mono IT sample and one ordinary pattern.
   Author material only: no proposed loop processing or reference algorithm. */
#include <stddef.h>
#include <string.h>
#include <stdint.h>
static void fixture_u16(unsigned char *p, unsigned n){p[0]=(unsigned char)n;p[1]=(unsigned char)(n>>8);}
static void fixture_u32(unsigned char *p, unsigned n){fixture_u16(p,n);fixture_u16(p+2,n>>16);}

#define FIX_MAX_ROWS 64
#define FIX_MAX_EVENTS 96

enum { FIXEV_NOTE, FIXEV_OFF };
struct fixture_event {
    int row;
    int channel;
    int kind;
    int note; /* IT note number for FIXEV_NOTE */
};

struct fixture_opts {
    int bits;                    /* 8 or 16 */
    int stereo;                  /* nonzero for an interleaved stereo sample */
    int extra_sample_flags;      /* IT_SAMPLE_LOOP / IT_SAMPLE_PINGPONG_SUS_LOOP */
    long length;                 /* sample length in frames */
    long sus_start, sus_end;     /* sustain loop [S,E) */
    long loop_start, loop_end;   /* ordinary loop, used with IT_SAMPLE_LOOP */
    int use_instrument;          /* emit one instrument carrying the sample */
    int nna;                     /* instrument new note action */
    int rows;                    /* pattern rows (1..64) */
    const struct fixture_event *events;
    int n_events;
};

/* Deterministic signed sample value for frame i, channel ch. */
static int fixture_pcm(long i, int ch) {
    int n = (int)(((unsigned long)i * 37u + (unsigned long)i * i * 3u) % 151u) - 75;
    if (ch) n = (int)(((unsigned long)i * 19u + 11u) % 131u) - 65;
    return n;
}

/* Build an IT module from opts. Returns bytes written, 0 if cap is too small
 * or the options are invalid. */
static size_t fixture_it_build(unsigned char *b, size_t cap,
                               const struct fixture_opts *o) {
    enum { HEADER = 192, SAMPLE_HDR = 208, INSTRUMENT = 554, PATTERN_HDR = 8 };
    unsigned n_instruments = o->use_instrument ? 1 : 0;
    unsigned n_samples = 1, n_patterns = 1, n_orders = 2;
    unsigned table_start, cursor;
    unsigned sample_off, instrument_off = 0, pattern_off, pattern_data_off, data_off;
    unsigned packed;
    unsigned char *p;
    long frame;
    int ch, row, ev;
    int sample_flags;
    int bytes_per_sample = (o->bits == 16 ? 2 : 1);
    int src_channels = o->stereo ? 2 : 1;
    long data_bytes = o->length * src_channels * bytes_per_sample;

    if (o->rows < 1 || o->rows > 64 || (o->bits != 8 && o->bits != 16))
        return 0;
    if (o->n_events > FIX_MAX_EVENTS || o->rows > FIX_MAX_ROWS)
        return 0;

    table_start = HEADER + n_orders;
    cursor = table_start + 4u * (n_instruments + n_samples + n_patterns);
    sample_off = cursor;
    cursor += SAMPLE_HDR;
    if (o->use_instrument) {
        instrument_off = cursor;
        cursor += INSTRUMENT;
    }
    pattern_off = cursor;
    pattern_data_off = pattern_off + PATTERN_HDR;
    /* Each event costs at most 5 bytes, plus one end-of-row byte per row. */
    data_off = pattern_data_off + (unsigned)o->n_events * 5u + (unsigned)o->rows + 1u;
    if (cap < (size_t)data_off + (size_t)data_bytes)
        return 0;

    memset(b, 0, data_off + (size_t)data_bytes);
    memcpy(b, "IMPM", 4);
    memcpy(b + 4, "sustain crossfade", 17);

    fixture_u16(b + 32, n_orders);
    fixture_u16(b + 34, n_instruments);
    fixture_u16(b + 36, n_samples);
    fixture_u16(b + 38, n_patterns);
    fixture_u16(b + 40, 0x214); /* CWT */
    fixture_u16(b + 42, 0x214); /* CMWT */
    fixture_u16(b + 44, 1);     /* flags: sample mode */
    b[48] = 128; b[49] = 48; b[50] = 1; b[51] = 125; b[52] = 128;
    memset(b + 64, 32, 64);
    memset(b + 128, 64, 64);
    b[192] = 0; b[193] = 255; /* order list: pattern 0, then end */

    /* Offset table: instruments, then samples, then patterns. */
    cursor = table_start;
    if (o->use_instrument) fixture_u32(b + cursor, instrument_off), cursor += 4;
    fixture_u32(b + cursor, sample_off), cursor += 4;
    fixture_u32(b + cursor, pattern_off), cursor += 4;

    /* Sample header (IMPS). */
    p = b + sample_off;
    memcpy(p, "IMPS", 4);
    p[17] = 64; /* convert: signed, uncompressed */
    sample_flags = 1 /* exists */ | 32 /* forward sustain */ | o->extra_sample_flags;
    if (o->stereo) sample_flags |= 4;
    if (o->bits == 16) sample_flags |= 2;
    p[18] = (unsigned char)sample_flags;
    p[19] = 64;
    p[46] = 1; /* convert: signed, uncompressed */
    p[47] = 32; /* default pan */
    fixture_u32(p + 48, (unsigned long)o->length);
    fixture_u32(p + 52, (unsigned long)o->loop_start);
    fixture_u32(p + 56, (unsigned long)o->loop_end);
    fixture_u32(p + 60, 6000); /* C5 speed */
    fixture_u32(p + 64, (unsigned long)o->sus_start);
    fixture_u32(p + 68, (unsigned long)o->sus_end);
    fixture_u32(p + 72, data_off);

    /* Optional instrument (IMPI), new format. */
    if (o->use_instrument) {
        unsigned char *q = b + instrument_off;
        memcpy(q, "IMPI", 4);
        q[17] = (unsigned char)o->nna;
        q[18] = 0; /* DCT off */
        q[19] = 0; /* DCA */
        fixture_u16(q + 20, 1024); /* fadeout */
        q[24] = 128; /* global volume */
        q[25] = 32;  /* default pan */
        /* Map C-5 (note 60) to sample 1; leave other notes unmapped. */
        q[64 + 60] = 60;             /* map_note */
        q[64 + 120 + 60] = 1;        /* map_sample */
        /* Envelopes at relative 304 (vol), 386 (pan), 468 (pitch): all off. */
    }

    /* Pattern. */
    fixture_u16(b + pattern_off, 0); /* packed length, filled below */
    fixture_u16(b + pattern_off + 2, (unsigned)o->rows);
    p = b + pattern_data_off;
    for (row = 0; row < o->rows; row++) {
        for (ev = 0; ev < o->n_events; ev++) {
            const struct fixture_event *e = &o->events[ev];
            if (e->row != row)
                continue;
            *p++ = (unsigned char)(0x80 | (e->channel + 1));
            if (e->kind == FIXEV_OFF) {
                *p++ = 1; /* mask: note present */
                *p++ = 255; /* note off */
            } else {
                *p++ = 3; /* mask: note + instrument */
                *p++ = (unsigned char)e->note;
                *p++ = 1; /* instrument/sample 1 */
            }
        }
        *p++ = 0; /* end of row */
    }
    packed = (unsigned)(p - (b + pattern_data_off));
    fixture_u16(b + pattern_off, packed);

    /* Sample PCM, signed and interleaved for stereo. */
    for (frame = 0; frame < o->length; frame++) {
        for (ch = 0; ch < src_channels; ch++) {
            int v = fixture_pcm(frame, ch);
            long idx = (frame * src_channels + ch) * bytes_per_sample;
            if (o->bits == 16) {
                b[data_off + idx] = (unsigned char)(v & 255);
                b[data_off + idx + 1] = (unsigned char)((v >> 8) & 255);
            } else {
                b[data_off + idx] = (unsigned char)v;
            }
        }
    }

    return data_off + (size_t)data_bytes;
}

static size_t fixture_it(unsigned char *b, size_t cap, int release_row) {
    enum {HEADER=192,SAMPLE=208,PATTERN=288,DATA=512,LENGTH=256};
    unsigned row, pos=PATTERN+8, packed;
    if(cap<DATA+LENGTH || release_row>31)return 0;
    memset(b,0,DATA+LENGTH);
    memcpy(b,"IMPM",4);memcpy(b+4,"ordinary sustain",16);
    fixture_u16(b+32,2); /* orders: pattern 0 then end */
    fixture_u16(b+36,1);fixture_u16(b+38,1);
    fixture_u16(b+40,0x214);fixture_u16(b+42,0x214);
    fixture_u16(b+44,1); /* stereo song, sample mode */
    b[48]=128;b[49]=48;b[50]=1;b[51]=125;b[52]=128;
    memset(b+64,32,64);memset(b+128,64,64);
    b[192]=0;b[193]=255;
    fixture_u32(b+194,SAMPLE);fixture_u32(b+198,PATTERN);
    memcpy(b+SAMPLE,"IMPS",4);b[SAMPLE+17]=64;
    b[SAMPLE+18]=1|32; /* exists, forward sustain; no regular loop */
    b[SAMPLE+19]=64;b[SAMPLE+46]=1;b[SAMPLE+47]=32|128;
    fixture_u32(b+SAMPLE+48,LENGTH);fixture_u32(b+SAMPLE+60,6000);
    fixture_u32(b+SAMPLE+64,32);fixture_u32(b+SAMPLE+68,160);
    fixture_u32(b+SAMPLE+72,DATA);
    for(row=0;row<32;row++) {
        if(row==0){b[pos++]=0x81;b[pos++]=3;b[pos++]=60;b[pos++]=1;}
        else if((int)row==release_row){b[pos++]=0x81;b[pos++]=1;b[pos++]=255;}
        b[pos++]=0;
    }
    packed=pos-(PATTERN+8);fixture_u16(b+PATTERN,packed);fixture_u16(b+PATTERN+2,32);
    for(row=0;row<LENGTH;row++) {
        int n=(int)((row*37u+row*row*3u)%151u)-75;
        b[DATA+row]=(unsigned char)(signed char)n;
    }
    return DATA+LENGTH;
}
#endif
