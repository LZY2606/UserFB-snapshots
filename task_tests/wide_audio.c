#include "../task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "linne.h"
#include "linne_encoder.h"
#include "linne_decoder.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "linne_wide.h"
#include "static_huffman.h"

/* ====================================================================== */
/* 共通ユーティリティ                                                     */
/* ====================================================================== */

#define TEST_MAX_SAMPLES 4200
#define TEST_CAP_BYTES   (1u << 20)

static int32_t g_in_l[TEST_MAX_SAMPLES];
static int32_t g_in_r[TEST_MAX_SAMPLES];
static int32_t g_out_l[TEST_MAX_SAMPLES];
static int32_t g_out_r[TEST_MAX_SAMPLES];
static uint8_t g_packed[1u << 20];

/* 独立したテスト用MSB-firstビットライタ（生産コードのライタは使わない） */
struct ref_bit_writer {
    uint8_t *data;
    uint32_t cap;
    uint32_t byte_pos;
    uint64_t acc;
    uint32_t bits;
};

static void ref_writer_open(struct ref_bit_writer *w, uint8_t *data, uint32_t cap)
{
    w->data = data;
    w->cap = cap;
    w->byte_pos = 0;
    w->acc = 0;
    w->bits = 0;
}

static void ref_writer_put(struct ref_bit_writer *w, uint64_t val, uint32_t nbits)
{
    uint32_t i;
    for (i = 0; i < nbits; i++) {
        const uint32_t bit = (uint32_t)((val >> (nbits - 1u - i)) & 1ULL);
        w->acc = (w->acc << 1) | (uint64_t)bit;
        w->bits++;
        if (w->bits == 8u) {
            w->data[w->byte_pos++] = (uint8_t)w->acc;
            w->acc = 0;
            w->bits = 0;
        }
    }
}

static uint32_t ref_writer_flush(struct ref_bit_writer *w)
{
    if (w->bits > 0u) {
        w->acc <<= (8u - w->bits);
        w->data[w->byte_pos++] = (uint8_t)w->acc;
        w->acc = 0;
        w->bits = 0;
    }
    return w->byte_pos;
}

/* テスト用Riceシンボル書き出し（仕様書通りの独立実装） */
static void ref_put_symbol(struct ref_bit_writer *w, uint64_t u, uint32_t k)
{
    const uint64_t q = u >> k;
    uint64_t mask = (k >= 64u) ? UINT64_MAX : ((1ULL << k) - 1ULL);
    uint32_t i;
    if (q < 31ULL) {
        for (i = 0; i < (uint32_t)q; i++) {
            ref_writer_put(w, 0, 1);
        }
        ref_writer_put(w, 1, 1);
        if (k > 0u) {
            ref_writer_put(w, u & mask, k);
        }
    } else {
        for (i = 0; i < 31u; i++) {
            ref_writer_put(w, 0, 1);
        }
        ref_writer_put(w, 1, 1);
        ref_writer_put(w, u, 64);
    }
}

static uint64_t ref_zigzag(int64_t x)
{
    return (x >= 0) ? ((uint64_t)x << 1) : (((uint64_t)(-(x + 1)) << 1) | 1ULL);
}

/* ====================================================================== */
/* precision グループ                                                     */
/* ====================================================================== */

static int run_whole_roundtrip(
        uint32_t num_channels, uint32_t block_size, uint8_t preset,
        LINNEChannelProcessMethod method, uint32_t num_samples,
        const int32_t *const *input, int32_t **output)
{
    struct LINNEEncoderConfig ec;
    struct LINNEDecoderConfig dc;
    struct LINNEEncodeParameter p;
    struct LINNEEncoder *e;
    struct LINNEDecoder *d;
    struct LINNEHeader h;
    uint32_t bytes = 0;
    LINNEApiResult r;

    ec.max_num_channels = num_channels;
    ec.max_num_samples_per_block = LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK;
    ec.max_num_layers = 3;
    ec.max_num_parameters_per_layer = 128;
    dc.max_num_channels = num_channels;
    dc.max_num_layers = 3;
    dc.max_num_parameters_per_layer = 128;
    dc.check_crc = 1;

    e = LINNEEncoder_Create(&ec, NULL, 0);
    d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);

    p.num_channels = (uint16_t)num_channels;
    p.bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE;
    p.sampling_rate = LINNE_WIDE_SAMPLING_RATE;
    p.num_samples_per_block = (uint16_t)block_size;
    p.preset = preset;
    p.ch_process_method = method;
    p.enable_learning = 0;
    p.num_afmethod_iterations = 0;

    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    r = LINNEEncoder_EncodeWhole(e, input, num_samples, g_packed, TEST_CAP_BYTES, &bytes);
    TASK_CHECK(r == LINNE_APIRESULT_OK);
    TASK_CHECK(bytes > LINNE_HEADER_SIZE);

    TASK_CHECK(LINNEDecoder_DecodeHeader(g_packed, bytes, &h) == LINNE_APIRESULT_OK);
    TASK_CHECK(h.format_version == LINNE_FORMAT_VERSION);
    TASK_CHECK(h.codec_version == LINNE_CODEC_VERSION_WIDE);
    TASK_CHECK(h.bits_per_sample == LINNE_WIDE_BITS_PER_SAMPLE);
    TASK_CHECK(h.num_channels == num_channels);
    TASK_CHECK(h.sampling_rate == LINNE_WIDE_SAMPLING_RATE);
    TASK_CHECK(h.num_samples == num_samples);

    memset(output[0], 0xCC, sizeof(int32_t) * num_samples);
    if (num_channels == 2u) {
        memset(output[1], 0xDD, sizeof(int32_t) * num_samples);
    }
    TASK_CHECK(LINNEDecoder_DecodeWhole(d, g_packed, bytes, output, num_channels, num_samples)
            == LINNE_APIRESULT_OK);

    {
        uint32_t ch, i;
        for (ch = 0; ch < num_channels; ch++) {
            for (i = 0; i < num_samples; i++) {
                TASK_CHECK(output[ch][i] == input[ch][i]);
            }
        }
    }

    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 同相・反相・負奇数・INT32_MIN/MAXを含む厳しい波形 */
static int precision_extremes_none(void)
{
    const int32_t *in[1] = { g_in_l };
    int32_t *out[1] = { g_out_l };
    uint32_t i;
    const int32_t vals[8] = {
        INT32_MIN, INT32_MAX, 0, -1, 1, -2147483647, 2147483646, -3
    };
    for (i = 0; i < TEST_MAX_SAMPLES; i++) {
        g_in_l[i] = vals[i % 8u];
    }
    return run_whole_roundtrip(1, 1024, 0, LINNE_CH_PROCESS_METHOD_NONE, TEST_MAX_SAMPLES, in, out);
}

