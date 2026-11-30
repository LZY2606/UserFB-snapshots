#include "sbc.h"
#include "task_support/check.h"

#include <stdint.h>
#include <string.h>

#define MAX_NSAMPLES (SBC_MAX_BLOCKS * SBC_MAX_SUBBANDS)
#define MAX_FRAME    512

/* --- Bit-level helpers, to inspect the compressed codewords --- */

static unsigned get_bits(const uint8_t *d, unsigned pos, unsigned n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned b = pos + i;
        v = (v << 1) | ((d[b >> 3] >> (7 - (b & 7))) & 1u);
    }
    return v;
}

static int bits_equal(const uint8_t *a, unsigned pa,
                      const uint8_t *b, unsigned pb, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        unsigned ba = (a[(pa + i) >> 3] >> (7 - ((pa + i) & 7))) & 1u;
        unsigned bb = (b[(pb + i) >> 3] >> (7 - ((pb + i) & 7))) & 1u;
        if (ba != bb)
            return 0;
    }
    return 1;
}

static int buffer_filled(const uint8_t *b, unsigned n, uint8_t v)
{
    for (unsigned i = 0; i < n; i++)
        if (b[i] != v)
            return 0;
    return 1;
}

/* --- PCM material : left = low frequency, right = high frequency --- */

static void gen_pcm(int16_t *pl, int16_t *pr, int n, int frame_idx)
{
    for (int i = 0; i < n; i++) {
        int t = i + frame_idx * 7;
        pl[i] = (int16_t)(((t / 16) & 1) ? 9000 : -9000);
        pr[i] = (int16_t)(((t /  2) & 1) ? 7000 : -7000);
    }
}

/* ----------------------------------------------------------------------------
 *  repack : split / merge round-trips on the compressed frames
 * ------------------------------------------------------------------------- */

