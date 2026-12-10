#include "../../src/yyjson.c"
__attribute__((noinline)) usize probe_wrap(bool esc, bool inv,
        const u8 *str, usize str_len, const char_enc_type *enc_table) {
    return measure_write_str_len(esc, inv, str, str_len, enc_table);
}
