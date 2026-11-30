#include <twolame.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { samples = 1152, frame_bytes = 576 };

static size_t encode(int model, unsigned char *out)
{
    short data[2*samples];
    twolame_options *enc = twolame_init();
    assert(enc != NULL);
    assert(twolame_set_num_channels(enc, 2) == 0);
    assert(twolame_set_in_samplerate(enc, 48000) == 0);
    assert(twolame_set_out_samplerate(enc, 48000) == 0);
    assert(twolame_set_bitrate(enc, 192) == 0);
    assert(twolame_set_mode(enc, TWOLAME_STEREO) == 0);
    assert(twolame_set_psymodel(enc, model) == 0);
    assert(twolame_set_verbosity(enc, 0) == 0);
    assert(twolame_init_params(enc) == 0);
    size_t used = 0;
    for (int frame = 0; frame < 4; frame++) {
        for (int i = 0; i < samples; i++) {
            data[2*i] = (short)((i * 443 + frame * 57) % 28000 - 14000);
            data[2*i+1] = i % 63 < frame * 7 ? 15000 : (short)((i * 911) % 18000 - 9000);
        }
        int n = twolame_encode_buffer_interleaved(enc, data, samples, out + used, 4096 - (int)used);
        assert(n == frame_bytes);
        assert(out[used] == 0xff && (out[used+1] & 0xe0) == 0xe0);
        used += (size_t)n;
    }
    assert(twolame_encode_flush(enc, out + used, 4096 - (int)used) == 0);
    twolame_close(&enc);
    return used;
}

int main(void)
{
    unsigned char a[4096], b[4096];
    size_t na = encode(3, a), nb = encode(4, b);
    assert(na == nb && memcmp(a, b, na) != 0);
    puts("MP2_PSYCHO models=3,4 frames_per_model=4 distinct_payload=1");
}