static int repack_roundtrip(enum sbc_bam bam, int nsubbands)
{
    struct sbc_frame dual = {
        .msbc = false, .freq = SBC_FREQ_44K1,
        .mode = SBC_MODE_DUAL_CHANNEL, .bam = bam,
        .nblocks = 16, .nsubbands = nsubbands, .bitpool = 24 };

    unsigned dual_size = sbc_get_frame_size(&dual);
    TASK_CHECK(dual_size > SBC_HEADER_SIZE && dual_size <= MAX_FRAME);

    int nsamples = dual.nblocks * nsubbands;

    sbc_t enc, dec_dual, dec_l, dec_r, dec_m;
    sbc_reset(&enc);
    sbc_reset(&dec_dual);
    sbc_reset(&dec_l);
    sbc_reset(&dec_r);
    sbc_reset(&dec_m);

    for (int f = 0; f < 4; f++) {
        int16_t pl[MAX_NSAMPLES], pr[MAX_NSAMPLES];
        int16_t dl[MAX_NSAMPLES], dr[MAX_NSAMPLES];
        int16_t sl[MAX_NSAMPLES], sr[MAX_NSAMPLES];
        int16_t ml[MAX_NSAMPLES], mr[MAX_NSAMPLES];
        uint8_t frame[MAX_FRAME];

        gen_pcm(pl, pr, nsamples, f);

        TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1,
            &dual, frame, dual_size) == 0);

        struct sbc_frame probed;
        TASK_CHECK(sbc_decode(&dec_dual, frame, dual_size,
            &probed, dl, 1, dr, 1) == 0);
        TASK_CHECK(probed.mode == SBC_MODE_DUAL_CHANNEL && !probed.msbc);

        /* --- Split the compressed frame --- */

        uint8_t fl[MAX_FRAME], fr[MAX_FRAME];
        unsigned nl = sizeof(fl), nr = sizeof(fr);

        TASK_CHECK(sbc_split_frame(frame, dual_size,
            fl, &nl, fr, &nr) == SBC_REPACK_OK);

        struct sbc_frame pfl, pfr;
        TASK_CHECK(sbc_probe(fl, &pfl) == 0);
        TASK_CHECK(sbc_probe(fr, &pfr) == 0);
        TASK_CHECK(!pfl.msbc && pfl.mode == SBC_MODE_MONO);
        TASK_CHECK(!pfr.msbc && pfr.mode == SBC_MODE_MONO);
        TASK_CHECK(pfl.freq == dual.freq && pfl.bam == bam &&
                   pfl.nblocks == dual.nblocks &&
                   pfl.nsubbands == nsubbands && pfl.bitpool == 24);
        TASK_CHECK(pfr.freq == dual.freq && pfr.bam == bam &&
                   pfr.nblocks == dual.nblocks &&
                   pfr.nsubbands == nsubbands && pfr.bitpool == 24);
        TASK_CHECK(nl == sbc_get_frame_size(&pfl));
        TASK_CHECK(nr == sbc_get_frame_size(&pfr));

        /* --- Each mono frame decodes to the matching channel --- */

        TASK_CHECK(sbc_decode(&dec_l, fl, nl, &pfl, sl, 1, NULL, 0) == 0);
        TASK_CHECK(sbc_decode(&dec_r, fr, nr, &pfr, sr, 1, NULL, 0) == 0);
        TASK_CHECK(memcmp(dl, sl, nsamples * sizeof(int16_t)) == 0);
        TASK_CHECK(memcmp(dr, sr, nsamples * sizeof(int16_t)) == 0);

        /* --- The codewords of each original channel are preserved ---
         *
         * Scale-factors : dual-channel frame stores both channels after
         * the 4 bytes header, the mono frames one channel each.
         *
         * Quantization indices : the bit allocation is per-channel and
         * consumes exactly `bitpool` bits per block and channel, the
         * chunks of each channel shall be found unchanged, including
         * the alignment left by zero-bits subbands. */

        int nsb = nsubbands;

        for (int isb = 0; isb < nsb; isb++) {
            TASK_CHECK(get_bits(frame, 32 + 4*isb, 4) ==
                       get_bits(fl,    32 + 4*isb, 4));
            TASK_CHECK(get_bits(frame, 32 + 4*nsb + 4*isb, 4) ==
                       get_bits(fr,    32 + 4*isb, 4));
        }

        unsigned bp = 24;
        unsigned dual_audio = 32 + 8u*nsb, mono_audio = 32 + 4u*nsb;

        for (int iblk = 0; iblk < dual.nblocks; iblk++) {
            TASK_CHECK(bits_equal(frame, dual_audio + (2*iblk + 0)*bp,
                                  fl,    mono_audio + iblk*bp, bp));
            TASK_CHECK(bits_equal(frame, dual_audio + (2*iblk + 1)*bp,
                                  fr,    mono_audio + iblk*bp, bp));
        }

        /* --- Merge back : the dual-channel frame is bit-exact --- */

        uint8_t merged[MAX_FRAME];
        unsigned nm = sizeof(merged);

        TASK_CHECK(sbc_merge_frames(fl, nl, fr, nr,
            merged, &nm) == SBC_REPACK_OK);
        TASK_CHECK(nm == dual_size);
        TASK_CHECK(memcmp(merged, frame, dual_size) == 0);

        TASK_CHECK(sbc_decode(&dec_m, merged, nm,
            &probed, ml, 1, mr, 1) == 0);
        TASK_CHECK(probed.mode == SBC_MODE_DUAL_CHANNEL);
        TASK_CHECK(memcmp(ml, dl, nsamples * sizeof(int16_t)) == 0);
        TASK_CHECK(memcmp(mr, dr, nsamples * sizeof(int16_t)) == 0);
    }

    return 0;
}

static int case_roundtrip_loudness_8sb(void)
{
    return repack_roundtrip(SBC_BAM_LOUDNESS, 8);
}

static int case_roundtrip_snr_8sb(void)
{
    return repack_roundtrip(SBC_BAM_SNR, 8);
}

static int case_roundtrip_loudness_4sb(void)
{
    return repack_roundtrip(SBC_BAM_LOUDNESS, 4);
}

static int case_roundtrip_snr_4sb(void)
{
    return repack_roundtrip(SBC_BAM_SNR, 4);
}

/* ----------------------------------------------------------------------------
 *  boundaries : target parameters limits, capacity and error reporting
 * ------------------------------------------------------------------------- */

