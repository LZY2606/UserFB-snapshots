#include "hydrogen.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int cleared(const uint8_t *buf, size_t size)
{
    for (size_t i=0;i<size;i++) {
        if (buf[i] != 0) return 0;
    }
    return 1;
}
int main(void)
{
    enum { CNT=2, SIZE=hydro_pwhash_STOREDBYTES };
    const uint8_t before_key[hydro_pwhash_MASTERKEYBYTES] = {1};
    const uint8_t after_key[hydro_pwhash_MASTERKEYBYTES] = {2};
    const char password[] = "synthetic local phrase";
    const size_t length = sizeof(password)-1;
    uint8_t records[CNT][SIZE], initial[CNT][SIZE], scratch[CNT*SIZE];

    if (hydro_init() != 0) return 2;
    for (size_t i=0;i<CNT;i++) {
        if (hydro_pwhash_create(records[i], password, length, before_key, 2, 0, 1) != 0) return 2;
    }
    memcpy(initial,records,sizeof records);
    memset(scratch,0xa5,sizeof scratch);
    int rc=hydro_pwhash_migrate_batch(records[0],CNT,before_key,after_key,3,0,1,1,scratch,sizeof scratch);
    if (rc != HYDRO_PWHASH_MIGRATE_BUDGET || memcmp(initial,records,sizeof records) != 0) {
        fputs("password migration: budget rejected without changing live records\n",stderr);
        return 1;
    }
    memset(scratch,0xa5,sizeof scratch);
    rc=hydro_pwhash_migrate_batch(records[0],CNT,before_key,after_key,3,0,1,2,scratch,sizeof scratch);
    if (rc != 0 || !cleared(scratch,sizeof scratch)) {
        fputs("password migration: success and exact scratch clearing\n",stderr);
        return 1;
    }
    for (size_t i=0;i<CNT;i++) {
        if (hydro_pwhash_verify(records[i],password,length,after_key,3,0,1) != 0 ||
            hydro_pwhash_verify(records[i],password,length,after_key,2,0,1) == 0 ||
            hydro_pwhash_verify(records[i],password,length,before_key,3,0,1) == 0) {
            fputs("password migration: cost and master-key change must both take effect\n",stderr);
            return 1;
        }
    }
    puts("HYDRO_BATCH real records, exact budget and live verification bound");
    return 0;
}
