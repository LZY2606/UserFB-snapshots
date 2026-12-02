/*
envelope_render.c

Offline rendering example for ma_sound volume envelopes.

A device-less ma_engine pulls PCM with ma_engine_read_pcm_frames(), so the whole render happens on
the CPU with no audio hardware. A synthetic stereo source is wrapped in an ma_audio_buffer_ref,
given a non-zero range and internal loop points, and a volume envelope is bound to its source
frames. The rendered frames are written to a raw interleaved f32 file.

The envelope is evaluated against source positions relative to the start of the range (the same
clock as ma_sound_get_cursor_in_pcm_frames): changing the playback speed would move through the same
curve faster or slower, and every natural loop wrap re-enters the curve at the loop's source
position instead of restarting it.

Build (from the repository root):

    cc -std=c99 -O2 -DMA_NO_DEVICE_IO -DMA_NO_RESOURCE_MANAGER -DMA_NO_DECODING \
        -DMA_NO_ENCODING -I. examples/envelope_render.c miniaudio.c -lm -lpthread \
        -o envelope_render

Run:

    ./envelope_render [output_file]

The default output file is envelope_render.f32: raw, little-endian, interleaved stereo f32 at
48 kHz. Play it back with e.g.:

    ffplay -f f32le -ar 48000 -ac 2 envelope_render.f32
*/
#include "miniaudio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define RENDER_SAMPLE_RATE  48000
#define RENDER_CHANNELS     2
#define SOURCE_FRAMES       96
#define RANGE_BEG           8
#define RANGE_END           72
#define LOOP_BEG            16      /* Relative to RANGE_BEG. */
#define LOOP_END            56      /* Relative to RANGE_BEG. */
#define OUTPUT_FRAMES       192
#ifndef MA_PI
#define MA_PI               3.14159265358979323846f
#endif

int main(int argc, char** argv)
{
    const char* outputPath = (argc > 1) ? argv[1] : "envelope_render.f32";
    ma_engine_config engineConfig;
    ma_engine engine;
    ma_audio_buffer_ref source;
    ma_sound sound;
    ma_volume_envelope_point envelope[5];
    float sourceData[SOURCE_FRAMES * RENDER_CHANNELS];
    float renderBuffer[32 * RENDER_CHANNELS];
    FILE* outputFile;
    ma_uint32 frame;
    ma_uint32 framesRendered = 0;
    ma_result result;

    /* A simple two-tone stereo signal: left and right carry different content. */
    for (frame = 0; frame < SOURCE_FRAMES; ++frame) {
        float t = (float)frame / (float)RENDER_SAMPLE_RATE;
        sourceData[frame * RENDER_CHANNELS]     = 0.5f * sinf(2.0f * MA_PI * 440.0f * t);
        sourceData[frame * RENDER_CHANNELS + 1] = 0.4f * sinf(2.0f * MA_PI * 660.0f * t);
    }

    engineConfig = ma_engine_config_init();
    engineConfig.noDevice = MA_TRUE;
    engineConfig.channels = RENDER_CHANNELS;
    engineConfig.sampleRate = RENDER_SAMPLE_RATE;
    engineConfig.periodSizeInFrames = 0;
    engineConfig.defaultVolumeSmoothTimeInPCMFrames = 0;

    result = ma_engine_init(&engineConfig, &engine);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_engine_init failed: %d\n", (int)result);
        return 1;
    }

    result = ma_audio_buffer_ref_init(ma_format_f32, RENDER_CHANNELS, sourceData, SOURCE_FRAMES, &source);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_audio_buffer_ref_init failed: %d\n", (int)result);
        return 2;
    }

    /* Range and loop points are configured before playback and left fixed afterwards. */
    result = ma_data_source_set_range_in_pcm_frames(&source, RANGE_BEG, RANGE_END);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_data_source_set_range_in_pcm_frames failed: %d\n", (int)result);
        return 3;
    }

    result = ma_data_source_set_loop_point_in_pcm_frames(&source, LOOP_BEG, LOOP_END);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_data_source_set_loop_point_in_pcm_frames failed: %d\n", (int)result);
        return 4;
    }

    result = ma_sound_init_from_data_source(&engine, &source,
        MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_sound_init_from_data_source failed: %d\n", (int)result);
        return 5;
    }

    ma_sound_set_looping(&sound, MA_TRUE);

    /*
    Gain curve in source-frame space (relative to the start of the range). The fade in and out are
    tied to the material, so each natural loop repeats the same shape; held end values cover any
    frame outside the key frames. The points are copied, so this stack array does not need to outlive
    the call.
    */
    envelope[0].frameIndex = 0;  envelope[0].volume = 0.0f;
    envelope[1].frameIndex = 8;  envelope[1].volume = 1.0f;
    envelope[2].frameIndex = 24; envelope[2].volume = 0.75f;
    envelope[3].frameIndex = 40; envelope[3].volume = 0.75f;
    envelope[4].frameIndex = 63; envelope[4].volume = 0.0f;

    result = ma_sound_set_volume_envelope(&sound, envelope, 5);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_sound_set_volume_envelope failed: %d\n", (int)result);
        return 6;
    }

    outputFile = fopen(outputPath, "wb");
    if (outputFile == NULL) {
        fprintf(stderr, "failed to open %s for writing\n", outputPath);
        return 7;
    }

    result = ma_sound_start(&sound);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_sound_start failed: %d\n", (int)result);
        return 8;
    }

    /* Pull the render offline in deliberately uneven chunks, as a real edit timeline might. */
    while (framesRendered < OUTPUT_FRAMES) {
        ma_uint32 chunk = OUTPUT_FRAMES - framesRendered;
        ma_uint64 framesRead = 0;

        if (chunk > 32) {
            chunk = (framesRendered % 2 == 0) ? 32 : 17;
        }

        result = ma_engine_read_pcm_frames(&engine, renderBuffer, chunk, &framesRead);
        if (result != MA_SUCCESS || framesRead != chunk) {
            fprintf(stderr, "ma_engine_read_pcm_frames failed at frame %u: %d\n", framesRendered, (int)result);
            fclose(outputFile);
            return 9;
        }

        if (fwrite(renderBuffer, sizeof(float), (size_t)framesRead * RENDER_CHANNELS, outputFile)
            != (size_t)framesRead * RENDER_CHANNELS) {
            fprintf(stderr, "short write to %s\n", outputPath);
            fclose(outputFile);
            return 10;
        }

        framesRendered += (ma_uint32)framesRead;
    }

    fclose(outputFile);

    printf("Rendered %u frames (%.3f s) of enveloped stereo f32 to %s\n",
        framesRendered, (double)framesRendered / (double)RENDER_SAMPLE_RATE, outputPath);
    printf("Range: source frames [%d, %d), loop points [%d, %d) relative to the range start.\n",
        RANGE_BEG, RANGE_END, LOOP_BEG, LOOP_END);

    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    return 0;
}
