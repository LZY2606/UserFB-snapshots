#ifndef AWS_LITE_LOGGING_H
#define AWS_LITE_LOGGING_H
#include <aws/common/common.h>

#define AWS_LOG_SUBJECT_STRIDE_BITS 10
#define AWS_LOG_SUBJECT_STRIDE (1U << AWS_LOG_SUBJECT_STRIDE_BITS)
#define AWS_LOG_SUBJECT_BEGIN_RANGE(x) ((x) * AWS_LOG_SUBJECT_STRIDE)
#define AWS_LOG_SUBJECT_END_RANGE(x) (((x) + 1) * AWS_LOG_SUBJECT_STRIDE - 1)

typedef uint32_t aws_log_subject_t;

struct aws_log_subject_info {
    aws_log_subject_t subject_id;
    const char *subject_name;
    const char *subject_description;
};

#define DEFINE_LOG_SUBJECT_INFO(id, name, desc)                                                                        \
    { .subject_id = (id), .subject_name = (name), .subject_description = (desc) }

struct aws_log_subject_info_list {
    struct aws_log_subject_info *subject_list;
    size_t count;
};

AWS_EXTERN_C_BEGIN
void aws_register_log_subject_info_list(struct aws_log_subject_info_list *log_subject_list);
void aws_unregister_log_subject_info_list(struct aws_log_subject_info_list *log_subject_list);
AWS_EXTERN_C_END

#define AWS_LOGF_TRACE(subject, ...) ((void)(subject))
#define AWS_LOGF_DEBUG(subject, ...) ((void)(subject))
#define AWS_LOGF_ERROR(subject, ...) ((void)(subject))

#endif
