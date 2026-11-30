/******************************************************************************
 *
 *  Copyright 2022 Google LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/**
 * Subband Codec (SBC)
 *
 * This implementation conforms to :
 *   Advanced Audio Distribution v1.3.2 - Appendix B
 *   Hands-Free Profile v1.8 - Appendix A
 *   Bluetooth Profile Specification
 *
 * ---
 *
 * Antoine SOULIER, Tempow / Google LLC
 *
 */

#ifndef __SBC_H
#define __SBC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdalign.h>


/**
 * Normative SBC Constants / Limits
 */

#define SBC_HEADER_SIZE   ( 4)
#define SBC_PROBE_SIZE SBC_HEADER_SIZE

#define SBC_MAX_SUBBANDS  ( 8)
#define SBC_MAX_BLOCKS    (16)
#define SBC_MAX_SAMPLES   (SBC_MAX_BLOCKS * SBC_MAX_SUBBANDS)

#define SBC_MSBC_SAMPLES  (120)
#define SBC_MSBC_SIZE     ( 57)


/**
 * SBC Frame description, include :
 * - The sampling frequency
 * - The channel mode
 * - The number of blocks, subbands encoded
 * - The bit allocation method and bitpool selected
 */

enum sbc_freq
{
    SBC_FREQ_16K,
    SBC_FREQ_32K,
    SBC_FREQ_44K1,
    SBC_FREQ_48K,

    SBC_NUM_FREQ
};

enum sbc_mode
{
    SBC_MODE_MONO,
    SBC_MODE_DUAL_CHANNEL,
    SBC_MODE_STEREO,
    SBC_MODE_JOINT_STEREO,

    SBC_NUM_MODE
};

enum sbc_bam
{
    SBC_BAM_LOUDNESS,
    SBC_BAM_SNR,

    SBC_NUM_BAM
};

struct sbc_frame
{
    bool msbc;
    enum sbc_freq freq;
    enum sbc_mode mode;
    enum sbc_bam bam;
    int nblocks, nsubbands;
    int bitpool;
};


/**
 * Algorithmic codec delay (Encoding + Decoding)
 * From number of subbands or frame configuration
 */

#define SBC_DELAY_SUBBANDS(nsubbands) \
    (10 * (nsubbands))

#define SBC_DELAY(frame) \
    SBC_DELAY_SUBBANDS((frame)->nsubbands)


/**
 * Private context
 */

struct sbc_dstate
{
    int idx;
    int16_t alignas(sizeof(int)) v[2][SBC_MAX_SUBBANDS][10];
};

struct sbc_estate
{
    int idx;
    int16_t alignas(sizeof(int)) x[2][SBC_MAX_SUBBANDS][5];
    int32_t y[4];
};

typedef struct sbc
{
    int nchannels;
    int nblocks, nsubbands;

    union {
        struct sbc_dstate dstates[2];
        struct sbc_estate estates[2];
    };

} sbc_t;


/**
 * Return the sampling frequency in Hz
 * freq            The frequency enum value
 * return          The Hz frequency value
 */
int sbc_get_freq_hz(enum sbc_freq freq);

/**
 * Return the frame size from a frame description
 * frame           The frame description
 * return          The size of the frame, 0 on error
 */
unsigned sbc_get_frame_size(const struct sbc_frame *frame);

/**
 * Return the bitrate from a frame description
 * frame           The frame description
 * return          The bitrate in bps, 0 on error
 */
unsigned sbc_get_frame_bitrate(const struct sbc_frame *frame);

/**
 * Reset of the context
 * sbc             Context to reset
 */
void sbc_reset(sbc_t *sbc);

/**
 * Probe the data and return frame description
 * data            Data pointer with at least ̀`SBC_PROBE_SIZE` bytes
 * frame           Frame description
 * return          0 on success, -1 otherwise
 */
int sbc_probe(const void *data, struct sbc_frame *frame);

/**
 * Decode a frame
 * sbc             Decoding context
 * data, size      Frame data, and maximum readable size
 * frame           Return of frame description
 * pcmx            Output PCM buffer for channel L/R
 * pitchx          Number of samples between two consecutives
 * return          0 on success, -1 otherwise
 *
 * `data` can be NULL to enable PLC emulation
 */
int sbc_decode(sbc_t *sbc,
    const void *data, unsigned size, struct sbc_frame *frame,
    int16_t *pcml, int pitchl, int16_t *pcmr, int pitchr);

/**
 * Encode a frame
 * sbc             Encoding context
 * pcmx            Input PCM buffer for channel L/R
 * pitchx          Number of samples between two consecutives
 * frame           Frame description as encoding parameters
 * data, size      Output frame data, and maximum writable size
 * return          0 on success, -1 otherwise
 */
int sbc_encode(sbc_t *sbc,
    const int16_t *pcml, int pitchl, const int16_t *pcmr, int pitchr,
    const struct sbc_frame *frame, void *data, unsigned size);


/**
 * Compressed frame repacking (dual-channel <-> 2 x mono)
 *
 * Status codes returned by `sbc_split_frame` / `sbc_merge_frames`
 */

enum sbc_repack_status
{
    SBC_REPACK_OK = 0,          /* Success                              */
    SBC_REPACK_ERR_INVALID,     /* Invalid input frame(s)               */
    SBC_REPACK_ERR_MODE,        /* Unsupported channel mode, only plain */
                                /* SBC dual-channel and mono allowed    */
    SBC_REPACK_ERR_MISMATCH,    /* Incompatible input frames            */
    SBC_REPACK_ERR_UNSUPPORTED, /* Target frame parameters unsupported  */
    SBC_REPACK_ERR_CAPACITY,    /* Output buffer capacity too small     */
};

/**
 * Split a "dual-channel" frame into two independent "mono" frames,
 * directly from the compressed data, without PCM transcoding.
 *
 * The per-channel scale-factors and quantization indices are preserved,
 * the headers, CRC and padding are regenerated for the mono frames.
 *
 * data, size      Input dual-channel frame data and size
 * data_l, size_l  Output left mono frame, `*size_l` holds the buffer
 *                 capacity on entry, the frame size on success
 * data_r, size_r  Output right mono frame, likewise
 * return          0 (SBC_REPACK_OK) on success, error status otherwise
 *
 * On any error, the output buffers and the given `*size_l` / `*size_r`
 * values are left unchanged.
 */
int sbc_split_frame(const void *data, unsigned size,
    void *data_l, unsigned *size_l, void *data_r, unsigned *size_r);

/**
 * Merge two "mono" frames into a single "dual-channel" frame,
 * directly from the compressed data, without PCM transcoding.
 *
 * Both input frames shall share the same sampling frequency, number of
 * blocks, number of subbands, bit allocation method and bitpool.
 *
 * data_l, size_l  Input left mono frame data and size
 * data_r, size_r  Input right mono frame data and size
 * data, size      Output dual-channel frame, `*size` holds the buffer
 *                 capacity on entry, the frame size on success
 * return          0 (SBC_REPACK_OK) on success, error status otherwise
 *
 * On any error, the output buffer and the given `*size` value
 * are left unchanged.
 */
int sbc_merge_frames(const void *data_l, unsigned size_l,
    const void *data_r, unsigned size_r, void *data, unsigned *size);


#ifdef __cplusplus
}
#endif

#endif /* !__SBC_H */
