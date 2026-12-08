#ifndef AWS_LITE_COMMON_H
#define AWS_LITE_COMMON_H
/*
 * Minimal subset of aws-c-common used by aws-c-event-stream's message codec.
 * Mirrors the upstream names and semantics for the functions that are used.
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
#    define AWS_EXTERN_C_BEGIN extern "C" {
#    define AWS_EXTERN_C_END }
#else
#    define AWS_EXTERN_C_BEGIN
#    define AWS_EXTERN_C_END
#endif

#define AWS_PUSH_SANE_WARNING_LEVEL
#define AWS_POP_SANE_WARNING_LEVEL

#define AWS_OP_SUCCESS (0)
#define AWS_OP_ERR (-1)

#define AWS_LIKELY(x) __builtin_expect(!!(x), 1)
#define AWS_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define AWS_ARRAY_SIZE(array) (sizeof(array) / (sizeof((array)[0])))
#define AWS_ZERO_STRUCT(object) memset(&(object), 0, sizeof(object))
#define AWS_ASSERT(cond) assert(cond)

#define AWS_FATAL_ASSERT(cond)                                                                                         \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "Fatal assertion failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__);                        \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)
#define AWS_FATAL_PRECONDITION(cond) AWS_FATAL_ASSERT(cond)

/* returns the error if cond is false (same polarity as aws-c-common) */
#define AWS_RETURN_ERROR_IF(cond, err)                                                                                 \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            return aws_raise_error(err);                                                                               \
        }                                                                                                              \
    } while (0)

/* allocator */
struct aws_allocator {
    void *(*mem_acquire)(struct aws_allocator *allocator, size_t size);
    void (*mem_release)(struct aws_allocator *allocator, void *ptr);
    void *(*mem_realloc)(struct aws_allocator *allocator, void *oldptr, size_t oldsize, size_t newsize);
    void *(*mem_calloc)(struct aws_allocator *allocator, size_t num, size_t size);
    void *impl;
};

AWS_EXTERN_C_BEGIN
struct aws_allocator *aws_default_allocator(void);
void *aws_mem_acquire(struct aws_allocator *allocator, size_t size);
void *aws_mem_calloc(struct aws_allocator *allocator, size_t num, size_t size);
void aws_mem_release(struct aws_allocator *allocator, void *ptr);
int aws_mem_realloc(struct aws_allocator *allocator, void **ptr, size_t oldsize, size_t newsize);
AWS_EXTERN_C_END

/* errors */
#define AWS_ERROR_ENUM_STRIDE_BITS 10
#define AWS_ERROR_ENUM_STRIDE (1U << AWS_ERROR_ENUM_STRIDE_BITS)
#define AWS_ERROR_ENUM_BEGIN_RANGE(x) ((x) * AWS_ERROR_ENUM_STRIDE)
#define AWS_ERROR_ENUM_END_RANGE(x) (((x) + 1) * AWS_ERROR_ENUM_STRIDE - 1)
#define AWS_C_EVENT_STREAM_PACKAGE_ID 4

enum aws_common_error {
    AWS_ERROR_SUCCESS = 0,
    AWS_ERROR_OOM,
    AWS_ERROR_UNKNOWN,
    AWS_ERROR_SHORT_BUFFER,
    AWS_ERROR_OVERFLOW_DETECTED,
    AWS_ERROR_INVALID_ARGUMENT,
    AWS_ERROR_INVALID_INDEX,
    AWS_ERROR_DEST_COPY_TOO_SMALL,
};

struct aws_error_info {
    int error_code;
    const char *literal_name;
    const char *error_str;
    const char *lib_name;
    const char *formatted_name;
};

struct aws_error_info_list {
    const struct aws_error_info *error_list;
    uint16_t count;
};

#define AWS_DEFINE_ERROR_INFO(C, ES, LN)                                                                               \
    { .literal_name = #C, .error_code = (C), .error_str = (ES), .lib_name = (LN), .formatted_name = LN ": " #C }

AWS_EXTERN_C_BEGIN
int aws_raise_error(int err);
int aws_last_error(void);
void aws_reset_error(void);
const char *aws_error_str(int err);
const char *aws_error_debug_str(int err);
void aws_register_error_info(const struct aws_error_info_list *error_info);
void aws_unregister_error_info(const struct aws_error_info_list *error_info);
AWS_EXTERN_C_END

/* math */
static inline int aws_add_size_checked(size_t a, size_t b, size_t *r) {
    if (a > SIZE_MAX - b) {
        return aws_raise_error(AWS_ERROR_OVERFLOW_DETECTED);
    }
    *r = a + b;
    return AWS_OP_SUCCESS;
}

static inline size_t aws_min_size(size_t a, size_t b) {
    return a < b ? a : b;
}

#endif