static int precision_extremes_ms(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t *out[2] = { g_out_l, g_out_r };
    uint32_t i;
    /* 全幅に近い二声道で、MSの差がINT32範囲を超える組 */
    for (i = 0; i < TEST_MAX_SAMPLES; i++) {
        g_in_l[i] = (i & 1u) ? INT32_MAX : INT32_MIN;
        g_in_r[i] = (i & 1u) ? INT32_MIN : INT32_MAX;
    }
    return run_whole_roundtrip(2, 1024, 2, LINNE_CH_PROCESS_METHOD_MS, TEST_MAX_SAMPLES, in, out);
}

/* 24bit範囲をまたぐ滑らかな波形（低8bitも非ゼロ） */
static int precision_smooth_cross24(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t *out[2] = { g_out_l, g_out_r };
    uint32_t i;
    for (i = 0; i < TEST_MAX_SAMPLES; i++) {
        const double phase = 2.0 * 3.14159265358979323846 * (double)i / 512.0;
        double s0 = sin(phase) * ((double)INT32_MAX * 0.9);
        double s1 = cos(phase * 0.5) * ((double)INT32_MAX * 0.7);
        g_in_l[i] = (int32_t)llround(s0) | (int32_t)(i & 0xFF);
        g_in_r[i] = (int32_t)llround(s1) | (int32_t)((i * 3) & 0xFF);
    }
    return run_whole_roundtrip(2, 2048, 5, LINNE_CH_PROCESS_METHOD_MS, TEST_MAX_SAMPLES, in, out);
}

/* 全presetでの往復 */
static int precision_all_presets(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t *out[2] = { g_out_l, g_out_r };
    uint32_t i, preset;
    for (i = 0; i < 2000u; i++) {
        g_in_l[i] = (int32_t)(i * 2654435761u) + (int32_t)(i & 0xFF);
        g_in_r[i] = g_in_l[i] - (int32_t)(i % 7);
    }
    for (preset = 0; preset < LINNE_NUM_PARAMETER_PRESETS; preset++) {
        if (run_whole_roundtrip(2, 512, (uint8_t)preset,
                    LINNE_CH_PROCESS_METHOD_NONE, 2000u, in, out) != 0) {
            return 1;
        }
    }
    return 0;
}

/* ブロックサイズで割り切れない連続した短い尾部 */
static int precision_short_tail(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t *out[2] = { g_out_l, g_out_r };
    uint32_t i;
    const uint32_t n = 256u * 3u + 37u;
    for (i = 0; i < n; i++) {
        g_in_l[i] = (int32_t)(i * 4099) ^ (int32_t)(i & 0x1FF);
        g_in_r[i] = -g_in_l[i] + 17;
    }
    return run_whole_roundtrip(2, 256, 3, LINNE_CH_PROCESS_METHOD_MS, n, in, out);
}

/* ブロック境界256/4096とその前後 */
static int precision_block_bounds(void)
{
    const int32_t *in[1] = { g_in_l };
    int32_t *out[1] = { g_out_l };
    uint32_t i;
    const uint32_t sizes[4] = { 256u, 257u, 4095u, 4096u };
    for (i = 0; i < TEST_MAX_SAMPLES; i++) {
        g_in_l[i] = (int32_t)(i * 1103515245u + 12345u) | (int32_t)(i & 0xFF);
    }
    for (i = 0; i < 4u; i++) {
        if (run_whole_roundtrip(1, sizes[i], 1, LINNE_CH_PROCESS_METHOD_NONE,
                    sizes[i], in, out) != 0) {
            return 1;
        }
    }
    return 0;
}

/* 呼び出し側PCMが変更されないこと */
static int precision_input_immutable(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t snap_l[512], snap_r[512];
    struct LINNEEncoderConfig ec = { 2, LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK, 3, 128 };
    struct LINNEEncodeParameter p = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 512, 4,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    uint32_t bytes = 0, i;
    TASK_CHECK(e != NULL);
    for (i = 0; i < 512u; i++) {
        g_in_l[i] = (int32_t)(i * 7919) | (int32_t)(i & 0xFF);
        g_in_r[i] = INT32_MAX - (int32_t)i;
        snap_l[i] = g_in_l[i];
        snap_r[i] = g_in_r[i];
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeBlock(e, in, 512u, g_packed, TEST_CAP_BYTES, &bytes)
            == LINNE_APIRESULT_OK);
    for (i = 0; i < 512u; i++) {
        TASK_CHECK(g_in_l[i] == snap_l[i]);
        TASK_CHECK(g_in_r[i] == snap_r[i]);
    }
    LINNEEncoder_Destroy(e);
    return 0;
}

/* ====================================================================== */
/* entropy グループ（生産の予測器/ライタを参照計算に使わない）            */
/* ====================================================================== */

