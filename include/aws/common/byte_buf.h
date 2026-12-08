#ifndef AWS_LITE_BYTE_BUF_H
#define AWS_LITE_BYTE_BUF_H
#include <aws/common/array_list.h>
#include <aws/common/common.h>

struct aws_byte_buf {
    size_t len;
    uint8_t *buffer;
    size_t capacity;
    struct aws_allocator *allocator;
};

struct aws_byte_cursor {
    size_t len;
    uint8_t *ptr;
};

#define PRInSTR "%.*s"
#define AWS_BYTE_CURSOR_PRI(C) ((int)(C).len < 0 ? 0 : (int)(C).len), (const char *)(C).ptr
#define AWS_BYTE_BUF_PRI(B) ((int)(B).len < 0 ? 0 : (int)(B).len), (const char *)(B).buffer

AWS_EXTERN_C_BEGIN
int aws_byte_buf_init(struct aws_byte_buf *buf, struct aws_allocator *allocator, size_t capacity);
int aws_byte_buf_init_copy(struct aws_byte_buf *dest, struct aws_allocator *allocator, const struct aws_byte_buf *src);
void aws_byte_buf_clean_up(struct aws_byte_buf *buf);
void aws_byte_buf_reset(struct aws_byte_buf *buf, bool zero_contents);
struct aws_byte_buf aws_byte_buf_from_array(const void *bytes, size_t len);
struct aws_byte_buf aws_byte_buf_from_empty_array(const void *bytes, size_t capacity);
bool aws_byte_buf_write(struct aws_byte_buf *buf, const uint8_t *src, size_t len);
bool aws_byte_buf_write_from_whole_buffer(struct aws_byte_buf *buf, struct aws_byte_buf src);
bool aws_byte_buf_write_from_whole_cursor(struct aws_byte_buf *buf, struct aws_byte_cursor src);
bool aws_byte_buf_write_u8(struct aws_byte_buf *buf, uint8_t c);
bool aws_byte_buf_write_be16(struct aws_byte_buf *buf, uint16_t x);
bool aws_byte_buf_write_be32(struct aws_byte_buf *buf, uint32_t x);
int aws_byte_buf_append_dynamic(struct aws_byte_buf *to, const struct aws_byte_cursor *from);
int aws_byte_buf_reserve(struct aws_byte_buf *buf, size_t requested_capacity);

struct aws_byte_cursor aws_byte_cursor_from_array(const void *bytes, size_t len);
struct aws_byte_cursor aws_byte_cursor_from_buf(const struct aws_byte_buf *buf);
struct aws_byte_cursor aws_byte_cursor_from_c_str(const char *c_str);
struct aws_byte_cursor aws_byte_cursor_advance(struct aws_byte_cursor *cursor, size_t len);
bool aws_byte_cursor_read(struct aws_byte_cursor *cur, void *dest, size_t len);
bool aws_byte_cursor_read_u8(struct aws_byte_cursor *cur, uint8_t *var);
bool aws_byte_cursor_read_be16(struct aws_byte_cursor *cur, uint16_t *var);
bool aws_byte_cursor_read_be32(struct aws_byte_cursor *cur, uint32_t *var);
AWS_EXTERN_C_END

#endif
