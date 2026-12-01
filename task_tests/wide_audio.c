#include "../task_support/check.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "linne_encoder.h"
#include "linne_decoder.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "linne_wide_coder.h"
#include "byte_array.h"
#include "static_huffman.h"

/* ====================================================================== */
/* 共通ユーティリティ                                                      */
/* ====================================================================== */

#define TEST_MAX_CHANNELS 2
#define TEST_MAX_BLOCK 4096
#define TEST_MAX_SAMPLES 4200
#define TEST_CAP (1u << 21)

/* 実機を通した32bitロスレス往復 */
static int wide_roundtrip(
    const int32_t *const *input, uint32_t nch, uint32_t num_samples,
    uint32_t block, uint32_t preset, LINNEChannelProcessMethod method,
    int32_t **decoded, uint8_t *packed, uint32_t cap, uint32_t *out_bytes,
    struct LINNEHeader *out_header)
{
    struct LINNEEncoderConfig ec = { TEST_MAX_CHANNELS, TEST_MAX_BLOCK, 3, 128 };
    struct LINNEDecoderConfig dc = { TEST_MAX_CHANNELS, 3, 128, 1, TEST_MAX_BLOCK };
    struct LINNEEncodeParameter p = {
        (uint16_t)nch, 32, 48000, (uint16_t)block, (uint8_t)preset, method, 0, 0 };
    struct LINNEEncoder *e;
    struct LINNEDecoder *d;
    LINNEApiResult ret;

    e = LINNEEncoder_Create(&ec, NULL, 0);
    d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);

    ret = LINNEEncoder_SetEncodeParameter(e, &p);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    ret = LINNEEncoder_EncodeWhole(e, input, num_samples, packed, cap, out_bytes);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    ret = LINNEDecoder_DecodeHeader(packed, *out_bytes, out_header);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    ret = LINNEDecoder_DecodeWhole(d, packed, *out_bytes, decoded, nch, num_samples);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);

    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

static int exact_compare(const int32_t *const *input, int32_t **decoded,
    uint32_t nch, uint32_t num_samples)
{
    uint32_t c, i;
    for (c = 0; c < nch; c++) {
        for (i = 0; i < num_samples; i++) {
            TASK_CHECK(input[c][i] == decoded[c][i]);
        }
    }
    return 0;
}

/* ブロック種別を走査して圧縮/raw/silentの個数を返す */
static int count_block_types(const uint8_t *packed, uint32_t bytes,
    uint32_t *n_compress, uint32_t *n_raw, uint32_t *n_silent)
{
    uint32_t off = LINNE_HEADER_SIZE;
    *n_compress = *n_raw = *n_silent = 0;
    while (off + 11U <= bytes) {
        uint32_t bsize;
        uint8_t type;
        TASK_CHECK(((uint16_t)((packed[off] << 8) | packed[off + 1])) == LINNE_BLOCK_SYNC_CODE);
        bsize = ((uint32_t)packed[off+2] << 24) | ((uint32_t)packed[off+3] << 16)
              | ((uint32_t)packed[off+4] << 8) | packed[off+5];
        type = packed[off + 8];
        if (type == LINNE_BLOCK_DATA_TYPE_COMPRESSDATA) { (*n_compress)++; }
        else if (type == LINNE_BLOCK_DATA_TYPE_RAWDATA) { (*n_raw)++; }
        else if (type == LINNE_BLOCK_DATA_TYPE_SILENT) { (*n_silent)++; }
        off += 6U + bsize;
    }
    TASK_CHECK(off == bytes);
    return 0;
}

/* ====================================================================== */
/* precision グループ                                                      */
/* ====================================================================== */

static int precision_in_phase(void)
{
    static int32_t in[2][TEST_MAX_SAMPLES], snap[2][TEST_MAX_SAMPLES], dec[2][TEST_MAX_SAMPLES];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    uint32_t bytes = 0, i;
    struct LINNEHeader h;
    const uint32_t N = 2048;

    for (i = 0; i < N; i++) {
        double ph = 2.0 * 3.14159265358979323846 * 6.0 * (double)i / (double)N;
        in[0][i] = (int32_t)floor(1.1e9 * sin(ph)) | (int32_t)(i & 0xff);
        in[1][i] = (int32_t)floor(1.1e9 * sin(ph)) | (int32_t)((i * 5 + 3) & 0xff);
    }
    memcpy(snap, in, sizeof in);

    TASK_CHECK(wide_roundtrip(input, 2, N, 1024, 2, LINNE_CH_PROCESS_METHOD_NONE,
        output, packed, sizeof packed, &bytes, &h) == 0);
    TASK_CHECK(h.format_version == 1);
    TASK_CHECK(h.codec_version == 3);
    TASK_CHECK(h.bits_per_sample == 32);
    TASK_CHECK(exact_compare(input, output, 2, N) == 0);
    TASK_CHECK(memcmp(snap, in, sizeof in) == 0);
    for (i = 0; i < N; i++) {
        TASK_CHECK((dec[0][i] & 0xff) == (in[0][i] & 0xff));
    }
    return 0;
}

static int precision_anti_phase(void)
{
    static int32_t in[2][TEST_MAX_SAMPLES], dec[2][TEST_MAX_SAMPLES];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    uint32_t bytes = 0, i;
    struct LINNEHeader h;
    const uint32_t N = 1500;

    for (i = 0; i < N; i++) {
        in[0][i] = (int32_t)(0x30000000 + (int32_t)(i * 97));
        in[1][i] = -in[0][i];
    }
    in[0][0] = INT32_MAX; in[1][0] = INT32_MIN + 1;
    in[0][1] = INT32_MIN; in[1][1] = INT32_MAX - 1;

    TASK_CHECK(wide_roundtrip(input, 2, N, 512, 4, LINNE_CH_PROCESS_METHOD_MS,
        output, packed, sizeof packed, &bytes, &h) == 0);
    TASK_CHECK(h.codec_version == 3);
    TASK_CHECK(exact_compare(input, output, 2, N) == 0);
    return 0;
}