/* 実エンコード/デコード往復に加え、圧縮ブロックが実在することを確認 */
static int entropy_real_compressed_block(void)
{
    const int32_t *in[2] = { g_in_l, g_in_r };
    int32_t *out[2] = { g_out_l, g_out_r };
    struct LINNEEncoderConfig ec = { 2, LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEEncodeParameter p = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 1024, 5,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    uint32_t bytes = 0, i, compress_blocks = 0, offset;
    const uint32_t n = 2048u;
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);
    /* 滑らかで24bitをまたぐ振幅 => 圧縮が効くはず */
    for (i = 0; i < n; i++) {
        const double ph = 2.0 * 3.14159265358979323846 * (double)i / 257.0;
        g_in_l[i] = (int32_t)llround(sin(ph) * (double)INT32_MAX * 0.8) | (int32_t)(i & 0xFF);
        g_in_r[i] = (int32_t)llround(cos(ph) * (double)INT32_MAX * 0.6) | (int32_t)((i >> 1) & 0xFF);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(e, in, n, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_DecodeWhole(d, g_packed, bytes, out, 2, n) == LINNE_APIRESULT_OK);
    for (i = 0; i < n; i++) {
        TASK_CHECK(out[0][i] == in[0][i]);
        TASK_CHECK(out[1][i] == in[1][i]);
    }
    /* ブロックヘッダを走査して圧縮ブロックの存在とrawより小さいことを確認 */
    offset = LINNE_HEADER_SIZE;
    while (offset + LINNE_BLOCK_HEADER_SIZE <= bytes) {
        uint32_t block_size_field;
        uint8_t btype;
        memcpy(&block_size_field, &g_packed[offset + 2], 4);
        block_size_field = ((block_size_field & 0xFFu) << 24)
                         | ((block_size_field & 0xFF00u) << 8)
                         | ((block_size_field & 0xFF0000u) >> 8)
                         | ((block_size_field >> 24) & 0xFFu);
        btype = g_packed[offset + 8];
        if (btype == LINNE_BLOCK_DATA_TYPE_COMPRESSDATA) {
            const uint32_t payload = block_size_field - 5u;
            const uint32_t raw = 4u * 1024u * 2u;
            TASK_CHECK(payload < raw);
            compress_blocks++;
        }
        offset += 6u + block_size_field;
    }
    TASK_CHECK(compress_blocks >= 1u);
    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 手作りv3圧縮ブロックをデコーダに食わせ、参照（広整数递推）と一致させる。
 * ビット列は独立したrefビットライタで構築する。係数はフォーマット定義の
 * ハフマン符号表（コードブック）から符号語を引き、refライタで書く。
 * 層構造はpreset0（2層、次数2/32）に固定する。 */
#define SYN_NUM_LAYERS 2
#define SYN_MAX_ORDER  128
static int build_synthetic_v3_block(
        uint32_t porder, const uint32_t *k_list,
        const int64_t *residual, uint32_t num_samples,
        const int64_t preem_prev[2][2], const int32_t preem_coef[2][2],
        const uint32_t num_units[2][SYN_NUM_LAYERS],
        const uint32_t rshift[2][SYN_NUM_LAYERS],
        const int32_t coef[2][SYN_NUM_LAYERS][SYN_MAX_ORDER],
        const struct StaticHuffmanCodes *coef_codes,
        uint16_t num_block_samples,
        uint8_t *out, uint32_t cap, uint32_t *out_size)
{
    struct ref_bit_writer rw;
    uint32_t ch, l, part, smpl;
    uint8_t *p = out;
    uint32_t payload_bytes;
    static const uint32_t layer_order[SYN_NUM_LAYERS] = { 2u, 32u };

    ref_writer_open(&rw, out + LINNE_BLOCK_HEADER_SIZE, cap - LINNE_BLOCK_HEADER_SIZE);

    /* プリエンファシス: prevを64bit zigzag、coefを4bit */
    for (ch = 0; ch < 2u; ch++) {
        for (l = 0; l < 2u; l++) {
            ref_writer_put(&rw, ref_zigzag(preem_prev[ch][l]), 64);
            ref_writer_put(&rw, (uint64_t)preem_coef[ch][l], LINNE_PREEMPHASIS_COEF_SHIFT - 1);
        }
    }
    /* 層パラメータ（preset0: 2層、次数2/32） */
    for (ch = 0; ch < 2u; ch++) {
        for (l = 0; l < SYN_NUM_LAYERS; l++) {
            uint32_t log2u = 0;
            uint32_t u = num_units[ch][l];
            while (u > 1u) { u >>= 1; log2u++; }
            ref_writer_put(&rw, log2u, LINNE_LOG2_NUM_UNITS_BITWIDTH);
            ref_writer_put(&rw, rshift[ch][l], LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
            {
                uint32_t i;
                for (i = 0; i < layer_order[l]; i++) {
                    const int32_t csym = coef[ch][l][i];
                    const uint32_t usym = LINNEUTILITY_SINT32_TO_UINT32(csym);
                    /* コードブックから符号語を引き、独立ライタで出力 */
                    ref_writer_put(&rw, coef_codes->codes[usym].code,
                            coef_codes->codes[usym].bit_count);
                }
            }
        }
    }
    /* 残差 */
    for (ch = 0; ch < 2u; ch++) {
        const uint32_t npart = 1u << porder;
        const uint32_t nsmpl = num_samples >> porder;
        ref_writer_put(&rw, porder, LINNEWIDE_PORDER_BITS);
        for (part = 0; part < npart; part++) {
            ref_writer_put(&rw, k_list[part], LINNEWIDE_K_BITS);
            for (smpl = 0; smpl < nsmpl; smpl++) {
                ref_put_symbol(&rw, ref_zigzag(residual[ch * num_samples + part * nsmpl + smpl]), k_list[part]);
            }
        }
    }
    payload_bytes = ref_writer_flush(&rw);

    /* ブロックヘッダ */
    p[0] = 0xFFu; p[1] = 0xFFu;
    {
        const uint32_t field = payload_bytes + 5u;
        p[2] = (uint8_t)(field >> 24); p[3] = (uint8_t)(field >> 16);
        p[4] = (uint8_t)(field >> 8);  p[5] = (uint8_t)field;
    }
    p[6] = 0u; p[7] = 0u; /* CRC後で設定 */
    p[8] = LINNE_BLOCK_DATA_TYPE_COMPRESSDATA;
    p[9] = (uint8_t)(num_block_samples >> 8);
    p[10] = (uint8_t)(num_block_samples & 0xFFu);
    {
        const uint16_t crc = LINNEUtility_CalculateCRC16(&out[8], payload_bytes + 3u);
        p[6] = (uint8_t)(crc >> 8);
        p[7] = (uint8_t)(crc & 0xFFu);
    }
    *out_size = LINNE_BLOCK_HEADER_SIZE + payload_bytes;
    return 0;
}

/* フォーマット定義の係数ハフマンコードブックを構築（preset0） */
static void build_coef_codebook(struct StaticHuffmanTree *tree, struct StaticHuffmanCodes *codes)
{
    StaticHuffman_BuildHuffmanTree(
            g_linne_parameter_preset[0].coef_symbol_freq_table,
            g_linne_parameter_preset[0].num_coef_symbols, tree);
    StaticHuffman_ConvertTreeToCodes(tree, codes);
}

/* 参照用の負無限大方向右シフト（広整数） */
static int64_t ref_floor_shift(int64_t val, uint32_t shift)
{
    uint64_t mag;
    uint64_t mask = (shift >= 64u) ? UINT64_MAX : ((1ULL << shift) - 1ULL);
    if (val >= 0) {
        return val >> shift;
    }
    mag = (uint64_t)(-(val + 1)) + 1ULL;
    return -(int64_t)((mag + mask) >> shift);
}

/* 参照用の広整数合成（生産の予測器は呼ばない） */
static void ref_synthesize(
        int64_t *data, uint32_t num_samples,
        const int32_t *coef, uint32_t coef_order, uint32_t rshift, uint32_t num_units)
{
    const uint32_t nppu = coef_order / num_units;
    const uint32_t nspu = num_samples / num_units;
    uint32_t u, smpl, ord;
    for (u = 0; u < num_units; u++) {
        int64_t *out = &data[u * nspu];
        const int32_t *pc = &coef[u * nppu];
        for (smpl = 0; smpl < nspu - nppu; smpl++) {
            int64_t predict = (int64_t)1 << (rshift - 1);
            for (ord = 0; ord < nppu; ord++) {
                predict += (int64_t)pc[ord] * out[smpl + ord];
            }
            out[smpl + nppu] -= ref_floor_shift(predict, rshift);
        }
    }
}

static void ref_deemphasis(int64_t *buf, uint32_t n,
        const int64_t prev[2], const int32_t coef[2])
{
    uint32_t smpl;
    buf[0] += ref_floor_shift(prev[1] * coef[1], LINNE_PREEMPHASIS_COEF_SHIFT);
    buf[1] += ref_floor_shift(buf[0] * coef[1], LINNE_PREEMPHASIS_COEF_SHIFT);
    buf[0] += ref_floor_shift(prev[0] * coef[0], LINNE_PREEMPHASIS_COEF_SHIFT);
    for (smpl = 2; smpl < n; smpl++) {
        buf[smpl] += ref_floor_shift(buf[smpl - 1] * coef[1], LINNE_PREEMPHASIS_COEF_SHIFT);
        buf[smpl - 1] += ref_floor_shift(buf[smpl - 2] * coef[0], LINNE_PREEMPHASIS_COEF_SHIFT);
    }
    buf[n - 1] += ref_floor_shift(buf[n - 2] * coef[0], LINNE_PREEMPHASIS_COEF_SHIFT);
}

/* 合成ブロックの前にv3ヘッダを置く（preset0でデコーダ側コードブックと整合） */
static void place_v3_header(uint32_t num_samples, uint32_t block_size,
        LINNEChannelProcessMethod method)
{
    struct LINNEHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.format_version = LINNE_FORMAT_VERSION;
    hdr.codec_version = LINNE_CODEC_VERSION_WIDE;
    hdr.num_channels = 2;
    hdr.num_samples = num_samples;
    hdr.sampling_rate = LINNE_WIDE_SAMPLING_RATE;
    hdr.bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE;
    hdr.num_samples_per_block = LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK;
    hdr.preset = 0;
    hdr.ch_process_method = method;
    memmove(g_packed + LINNE_HEADER_SIZE, g_packed, block_size);
    (void)LINNEEncoder_EncodeHeader(&hdr, g_packed, TEST_CAP_BYTES);
}

/* 31閾値両側・k=0・広残差。非ゼロ層/プリエンファシスパラメータを含み、
 * 期待PCMは広整数递推（ref_synthesize/ref_deemphasis）で算出する */
static int entropy_synthetic_codec(void)
{
    const uint32_t n = 256u;
    int64_t residual[2u * 256u];
    int64_t expected[2u][256u];
    int64_t preem_prev[2][2];
    int32_t preem_coef[2][2];
    uint32_t num_units[2][SYN_NUM_LAYERS];
    uint32_t rshift[2][SYN_NUM_LAYERS];
    int32_t coef[2][SYN_NUM_LAYERS][SYN_MAX_ORDER];
    uint32_t k_list[1] = { 0u };
    uint32_t block_size = 0, ch, i;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEDecoder *d;
    struct LINNEHeader header;
    int32_t *outp[2] = { g_out_l, g_out_r };
    uint32_t dec_size, dec_n;
    static const uint32_t layer_order[SYN_NUM_LAYERS] = { 2u, 32u };

    build_coef_codebook(&tree, &codes);
    memset(coef, 0, sizeof(coef));
    memset(num_units, 0, sizeof(num_units));
    memset(rshift, 0, sizeof(rshift));
    /* 非ゼロのLPC係数（層0・次数2）。層1（次数32）は係数0 */
    for (ch = 0; ch < 2u; ch++) {
        uint32_t l;
        for (l = 0; l < SYN_NUM_LAYERS; l++) {
            num_units[ch][l] = 1u;
            rshift[ch][l] = 7u;
        }
        coef[ch][0][0] = 4;
        coef[ch][0][1] = -2;
    }
    /* 非ゼロのプリエンファシス係数とprev */
    for (ch = 0; ch < 2u; ch++) {
        preem_prev[ch][0] = (ch == 0u) ? 123456 : -789;
        preem_prev[ch][1] = (ch == 0u) ? -3 : 99;
        preem_coef[ch][0] = 7;
        preem_coef[ch][1] = 3;
    }

    /* k=0 で unary 31境界の両側と、int32範囲の大きな残差を配置。
     * q=zigzag(x)>>0: x=15 -> u=30(q=30, unary), x=-16 -> u=31(q=31, 64bitリテラル) */
    for (i = 0; i < n; i++) {
        int64_t v;
        if (i == 0u) { v = 15; }                  /* q=30 (<31) */
        else if (i == 1u) { v = -16; }            /* u=31 (>=31, 64bitリテラル) */
        else if (i == 2u) { v = 1000000000; }     /* 大きな正残差（リテラル） */
        else if (i == 3u) { v = INT32_MIN; }      /* zigzagが32bit超、リテラル */
        else { v = ((int64_t)(i % 11) - 5); }
        residual[i] = v;
        residual[n + i] = -v - 1;
    }

    if (build_synthetic_v3_block(0, k_list, residual, n,
                preem_prev, preem_coef, num_units, rshift, coef,
                &codes, (uint16_t)n, g_packed, TEST_CAP_BYTES, &block_size) != 0) {
        return 1;
    }
    place_v3_header(n, block_size, LINNE_CH_PROCESS_METHOD_NONE);

    /* 期待値: 残差から広整数递推で合成（層を逆順に適用）し、デエンファシス */
    for (ch = 0; ch < 2u; ch++) {
        int32_t l;
        for (i = 0; i < n; i++) {
            expected[ch][i] = residual[ch * n + i];
        }
        for (l = SYN_NUM_LAYERS - 1; l >= 0; l--) {
            ref_synthesize(expected[ch], n, coef[ch][l], layer_order[l], rshift[ch][l], num_units[ch][l]);
        }
        ref_deemphasis(expected[ch], n, preem_prev[ch], preem_coef[ch]);
        /* int32に収まること（テスト設計上） */
        for (i = 0; i < n; i++) {
            if ((expected[ch][i] < INT32_MIN) || (expected[ch][i] > INT32_MAX)) {
                return 1;
            }
        }
    }

    d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(d != NULL);
    TASK_CHECK(LINNEDecoder_DecodeHeader(g_packed, LINNE_HEADER_SIZE + block_size, &header) == LINNE_APIRESULT_OK);
    TASK_CHECK(header.codec_version == LINNE_CODEC_VERSION_WIDE);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &header) == LINNE_APIRESULT_OK);
    {
        LINNEApiResult rr = LINNEDecoder_DecodeBlock(d, g_packed + LINNE_HEADER_SIZE, block_size,
                    outp, 2, n, &dec_size, &dec_n);
        if (rr != LINNE_APIRESULT_OK) { fprintf(stderr, "decode ret=%d block_size=%u\n", rr, block_size); }
        TASK_CHECK(rr == LINNE_APIRESULT_OK);
    }
    TASK_CHECK(dec_n == n);
    TASK_CHECK(dec_size == block_size);
    for (i = 0; i < n; i++) {
        TASK_CHECK((int64_t)g_out_l[i] == expected[0][i]);
        TASK_CHECK((int64_t)g_out_r[i] == expected[1][i]);
    }
    LINNEDecoder_Destroy(d);
    return 0;
}

/* k=63 と広残差リテラルを別ブロックで検証（パラメータは0、期待値は残差そのもの） */
static int entropy_synthetic_k63(void)
{
    const uint32_t n = 256u;
    int64_t residual[2u * 256u];
    int64_t preem_prev[2][2];
    int32_t preem_coef[2][2];
    uint32_t num_units[2][SYN_NUM_LAYERS];
    uint32_t rshift[2][SYN_NUM_LAYERS];
    int32_t coef[2][SYN_NUM_LAYERS][SYN_MAX_ORDER];
    uint32_t k_list[1] = { 63u };
    uint32_t block_size = 0, i;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEDecoder *d;
    struct LINNEHeader header;
    int32_t *outp[2] = { g_out_l, g_out_r };
    uint32_t dec_size, dec_n;

    build_coef_codebook(&tree, &codes);
    memset(coef, 0, sizeof(coef));
    memset(num_units, 0, sizeof(num_units));
    memset(rshift, 0, sizeof(rshift));
    memset(preem_prev, 0, sizeof(preem_prev));
    memset(preem_coef, 0, sizeof(preem_coef));
    {
        uint32_t ch, l;
        for (ch = 0; ch < 2u; ch++) {
            for (l = 0; l < SYN_NUM_LAYERS; l++) {
                num_units[ch][l] = 1u;
                rshift[ch][l] = 7u;
            }
        }
    }
    /* k=63: int32範囲でもzigzagは最大約4.29e9。q=u>>63=0なのでunary+63bit余りを通す */
    for (i = 0; i < n; i++) {
        residual[i] = (i == 0u) ? (int64_t)INT32_MAX : ((int64_t)i - 100);
        residual[n + i] = (i == 0u) ? (int64_t)INT32_MIN : (100 - (int64_t)i);
    }
    if (build_synthetic_v3_block(0, k_list, residual, n,
                preem_prev, preem_coef, num_units, rshift, coef,
                &codes, (uint16_t)n, g_packed, TEST_CAP_BYTES, &block_size) != 0) {
        return 1;
    }
    place_v3_header(n, block_size, LINNE_CH_PROCESS_METHOD_NONE);
    d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(d != NULL);
    TASK_CHECK(LINNEDecoder_DecodeHeader(g_packed, LINNE_HEADER_SIZE + block_size, &header) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &header) == LINNE_APIRESULT_OK);
    {
        LINNEApiResult rr = LINNEDecoder_DecodeBlock(d, g_packed + LINNE_HEADER_SIZE, block_size,
                    outp, 2, n, &dec_size, &dec_n);
        if (rr != LINNE_APIRESULT_OK) { fprintf(stderr, "decode ret=%d block_size=%u\n", rr, block_size); }
        TASK_CHECK(rr == LINNE_APIRESULT_OK);
    }
    TASK_CHECK(dec_n == n);
    for (i = 0; i < n; i++) {
        TASK_CHECK((int64_t)g_out_l[i] == residual[i]);
        TASK_CHECK((int64_t)g_out_r[i] == residual[n + i]);
    }
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 不正な分区（porderの2^pがブロック長を割り切らない）はエラー */
static int entropy_bad_partition(void)
{
    const uint32_t n = 300u; /* 300=4*75。porder=3(8分区)では割り切れない */
    int64_t residual[2u * 300u];
    int64_t preem_prev[2][2];
    int32_t preem_coef[2][2];
    uint32_t num_units[2][SYN_NUM_LAYERS];
    uint32_t rshift[2][SYN_NUM_LAYERS];
    int32_t coef[2][SYN_NUM_LAYERS][SYN_MAX_ORDER];
    uint32_t k_list[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    uint32_t block_size = 0;
    struct StaticHuffmanTree tree;
    struct StaticHuffmanCodes codes;
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEDecoder *d;
    struct LINNEHeader header;
    int32_t *outp[2] = { g_out_l, g_out_r };
    uint32_t dec_size, dec_n;

    build_coef_codebook(&tree, &codes);
    memset(residual, 0, sizeof(residual));
    memset(coef, 0, sizeof(coef));
    memset(num_units, 0, sizeof(num_units));
    memset(rshift, 0, sizeof(rshift));
    memset(preem_prev, 0, sizeof(preem_prev));
    memset(preem_coef, 0, sizeof(preem_coef));
    {
        uint32_t ch, l;
        for (ch = 0; ch < 2u; ch++) {
            for (l = 0; l < SYN_NUM_LAYERS; l++) {
                num_units[ch][l] = 1u;
                rshift[ch][l] = 7u;
            }
        }
    }
    if (build_synthetic_v3_block(3, k_list, residual, n,
                preem_prev, preem_coef, num_units, rshift, coef,
                &codes, (uint16_t)n, g_packed, TEST_CAP_BYTES, &block_size) != 0) {
        return 1;
    }
    place_v3_header(n, block_size, LINNE_CH_PROCESS_METHOD_NONE);
    d = LINNEDecoder_Create(&dc, NULL, 0);
    TASK_CHECK(d != NULL);
    TASK_CHECK(LINNEDecoder_DecodeHeader(g_packed, LINNE_HEADER_SIZE + block_size, &header) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &header) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_DecodeBlock(d, g_packed + LINNE_HEADER_SIZE, block_size,
                outp, 2, n, &dec_size, &dec_n) != LINNE_APIRESULT_OK);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 截断されたフィールドはエラー */
static int entropy_truncated(void)
{
    const int32_t *in[1] = { g_in_l };
    int32_t *out[1] = { g_out_l };
    struct LINNEEncoderConfig ec = { 1, LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK, 3, 128 };
    struct LINNEDecoderConfig dc = { 1, 3, 128, 1 };
    struct LINNEEncodeParameter p = {
        1, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 256, 0,
        LINNE_CH_PROCESS_METHOD_NONE, 0, 0
    };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    uint32_t bytes = 0, dec_size, dec_n;
    uint32_t i;
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);
    for (i = 0; i < 256u; i++) {
        g_in_l[i] = (int32_t)(i * 40961) | (int32_t)(i & 0xFF);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeBlock(e, in, 256u, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &(struct LINNEHeader){
            .format_version = LINNE_FORMAT_VERSION,
            .codec_version = LINNE_CODEC_VERSION_WIDE,
            .num_channels = 1, .num_samples = 256,
            .sampling_rate = LINNE_WIDE_SAMPLING_RATE,
            .bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE,
            .num_samples_per_block = 256, .preset = 0,
            .ch_process_method = LINNE_CH_PROCESS_METHOD_NONE }) == LINNE_APIRESULT_OK);
    /* 後半を切り落とす */
    TASK_CHECK(LINNEDecoder_DecodeBlock(d, g_packed, bytes / 2u, out, 1, 256,
                &dec_size, &dec_n) != LINNE_APIRESULT_OK);
    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* ブロック長詐称（実データより大きい）は後続を借用せずエラー */
static int entropy_bad_block_length(void)
{
    const int32_t *in[1] = { g_in_l };
    int32_t *out[1] = { g_out_l };
    struct LINNEEncoderConfig ec = { 1, LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK, 3, 128 };
    struct LINNEDecoderConfig dc = { 1, 3, 128, 1 };
    struct LINNEEncodeParameter p = {
        1, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 256, 0,
        LINNE_CH_PROCESS_METHOD_NONE, 0, 0
    };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    uint32_t bytes = 0, dec_size, dec_n, i;
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);
    for (i = 0; i < 256u; i++) {
        g_in_l[i] = (int32_t)(i * 17) | 1;
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &p) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeBlock(e, in, 256u, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &(struct LINNEHeader){
            .format_version = LINNE_FORMAT_VERSION,
            .codec_version = LINNE_CODEC_VERSION_WIDE,
            .num_channels = 1, .num_samples = 256,
            .sampling_rate = LINNE_WIDE_SAMPLING_RATE,
            .bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE,
            .num_samples_per_block = 256, .preset = 0,
            .ch_process_method = LINNE_CH_PROCESS_METHOD_NONE }) == LINNE_APIRESULT_OK);
    /* ブロックサイズフィールドを水増し */
    g_packed[5] = (uint8_t)(g_packed[5] + 40u);
    TASK_CHECK(LINNEDecoder_DecodeBlock(d, g_packed, bytes, out, 1, 256,
                &dec_size, &dec_n) != LINNE_APIRESULT_OK);
    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* ====================================================================== */
/* compatibility グループ                                                 */
/* ====================================================================== */

/* legacy16.linne の完全バイト一致 */
static int compat_legacy_bytes(void)
{
    enum { N = 2048, CAP = 65536 };
    int32_t left[N], right[N];
    const int32_t *input[2] = { left, right };
    struct LINNEEncoderConfig ec = { 2, 1024, 3, 128 };
    struct LINNEEncodeParameter pp = {
        2, 16, 48000, 1024, 0, LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    uint32_t bytes = 0, i;
    uint8_t *gold;
    long gold_size;
    FILE *f;
    TASK_CHECK(e != NULL);
    for (i = 0; i < N; i++) {
        left[i] = ((int32_t)(i % 101u) - 50) * 37;
        right[i] = left[i] + ((int32_t)(i % 3u) - 1);
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &pp) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(e, input, N, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);

    f = fopen("task_support/fixtures/legacy16.linne", "rb");
    TASK_CHECK(f != NULL);
    gold = (uint8_t *)malloc(CAP);
    TASK_CHECK(gold != NULL);
    gold_size = (long)fread(gold, 1, CAP, f);
    fclose(f);
    TASK_CHECK((uint32_t)gold_size == bytes);
    TASK_CHECK(memcmp(gold, g_packed, bytes) == 0);
    free(gold);
    LINNEEncoder_Destroy(e);
    return 0;
}

/* 旧ビット深度（8/16/24）がv2のまま往復する */
static int compat_legacy_depths(void)
{
    enum { N = 600 };
    static int32_t ch0[N];
    static int32_t ch1[N];
    static int32_t o0[N];
    static int32_t o1[N];
    const int32_t *in[2] = { ch0, ch1 };
    int32_t *out[2] = { o0, o1 };
    const uint16_t depths[3] = { 8, 16, 24 };
    uint32_t di, i;
    struct LINNEEncoderConfig ec = { 2, 512, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEEncoder *e = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEHeader h;
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);
    for (i = 0; i < N; i++) {
        ch0[i] = (int32_t)(i % 53u) - 26;
        ch1[i] = ch0[i] + 1;
    }
    for (di = 0; di < 3u; di++) {
        struct LINNEEncodeParameter pp = {
            2, depths[di], 48000, 256, 1, LINNE_CH_PROCESS_METHOD_MS, 0, 0
        };
        uint32_t bytes = 0;
        TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &pp) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEEncoder_EncodeWhole(e, in, N, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);
        TASK_CHECK(LINNEDecoder_DecodeHeader(g_packed, bytes, &h) == LINNE_APIRESULT_OK);
        TASK_CHECK(h.codec_version == LINNE_CODEC_VERSION);
        TASK_CHECK(h.bits_per_sample == depths[di]);
        TASK_CHECK(LINNEDecoder_DecodeWhole(d, g_packed, bytes, out, 2, N) == LINNE_APIRESULT_OK);
        for (i = 0; i < N; i++) {
            TASK_CHECK(o0[i] == ch0[i]);
            TASK_CHECK(o1[i] == ch1[i]);
        }
    }
    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 単一ブロックと全体エンコードが同一結果 */
static int compat_block_vs_whole(void)
{
    enum { N = 1024 };
    static int32_t ch0[N], ch1[N], o0[N], o1[N];
    const int32_t *in[2] = { ch0, ch1 };
    int32_t *out[2] = { o0, o1 };
    struct LINNEEncoderConfig ec = { 2, N, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEEncodeParameter pp = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, N, 2,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *e1 = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEEncoder *e2 = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *d = LINNEDecoder_Create(&dc, NULL, 0);
    uint32_t whole_bytes = 0, i;
    TASK_CHECK(e1 != NULL);
    TASK_CHECK(e2 != NULL);
    TASK_CHECK(d != NULL);
    for (i = 0; i < N; i++) {
        ch0[i] = (int32_t)llround(sin((double)i / 9.0) * (double)INT32_MAX * 0.5) | (int32_t)(i & 0xFF);
        ch1[i] = (int32_t)llround(cos((double)i / 7.0) * (double)INT32_MAX * 0.4) | 1;
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e1, &pp) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e2, &pp) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeWhole(e1, in, N, g_packed, TEST_CAP_BYTES, &whole_bytes) == LINNE_APIRESULT_OK);
    {
        uint8_t tmp[TEST_CAP_BYTES];
        uint32_t bsz = 0;
        TASK_CHECK(LINNEEncoder_EncodeBlock(e2, in, N, tmp, TEST_CAP_BYTES, &bsz) == LINNE_APIRESULT_OK);
        /* ブロック部分（ヘッダ30byte以降）が一致 */
        TASK_CHECK(bsz == whole_bytes - LINNE_HEADER_SIZE);
        TASK_CHECK(memcmp(tmp, g_packed + LINNE_HEADER_SIZE, bsz) == 0);
    }
    TASK_CHECK(LINNEDecoder_DecodeWhole(d, g_packed, whole_bytes, out, 2, N) == LINNE_APIRESULT_OK);
    for (i = 0; i < N; i++) {
        TASK_CHECK(o0[i] == ch0[i]);
        TASK_CHECK(o1[i] == ch1[i]);
    }
    LINNEEncoder_Destroy(e1);
    LINNEEncoder_Destroy(e2);
    LINNEDecoder_Destroy(d);
    return 0;
}

/* 外部workの両側センチネル */
static int compat_external_work_sentinels(void)
{
    enum { GUARD = 64 };
    struct LINNEEncoderConfig ec = { 2, 512, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    int32_t esize, dsize, i;
    uint8_t *ework, *dwork;
    uint8_t guard_before[GUARD], guard_after[GUARD];
    struct LINNEEncoder *e;
    struct LINNEDecoder *d;
    static int32_t ch0[512], ch1[512], o0[512], o1[512];
    const int32_t *in[2] = { ch0, ch1 };
    int32_t *out[2] = { o0, o1 };
    struct LINNEEncodeParameter pp = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 512, 3,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    uint32_t bytes = 0;

    esize = LINNEEncoder_CalculateWorkSize(&ec);
    dsize = LINNEDecoder_CalculateWorkSize(&dc);
    TASK_CHECK(esize > 0);
    TASK_CHECK(dsize > 0);
    ework = (uint8_t *)malloc((size_t)esize + 2u * GUARD);
    dwork = (uint8_t *)malloc((size_t)dsize + 2u * GUARD);
    TASK_CHECK(ework != NULL);
    TASK_CHECK(dwork != NULL);
    memset(guard_before, 0xAB, GUARD);
    memset(guard_after, 0xCD, GUARD);
    memcpy(ework, guard_before, GUARD);
    memcpy(ework + GUARD + esize, guard_after, GUARD);
    memcpy(dwork, guard_before, GUARD);
    memcpy(dwork + GUARD + dsize, guard_after, GUARD);

    e = LINNEEncoder_Create(&ec, ework + GUARD, esize);
    d = LINNEDecoder_Create(&dc, dwork + GUARD, dsize);
    TASK_CHECK(e != NULL);
    TASK_CHECK(d != NULL);
    for (i = 0; i < 512; i++) {
        ch0[i] = (int32_t)(i * 991) | (int32_t)(i & 0xFF);
        ch1[i] = -ch0[i];
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(e, &pp) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_EncodeBlock(e, in, 512, g_packed, TEST_CAP_BYTES, &bytes) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(d, &(struct LINNEHeader){
            .format_version = LINNE_FORMAT_VERSION,
            .codec_version = LINNE_CODEC_VERSION_WIDE,
            .num_channels = 2, .num_samples = 512,
            .sampling_rate = LINNE_WIDE_SAMPLING_RATE,
            .bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE,
            .num_samples_per_block = 512, .preset = 3,
            .ch_process_method = LINNE_CH_PROCESS_METHOD_MS }) == LINNE_APIRESULT_OK);
    {
        uint32_t dec_size = 0, dec_n = 0;
        TASK_CHECK(LINNEDecoder_DecodeBlock(d, g_packed, bytes, out, 2, 512,
                    &dec_size, &dec_n) == LINNE_APIRESULT_OK);
    }
    for (i = 0; i < 512; i++) {
        TASK_CHECK(o0[i] == ch0[i]);
        TASK_CHECK(o1[i] == ch1[i]);
    }
    /* センチネルが破壊されていない */
    TASK_CHECK(memcmp(ework, guard_before, GUARD) == 0);
    TASK_CHECK(memcmp(ework + GUARD + esize, guard_after, GUARD) == 0);
    TASK_CHECK(memcmp(dwork, guard_before, GUARD) == 0);
    TASK_CHECK(memcmp(dwork + GUARD + dsize, guard_after, GUARD) == 0);

    LINNEEncoder_Destroy(e);
    LINNEDecoder_Destroy(d);
    free(ework);
    free(dwork);
    return 0;
}

/* 2インスタンスの交互利用が互いを汚染しない */
static int compat_two_instances_interleave(void)
{
    enum { N = 800 };
    static int32_t a0[N], a1[N], b0[N], b1[N];
    static int32_t oa0[N], oa1[N], ob0[N], ob1[N];
    const int32_t *in_a[2] = { a0, a1 };
    const int32_t *in_b[2] = { b0, b1 };
    struct LINNEEncoderConfig ec = { 2, 512, 3, 128 };
    struct LINNEDecoderConfig dc = { 2, 3, 128, 1 };
    struct LINNEEncodeParameter pa = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 512, 0,
        LINNE_CH_PROCESS_METHOD_NONE, 0, 0
    };
    struct LINNEEncodeParameter pb = {
        2, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE, 512, 6,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *ea = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEEncoder *eb = LINNEEncoder_Create(&ec, NULL, 0);
    struct LINNEDecoder *da = LINNEDecoder_Create(&dc, NULL, 0);
    struct LINNEDecoder *db = LINNEDecoder_Create(&dc, NULL, 0);
    static uint8_t pa_bytes[TEST_CAP_BYTES], pb_bytes[TEST_CAP_BYTES];
    uint32_t sa = 0, sb = 0, sa1 = 0, sb1 = 0, i;
    TASK_CHECK(ea != NULL);
    TASK_CHECK(eb != NULL);
    TASK_CHECK(da != NULL);
    TASK_CHECK(db != NULL);
    for (i = 0; i < N; i++) {
        a0[i] = (int32_t)(i * 131) | (int32_t)(i & 1);
        a1[i] = a0[i] + 5;
        b0[i] = (int32_t)llround(sin((double)i / 3.0) * (double)INT32_MAX * 0.9) | 7;
        b1[i] = (int32_t)llround(cos((double)i / 5.0) * (double)INT32_MAX * 0.8) | 3;
    }
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(ea, &pa) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEEncoder_SetEncodeParameter(eb, &pb) == LINNE_APIRESULT_OK);

    /* 交互にブロック符号化（512 + 288 の2ブロック構成） */
    {
        const int32_t *in_a_tail[2] = { a0 + 512, a1 + 512 };
        const int32_t *in_b_tail[2] = { b0 + 512, b1 + 512 };
        uint32_t tail = 0;
        TASK_CHECK(LINNEEncoder_EncodeBlock(ea, in_a, 512, pa_bytes, TEST_CAP_BYTES, &sa1) == LINNE_APIRESULT_OK);
        sa = sa1;
        TASK_CHECK(LINNEEncoder_EncodeBlock(eb, in_b, 512, pb_bytes, TEST_CAP_BYTES, &sb1) == LINNE_APIRESULT_OK);
        sb = sb1;
        TASK_CHECK(LINNEEncoder_EncodeBlock(ea, in_a_tail, 288, pa_bytes + sa, TEST_CAP_BYTES - sa, &tail) == LINNE_APIRESULT_OK);
        sa += tail;
        TASK_CHECK(LINNEEncoder_EncodeBlock(eb, in_b_tail, 288, pb_bytes + sb, TEST_CAP_BYTES - sb, &tail) == LINNE_APIRESULT_OK);
        sb += tail;
    }

    TASK_CHECK(LINNEDecoder_SetHeader(da, &(struct LINNEHeader){
            .format_version = LINNE_FORMAT_VERSION,
            .codec_version = LINNE_CODEC_VERSION_WIDE,
            .num_channels = 2, .num_samples = N,
            .sampling_rate = LINNE_WIDE_SAMPLING_RATE,
            .bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE,
            .num_samples_per_block = 512, .preset = 0,
            .ch_process_method = LINNE_CH_PROCESS_METHOD_NONE }) == LINNE_APIRESULT_OK);
    TASK_CHECK(LINNEDecoder_SetHeader(db, &(struct LINNEHeader){
            .format_version = LINNE_FORMAT_VERSION,
            .codec_version = LINNE_CODEC_VERSION_WIDE,
            .num_channels = 2, .num_samples = N,
            .sampling_rate = LINNE_WIDE_SAMPLING_RATE,
            .bits_per_sample = LINNE_WIDE_BITS_PER_SAMPLE,
            .num_samples_per_block = 512, .preset = 6,
            .ch_process_method = LINNE_CH_PROCESS_METHOD_MS }) == LINNE_APIRESULT_OK);

    /* 交互に復号（2ブロック目は512サンプル位置に書く） */
    {
        uint32_t ds = 0, dn = 0;
        int32_t *oa[2] = { oa0, oa1 };
        int32_t *ob[2] = { ob0, ob1 };
        int32_t *oa_tail[2] = { oa0 + 512, oa1 + 512 };
        int32_t *ob_tail[2] = { ob0 + 512, ob1 + 512 };
        TASK_CHECK(LINNEDecoder_DecodeBlock(da, pa_bytes, sa, oa, 2, N, &ds, &dn) == LINNE_APIRESULT_OK);
        TASK_CHECK(dn == 512u);
        TASK_CHECK(LINNEDecoder_DecodeBlock(db, pb_bytes, sb, ob, 2, N, &ds, &dn) == LINNE_APIRESULT_OK);
        TASK_CHECK(dn == 512u);
        TASK_CHECK(LINNEDecoder_DecodeBlock(da, pa_bytes + sa1, sa - sa1, oa_tail, 2, N - 512u, &ds, &dn) == LINNE_APIRESULT_OK);
        TASK_CHECK(dn == 288u);
        TASK_CHECK(LINNEDecoder_DecodeBlock(db, pb_bytes + sb1, sb - sb1, ob_tail, 2, N - 512u, &ds, &dn) == LINNE_APIRESULT_OK);
        TASK_CHECK(dn == 288u);
    }
    for (i = 0; i < N; i++) {
        TASK_CHECK(oa0[i] == a0[i]);
        TASK_CHECK(oa1[i] == a1[i]);
        TASK_CHECK(ob0[i] == b0[i]);
        TASK_CHECK(ob1[i] == b1[i]);
    }
    LINNEEncoder_Destroy(ea);
    LINNEEncoder_Destroy(eb);
    LINNEDecoder_Destroy(da);
    LINNEDecoder_Destroy(db);
    return 0;
}

/* ====================================================================== */
/* 登録                                                                   */
/* ====================================================================== */

const struct task_case task_cases[] = {
    /* precision */
    { "precision", "extremes_none",   precision_extremes_none },
    { "precision", "extremes_ms",     precision_extremes_ms },
    { "precision", "smooth_cross24",  precision_smooth_cross24 },
    { "precision", "all_presets",     precision_all_presets },
    { "precision", "short_tail",      precision_short_tail },
    { "precision", "block_bounds",    precision_block_bounds },
    { "precision", "input_immutable", precision_input_immutable },
    /* entropy */
    { "entropy", "real_compressed_block", entropy_real_compressed_block },
    { "entropy", "synthetic_codec",       entropy_synthetic_codec },
    { "entropy", "synthetic_k63",         entropy_synthetic_k63 },
    { "entropy", "bad_partition",         entropy_bad_partition },
    { "entropy", "truncated",             entropy_truncated },
    { "entropy", "bad_block_length",      entropy_bad_block_length },
    /* compatibility */
    { "compatibility", "legacy_bytes",            compat_legacy_bytes },
    { "compatibility", "legacy_depths",           compat_legacy_depths },
    { "compatibility", "block_vs_whole",          compat_block_vs_whole },
    { "compatibility", "external_work_sentinels", compat_external_work_sentinels },
    { "compatibility", "two_instances_interleave", compat_two_instances_interleave },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
