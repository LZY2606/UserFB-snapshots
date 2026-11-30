#include "hydrogen.h"
#include <stdint.h>
#include <stdio.h>

int main(void)
{
    uint8_t key[hydro_pwhash_MASTERKEYBYTES] = {0};
    uint8_t record[hydro_pwhash_STOREDBYTES];
    const char test_password[] = "local example";
    const size_t n = sizeof(test_password) - 1;
    if (hydro_init() != 0 ||
        hydro_pwhash_create(record, test_password, n, key, 2, 0, 1) != 0 ||
        hydro_pwhash_verify(record, test_password, n, key, 2, 0, 1) != 0 ||
        hydro_pwhash_upgrade(record, key, 3, 0, 1) != 0 ||
        hydro_pwhash_verify(record, test_password, n, key, 3, 0, 1) != 0)
        return 1;
    puts("HYDRO fixed local record verified after cost update");
    return 0;
}
