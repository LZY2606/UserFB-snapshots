#ifndef AWS_LITE_CHECKSUMS_CRC_H
#define AWS_LITE_CHECKSUMS_CRC_H
#include <aws/common/common.h>

AWS_EXTERN_C_BEGIN
/* CRC32 (ethernet/gzip polynomial), continuing from previous_crc32 (0 for a fresh checksum). */
uint32_t aws_checksums_crc32(const uint8_t *input, int length, uint32_t previous_crc32);
AWS_EXTERN_C_END

#endif