static int precision_negative_odd_and_extremes(void)
{
    static int32_t in[1][TEST_MAX_SAMPLES], dec[1][TEST_MAX_SAMPLES];
    const int32_t *input[1] = { in[0] };
    int32_t *output[1] = { dec[0] };
    static uint8_t packed[TEST_CAP];
    uint32_t bytes = 0, i;
    struct LINNEHeader h;
    const uint32_t N = 777;

    for (i = 0; i < N; i++) {
        in[0][i] = -(int32_t)(2 * i + 1);
    }
    in[0][3] = INT32_MIN;
    in[0][4] = INT32_MAX;
    in[0][5] = INT32_MIN + 1;
    in[0][6] = INT32_MAX - 1;
    in[0][7] = -1;
    in[0][8] = 0;
    in[0][9] = 1;

    TASK_CHECK(wide_roundtrip(input, 1, N, 256, 1, LINNE_CH_PROCESS_METHOD_NONE,
        output, packed, sizeof packed, &bytes, &h) == 0);
    TASK_CHECK(exact_compare(input, output, 1, N) == 0);
    return 0;
}

static int precision_smooth_cross_24bit(void)
{
    static int32_t in[2][TEST_MAX_SAMPLES], dec[2][TEST_MAX_SAMPLES];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    uint32_t bytes = 0, i;
    struct LINNEHeader h;
    const uint32_t N = 3000;
    int crossed = 0;

    for (i = 0; i < N; i++) {
        double ramp = (double)i / (double)N;
        double env = 2.0e7 * ramp;
        double ph = 2.0 * 3.14159265358979 * 3.0 * (double)i / (double)N;
        in[0][i] = (int32_t)floor(env * sin(ph)) + (int32_t)((i * 11) & 0x7f);
        in[1][i] = (int32_t)floor(env * cos(ph * 0.7)) - (int32_t)((i * 13) & 0x7f);
        if ((in[0][i] > 8388608) || (in[0][i] < -8388608)) {
            crossed = 1;
        }
    }
    TASK_CHECK(crossed);

    TASK_CHECK(wide_roundtrip(input, 2, N, 1024, 5, LINNE_CH_PROCESS_METHOD_MS,
        output, packed, sizeof packed, &bytes, &h) == 0);
    TASK_CHECK(exact_compare(input, output, 2, N) == 0);
    return 0;
}

static int precision_all_presets(void)
{
    static int32_t in[1][TEST_MAX_SAMPLES], dec[1][TEST_MAX_SAMPLES];
    const int32_t *input[1] = { in[0] };
    int32_t *output[1] = { dec[0] };
    static uint8_t packed[TEST_CAP];
    uint32_t preset, i;
    const uint32_t N = 1024;

    for (i = 0; i < N; i++) {
        in[0][i] = (int32_t)floor(5.0e8 * sin(2.0 * 3.14159265 * 9.0 * i / N))
                 + (int32_t)(i & 0x3f) - 32;
    }

    for (preset = 0; preset < LINNE_NUM_PARAMETER_PRESETS; preset++) {
        uint32_t bytes = 0;
        struct LINNEHeader h;
        TASK_CHECK(wide_roundtrip(input, 1, N, 1024, preset, LINNE_CH_PROCESS_METHOD_NONE,
            output, packed, sizeof packed, &bytes, &h) == 0);
        TASK_CHECK(h.preset == preset);
        TASK_CHECK(exact_compare(input, output, 1, N) == 0);
    }
    return 0;
}

static int precision_short_tails(void)
{
    static int32_t in[2][TEST_MAX_SAMPLES], dec[2][TEST_MAX_SAMPLES];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    const uint32_t lengths[] = { 1, 2, 255, 256, 257, 513, 1000, 2049, 4097 };
    uint32_t li, i;

    for (li = 0; li < sizeof lengths / sizeof lengths[0]; li++) {
        uint32_t bytes = 0, N = lengths[li];
        struct LINNEHeader h;
        for (i = 0; i < N; i++) {
            in[0][i] = (int32_t)((i * 2654435761u) & 0x7fffffff) - 1000000000;
            in[1][i] = -(in[0][i]) + (int32_t)(i & 0xff);
        }
        TASK_CHECK(wide_roundtrip(input, 2, N, 256, 3, LINNE_CH_PROCESS_METHOD_MS,
            output, packed, sizeof packed, &bytes, &h) == 0);
        TASK_CHECK(exact_compare(input, output, 2, N) == 0);
    }
    return 0;
}

/* ====================================================================== */
/* entropy グループ                                                        */
/* ====================================================================== */

/* 実エンコーダが滑らかな広域信号を実際に圧縮し、rawより小さいこと */
static int entropy_real_compression_beats_raw(void)
{
    static int32_t in[2][TEST_MAX_SAMPLES], dec[2][TEST_MAX_SAMPLES];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    uint32_t bytes = 0, i, nc, nr, ns;
    struct LINNEHeader h;
    const uint32_t N = 2048;
    const uint32_t raw_bytes = 30U + 2U * (N / 1024U) * 11U + 4U * N * 2U;

    for (i = 0; i < N; i++) {
        double ph = 2.0 * 3.14159265358979 * 5.0 * (double)i / (double)N;
        in[0][i] = (int32_t)floor(1.2e9 * sin(ph)) + (int32_t)(i & 0xff);
        in[1][i] = (int32_t)floor(1.15e9 * cos(ph * 1.2)) - (int32_t)(i & 0x0f);
    }

    TASK_CHECK(wide_roundtrip(input, 2, N, 1024, 2, LINNE_CH_PROCESS_METHOD_MS,
        output, packed, sizeof packed, &bytes, &h) == 0);
    TASK_CHECK(count_block_types(packed, bytes, &nc, &nr, &ns) == 0);
    TASK_CHECK(nc >= 1);
    TASK_CHECK(bytes < raw_bytes);
    TASK_CHECK(exact_compare(input, output, 2, N) == 0);
    return 0;
}

