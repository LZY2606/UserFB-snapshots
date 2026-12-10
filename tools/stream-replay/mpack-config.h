/* stream-replay 用的 mpack 配置：分配走计数钩子，其余保持默认。 */
#ifndef STREAM_REPLAY_MPACK_CONFIG_H
#define STREAM_REPLAY_MPACK_CONFIG_H 1
#include <stddef.h>
void* replay_malloc(size_t size);
void* replay_realloc(void* ptr, size_t size);
void replay_free(void* ptr);
#define MPACK_MALLOC replay_malloc
#define MPACK_REALLOC replay_realloc
#define MPACK_FREE replay_free
#define MPACK_EXTENSIONS 1
#endif
