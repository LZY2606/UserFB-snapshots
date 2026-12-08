/*
 * Minimal subset of aws-c-common / aws-checksums used by the event-stream codec.
 */
#include <aws/checksums/crc.h>
#include <aws/common/array_list.h>
#include <aws/common/byte_buf.h>
#include <aws/common/encoding.h>
#include <aws/common/logging.h>
#include <aws/io/io.h>

/* ---------------- allocator ---------------- */
static void *s_default_acquire(struct aws_allocator *a, size_t size) {
    (void)a;
    return malloc(size);
}
static void s_default_release(struct aws_allocator *a, void *ptr) {
    (void)a;
    free(ptr);
}
static void *s_default_realloc(struct aws_allocator *a, void *p, size_t oldsize, size_t newsize) {
    (void)a;
    (void)oldsize;
    return realloc(p, newsize);
}
static void *s_default_calloc(struct aws_allocator *a, size_t n, size_t size) {
    (void)a;
    return calloc(n, size);
}
static struct aws_allocator s_default_allocator = {
    .mem_acquire = s_default_acquire,
    .mem_release = s_default_release,
    .mem_realloc = s_default_realloc,
    .mem_calloc = s_default_calloc,
};

struct aws_allocator *aws_default_allocator(void) {
    return &s_default_allocator;
}

void *aws_mem_acquire(struct aws_allocator *allocator, size_t size) {
    void *mem = allocator->mem_acquire(allocator, size ? size : 1);
    if (!mem) {
        fprintf(stderr, "out of memory\n");
        abort();
    }
    return mem;
}

void *aws_mem_calloc(struct aws_allocator *allocator, size_t num, size_t size) {
    void *mem = NULL;
    if (allocator->mem_calloc) {
        mem = allocator->mem_calloc(allocator, num ? num : 1, size ? size : 1);
    } else {
        mem = allocator->mem_acquire(allocator, num * size ? num * size : 1);
        if (mem) {
            memset(mem, 0, num * size);
        }
    }
    if (!mem) {
        fprintf(stderr, "out of memory\n");
        abort();
    }
    return mem;
}

void aws_mem_release(struct aws_allocator *allocator, void *ptr) {
    if (ptr) {
        allocator->mem_release(allocator, ptr);
    }
}

int aws_mem_realloc(struct aws_allocator *allocator, void **ptr, size_t oldsize, size_t newsize) {
    void *n = NULL;
    if (allocator->mem_realloc) {
        n = allocator->mem_realloc(allocator, *ptr, oldsize, newsize);
    } else {
        n = allocator->mem_acquire(allocator, newsize);
        if (n && *ptr) {
            memcpy(n, *ptr, oldsize < newsize ? oldsize : newsize);
            allocator->mem_release(allocator, *ptr);
        }
    }
    if (!n) {
        return aws_raise_error(AWS_ERROR_OOM);
    }
    *ptr = n;
    return AWS_OP_SUCCESS;
}

/* ---------------- errors ---------------- */
static _Thread_local int s_last_error = 0;
#define MAX_ERROR_LISTS 8
static const struct aws_error_info_list *s_error_lists[MAX_ERROR_LISTS];

int aws_raise_error(int err) {
    s_last_error = err;
    return AWS_OP_ERR;
}
int aws_last_error(void) {
    return s_last_error;
}
void aws_reset_error(void) {
    s_last_error = 0;
}

static const struct aws_error_info *s_find_error(int err) {
    for (size_t i = 0; i < MAX_ERROR_LISTS; ++i) {
        const struct aws_error_info_list *l = s_error_lists[i];
        if (!l) {
            continue;
        }
        for (uint16_t j = 0; j < l->count; ++j) {
            if (l->error_list[j].error_code == err) {
                return &l->error_list[j];
            }
        }
    }
    return NULL;
}

const char *aws_error_str(int err) {
    const struct aws_error_info *info = s_find_error(err);
    return info ? info->error_str : "Unknown Error Code";
}

const char *aws_error_debug_str(int err) {
    const struct aws_error_info *info = s_find_error(err);
    return info ? info->formatted_name : "Unknown Error Code";
}