static int case_bitpool_limit(void)
{
    /* A legal 4 blocks / 4 subbands / bitpool=56 dual-channel frame,
     * whose bitpool exceeds the mono limit (52) */

    struct sbc_frame d56 = {
        .msbc = false, .freq = SBC_FREQ_32K,
        .mode = SBC_MODE_DUAL_CHANNEL, .bam = SBC_BAM_LOUDNESS,
        .nblocks = 4, .nsubbands = 4, .bitpool = 56 };

    unsigned sz = sbc_get_frame_size(&d56);
    TASK_CHECK(sz == 64);

    sbc_t enc, dec;
    sbc_reset(&enc);
    sbc_reset(&dec);

    int16_t pl[16], pr[16];
    for (int i = 0; i < 16; i++) {
        pl[i] = (int16_t)(i * 977 - 7000);
        pr[i] = (int16_t)(6000 - i * 631);
    }

    uint8_t frame[64];
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1, &d56, frame, sz) == 0);

    /* The source frame is valid for the public API */

    struct sbc_frame probed;
    TASK_CHECK(sbc_probe(frame, &probed) == 0);
    TASK_CHECK(probed.mode == SBC_MODE_DUAL_CHANNEL &&
               probed.nblocks == 4 && probed.nsubbands == 4 &&
               probed.bitpool == 56);

    int16_t dl[16], dr[16];
    TASK_CHECK(sbc_decode(&dec, frame, sz, &probed, dl, 1, dr, 1) == 0);

    /* Same bitpool is not allowed for the mono target frames */

    struct sbc_frame m56 = d56;
    m56.mode = SBC_MODE_MONO;
    TASK_CHECK(sbc_get_frame_size(&m56) == 0);

    uint8_t ml[64], mr[64];
    memset(ml, 0xa5, sizeof(ml));
    memset(mr, 0x5a, sizeof(mr));
    unsigned nl = sizeof(ml), nr = sizeof(mr);

    TASK_CHECK(sbc_split_frame(frame, sz, ml, &nl, mr, &nr) ==
               SBC_REPACK_ERR_UNSUPPORTED);
    TASK_CHECK(nl == sizeof(ml) && nr == sizeof(mr));
    TASK_CHECK(buffer_filled(ml, sizeof(ml), 0xa5));
    TASK_CHECK(buffer_filled(mr, sizeof(mr), 0x5a));

    /* With a mono-accommodating bitpool, split and merge succeed */

    struct sbc_frame d52 = d56;
    d52.bitpool = 52;

    unsigned sz52 = sbc_get_frame_size(&d52);
    TASK_CHECK(sz52 > SBC_HEADER_SIZE && sz52 <= sizeof(frame));

    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1, &d52, frame, sz52) == 0);

    nl = sizeof(ml);
    nr = sizeof(mr);
    TASK_CHECK(sbc_split_frame(frame, sz52, ml, &nl, mr, &nr) ==
               SBC_REPACK_OK);

    struct sbc_frame pm;
    TASK_CHECK(sbc_probe(ml, &pm) == 0);
    TASK_CHECK(pm.mode == SBC_MODE_MONO && pm.bitpool == 52 &&
               pm.nblocks == 4 && pm.nsubbands == 4);
    TASK_CHECK(sbc_probe(mr, &pm) == 0 && pm.bitpool == 52);

    uint8_t merged[64];
    unsigned nm = sizeof(merged);
    TASK_CHECK(sbc_merge_frames(ml, nl, mr, nr, merged, &nm) ==
               SBC_REPACK_OK);
    TASK_CHECK(nm == sz52);
    TASK_CHECK(memcmp(merged, frame, sz52) == 0);

    return 0;
}

