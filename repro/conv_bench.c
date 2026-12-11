/* 小卷积网的 CPU 训练步与单样本推理耗时（随机数据，仅用于观察性能）。 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "kann.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static kann_t *model_2d(void)
{
	kad_node_t *t = kad_feed(4, 1, 3, 32, 32);
	t->ext_flag |= KANN_F_IN;
	t = kad_relu(kann_layer_conv2d(t, 32, 3, 3, 1, 1, 1, 1));
	t = kad_relu(kann_layer_conv2d(t, 32, 3, 3, 1, 1, 1, 1));
	t = kad_max2d(t, 2, 2, 2, 2, 0, 0);
	t = kad_relu(kann_layer_dense(t, 64));
	return kann_new(kann_layer_cost(t, 10, KANN_C_CEM), 0);
}

static kann_t *model_1d(void)
{
	kad_node_t *t = kad_feed(3, 1, 4, 256);
	t->ext_flag |= KANN_F_IN;
	t = kad_relu(kann_layer_conv1d(t, 32, 7, 1, 3));
	t = kad_max1d(t, 2, 2, 0);
	t = kad_relu(kann_layer_conv1d(t, 32, 7, 1, 3));
	t = kad_relu(kann_layer_dense(t, 32));
	return kann_new(kann_layer_cost(t, 4, KANN_C_CEM), 0);
}

static void bench(const char *name, kann_t *ann, int n_out, int B, int steps)
{
	int i, n_in = kann_dim_in(ann), n_var = kann_size_var(ann);
	float *x = (float*)malloc(sizeof(float) * B * n_in), *y = (float*)calloc(B * n_out, sizeof(float));
	float *r = (float*)calloc(n_var, sizeof(float));
	double t0;
	for (i = 0; i < B * n_in; ++i) x[i] = (float)kad_drand(0);
	for (i = 0; i < B; ++i) y[i * n_out + i % n_out] = 1.0f;
	kann_feed_bind(ann, KANN_F_IN, 0, &x);
	kann_feed_bind(ann, KANN_F_TRUTH, 0, &y);
	kann_set_batch_size(ann, B);
	kann_switch(ann, 1);
	t0 = now();
	for (i = 0; i < steps; ++i) {
		kann_cost(ann, 0, 1);
		kann_RMSprop(n_var, 0.001f, 0, 0.9f, ann->g, ann->x, r);
	}
	printf("%s train  batch=%d  %8.2f ms/step\n", name, B, (now() - t0) / steps * 1e3);
	kann_switch(ann, 0);
	t0 = now();
	for (i = 0; i < 50; ++i) kann_apply1(ann, x + (i % B) * n_in);
	printf("%s infer  batch=1   %8.3f ms/sample\n", name, (now() - t0) / 50 * 1e3);
	free(x); free(y); free(r);
	kann_delete(ann);
}

int main(void)
{
	kann_srand(7);
	bench("2d", model_2d(), 10, 32, 5);
	bench("1d", model_1d(), 4, 32, 5);
	return 0;
}
