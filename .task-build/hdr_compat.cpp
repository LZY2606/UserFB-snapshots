#include "ubpf.h"

int main(void)
{
    struct ubpf_safe_helper_effect span = {};
    span.pointer_arg_index = 1;
    span.length_arg_index = 2;
    span.fixed_length = 0;
    span.access = UBPF_SAFE_HELPER_ACCESS_READ_WRITE;
    span.write_commit = UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX;
    (void)span;
    (void)ubpf_register_safe_helper_effects;
    return 0;
}