static int case_error_paths(void)
{
    struct sbc_frame dual = {
        .msbc = false, .freq = SBC_FREQ_44K1,
        .mode = SBC_MODE_DUAL_CHANNEL, .bam = SBC_BAM_LOUDNESS,
        .nblocks = 8, .nsubbands = 8, .bitpool = 32 };

    unsigned sz = sbc_get_frame_size(&dual);
    TASK_CHECK(sz > SBC_HEADER_SIZE && sz <= MAX_FRAME);

    sbc_t enc;
    sbc_reset(&enc);

    int16_t pl[MAX_NSAMPLES], pr[MAX_NSAMPLES];
    gen_pcm(pl, pr, dual.nblocks * dual.nsubbands, 0);

    uint8_t frame[MAX_FRAME];
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1, &dual, frame, sz) == 0);

    /* Reference split, to learn the mono frame sizes */

    uint8_t fl[MAX_FRAME], fr[MAX_FRAME];
    unsigned nl = sizeof(fl), nr = sizeof(fr);
    TASK_CHECK(sbc_split_frame(frame, sz, fl, &nl, fr, &nr) ==
               SBC_REPACK_OK);
    unsigned mono_size = nl;
    TASK_CHECK(nr == mono_size);

    /* --- Capacity too small : outputs and lengths unchanged --- */

    uint8_t ol[MAX_FRAME], orr[MAX_FRAME];
    memset(ol, 0xa5, sizeof(ol));
    memset(orr, 0x5a, sizeof(orr));

    unsigned cl = mono_size - 1, cr = sizeof(orr);
    TASK_CHECK(sbc_split_frame(frame, sz, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(cl == mono_size - 1 && cr == sizeof(orr));
    TASK_CHECK(buffer_filled(ol, sizeof(ol), 0xa5));
    TASK_CHECK(buffer_filled(orr, sizeof(orr), 0x5a));

    cl = sizeof(ol);
    cr = mono_size - 1;
    TASK_CHECK(sbc_split_frame(frame, sz, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(cl == sizeof(ol) && cr == mono_size - 1);
    TASK_CHECK(buffer_filled(ol, sizeof(ol), 0xa5));
    TASK_CHECK(buffer_filled(orr, sizeof(orr), 0x5a));

    uint8_t om[MAX_FRAME];
    memset(om, 0x3c, sizeof(om));
    unsigned cm = sz - 1;
    TASK_CHECK(sbc_merge_frames(fl, nl, fr, nr, om, &cm) ==
               SBC_REPACK_ERR_CAPACITY);
    TASK_CHECK(cm == sz - 1);
    TASK_CHECK(buffer_filled(om, sizeof(om), 0x3c));

    /* --- Unsupported channel modes --- */

    struct sbc_frame stereo = dual;
    stereo.mode = SBC_MODE_STEREO;
    unsigned ssz = sbc_get_frame_size(&stereo);
    uint8_t sframe[MAX_FRAME];
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1,
        &stereo, sframe, ssz) == 0);

    cl = sizeof(ol);
    cr = sizeof(orr);
    TASK_CHECK(sbc_split_frame(sframe, ssz, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_MODE);
    TASK_CHECK(cl == sizeof(ol) && cr == sizeof(orr));

    struct sbc_frame jstereo = dual;
    jstereo.mode = SBC_MODE_JOINT_STEREO;
    unsigned jsz = sbc_get_frame_size(&jstereo);
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1,
        &jstereo, sframe, jsz) == 0);
    TASK_CHECK(sbc_split_frame(sframe, jsz, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_MODE);

    struct sbc_frame msbc = { .msbc = true };
    int16_t mpcm[SBC_MSBC_SAMPLES];
    for (int i = 0; i < SBC_MSBC_SAMPLES; i++)
        mpcm[i] = (int16_t)(i * 137 - 8000);
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, mpcm, 1, mpcm, 1,
        &msbc, sframe, SBC_MSBC_SIZE) == 0);
    TASK_CHECK(sbc_split_frame(sframe, SBC_MSBC_SIZE,
        ol, &cl, orr, &cr) == SBC_REPACK_ERR_MODE);

    /* A mono frame is not a splittable dual-channel frame */
    TASK_CHECK(sbc_split_frame(fl, nl, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_MODE);

    /* Stereo / mSBC inputs are rejected on merge as well */
    cm = sizeof(om);
    TASK_CHECK(sbc_merge_frames(sframe, SBC_MSBC_SIZE, fr, nr,
        om, &cm) == SBC_REPACK_ERR_MODE);
    TASK_CHECK(cm == sizeof(om));

    /* --- Incompatible input frames --- */

    struct sbc_frame mono_bp = {
        .msbc = false, .freq = SBC_FREQ_44K1, .mode = SBC_MODE_MONO,
        .bam = SBC_BAM_LOUDNESS, .nblocks = 8, .nsubbands = 8,
        .bitpool = 24 };
    unsigned bpsz = sbc_get_frame_size(&mono_bp);
    uint8_t fbp[MAX_FRAME];
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pl, 1, pl, 1,
        &mono_bp, fbp, bpsz) == 0);

    memset(om, 0x3c, sizeof(om));
    cm = sizeof(om);
    TASK_CHECK(sbc_merge_frames(fl, nl, fbp, bpsz, om, &cm) ==
               SBC_REPACK_ERR_MISMATCH);
    TASK_CHECK(cm == sizeof(om));
    TASK_CHECK(buffer_filled(om, sizeof(om), 0x3c));

    struct sbc_frame mono_4sb = mono_bp;
    mono_4sb.nsubbands = 4;
    mono_4sb.bitpool = 32;
    unsigned s4sz = sbc_get_frame_size(&mono_4sb);
    sbc_reset(&enc);
    TASK_CHECK(sbc_encode(&enc, pl, 1, pl, 1,
        &mono_4sb, fbp, s4sz) == 0);
    TASK_CHECK(sbc_merge_frames(fl, nl, fbp, s4sz, om, &cm) ==
               SBC_REPACK_ERR_MISMATCH);

    /* --- Invalid input frames --- */

    uint8_t corrupt[MAX_FRAME];
    memcpy(corrupt, frame, sz);
    corrupt[5] ^= 0xff;

    cl = sizeof(ol);
    cr = sizeof(orr);
    memset(ol, 0xa5, sizeof(ol));
    memset(orr, 0x5a, sizeof(orr));
    TASK_CHECK(sbc_split_frame(corrupt, sz, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_INVALID);
    TASK_CHECK(cl == sizeof(ol) && cr == sizeof(orr));
    TASK_CHECK(buffer_filled(ol, sizeof(ol), 0xa5));
    TASK_CHECK(buffer_filled(orr, sizeof(orr), 0x5a));

    TASK_CHECK(sbc_split_frame(frame, sz - 1, ol, &cl, orr, &cr) ==
               SBC_REPACK_ERR_INVALID);
    TASK_CHECK(sbc_split_frame(frame, SBC_HEADER_SIZE - 1,
        ol, &cl, orr, &cr) == SBC_REPACK_ERR_INVALID);

    memcpy(corrupt, fr, nr);
    corrupt[4] ^= 0x01;
    cm = sizeof(om);
    memset(om, 0x3c, sizeof(om));
    TASK_CHECK(sbc_merge_frames(fl, nl, corrupt, nr, om, &cm) ==
               SBC_REPACK_ERR_INVALID);
    TASK_CHECK(cm == sizeof(om));
    TASK_CHECK(buffer_filled(om, sizeof(om), 0x3c));

    return 0;
}

