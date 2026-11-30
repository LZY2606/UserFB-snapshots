#include "sbc.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    sbc_t enc, dec;
    struct sbc_frame mode = {0, SBC_FREQ_44K1, SBC_MODE_STEREO, SBC_BAM_LOUDNESS, 16, 8, 32};
    struct sbc_frame got;
    uint8_t frame[512];
    int16_t left[128], right[128], decoded_left[128], decoded_right[128];
    unsigned size = sbc_get_frame_size(&mode);
    long long energy = 0;
    sbc_reset(&enc);
    sbc_reset(&dec);
    assert(size > SBC_HEADER_SIZE && size <= sizeof(frame));
    for (int block = 0; block < 3; block++) {
        for (int i = 0; i < 128; i++) {
            left[i] = (int16_t)((i * 475 + block * 337) % 10000 - 5000);
            right[i] = (int16_t)((i * 619 + block * 317) % 8000 - 4000);
        }
        assert(sbc_encode(&enc, left, 1, right, 1, &mode, frame, size) == 0);
        assert(sbc_probe(frame, &got) == 0 && got.bitpool == mode.bitpool);
        assert(sbc_decode(&dec, frame, size, &got, decoded_left, 1, decoded_right, 1) == 0);
        for (int i = 0; i < 128; i++)
            energy += (long long)decoded_left[i] * decoded_left[i] + (long long)decoded_right[i] * decoded_right[i];
    }
    assert(energy > 0);
    printf("SBC_ENCODE_DECODE frames=3 bytes_per_frame=%u sampled_channels=2 pcm_nonzero=1\n", size);
}