void aws_register_error_info(const struct aws_error_info_list *error_info) {
    for (size_t i = 0; i < MAX_ERROR_LISTS; ++i) {
        if (!s_error_lists[i] || s_error_lists[i] == error_info) {
            s_error_lists[i] = error_info;
            return;
        }
    }
}

void aws_unregister_error_info(const struct aws_error_info_list *error_info) {
    for (size_t i = 0; i < MAX_ERROR_LISTS; ++i) {
        if (s_error_lists[i] == error_info) {
            s_error_lists[i] = NULL;
        }
    }
}

void aws_register_log_subject_info_list(struct aws_log_subject_info_list *log_subject_list) {
    (void)log_subject_list;
}
void aws_unregister_log_subject_info_list(struct aws_log_subject_info_list *log_subject_list) {
    (void)log_subject_list;
}

void aws_io_library_init(struct aws_allocator *allocator) {
    (void)allocator;
}
void aws_io_library_clean_up(void) {}

/* ---------------- array list ---------------- */
int aws_array_list_init_dynamic(
    struct aws_array_list *list,
    struct aws_allocator *alloc,
    size_t initial_item_allocation,
    size_t item_size) {
    AWS_ZERO_STRUCT(*list);
    list->alloc = alloc;
    list->item_size = item_size;
    if (initial_item_allocation) {
        list->data = aws_mem_acquire(alloc, initial_item_allocation * item_size);
        list->current_size = initial_item_allocation * item_size;
    }
    return AWS_OP_SUCCESS;
}

void aws_array_list_clean_up(struct aws_array_list *list) {
    if (list->alloc && list->data) {
        aws_mem_release(list->alloc, list->data);
    }
    AWS_ZERO_STRUCT(*list);
}

int aws_array_list_push_back(struct aws_array_list *list, const void *val) {
    size_t needed = (list->length + 1) * list->item_size;
    if (needed > list->current_size) {
        size_t new_size = list->current_size ? list->current_size * 2 : list->item_size * 4;
        while (new_size < needed) {
            new_size *= 2;
        }
        if (aws_mem_realloc(list->alloc, &list->data, list->current_size, new_size)) {
            return AWS_OP_ERR;
        }
        list->current_size = new_size;
    }
    memcpy((uint8_t *)list->data + list->length * list->item_size, val, list->item_size);
    list->length++;
    return AWS_OP_SUCCESS;
}

int aws_array_list_get_at_ptr(const struct aws_array_list *list, void **val, size_t index) {
    if (index >= list->length) {
        return aws_raise_error(AWS_ERROR_INVALID_INDEX);
    }
    *val = (uint8_t *)list->data + index * list->item_size;
    return AWS_OP_SUCCESS;
}

size_t aws_array_list_length(const struct aws_array_list *list) {
    return list->length;
}

bool aws_array_list_is_valid(const struct aws_array_list *list) {
    return list && list->item_size && list->length * list->item_size <= list->current_size;
}

/* ---------------- byte buf / cursor ---------------- */
int aws_byte_buf_init(struct aws_byte_buf *buf, struct aws_allocator *allocator, size_t capacity) {
    buf->buffer = capacity ? (uint8_t *)aws_mem_acquire(allocator, capacity) : NULL;
    buf->len = 0;
    buf->capacity = capacity;
    buf->allocator = allocator;
    return AWS_OP_SUCCESS;
}

int aws_byte_buf_init_copy(struct aws_byte_buf *dest, struct aws_allocator *allocator, const struct aws_byte_buf *src) {
    aws_byte_buf_init(dest, allocator, src->len);
    if (src->len) {
        memcpy(dest->buffer, src->buffer, src->len);
    }
    dest->len = src->len;
    return AWS_OP_SUCCESS;
}

void aws_byte_buf_clean_up(struct aws_byte_buf *buf) {
    if (buf->allocator && buf->buffer) {
        aws_mem_release(buf->allocator, buf->buffer);
    }
    buf->allocator = NULL;
    buf->buffer = NULL;
    buf->len = 0;
    buf->capacity = 0;
}

