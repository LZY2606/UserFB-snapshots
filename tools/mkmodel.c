/* 生成随机权重的 llama2.c v0 格式 checkpoint。
   用法: mkmodel out.bin dim hidden_dim n_layers n_heads n_kv_heads vocab seq_len seed
   vocab 为负数时写出独立的 classifier 权重（与 run.c 的约定一致），否则与 embedding 共享。 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static unsigned long long st;
static float urand(void) { /* [-1,1) */
    st ^= st >> 12; st ^= st << 25; st ^= st >> 27;
    unsigned int r = (unsigned int)((st * 0x2545F4914F6CDD1Dull) >> 32);
    return (r >> 8) / 8388608.0f - 1.0f;
}
static void put(FILE *f, long long n, float scale, float bias) {
    float buf[4096];
    while (n > 0) {
        int k = n > 4096 ? 4096 : (int)n;
        for (int i = 0; i < k; i++) buf[i] = bias + scale * urand();
        fwrite(buf, sizeof(float), k, f);
        n -= k;
    }
}
int main(int argc, char **argv) {
    if (argc != 10) { fprintf(stderr, "usage: mkmodel out dim hidden layers heads kv_heads vocab seq_len seed\n"); return 1; }
    int cfg[7];
    for (int i = 0; i < 7; i++) cfg[i] = atoi(argv[2 + i]);
    st = strtoull(argv[9], NULL, 10) * 2654435761ull + 88172645463325252ull;
    int dim = cfg[0], hid = cfg[1], L = cfg[2], H = cfg[3], KV = cfg[4], V = abs(cfg[5]), T = cfg[6];
    int hs = dim / H, kvd = hs * KV;
    FILE *f = fopen(argv[1], "wb");
    if (!f) { perror("open"); return 1; }
    fwrite(cfg, sizeof(int), 7, f);
    float s = 1.0f / sqrtf((float)dim), sh = 1.0f / sqrtf((float)hid);
    put(f, (long long)V * dim, 0.35f, 0.0f);          /* token embedding / classifier */
    put(f, (long long)L * dim, 0.1f, 1.0f);           /* rms_att */
    put(f, (long long)L * dim * dim, s, 0.0f);        /* wq */
    put(f, (long long)L * dim * kvd, s, 0.0f);        /* wk */
    put(f, (long long)L * dim * kvd, s, 0.0f);        /* wv */
    put(f, (long long)L * dim * dim, s, 0.0f);        /* wo */
    put(f, (long long)L * dim, 0.1f, 1.0f);           /* rms_ffn */
    put(f, (long long)L * dim * hid, s, 0.0f);        /* w1 */
    put(f, (long long)L * hid * dim, sh, 0.0f);       /* w2 */
    put(f, (long long)L * dim * hid, s, 0.0f);        /* w3 */
    put(f, dim, 0.1f, 1.0f);                          /* rms_final */
    put(f, (long long)T * hs, 0.0f, 0.0f);            /* legacy freq_cis */
    if (cfg[5] < 0) put(f, (long long)V * dim, 0.35f, 0.0f); /* separate classifier */
    fclose(f);
    return 0;
}
