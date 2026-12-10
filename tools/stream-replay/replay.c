/*
 * stream-replay: 用节点树流式接口（mpack_tree_init_stream）回放几段
 * 线上抓到的消息形态，按不同的读取粒度喂给解析器，统计被拒的消息和堆分配次数。
 *
 *   ingest   阻塞读，每次 read 最多给 chunk 字节
 *   trickle  非阻塞读，每次可读事件给 chunk 字节，中间穿插"暂时没数据"
 *   flood    大量小消息连续到达，统计库内堆分配调用次数
 */
#include "mpack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t g_alloc_calls;

void* replay_malloc(size_t size) { ++g_alloc_calls; return malloc(size); }
void* replay_realloc(void* ptr, size_t size) { ++g_alloc_calls; return realloc(ptr, size); }
void replay_free(void* ptr) { free(ptr); }

typedef struct {
    const char* data;
    size_t len, pos, chunk;
    int nonblocking;
    unsigned tick;
} feed_t;

static size_t feed_read(mpack_tree_t* tree, char* buf, size_t count) {
    feed_t* f = (feed_t*)mpack_tree_context(tree);
    if (f->nonblocking && (f->tick++ % 3) != 0)
        return 0; /* 这一轮 socket 上还没有新数据 */
    size_t n = f->len - f->pos;
    if (n == 0) {
        mpack_tree_flag_error(tree, mpack_error_eof);
        return 0;
    }
    if (n > count) n = count;
    if (n > f->chunk) n = f->chunk;
    memcpy(buf, f->data + f->pos, n);
    f->pos += n;
    return n;
}

/* 返回解析成功的消息条数；遇到错误时把错误和消息序号写到 err/at */
static int replay(const char* data, size_t len, size_t chunk, int nonblocking,
        size_t max_size, size_t max_nodes, mpack_error_t* err, int* at) {
    feed_t f = {data, len, 0, chunk, nonblocking, 0};
    mpack_tree_t tree;
    mpack_tree_init_stream(&tree, feed_read, &f, max_size, max_nodes);
    int ok = 0;
    *err = mpack_ok;
    while (f.pos < f.len || tree.data_length > tree.size) {
        if (nonblocking) {
            unsigned spins = 0;
            while (!mpack_tree_try_parse(&tree)) {
                if (mpack_tree_error(&tree) != mpack_ok || ++spins > 100000000u)
                    break;
            }
        } else {
            mpack_tree_parse(&tree);
        }
        if (mpack_tree_error(&tree) != mpack_ok)
            break;
        ++ok;
    }
    *err = mpack_tree_error(&tree);
    *at = ok;
    mpack_tree_destroy(&tree);
    return ok;
}

static unsigned rng_state = 12345u;
static unsigned rng(void) { rng_state = rng_state * 1103515245u + 12345u; return (rng_state >> 8) & 0xffffff; }

int main(void) {
    char* data;
    size_t len;
    mpack_writer_t w;

    /* ingest：带二进制附件的上报记录，单条上限 64 KiB / 4096 节点 */
    const size_t ingest_max = 64 * 1024;
    int ingest_count = 40;
    mpack_writer_init_growable(&w, &data, &len);
    for (int i = 0; i < ingest_count; ++i) {
        size_t blob = 1000 + (size_t)i * 1600;
        if (blob > ingest_max - 64) blob = ingest_max - 64;
        char* tmp = (char*)calloc(1, blob);
        for (size_t k = 0; k < blob; ++k) tmp[k] = (char)(k * 31 + i);
        mpack_start_map(&w, 3);
        mpack_write_cstr(&w, "id"); mpack_write_uint(&w, (uint64_t)i);
        mpack_write_cstr(&w, "kind"); mpack_write_cstr(&w, "snapshot");
        mpack_write_cstr(&w, "blob"); mpack_write_bin(&w, tmp, (uint32_t)blob);
        mpack_finish_map(&w);
        free(tmp);
    }
    mpack_writer_destroy(&w);
    printf("[ingest] %d 条记录, 共 %zu 字节, 上限 max_size=%zu max_nodes=4096\n", ingest_count, len, ingest_max);
    size_t chunks[] = {1460, 4096, 16384, 65536};
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); ++c) {
        mpack_error_t err; int at;
        int ok = replay(data, len, chunks[c], 0, ingest_max, 4096, &err, &at);
        printf("  blocking chunk=%-6zu ok=%d/%d", chunks[c], ok, ingest_count);
        if (ok < ingest_count) printf("  第 %d 条报 %s", at + 1, mpack_error_to_string(err));
        printf("\n");
    }
    free(data);

    /* trickle：大数组消息从慢连接一点点到达，单条上限 1 MiB / 20000 节点 */
    int trickle_count = 12;
    mpack_writer_init_growable(&w, &data, &len);
    for (int i = 0; i < trickle_count; ++i) {
        uint32_t n = 600 + (uint32_t)i * 900;
        mpack_start_array(&w, n);
        for (uint32_t k = 0; k < n; ++k) mpack_write_uint(&w, (k * 7u + (uint32_t)i) & 0x7f);
        mpack_finish_array(&w);
    }
    mpack_writer_destroy(&w);
    printf("[trickle] %d 条记录, 共 %zu 字节, 上限 max_size=1048576 max_nodes=20000\n", trickle_count, len);
    size_t tchunks[] = {256, 1460, 8192};
    for (size_t c = 0; c < sizeof(tchunks) / sizeof(tchunks[0]); ++c) {
        mpack_error_t err; int at;
        int ok = replay(data, len, tchunks[c], 1, 1 << 20, 20000, &err, &at);
        printf("  nonblocking chunk=%-6zu ok=%d/%d", tchunks[c], ok, trickle_count);
        if (ok < trickle_count) printf("  第 %d 条报 %s", at + 1, mpack_error_to_string(err));
        printf("\n");
        mpack_error_t err2; int at2;
        ok = replay(data, len, tchunks[c], 0, 1 << 20, 20000, &err2, &at2);
        printf("  blocking    chunk=%-6zu ok=%d/%d\n", tchunks[c], ok, trickle_count);
    }
    free(data);

    /* flood：心跳类小消息，嵌套层数不一 */
    int flood_count = 20000;
    mpack_writer_init_growable(&w, &data, &len);
    for (int i = 0; i < flood_count; ++i) {
        int depth = 6 + (int)(rng() % 30);
        mpack_start_map(&w, 2);
        mpack_write_cstr(&w, "seq"); mpack_write_uint(&w, (uint64_t)i);
        mpack_write_cstr(&w, "path");
        for (int d = 0; d < depth; ++d) mpack_start_array(&w, 1);
        mpack_write_int(&w, -i);
        for (int d = 0; d < depth; ++d) mpack_finish_array(&w);
        mpack_finish_map(&w);
    }
    mpack_writer_destroy(&w);
    {
        mpack_error_t err; int at;
        size_t before = g_alloc_calls;
        int ok = replay(data, len, 4096, 0, 1 << 20, 4096, &err, &at);
        size_t calls = g_alloc_calls - before;
        printf("[flood] %d 条小消息, 共 %zu 字节: ok=%d 库内堆分配调用 %zu 次, 平均每条 %.3f 次\n",
                flood_count, len, ok, calls, (double)calls / (ok ? ok : 1));
    }
    free(data);
    return 0;
}
