#ifndef AWS_LITE_ARRAY_LIST_H
#define AWS_LITE_ARRAY_LIST_H
#include <aws/common/common.h>

struct aws_array_list {
    struct aws_allocator *alloc;
    size_t current_size;
    size_t length;
    size_t item_size;
    void *data;
};

AWS_EXTERN_C_BEGIN
int aws_array_list_init_dynamic(
    struct aws_array_list *list,
    struct aws_allocator *alloc,
    size_t initial_item_allocation,
    size_t item_size);
void aws_array_list_clean_up(struct aws_array_list *list);
int aws_array_list_push_back(struct aws_array_list *list, const void *val);
int aws_array_list_get_at_ptr(const struct aws_array_list *list, void **val, size_t index);
size_t aws_array_list_length(const struct aws_array_list *list);
bool aws_array_list_is_valid(const struct aws_array_list *list);
AWS_EXTERN_C_END

#endif