/* ---- テスト専用の独立したCビット書き込み器（生産コードは使わない） ---- */
struct ref_bitwriter {
    uint8_t *mem;
    uint64_t bitpos;
    uint32_t cap;
};

static void ref_wopen(struct ref_bitwriter *w, uint8_t *mem, uint32_t cap)
{
    w->mem = mem; w->bitpos = 0; w->cap = cap;
}

static void ref_wput(struct ref_bitwriter *w, uint64_t value, uint32_t nbits)
{
    uint32_t i;
    if (nbits == 0) { return; }
    if (nbits < 64) { value &= (((uint64_t)1 << nbits) - 1U); }
    for (i = 0; i < nbits; i++) {
        uint32_t bi = nbits - 1U - i;
        uint64_t byteidx = (w->bitpos + i) >> 3;
        uint32_t shift = (uint32_t)(7U - ((w->bitpos + i) & 7U));
        uint8_t bit = (uint8_t)((value >> bi) & 1U);
        assert(byteidx < w->cap);
        if (bit) { w->mem[byteidx] |= (uint8_t)(1U << shift); }
        else { w->mem[byteidx] &= (uint8_t)~(1U << shift); }
    }
    w->bitpos += nbits;
}

static void ref_walign(struct ref_bitwriter *w)
{
    uint64_t pad = (8U - (w->bitpos & 7U)) & 7U;
    if (pad) { ref_wput(w, 0, (uint32_t)pad); }
}

/* テスト専用の64bit zigzag */
static uint64_t ref_zz64(int64_t x)
{
    return (x >= 0) ? (((uint64_t)x) << 1) : ((((uint64_t)(-(x + 1))) << 1) | 1U);
}

/* 2の冪による負無限大方向丸め */
static int64_t ref_floor_shift128(__int128_t v, uint32_t sh)
{
    __int128_t q;
    if (v >= 0) { q = v >> sh; }
    else { q = (v - (((__int128_t)1 << sh) - 1)) >> sh; }
    assert(q >= INT64_MIN && q <= INT64_MAX);
    return (int64_t)q;
}

/* 残差1チャンネルを仕様通りに書く（テスト専用） */
static void ref_put_residuals(struct ref_bitwriter *w, const int64_t *r,
    uint32_t n, uint32_t porder, const uint8_t *ks)
{
    uint32_t npart = 1U << porder;
    uint32_t nsmpl = n >> porder;
    uint32_t part, s;
    ref_wput(w, porder, 10);
    for (part = 0; part < npart; part++) { ref_wput(w, ks[part], 6); }
    for (part = 0; part < npart; part++) {
        uint8_t k = ks[part];
        for (s = 0; s < nsmpl; s++) {
            uint64_t u = ref_zz64(r[part * nsmpl + s]);
            uint64_t q = u >> k;
            uint32_t i;
            if (q < 31) {
                for (i = 0; i < q; i++) { ref_wput(w, 0, 1); }
                ref_wput(w, 1, 1);
                if (k) { ref_wput(w, u & (((uint64_t)1 << k) - 1U), k); }
            } else {
                for (i = 0; i < 31; i++) { ref_wput(w, 0, 1); }
                ref_wput(w, 1, 1);
                ref_wput(w, u, 64);
            }
        }
    }
}

/* 手作りv3ブロックのヘッダを構築 */
static void ref_write_block_header(uint8_t *p, uint32_t payload_len, uint8_t type, uint16_t nsamples)
{
    uint8_t *q = p;
    ByteArray_PutUint16BE(q, LINNE_BLOCK_SYNC_CODE);
    ByteArray_PutUint32BE(q, payload_len + 5U);
    ByteArray_PutUint16BE(q, 0); /* CRC後で */
    ByteArray_PutUint8(q, type);
    ByteArray_PutUint16BE(q, nsamples);
    {
        uint16_t crc = LINNEUtility_CalculateCRC16(&p[8], payload_len + 3U);
        ByteArray_WriteUint16BE(&p[6], crc);
    }
}

/* 生産デコーダへ食わせるv3ヘッダ */
static struct LINNEHeader make_v3_header(uint32_t nch, uint32_t nsamples,
    uint32_t block, uint32_t preset, LINNEChannelProcessMethod method)
{
    struct LINNEHeader h;
    memset(&h, 0, sizeof h);
    h.format_version = LINNE_FORMAT_VERSION;
    h.codec_version = LINNE_CODEC_VERSION_WIDE;
    h.num_channels = (uint16_t)nch;
    h.num_samples = nsamples;
    h.sampling_rate = 48000;
    h.bits_per_sample = 32;
    h.num_samples_per_block = block;
    h.preset = (uint8_t)preset;
    h.ch_process_method = method;
    return h;
}

