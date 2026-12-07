/*
Offline volume envelope rendering example.

This example uses a no-device miniaudio engine to render a short piece of audio to memory with a
volume envelope applied to a sound. It demonstrates the workflow used by an audio-editing preview:

  1. Build a source buffer (here a short chirp, but any ma_data_source works).
  2. Configure the range and loop points before playback.
  3. Set the volume envelope after initialization and before starting the sound. The envelope is
     addressed by source frame (relative to the range start), so it moves with the material when
     the pitch is changed and restarts from the loop point on each natural loop.
  4. Render with ma_engine_read_pcm_frames() and inspect the output.

The example prints a few samples and writes a 16-bit PCM WAV file if a path is given on the command
line. Build with the same flags used by the task:

    cc -std=c99 -DMA_NO_DEVICE_IO -DMA_NO_RESOURCE_MANAGER -DMA_NO_DECODING -DMA_NO_ENCODING \
       examples/envelope_offline.c -lm -pthread -o envelope_offline

Run:

    ./envelope_offline                 # Print only
    ./envelope_offline out.wav         # Also write a WAV file
*/

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RENDER_CHANNELS     2
#define RENDER_SAMPLE_RATE  48000

static void write_wav(const char* pFilePath, const float* pFrames, ma_uint64 frameCount, ma_uint32 channels, ma_uint32 sampleRate)
{
    /* Minimal RIFF/WAVE writer. Only 16-bit PCM is produced here so the example has no dependencies. */
    FILE* pFile;
    ma_uint16 blockAlign;
    ma_uint32 byteRate;
    ma_uint32 dataSize;
    ma_uint32 riffSize;
    ma_uint16 format;
    ma_uint16 channelCount;
    ma_uint32 rate;
    ma_uint16 bitsPerSample;
    ma_uint64 i;

    pFile = fopen(pFilePath, "wb");
    if (pFile == NULL) {
        fprintf(stderr, "Failed to open %s for writing.\n", pFilePath);
        return;
    }

    blockAlign    = (ma_uint16)(channels * 2);
    byteRate      = sampleRate * blockAlign;
    dataSize      = (ma_uint32)(frameCount * blockAlign);
    riffSize      = 36 + dataSize;
    format        = 1;
    channelCount  = (ma_uint16)channels;
    rate          = sampleRate;
    bitsPerSample = 16;

    fwrite("RIFF", 1, 4, pFile);
    fwrite(&riffSize, 4, 1, pFile);
    fwrite("WAVE", 1, 4, pFile);
    fwrite("fmt ", 1, 4, pFile);
    { ma_uint32 fmtSize = 16; fwrite(&fmtSize, 4, 1, pFile); }
    fwrite(&format, 2, 1, pFile);
    fwrite(&channelCount, 2, 1, pFile);
    fwrite(&rate, 4, 1, pFile);
    fwrite(&byteRate, 4, 1, pFile);
    fwrite(&blockAlign, 2, 1, pFile);
    fwrite(&bitsPerSample, 2, 1, pFile);
    fwrite("data", 1, 4, pFile);
    fwrite(&dataSize, 4, 1, pFile);

    for (i = 0; i < frameCount * channels; i += 1) {
        float x = pFrames[i];
        ma_int16 s;
        if (x >  1.0f) { x =  1.0f; }
        if (x < -1.0f) { x = -1.0f; }
        s = (ma_int16)(x * 32767.0f);
        fwrite(&s, 2, 1, pFile);
    }

    fclose(pFile);
    printf("Wrote %s (%llu frames, %u channels, %u Hz).\n", pFilePath, (unsigned long long)frameCount, channels, sampleRate);
}