void aws_byte_buf_reset(struct aws_byte_buf *buf, bool zero_contents) {
    if (zero_contents && buf->buffer) {
        memset(buf->buffer, 0, buf->capacity);
    }
    buf->len = 0;
}

struct aws_byte_buf aws_byte_buf_from_array(const void *bytes, size_t len) {
    struct aws_byte_buf b = {.len = len, .buffer = (uint8_t *)bytes, .capacity = len, .allocator = NULL};
    return b;
}

struct aws_byte_buf aws_byte_buf_from_empty_array(const void *bytes, size_t capacity) {
    struct aws_byte_buf b = {.len = 0, .buffer = (uint8_t *)bytes, .capacity = capacity, .allocator = NULL};
    return b;
}

bool aws_byte_buf_write(struct aws_byte_buf *buf, const uint8_t *src, size_t len) {
    if (len == 0) {
        return true;
    }
    if (buf->capacity - buf->len < len) {
        return false;
    }
    memcpy(buf->buffer + buf->len, src, len);
    buf->len += len;
    return true;
}

bool aws_byte_buf_write_from_whole_buffer(struct aws_byte_buf *buf, struct aws_byte_buf src) {
    return aws_byte_buf_write(buf, src.buffer, src.len);
}

bool aws_byte_buf_write_from_whole_cursor(struct aws_byte_buf *buf, struct aws_byte_cursor src) {
    return aws_byte_buf_write(buf, src.ptr, src.len);
}

bool aws_byte_buf_write_u8(struct aws_byte_buf *buf, uint8_t c) {
    return aws_byte_buf_write(buf, &c, 1);
}

bool aws_byte_buf_write_be16(struct aws_byte_buf *buf, uint16_t x) {
    uint8_t b[2];
    aws_write_u16(x, b);
    return aws_byte_buf_write(buf, b, 2);
}

bool aws_byte_buf_write_be32(struct aws_byte_buf *buf, uint32_t x) {
    uint8_t b[4];
    aws_write_u32(x, b);
    return aws_byte_buf_write(buf, b, 4);
}

int aws_byte_buf_reserve(struct aws_byte_buf *buf, size_t requested_capacity) {
    if (requested_capacity <= buf->capacity) {
        return AWS_OP_SUCCESS;
    }
    if (!buf->allocator) {
        return aws_raise_error(AWS_ERROR_INVALID_ARGUMENT);
    }
    void *p = buf->buffer;
    if (aws_mem_realloc(buf->allocator, &p, buf->capacity, requested_capacity)) {
        return AWS_OP_ERR;
    }
    buf->buffer = p;
    buf->capacity = requested_capacity;
    return AWS_OP_SUCCESS;
}

int aws_byte_buf_append_dynamic(struct aws_byte_buf *to, const struct aws_byte_cursor *from) {
    if (to->capacity - to->len < from->len) {
        size_t required = to->len + from->len;
        size_t doubled = to->capacity * 2;
        size_t new_cap = doubled > required ? doubled : required;
        if (aws_byte_buf_reserve(to, new_cap)) {
            return AWS_OP_ERR;
        }
    }
    if (from->len) {
        memcpy(to->buffer + to->len, from->ptr, from->len);
        to->len += from->len;
    }
    return AWS_OP_SUCCESS;
}

struct aws_byte_cursor aws_byte_cursor_from_array(const void *bytes, size_t len) {
    struct aws_byte_cursor c = {.len = len, .ptr = (uint8_t *)bytes};
    return c;
}

struct aws_byte_cursor aws_byte_cursor_from_buf(const struct aws_byte_buf *buf) {
    struct aws_byte_cursor c = {.len = buf->len, .ptr = buf->buffer};
    return c;
}

struct aws_byte_cursor aws_byte_cursor_from_c_str(const char *c_str) {
    struct aws_byte_cursor c = {.len = c_str ? strlen(c_str) : 0, .ptr = (uint8_t *)c_str};
    return c;
}