/* 独立した広整数递推で期待PCMを計算（生産の予測器は使わない） */
static void ref_expected_pcm(const int64_t *residual, uint32_t n,
    const int32_t *coef0, uint32_t order0, uint32_t rshift0,
    const int64_t preem_prev[2], const int32_t preem_coef[2],
    int64_t *pcm)
{
    uint32_t i, ord;
    int stage;
    /* 層1は係数0で恒等。層0の合成: x = residual から始める */
    for (i = 0; i < n; i++) { pcm[i] = residual[i]; }
    for (i = 0; i + order0 < n; i++) {
        __int128_t predict = (__int128_t)1 << (rshift0 - 1);
        for (ord = 0; ord < order0; ord++) {
            predict += (__int128_t)coef0[ord] * (__int128_t)pcm[i + ord];
        }
        pcm[i + order0] -= ref_floor_shift128(predict, rshift0);
    }
    /* デエンファシス: 段1→段0 の順 */
    for (stage = 1; stage >= 0; stage--) {
        int64_t prev = preem_prev[stage];
        int32_t coef = preem_coef[stage];
        for (i = 0; i < n; i++) {
            __int128_t prod = (__int128_t)prev * (__int128_t)coef;
            pcm[i] += ref_floor_shift128(prod, LINNE_PREEMPHASIS_COEF_SHIFT);
            prev = pcm[i];
        }
    }
}