int main(int argc, char** argv)
{
    ma_result result;
    ma_engine engine;
    ma_engine_config engineConfig;
    ma_audio_buffer_ref source;
    ma_sound sound;
    float* pInput;
    float* pOutput;
    ma_uint64 inputFrameCount;
    ma_uint64 outputFrameCount;
    ma_uint64 framesRead;
    ma_uint64 i;
    ma_uint32 c;

    /* Input material: a short chirp across the whole buffer. The sound will only play a range of it. */
    inputFrameCount = RENDER_SAMPLE_RATE;   /* One second. */
    pInput = (float*)malloc((size_t)(inputFrameCount * RENDER_CHANNELS * sizeof(float)));
    if (pInput == NULL) {
        return 1;
    }

    for (i = 0; i < inputFrameCount; i += 1) {
        double t = (double)i / (double)RENDER_SAMPLE_RATE;
        float phase = (float)(2.0 * 3.14159265358979323846 * (200.0 + 600.0 * t) * t);
        pInput[i * RENDER_CHANNELS + 0] = 0.5f * (float)sin(phase);
        pInput[i * RENDER_CHANNELS + 1] = 0.5f * (float)sin(phase + 0.5);
    }

    /* No device. We drive the engine manually with ma_engine_read_pcm_frames(). */
    engineConfig = ma_engine_config_init();
    engineConfig.noDevice                       = MA_TRUE;
    engineConfig.channels                       = RENDER_CHANNELS;
    engineConfig.sampleRate                     = RENDER_SAMPLE_RATE;
    engineConfig.periodSizeInFrames             = 0;
    engineConfig.defaultVolumeSmoothTimeInPCMFrames = 0;

    result = ma_engine_init(&engineConfig, &engine);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_engine_init() failed: %s\n", ma_result_description(result));
        free(pInput);
        return 1;
    }

    result = ma_audio_buffer_ref_init(ma_format_f32, RENDER_CHANNELS, pInput, inputFrameCount, &source);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_audio_buffer_ref_init() failed: %s\n", ma_result_description(result));
        ma_engine_uninit(&engine);
        free(pInput);
        return 1;
    }

    /*
    Configure the range and loop points before playback. These are relative to the range beginning:
    the sound plays source frames 12000..24000 and loops the sub-range 12000..18000 (i.e. the loop
    point is 6000 frames into the range and 12000 frames long).
    */
    ma_data_source_set_range_in_pcm_frames(&source, 12000, 24000);
    ma_data_source_set_loop_point_in_pcm_frames(&source, 0, 6000);

    result = ma_sound_init_from_data_source(&engine, &source,
        MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_sound_init_from_data_source() failed: %s\n", ma_result_description(result));
        ma_audio_buffer_ref_uninit(&source);
        ma_engine_uninit(&engine);
        free(pInput);
        return 1;
    }

    ma_sound_set_looping(&sound, MA_TRUE);

    /*
    The envelope is a fade-in, a swell, and a fade-out, all addressed by source frame (relative to
    the range start). Because it is tied to the material it follows any pitch change and continues
    from the loop point when the sound loops.
    */
    {
        ma_volume_envelope_point points[5];
        points[0].frameIndex = 0;     points[0].volume = 0.00f;
        points[1].frameIndex = 3000;  points[1].volume = 1.00f;
        points[2].frameIndex = 6000;  points[2].volume = 0.35f;   /* Dips just before the loop point. */
        points[3].frameIndex = 9000;  points[3].volume = 1.20f;
        points[4].frameIndex = 12000; points[4].volume = 0.00f;

        result = ma_sound_set_volume_envelope(&sound, points, 5);
        if (result != MA_SUCCESS) {
            fprintf(stderr, "ma_sound_set_volume_envelope() failed: %s\n", ma_result_description(result));
            ma_sound_uninit(&sound);
            ma_audio_buffer_ref_uninit(&source);
            ma_engine_uninit(&engine);
            free(pInput);
            return 1;
        }
    }

    /* Optionally demonstrate that the envelope follows the material when the pitch is changed. */
    ma_sound_set_pitch(&sound, 1.25f);

    outputFrameCount = RENDER_SAMPLE_RATE / 2;   /* Render half a second. */
    pOutput = (float*)malloc((size_t)(outputFrameCount * RENDER_CHANNELS * sizeof(float)));
    if (pOutput == NULL) {
        ma_sound_uninit(&sound);
        ma_audio_buffer_ref_uninit(&source);
        ma_engine_uninit(&engine);
        free(pInput);
        return 1;
    }

    result = ma_sound_start(&sound);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "ma_sound_start() failed: %s\n", ma_result_description(result));
        free(pOutput);
        ma_sound_uninit(&sound);
        ma_audio_buffer_ref_uninit(&source);
        ma_engine_uninit(&engine);
        free(pInput);
        return 1;
    }

    result = ma_engine_read_pcm_frames(&engine, pOutput, outputFrameCount, &framesRead);
    if (result != MA_SUCCESS || framesRead != outputFrameCount) {
        fprintf(stderr, "ma_engine_read_pcm_frames() failed: %s\n", ma_result_description(result));
    }

    /* Print a few samples so the envelope shape is visible without listening. */
    printf("Rendered %llu frames with a source-clocked volume envelope.\n", (unsigned long long)framesRead);
    for (i = 0; i < 8; i += 1) {
        ma_uint64 at = (framesRead / 16) + (i * (framesRead / 9));
        if (at >= framesRead) {
            break;
        }
        printf("  frame %6llu: ", (unsigned long long)at);
        for (c = 0; c < RENDER_CHANNELS; c += 1) {
            printf("% .4f ", pOutput[at * RENDER_CHANNELS + c]);
        }
        printf("\n");
    }

    if (argc > 1) {
        write_wav(argv[1], pOutput, framesRead, RENDER_CHANNELS, RENDER_SAMPLE_RATE);
    }

    free(pOutput);
    ma_sound_uninit(&sound);
    ma_audio_buffer_ref_uninit(&source);
    ma_engine_uninit(&engine);
    free(pInput);

    return 0;
}