struct aws_byte_cursor aws_byte_cursor_advance(struct aws_byte_cursor *cursor, size_t len) {
    struct aws_byte_cursor rv = {.len = 0, .ptr = NULL};
    if (cursor->len >= len) {
        rv.ptr = cursor->ptr;
        rv.len = len;
        cursor->ptr = cursor->ptr ? cursor->ptr + len : NULL;
        cursor->len -= len;
    }
    return rv;
}

bool aws_byte_cursor_read(struct aws_byte_cursor *cur, void *dest, size_t len) {
    if (len == 0) {
        return true;
    }
    if (cur->len < len) {
        return false;
    }
    memcpy(dest, cur->ptr, len);
    aws_byte_cursor_advance(cur, len);
    return true;
}

bool aws_byte_cursor_read_u8(struct aws_byte_cursor *cur, uint8_t *var) {
    return aws_byte_cursor_read(cur, var, 1);
}

bool aws_byte_cursor_read_be16(struct aws_byte_cursor *cur, uint16_t *var) {
    uint8_t b[2];
    if (!aws_byte_cursor_read(cur, b, 2)) {
        return false;
    }
    *var = aws_read_u16(b);
    return true;
}

bool aws_byte_cursor_read_be32(struct aws_byte_cursor *cur, uint32_t *var) {
    uint8_t b[4];
    if (!aws_byte_cursor_read(cur, b, 4)) {
        return false;
    }
    *var = aws_read_u32(b);
    return true;
}

/* ---------------- base64 ---------------- */
static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int aws_base64_compute_encoded_len(size_t to_encode_len, size_t *encoded_len) {
    *encoded_len = ((to_encode_len + 2) / 3) * 4;
    return AWS_OP_SUCCESS;
}

int aws_base64_encode(const struct aws_byte_cursor *to_encode, struct aws_byte_buf *output) {
    size_t need = 0;
    aws_base64_compute_encoded_len(to_encode->len, &need);
    if (output->capacity - output->len < need) {
        return aws_raise_error(AWS_ERROR_SHORT_BUFFER);
    }
    const uint8_t *in = to_encode->ptr;
    size_t n = to_encode->len;
    uint8_t *out = output->buffer + output->len;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (i + 2 < n) {
            v |= in[i + 2];
        }
        out[o++] = (uint8_t)s_b64[(v >> 18) & 63];
        out[o++] = (uint8_t)s_b64[(v >> 12) & 63];
        out[o++] = (uint8_t)(i + 1 < n ? s_b64[(v >> 6) & 63] : '=');
        out[o++] = (uint8_t)(i + 2 < n ? s_b64[v & 63] : '=');
    }
    output->len += o;
    return AWS_OP_SUCCESS;
}

/* ---------------- crc32 ---------------- */
static uint32_t s_crc_table[8][256];
static int s_crc_table_ready = 0;

static void s_crc_init(void) {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        }
        s_crc_table[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        for (int t = 1; t < 8; ++t) {
            s_crc_table[t][i] = (s_crc_table[t - 1][i] >> 8) ^ s_crc_table[0][s_crc_table[t - 1][i] & 0xff];
        }
    }
    s_crc_table_ready = 1;
}

uint32_t aws_checksums_crc32(const uint8_t *input, int length, uint32_t previous_crc32) {
    if (!s_crc_table_ready) {
        s_crc_init();
    }
    uint32_t crc = ~previous_crc32;
    while (length >= 8) {
        uint32_t a = crc ^ ((uint32_t)input[0] | ((uint32_t)input[1] << 8) | ((uint32_t)input[2] << 16) |
                            ((uint32_t)input[3] << 24));
        crc = s_crc_table[7][a & 0xff] ^ s_crc_table[6][(a >> 8) & 0xff] ^ s_crc_table[5][(a >> 16) & 0xff] ^
              s_crc_table[4][a >> 24] ^ s_crc_table[3][input[4]] ^ s_crc_table[2][input[5]] ^
              s_crc_table[1][input[6]] ^ s_crc_table[0][input[7]];
        input += 8;
        length -= 8;
    }
    while (length-- > 0) {
        crc = s_crc_table[0][(crc ^ *input++) & 0xff] ^ (crc >> 8);
    }
    return ~crc;
}