/* ----------------------------------------------------------------------------
 *  compatibility : legacy API and public readers on repacked frames
 * ------------------------------------------------------------------------- */

static int case_legacy_encode_decode(void)
{
    sbc_t enc, dec;
    sbc_reset(&enc);
    sbc_reset(&dec);

    /* Stereo, as the pre-existing usage */

    struct sbc_frame mode = {
        .msbc = false, .freq = SBC_FREQ_44K1, .mode = SBC_MODE_STEREO,
        .bam = SBC_BAM_LOUDNESS, .nblocks = 16, .nsubbands = 8,
        .bitpool = 32 };

    unsigned size = sbc_get_frame_size(&mode);
    TASK_CHECK(size > SBC_HEADER_SIZE && size <= MAX_FRAME);
    TASK_CHECK(sbc_get_frame_bitrate(&mode) > 0);

    uint8_t frame[MAX_FRAME];
    int16_t left[128], right[128], dl[128], dr[128];
    long long energy = 0;

    for (int block = 0; block < 3; block++) {
        for (int i = 0; i < 128; i++) {
            left[i]  = (int16_t)((i * 475 + block * 337) % 10000 - 5000);
            right[i] = (int16_t)((i * 619 + block * 317) % 8000 - 4000);
        }
        TASK_CHECK(sbc_encode(&enc, left, 1, right, 1,
            &mode, frame, size) == 0);

        struct sbc_frame got;
        TASK_CHECK(sbc_probe(frame, &got) == 0);
        TASK_CHECK(got.bitpool == mode.bitpool &&
                   got.mode == SBC_MODE_STEREO);
        TASK_CHECK(sbc_decode(&dec, frame, size,
            &got, dl, 1, dr, 1) == 0);

        for (int i = 0; i < 128; i++)
            energy += (long long)dl[i] * dl[i] + (long long)dr[i] * dr[i];
    }
    TASK_CHECK(energy > 0);

    /* Joint-Stereo and mSBC remain supported */

    struct sbc_frame js = {
        .msbc = false, .freq = SBC_FREQ_48K,
        .mode = SBC_MODE_JOINT_STEREO, .bam = SBC_BAM_SNR,
        .nblocks = 8, .nsubbands = 4, .bitpool = 24 };

    unsigned jsz = sbc_get_frame_size(&js);
    TASK_CHECK(jsz > SBC_HEADER_SIZE && jsz <= MAX_FRAME);

    sbc_reset(&enc);
    sbc_reset(&dec);
    TASK_CHECK(sbc_encode(&enc, left, 1, right, 1, &js, frame, jsz) == 0);

    struct sbc_frame got;
    TASK_CHECK(sbc_probe(frame, &got) == 0);
    TASK_CHECK(got.mode == SBC_MODE_JOINT_STEREO && !got.msbc);
    TASK_CHECK(sbc_decode(&dec, frame, jsz, &got, dl, 1, dr, 1) == 0);

    struct sbc_frame msbc = { .msbc = true };
    int16_t mpcm[SBC_MSBC_SAMPLES], mout[SBC_MSBC_SAMPLES];
    for (int i = 0; i < SBC_MSBC_SAMPLES; i++)
        mpcm[i] = (int16_t)((i * 263) % 9000 - 4500);

    sbc_reset(&enc);
    sbc_reset(&dec);
    TASK_CHECK(sbc_encode(&enc, mpcm, 1, mpcm, 1,
        &msbc, frame, SBC_MSBC_SIZE) == 0);
    TASK_CHECK(sbc_probe(frame, &got) == 0);
    TASK_CHECK(got.msbc && got.mode == SBC_MODE_MONO);
    TASK_CHECK(sbc_decode(&dec, frame, SBC_MSBC_SIZE,
        &got, mout, 1, NULL, 0) == 0);

    return 0;
}

