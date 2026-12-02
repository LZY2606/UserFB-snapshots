#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cc -std=c99 -O2 -Isrc -Itests src/monocypher.c tests/utils.c -x c -o "${TMPDIR}/crypto_smoke" - <<\STDIN
#include "monocypher.h"
#include <string.h>
int main(void) {
    uint8_t key[32]={0}, nonce[24]={0}, msg[3]={1,2,3}, cipher[3], tag[16], out[3];
    crypto_aead_ctx a,b;
    crypto_aead_init_x(&a,key,nonce);
    crypto_aead_init_x(&b,key,nonce);
    crypto_aead_write(&a,cipher,tag,0,0,msg,sizeof msg);
    if (crypto_aead_read(&b,out,tag,0,0,cipher,sizeof cipher) || memcmp(msg,out,sizeof msg)) return 1;
    return 0;
}
STDIN
"${TMPDIR}/crypto_smoke"
printf '%s\n' 'TASK_BASELINE_PASSED'
