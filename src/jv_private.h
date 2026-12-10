#ifndef JV_PRIVATE
#define JV_PRIVATE

int jvp_number_cmp(jv, jv);
int jvp_number_is_nan(jv);
int jvp_string_length_borrowed(jv);

/* Borrowed raw tree walk for the fast sort tokenizer (no refcount ops). */
int jvp_array_len_borrowed(jv a);
const jv* jvp_array_slot_borrowed(jv a, int i);
int jvp_object_capacity_borrowed(jv o);
int jvp_object_slot_used_borrowed(jv o, int i);
const jv* jvp_object_key_borrowed(jv o, int i);
const jv* jvp_object_value_borrowed(jv o, int i);
#ifdef USE_DECNUM
int jvp_literal_number_sort_key(jv n, unsigned char *out, int cap);
#endif

/* Sort-family core used by the sort/unique/group_by builtins and by
 * min/max[_by].  Consumes both jv arguments (arrays of equal length);
 * returns the selected value for jvp_minmax_by (owned) or a
 * jv_invalid_with_msg("Comparison too deep") on excessive nesting. */
jv jvp_minmax_by(jv values, jv keys, int is_min);

#endif //JV_PRIVATE
