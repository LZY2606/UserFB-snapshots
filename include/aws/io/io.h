#ifndef AWS_LITE_IO_H
#define AWS_LITE_IO_H
#include <aws/common/common.h>

AWS_EXTERN_C_BEGIN
void aws_io_library_init(struct aws_allocator *allocator);
void aws_io_library_clean_up(void);
AWS_EXTERN_C_END

#endif
