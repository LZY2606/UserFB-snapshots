#ifndef SFOTOOL_SUBSET_H
#define SFOTOOL_SUBSET_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Write a new SoundFont 2 file containing only the samples reachable from
 * the requested bank:preset identities. The output is not touched when the
 * input is rejected; on failure a human readable message is written to err.
 *
 * preset_list is a comma separated list of "bank:preset" pairs.
 * Returns 0 on success and a non-zero value on failure.
 */
int sfo_subset_file(const char *input_path, const char *output_path,
                    const char *preset_list, char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* SFOTOOL_SUBSET_H */