/* 非ゼロ層パラメータとプリエンファシスを持つ手作りブロックの往復 */
static int entropy_handcrafted_nonzero_params(void)
{
    enum { N = 64 };
    static uint8_t block[1024];
    static int32_t out[1][N];
    int32_t *buf[1] = { out[0] };
    struct ref_bitwriter w;
    struct LINNEDecoderConfig dc = { 1, 3, 128, 1, TEST_MAX_BLOCK };
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEHeader h;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    const struct LINNEParameterPreset *preset = &g_linne_parameter_preset[0];
    int64_t residual[N], expected[N], pcm64[N];
    int64_t preem_prev[2];
    int32_t preem_coef[2];
    int32_t coef0[2];
    uint32_t rshift0 = 5;
    uint32_t payload_len, payload_bits, decode_size = 0, ndec = 0;
    uint32_t i, l;
    uint8_t ks[2] = { 0, 1 };
    LINNEApiResult ret;

    TASK_CHECK(d != NULL);

    /* 残差は小さく、int32に収まる期待PCMになるよう選ぶ */
    for (i = 0; i < N; i++) { residual[i] = (int64_t)((int32_t)(i % 7) - 3); }

    preem_prev[0] = 100; preem_prev[1] = -50;
    preem_coef[0] = 1; preem_coef[1] = 1;
    /* 安定な小係数（rshift5で各1/32のフィードバック、和<1）。両方非ゼロ */
    coef0[0] = 1; coef0[1] = 1;

    memset(block, 0, sizeof block);
    ref_wopen(&w, block + 11, (uint32_t)sizeof block - 11U);

    /* プリエンファシス: 1ch × 2段 */
    for (l = 0; l < 2; l++) {
        ref_wput(&w, ref_zz64(preem_prev[l]), 64);
        ref_wput(&w, (uint64_t)preem_coef[l], LINNE_PREEMPHASIS_COEF_SHIFT - 1U);
    }
    /* ハフマン符号は周波数表から木を起こして取得（予測器/ビット書き込み器ではない） */
    StaticHuffman_BuildHuffmanTree(preset->coef_symbol_freq_table,
        preset->num_coef_symbols, &tree);
    StaticHuffman_ConvertTreeToCodes(&tree, &codes);
    /* 層0: units=1(log0), rshift0, 2係数[+1,-1] → zigzag symbol [2,1] */
    ref_wput(&w, 0, LINNE_LOG2_NUM_UNITS_BITWIDTH);
    ref_wput(&w, rshift0, LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
    ref_wput(&w, codes.codes[LINNEWide_SInt32ToUInt32(coef0[0])].code,
        codes.codes[LINNEWide_SInt32ToUInt32(coef0[0])].bit_count);
    ref_wput(&w, codes.codes[LINNEWide_SInt32ToUInt32(coef0[1])].code,
        codes.codes[LINNEWide_SInt32ToUInt32(coef0[1])].bit_count);
    /* 層1: units=1, rshift=8, 32係数すべて0 */
    ref_wput(&w, 0, LINNE_LOG2_NUM_UNITS_BITWIDTH);
    ref_wput(&w, 8, LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
    for (i = 0; i < preset->layer_num_params_list[1]; i++) {
        ref_wput(&w, codes.codes[0].code, codes.codes[0].bit_count);
    }
    /* 残差 porder=1, k=0/1 */
    ref_put_residuals(&w, residual, N, 1, ks);
    ref_walign(&w);
    payload_bits = (uint32_t)w.bitpos;
    TASK_CHECK((payload_bits & 7U) == 0);
    payload_len = payload_bits / 8U;

    ref_write_block_header(block, payload_len, LINNE_BLOCK_DATA_TYPE_COMPRESSDATA, N);

    /* 期待PCMを広整数递推で計算 */
    ref_expected_pcm(residual, N, coef0, 2, rshift0, preem_prev, preem_coef, expected);
    for (i = 0; i < N; i++) {
        TASK_CHECK(expected[i] >= INT32_MIN && expected[i] <= INT32_MAX);
        pcm64[i] = expected[i];
    }

    h = make_v3_header(1, N, TEST_MAX_BLOCK, 0, LINNE_CH_PROCESS_METHOD_NONE);
    ret = LINNEDecoder_SetHeader(d, &h);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    ret = LINNEDecoder_DecodeBlock(d, block, 11U + payload_len, buf, 1, N,
        &decode_size, &ndec);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    TASK_CHECK(ndec == N);
    TASK_CHECK(decode_size == 11U + payload_len);
    for (i = 0; i < N; i++) {
        TASK_CHECK(out[0][i] == (int32_t)pcm64[i]);
    }
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 31閾値の両側・k=0/63・広残差・リテラルを手作りで検査 */
static int entropy_handcrafted_rice_thresholds(void)
{
    enum { N = 64 };
    static uint8_t block[1024];
    static int32_t out[1][N];
    int32_t *buf[1] = { out[0] };
    struct ref_bitwriter w;
    struct LINNEDecoderConfig dc = { 1, 3, 128, 1, TEST_MAX_BLOCK };
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEHeader h;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    const struct LINNEParameterPreset *preset = &g_linne_parameter_preset[0];
    int64_t residual[N];
    int64_t preem_prev[2] = { 0, 0 };
    int32_t preem_coef[2] = { 0, 0 };
    uint32_t payload_len, decode_size = 0, ndec = 0, i, l;
    uint8_t ks[2] = { 0, 63 };
    LINNEApiResult ret;

    TASK_CHECK(d != NULL);

    /* パーティション0(k=0): q<31側とq>=31(リテラル)側を両方含む */
    for (i = 0; i < 32; i++) {
        if (i == 10) { residual[i] = 16; }  /* u=32 → q=32 >=31 → リテラル */
        else if (i == 11) { residual[i] = 15; } /* u=30 → q=30 <31 */
        else if (i == 12) { residual[i] = -16; } /* u=31 → q=31 リテラル */
        else { residual[i] = (int64_t)(i % 5); }
    }
    /* パーティション1(k=63): 上位ビットが0/1の両方 */
    for (i = 32; i < 64; i++) {
        residual[i] = ((i & 1) == 0)
            ? ((int64_t)(int32_t)i - 48)
            : -((int64_t)(int32_t)i - 40);
    }

    memset(block, 0, sizeof block);
    ref_wopen(&w, block + 11, (uint32_t)sizeof block - 11U);
    for (l = 0; l < 2; l++) {
        ref_wput(&w, ref_zz64(preem_prev[l]), 64);
        ref_wput(&w, (uint64_t)preem_coef[l], LINNE_PREEMPHASIS_COEF_SHIFT - 1U);
    }
    StaticHuffman_BuildHuffmanTree(preset->coef_symbol_freq_table,
        preset->num_coef_symbols, &tree);
    StaticHuffman_ConvertTreeToCodes(&tree, &codes);
    /* 両層とも係数0（恒等） */
    for (l = 0; l < preset->num_layers; l++) {
        uint32_t order = preset->layer_num_params_list[l];
        ref_wput(&w, 0, LINNE_LOG2_NUM_UNITS_BITWIDTH);
        ref_wput(&w, 8, LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
        for (i = 0; i < order; i++) {
            ref_wput(&w, codes.codes[0].code, codes.codes[0].bit_count);
        }
    }
    ref_put_residuals(&w, residual, N, 1, ks);
    ref_walign(&w);
    TASK_CHECK((w.bitpos & 7U) == 0);
    payload_len = (uint32_t)(w.bitpos / 8U);
    ref_write_block_header(block, payload_len, LINNE_BLOCK_DATA_TYPE_COMPRESSDATA, N);

    h = make_v3_header(1, N, TEST_MAX_BLOCK, 0, LINNE_CH_PROCESS_METHOD_NONE);
    ret = LINNEDecoder_SetHeader(d, &h);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    ret = LINNEDecoder_DecodeBlock(d, block, 11U + payload_len, buf, 1, N,
        &decode_size, &ndec);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);
    TASK_CHECK(ndec == N);
    /* 係数/プリエンファシスが0なので出力==残差 */
    for (i = 0; i < N; i++) {
        TASK_CHECK(out[0][i] == (int32_t)residual[i]);
    }
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 切り詰めと不正ブロック長がエラーになること */
static int entropy_truncation_and_bad_length(void)
{
    enum { N = 64 };
    static uint8_t block[1024];
    static int32_t out[1][N];
    int32_t *buf[1] = { out[0] };
    struct ref_bitwriter w;
    struct LINNEDecoderConfig dc = { 1, 3, 128, 1, TEST_MAX_BLOCK };
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEHeader h;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    const struct LINNEParameterPreset *preset = &g_linne_parameter_preset[0];
    int64_t residual[N];
    int64_t preem_prev[2] = { 5, -5 };
    int32_t preem_coef[2] = { 2, 0 };
    uint8_t ks[1] = { 0 };
    uint32_t payload_len, decode_size = 0, ndec = 0, i, l;
    LINNEApiResult ret;

    TASK_CHECK(d != NULL);
    for (i = 0; i < N; i++) { residual[i] = (int64_t)((int32_t)(i % 9) - 4); }

    memset(block, 0, sizeof block);
    ref_wopen(&w, block + 11, (uint32_t)sizeof block - 11U);
    for (l = 0; l < 2; l++) {
        ref_wput(&w, ref_zz64(preem_prev[l]), 64);
        ref_wput(&w, (uint64_t)preem_coef[l], LINNE_PREEMPHASIS_COEF_SHIFT - 1U);
    }
    StaticHuffman_BuildHuffmanTree(preset->coef_symbol_freq_table,
        preset->num_coef_symbols, &tree);
    StaticHuffman_ConvertTreeToCodes(&tree, &codes);
    for (l = 0; l < preset->num_layers; l++) {
        uint32_t order = preset->layer_num_params_list[l];
        ref_wput(&w, 0, LINNE_LOG2_NUM_UNITS_BITWIDTH);
        ref_wput(&w, 8, LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
        for (i = 0; i < order; i++) {
            ref_wput(&w, codes.codes[0].code, codes.codes[0].bit_count);
        }
    }
    ref_put_residuals(&w, residual, N, 0, ks);
    ref_walign(&w);
    payload_len = (uint32_t)(w.bitpos / 8U);
    ref_write_block_header(block, payload_len, LINNE_BLOCK_DATA_TYPE_COMPRESSDATA, N);

    h = make_v3_header(1, N, TEST_MAX_BLOCK, 0, LINNE_CH_PROCESS_METHOD_NONE);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &h) == LINNE_APIRESULT_OK);

    /* 正常系が通ること */
    ret = LINNEDecoder_DecodeBlock(d, block, 11U + payload_len, buf, 1, N,
        &decode_size, &ndec);
    TASK_CHECK(ret == LINNE_APIRESULT_OK);

    /* 切り詰め: 1バイト不足はエラー */
    ret = LINNEDecoder_DecodeBlock(d, block, 11U + payload_len - 1U, buf, 1, N,
        &decode_size, &ndec);
    TASK_CHECK(ret != LINNE_APIRESULT_OK);

    /* 不正なパーティション: porderを満たさないブロック長(N=63)は別ブロックで */
    {
        static uint8_t bad[1024];
        struct ref_bitwriter bw;
        int64_t r63[63];
        uint8_t k1[2] = { 0, 0 };
        uint32_t plen;
        for (i = 0; i < 63; i++) { r63[i] = (int64_t)((int32_t)i - 31); }
        memset(bad, 0, sizeof bad);
        ref_wopen(&bw, bad + 11, sizeof bad - 11U);
        for (l = 0; l < 2; l++) { ref_wput(&bw, 0, 64); ref_wput(&bw, 0, 4); }
        for (l = 0; l < preset->num_layers; l++) {
            uint32_t order = preset->layer_num_params_list[l];
            ref_wput(&bw, 0, 3); ref_wput(&bw, 8, 4);
            for (i = 0; i < order; i++) { ref_wput(&bw, codes.codes[0].code, codes.codes[0].bit_count); }
        }
        /* porder=1 を宣言するが63は2で割り切れない → 不正パーティション */
        ref_put_residuals(&bw, r63, 63, 1, k1);
        ref_walign(&bw);
        plen = (uint32_t)(bw.bitpos / 8U);
        ref_write_block_header(bad, plen, LINNE_BLOCK_DATA_TYPE_COMPRESSDATA, 63);
        ret = LINNEDecoder_DecodeBlock(d, bad, 11U + plen, buf, 1, N,
            &decode_size, &ndec);
        TASK_CHECK(ret != LINNE_APIRESULT_OK);
    }

    /* ブロック長の水増し: 実データを超える宣言はINSUFFICIENT_DATA */
    {
        static uint8_t infl[1024];
        uint32_t bsize;
        memcpy(infl, block, 11U + payload_len);
        bsize = payload_len + 5U + 16U;
        ByteArray_WriteUint32BE(&infl[2], bsize);
        ret = LINNEDecoder_DecodeBlock(d, infl, 11U + payload_len, buf, 1, N,
            &decode_size, &ndec);
        TASK_CHECK(ret == LINNE_APIRESULT_INSUFFICIENT_DATA);
    }

    LINNEDecoder_Destroy(d);
    return 0;
}

/* ====================================================================== */
/* compatibility グループ                                                  */
/* ====================================================================== */

/* legacy16.linne の完全バイト一致 */
static int compat_legacy16_exact_bytes(void)
{
    enum { N = 2048, CAP = 65536 };
    static int32_t left[N], right[N], a[N], b[N];
    const int32_t *input[2] = { left, right };
    int32_t *output[2] = { a, b };
    static uint8_t packed[CAP], gold[CAP];
    uint32_t bytes = 0, i;
    struct LINNEHeader h;
    struct LINNEEncoderConfig ec = { 2, 1024, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1, 0 };
    struct LINNEEncodeParameter p = { 2, 16, 48000, 1024, 0, LINNE_CH_PROCESS_METHOD_MS, 0, 0 };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    FILE *f;
    long goldsize;
    TASK_CHECK(e != NULL && d != NULL);

    /* baseline.c と同一のPCM生成 */
    for (i = 0; i < N; i++) {
        left[i] = (int32_t)(i % 101 - 50) * 37;
        right[i] = left[i] + (int32_t)(i % 3 - 1);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(e, input, N, packed, CAP, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_DecodeHeader(packed, bytes, &h) == LINNE_APIRESULT_OK);
    TASK_CHECK(h.codec_version == 2 && h.bits_per_sample == 16);
    TASK_CHECK(LINNEDecoder_DecodeWhole(d, packed, bytes, output, 2, N) == LINNE_APIRESULT_OK);
    TASK_CHECK(memcmp(left, a, sizeof left) == 0);
    TASK_CHECK(memcmp(right, b, sizeof right) == 0);

    f = fopen("task_support/fixtures/legacy16.linne", "rb");
    TASK_CHECK(f != NULL);
    goldsize = (long)fread(gold, 1, CAP, f);
    fclose(f);
    TASK_CHECK((uint32_t)goldsize == bytes);
    TASK_CHECK(memcmp(gold, packed, bytes) == 0);

    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 旧ビット深度(8/16/24)はv2のまま往復 */
static int compat_legacy_bit_depths(void)
{
    static int32_t in[1][600], dec[1][600];
    const int32_t *input[1] = { in[0] };
    int32_t *output[1] = { dec[0] };
    static uint8_t packed[TEST_CAP];
    const uint16_t depths[] = { 8, 16, 24 };
    uint32_t di, i;
    const uint32_t N = 600;

    for (di = 0; di < 3; di++) {
        struct LINNEEncoderConfig ec = { 1, 1024, 3, 128 };
        struct LINNEDecoderConfig dc = { 1, 3, 128, 1, 0 };
        struct LINNEEncodeParameter p = { 1, depths[di], 48000, 256, 2, LINNE_CH_PROCESS_METHOD_NONE, 0, 0 };
        struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
        struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
        uint32_t bytes = 0;
        struct LINNEHeader h;
        int64_t lim = (int64_t)1 << (depths[di] - 1);
        TASK_CHECK(e != NULL && d != NULL);
        for (i = 0; i < N; i++) {
            in[0][i] = (int32_t)((i % 201) - 100);
            if ((int64_t)in[0][i] >= lim) { in[0][i] = (int32_t)(lim - 1); }
            if ((int64_t)in[0][i] < -lim) { in[0][i] = (int32_t)(-lim); }
        }
        TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEEncoder_EncodeWhole(e, input, N, packed, sizeof packed, &bytes) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEDecoder_DecodeHeader(packed, bytes, &h) == LINNE_APIRESULT_OK);
        TASK_CHECK(h.codec_version == 2);
        TASK_CHECK(h.bits_per_sample == depths[di]);
        TASK_CHECK(LINNEDecoder_DecodeWhole(d, packed, bytes, output, 1, N) == LINNE_APIRESULT_OK);
        TASK_CHECK(exact_compare(input, output, 1, N) == 0);
        LINNEEncoder_Destroy(e);
        LINNEDecoder_Destroy(d);
    }
    return 0;
}

/* 単一ブロックと整ファイルのバイト一致 */
static int compat_block_vs_whole(void)
{
    enum { N = 1024, CAP = 65536 };
    static int32_t in[2][N], a[2][N], b[2][N];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *out_whole[2] = { a[0], a[1] };
    int32_t *out_block[2] = { b[0], b[1] };
    static uint8_t whole[CAP], oneblock[CAP];
    uint32_t whole_bytes = 0, block_bytes = 0, i;
    struct LINNEEncoderConfig ec = { 2, 1024, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1, 0 };
    struct LINNEEncodeParameter p = { 2, 16, 48000, 1024, 0, LINNE_CH_PROCESS_METHOD_MS, 0, 0 };
    struct LINNEEncoder *ew = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEEncoder *eb = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(ew != NULL && eb != NULL && d != NULL);

    for (i = 0; i < N; i++) {
        in[0][i] = (int32_t)((i % 71) - 35) * 257;
        in[1][i] = (int32_t)((i % 13) - 6) * 1009;
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(ew, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(eb, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(ew, input, N, whole, CAP, &whole_bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeBlock(eb, input, N, oneblock, CAP, &block_bytes) == LINNE_APIRESULT_OK);

    /* 整ファイルの先頭ブロックと単一ブロック出力が一致 */
    TASK_CHECK(whole_bytes == LINNE_HEADER_SIZE + block_bytes);
    TASK_CHECK(memcmp(whole + LINNE_HEADER_SIZE, oneblock, block_bytes) == 0);

    TASK_CHECK(LINNEDecoder_DecodeWhole(d, whole, whole_bytes, out_whole, 2, N) == LINNE_APIRESULT_OK);
    TASK_CHECK(exact_compare(input, out_whole, 2, N) == 0);
    LINNEEncoder_Destroy(ew);
    LINNEEncoder_Destroy(eb);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 外部workの両側センチネル */
static int compat_external_work_sentinels(void)
{
    enum { N = 512, GUARD = 32 };
    static int32_t in[2][N], dec[2][N];
    const int32_t *input[2] = { in[0], in[1] };
    int32_t *output[2] = { dec[0], dec[1] };
    static uint8_t packed[TEST_CAP];
    struct LINNEEncoderConfig ec = { 2, 1024, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1, 1024 };
    int32_t esize = LINNEEncoder_CalculateWorkSize(&ec);
    int32_t dsize = LINNEDecoder_CalculateWorkSize(&dc);
    uint8_t *ebase, *dbase, *ework, *dwork;
    struct LINNEEncoder *e;
    struct LINNEDecoder *d;
    struct LINNEEncodeParameter p = { 2, 32, 48000, 512, 1, LINNE_CH_PROCESS_METHOD_MS, 0, 0 };
    uint32_t bytes = 0, i;
    const uint8_t canary = 0xA5;

    TASK_CHECK(esize > 0 && dsize > 0);
    ebase = (uint8_t *)malloc((size_t)esize + 2U * GUARD);
    dbase = (uint8_t *)malloc((size_t)dsize + 2U * GUARD);
    TASK_CHECK(ebase != NULL && dbase != NULL);
    memset(ebase, canary, (size_t)esize + 2U * GUARD);
    memset(dbase, canary, (size_t)dsize + 2U * GUARD);
    ework = ebase + GUARD;
    dwork = dbase + GUARD;

    e = LINNEEncoder_Create(&ec, ework, esize);
    d = LINNEDecoder_Create(&dc, dwork, dsize);
    TASK_CHECK(e != NULL && d != NULL);
    for (i = 0; i < N; i++) {
        in[0][i] = (int32_t)floor(8.0e8 * sin(2.0 * 3.14159 * 4 * i / N)) + (i & 0xff);
        in[1][i] = -in[0][i] + (int32_t)(i & 0x03);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(e, input, N, packed, sizeof packed, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_DecodeWhole(d, packed, bytes, output, 2, N) == LINNE_APIRESULT_OK);
    TASK_CHECK(exact_compare(input, output, 2, N) == 0);

    /* センチネルが破壊されていない */
    for (i = 0; i < GUARD; i++) {
        TASK_CHECK(ebase[i] == canary);
        TASK_CHECK(ebase[GUARD + (uint32_t)esize + i] == canary);
        TASK_CHECK(dbase[i] == canary);
        TASK_CHECK(dbase[GUARD + (uint32_t)dsize + i] == canary);
    }
    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    free(ebase);
    free(dbase);
    return 0;
}

/* 2インスタンスの交差実行 */
static int compat_two_instances_interleaved(void)
{
    enum { N1 = 700, N2 = 900, CAP = 1 << 20 };
    static int32_t in1[2][N1], in2[2][N2], o1[2][N1], o2[2][N2];
    const int32_t *inp1[2] = { in1[0], in1[1] };
    const int32_t *inp2[2] = { in2[0], in2[1] };
    int32_t *out1[2] = { o1[0], o1[1] };
    int32_t *out2[2] = { o2[0], o2[1] };
    static uint8_t pk1[CAP], pk2[CAP];
    uint32_t b1 = 0, b2 = 0, i;
    struct LINNEEncoderConfig ec = { 2, 1024, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1, 1024 };
    struct LINNEEncodeParameter p1 = { 2, 32, 48000, 512, 1, LINNE_CH_PROCESS_METHOD_MS, 0, 0 };
    struct LINNEEncodeParameter p2 = { 2, 32, 48000, 256, 4, LINNE_CH_PROCESS_METHOD_NONE, 0, 0 };
    struct LINNEEncoder *e1 = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEEncoder *e2 = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d1 = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEDecoder *d2 = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(e1 && e2 && d1 && d2);

    for (i = 0; i < N1; i++) {
        in1[0][i] = (int32_t)floor(7.0e8 * sin(2.0 * 3.14159 * 5 * i / N1)) + (i & 0x1f);
        in1[1][i] = (int32_t)floor(6.0e8 * cos(2.0 * 3.14159 * 3 * i / N1));
    }
    for (i = 0; i < N2; i++) {
        in2[0][i] = (int32_t)floor(9.0e8 * sin(2.0 * 3.14159 * 7 * i / N2)) - (i & 0x0f);
        in2[1][i] = (int32_t)floor(5.0e8 * cos(2.0 * 3.14159 * 2 * i / N2)) + (i & 0x7);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e1, &p1) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e2, &p2) == LINNE_APIRESULT_OK);

    /* 交差でブロック符号化（e2は256ブロック: 256+256+256+末尾132） */
    {
        const int32_t *sub1[2] = { &inp1[0][512], &inp1[1][512] };
        const int32_t *sub2a[2] = { &inp2[0][256], &inp2[1][256] };
        const int32_t *sub2b[2] = { &inp2[0][512], &inp2[1][512] };
        const int32_t *sub2c[2] = { &inp2[0][768], &inp2[1][768] };
        TASK_CHECK(LINNEEncoder_EncodeBlock(e1, inp1, 512, pk1, CAP, &b1) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEEncoder_EncodeBlock(e2, inp2, 256, pk2, CAP, &b2) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEEncoder_EncodeBlock(e1, sub1, N1 - 512, pk1 + b1, CAP - b1, &i) == LINNE_APIRESULT_OK);
        b1 += i;
        TASK_CHECK(LINNEEncoder_EncodeBlock(e2, sub2a, 256, pk2 + b2, CAP - b2, &i) == LINNE_APIRESULT_OK);
        b2 += i;
        TASK_CHECK(LINNEEncoder_EncodeBlock(e2, sub2b, 256, pk2 + b2, CAP - b2, &i) == LINNE_APIRESULT_OK);
        b2 += i;
        TASK_CHECK(LINNEEncoder_EncodeBlock(e2, sub2c, N2 - 768, pk2 + b2, CAP - b2, &i) == LINNE_APIRESULT_OK);
        b2 += i;
    }

    /* ヘッダを別途付けてDecodeWholeするため、手書きヘッダ + ブロック列 */
    {
        struct LINNEHeader h1 = make_v3_header(2, N1, 512, 1, LINNE_CH_PROCESS_METHOD_MS);
        struct LINNEHeader h2 = make_v3_header(2, N2, 256, 4, LINNE_CH_PROCESS_METHOD_NONE);
        static uint8_t full1[CAP], full2[CAP];
        uint32_t f1 = 0, f2 = 0;
        TASK_CHECK(LINNEEncoder_EncodeHeader(&h1, full1, CAP) == LINNE_APIRESULT_OK);
        f1 = LINNE_HEADER_SIZE;
        memcpy(full1 + f1, pk1, b1); f1 += b1;
        TASK_CHECK(LINNEEncoder_EncodeHeader(&h2, full2, CAP) == LINNE_APIRESULT_OK);
        f2 = LINNE_HEADER_SIZE;
        memcpy(full2 + f2, pk2, b2); f2 += b2;
        TASK_CHECK(LINNEDecoder_DecodeWhole(d1, full1, f1, out1, 2, N1) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEDecoder_DecodeWhole(d2, full2, f2, out2, 2, N2) == LINNE_APIRESULT_OK);
    }
    TASK_CHECK(exact_compare(inp1, out1, 2, N1) == 0);
    TASK_CHECK(exact_compare(inp2, out2, 2, N2) == 0);

    LINNEEncoder_Destroy(e1); LINNEEncoder_Destroy(e2);
    LINNEDecoder_Destroy(d1); LINNEDecoder_Destroy(d2);
    return 0;
}

/* ====================================================================== */
/* 登録                                                                    */
/* ====================================================================== */

const struct task_case task_cases[] = {
    /* precision */
    { "precision", "in_phase", precision_in_phase },
    { "precision", "anti_phase", precision_anti_phase },
    { "precision", "negative_odd_extremes", precision_negative_odd_and_extremes },
    { "precision", "smooth_cross_24bit", precision_smooth_cross_24bit },
    { "precision", "all_presets", precision_all_presets },
    { "precision", "short_tails", precision_short_tails },
    /* entropy */
    { "entropy", "real_compression_beats_raw", entropy_real_compression_beats_raw },
    { "entropy", "handcrafted_nonzero_params", entropy_handcrafted_nonzero_params },
    { "entropy", "handcrafted_rice_thresholds", entropy_handcrafted_rice_thresholds },
    { "entropy", "truncation_and_bad_length", entropy_truncation_and_bad_length },
    /* compatibility */
    { "compatibility", "legacy16_exact_bytes", compat_legacy16_exact_bytes },
    { "compatibility", "legacy_bit_depths", compat_legacy_bit_depths },
    { "compatibility", "block_vs_whole", compat_block_vs_whole },
    { "compatibility", "external_work_sentinels", compat_external_work_sentinels },
    { "compatibility", "two_instances_interleaved", compat_two_instances_interleaved },
};
const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