static int case_public_readers_on_repacked(void)
{
    /* The repacked frames are plain SBC frames for the public API */

    struct sbc_frame dual = {
        .msbc = false, .freq = SBC_FREQ_16K,
        .mode = SBC_MODE_DUAL_CHANNEL, .bam = SBC_BAM_SNR,
        .nblocks = 12, .nsubbands = 8, .bitpool = 30 };

    unsigned sz = sbc_get_frame_size(&dual);
    TASK_CHECK(sz > SBC_HEADER_SIZE && sz <= MAX_FRAME);
    TASK_CHECK(sbc_get_freq_hz(dual.freq) == 16000);

    sbc_t enc, dec;
    sbc_reset(&enc);
    sbc_reset(&dec);

    int16_t pl[MAX_NSAMPLES], pr[MAX_NSAMPLES];
    gen_pcm(pl, pr, dual.nblocks * dual.nsubbands, 1);

    uint8_t frame[MAX_FRAME];
    TASK_CHECK(sbc_encode(&enc, pl, 1, pr, 1, &dual, frame, sz) == 0);

    uint8_t fl[MAX_FRAME], fr[MAX_FRAME];
    unsigned nl = sizeof(fl), nr = sizeof(fr);
    TASK_CHECK(sbc_split_frame(frame, sz, fl, &nl, fr, &nr) ==
               SBC_REPACK_OK);

    uint8_t merged[MAX_FRAME];
    unsigned nm = sizeof(merged);
    TASK_CHECK(sbc_merge_frames(fl, nl, fr, nr, merged, &nm) ==
               SBC_REPACK_OK);

    /* Frame descriptions and metrics are consistent through repacking */

    struct sbc_frame src, out;
    TASK_CHECK(sbc_probe(frame, &src) == 0);
    TASK_CHECK(sbc_probe(merged, &out) == 0);
    TASK_CHECK(src.freq == out.freq && src.mode == out.mode &&
               src.bam == out.bam && src.nblocks == out.nblocks &&
               src.nsubbands == out.nsubbands &&
               src.bitpool == out.bitpool);
    TASK_CHECK(sbc_get_frame_bitrate(&src) == sbc_get_frame_bitrate(&out));
    TASK_CHECK(sbc_get_frame_size(&out) == nm);

    int16_t dl[MAX_NSAMPLES], dr[MAX_NSAMPLES];
    TASK_CHECK(sbc_decode(&dec, merged, nm, &out, dl, 1, dr, 1) == 0);

    return 0;
}

/* ----------------------------------------------------------------------------
 *  Case registration
 * ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "repack", "roundtrip_loudness_8sb", case_roundtrip_loudness_8sb },
    { "repack", "roundtrip_snr_8sb",      case_roundtrip_snr_8sb      },
    { "repack", "roundtrip_loudness_4sb", case_roundtrip_loudness_4sb },
    { "repack", "roundtrip_snr_4sb",      case_roundtrip_snr_4sb      },
    { "boundaries", "bitpool_limit",      case_bitpool_limit          },
    { "boundaries", "error_paths",        case_error_paths            },
    { "compatibility", "legacy_encode_decode",
      case_legacy_encode_decode },
    { "compatibility", "public_readers_on_repacked",
      case_public_readers_on_repacked },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
