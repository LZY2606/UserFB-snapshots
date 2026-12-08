#ifndef AWS_LITE_ENCODING_H
#define AWS_LITE_ENCODING_H
#include <aws/common/byte_buf.h>

AWS_EXTERN_C_BEGIN
int aws_base64_compute_encoded_len(size_t to_encode_len, size_t *encoded_len);
int aws_base64_encode(const struct aws_byte_cursor *to_encode, struct aws_byte_buf *output);
AWS_EXTERN_C_END

static inline void aws_write_u64(uint64_t value, uint8_t *buffer) {
    for (int i = 7; i >= 0; --i) {
        buffer[i] = (uint8_t)(value & 0xff);
        value >>= 8;
    }
}
static inline uint64_t aws_read_u64(const uint8_t *buffer) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | buffer[i];
    }
    return v;
}
static inline void aws_write_u32(uint32_t value, uint8_t *buffer) {
    buffer[0] = (uint8_t)(value >> 24);
    buffer[1] = (uint8_t)(value >> 16);
    buffer[2] = (uint8_t)(value >> 8);
    buffer[3] = (uint8_t)(value);
}
static inline uint32_t aws_read_u32(const uint8_t *buffer) {
    return ((uint32_t)buffer[0] << 24) | ((uint32_t)buffer[1] << 16) | ((uint32_t)buffer[2] << 8) | (uint32_t)buffer[3];
}
static inline void aws_write_u16(uint16_t value, uint8_t *buffer) {
    buffer[0] = (uint8_t)(value >> 8);
    buffer[1] = (uint8_t)(value);
}
static inline uint16_t aws_read_u16(const uint8_t *buffer) {
    return (uint16_t)(((uint16_t)buffer[0] << 8) | buffer[1]);
}

#endif
