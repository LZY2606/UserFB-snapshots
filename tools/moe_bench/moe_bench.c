// CPU micro benchmark for a gpt-oss style MoE FFN block.
// Builds dense and expert (mul_mat_id) matmuls over the same quantized weights
// and reports retired instructions per output element and wall time.
#include "ggml.h"
#include "ggml-cpu.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
static double retired_instructions(void) {
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *) &ri) != 0) {
        return 0.0;
    }
    return (double) ri.ri_instructions;
}
#else
static double retired_instructions(void) { return 0.0; }
#endif

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
static uint32_t rng_u32(void) {
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return (uint32_t) (rng_state >> 11);
}
static float rng_f(void) { return (rng_u32() >> 8) / 8388608.0f - 1.0f; }

static void fill_quant(struct ggml_tensor * t, int64_t rows, int64_t cols) {
    float * tmp = malloc(sizeof(float) * rows * cols);
    for (int64_t i = 0; i < rows * cols; i++) tmp[i] = 0.5f * rng_f();
    ggml_quantize_chunk(t->type, tmp, t->data, 0, rows, cols, NULL);
    free(tmp);
}

struct cfg { const char * name; enum ggml_type type; int n_embd, n_ff, n_expert, n_used, n_tok; };

static void run(const struct cfg * c, int n_threads, int reps) {
    struct ggml_init_params ip = { (size_t) 1 << 30, NULL, false };
    struct ggml_context * ctx = ggml_init(ip);

    const int K = c->n_embd, F = c->n_ff, E = c->n_expert, U = c->n_used, B = c->n_tok;

    struct ggml_tensor * up   = ggml_new_tensor_3d(ctx, c->type, K, F, E);
    struct ggml_tensor * down = ggml_new_tensor_3d(ctx, c->type, F, K, E);
    fill_quant(up,   (int64_t) F * E, K);
    fill_quant(down, (int64_t) K * E, F);

    struct ggml_tensor * x   = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, K, 1, B);
    struct ggml_tensor * ids = ggml_new_tensor_2d(ctx, GGML_TYPE_I32, U, B);
    for (int64_t i = 0; i < (int64_t) K * B; i++) ((float *) x->data)[i] = rng_f();
    for (int b = 0; b < B; b++) {
        int32_t * row = (int32_t *) ids->data + (int64_t) b * U;
        for (int u = 0; u < U; u++) {
            int e, dup;
            do {
                e = (int) (rng_u32() % E);
                dup = 0;
                for (int v = 0; v < u; v++) dup |= row[v] == e;
            } while (dup);
            row[u] = e;
        }
    }

    // expert path
    struct ggml_tensor * h = ggml_mul_mat_id(ctx, up, x, ids);    // [F, U, B]
    h = ggml_silu(ctx, h);
    struct ggml_tensor * y = ggml_mul_mat_id(ctx, down, h, ids);  // [K, U, B]
    struct ggml_cgraph * g_moe = ggml_new_graph(ctx);
    ggml_build_forward_expand(g_moe, y);

    // dense path: expert 0 weights applied to every token
    struct ggml_tensor * up0 = ggml_view_2d(ctx, up, K, F, up->nb[1], 0);
    struct ggml_tensor * x2  = ggml_reshape_2d(ctx, x, K, B);
    struct ggml_tensor * yd  = ggml_mul_mat(ctx, up0, x2);       // [F, B]
    struct ggml_cgraph * g_dense = ggml_new_graph(ctx);
    ggml_build_forward_expand(g_dense, yd);

    ggml_graph_compute_with_ctx(ctx, g_moe, n_threads);
    ggml_graph_compute_with_ctx(ctx, g_dense, n_threads);

    double i0 = retired_instructions(), t0 = now_ms();
    for (int r = 0; r < reps; r++) ggml_graph_compute_with_ctx(ctx, g_moe, n_threads);
    double i1 = retired_instructions(), t1 = now_ms();
    for (int r = 0; r < reps; r++) ggml_graph_compute_with_ctx(ctx, g_dense, n_threads);
    double i2 = retired_instructions(), t2 = now_ms();

    const double moe_outs   = (double) B * U * (F + K);
    const double dense_outs = (double) B * F;
    double cks = 0;
    for (int64_t i = 0; i < ggml_nelements(y); i++) cks += ((float *) y->data)[i];

    printf("%-10s %-6s tok=%-3d experts=%d/%d  moe: %8.1f instr/out %8.2f ms   dense: %8.1f instr/out %8.2f ms   checksum=%.6e\n",
           c->name, ggml_type_name(c->type), B, U, E,
           (i1 - i0) / reps / moe_outs, (t1 - t0) / reps,
           (i2 - i1) / reps / dense_outs, (t2 - t1) / reps, cks);

    ggml_free(ctx);
}

int main(int argc, char ** argv) {
    int n_threads = argc > 1 ? atoi(argv[1]) : 1;
    int reps      = argc > 2 ? atoi(argv[2]) : 3;
    const struct cfg cfgs[] = {
        { "decode",  GGML_TYPE_MXFP4, 1024, 1024, 16, 4,  1 },
        { "verify4", GGML_TYPE_MXFP4, 1024, 1024, 16, 4,  4 },
        { "verify5", GGML_TYPE_MXFP4, 1024, 1024, 16, 4,  5 },
        { "batch16", GGML_TYPE_MXFP4, 1024, 1024, 16, 4, 16 },
        { "batch16", GGML_TYPE_Q4_0,  1024, 1024, 16, 4, 16 },
        { "batch16", GGML_TYPE_Q8_0,  1024, 1024, 16, 4, 16 },
    };
    printf("threads=%d reps=%d\n", n_threads, reps);
    for (size_t i = 0; i < sizeof(cfgs) / sizeof(cfgs[0]); i++) run(&cfgs[i], n_threads, reps);
    return 0;
}
