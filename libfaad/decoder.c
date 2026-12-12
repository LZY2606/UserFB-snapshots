/*
** FAAD2 - Freeware Advanced Audio (AAC) Decoder including SBR decoding
** Copyright (C) 2003-2005 M. Bakker, Nero AG, http://www.nero.com
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation; either version 2 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software
** Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
**
** Any non-GPL usage of this software or parts of this software is strictly
** forbidden.
**
** The "appropriate copyright message" mentioned in section 2c of the GPLv2
** must read: "Code from FAAD2 is copyright (c) Nero AG, www.nero.com"
**
** Commercial non-GPL licensing of this software is possible.
** For more info contact Nero AG through Mpeg4AAClicense@nero.com.
**
** $Id: decoder.c,v 1.119 2015/01/24 14:21:05 knik Exp $
**/

#include "common.h"
#include "structs.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "mp4.h"
#include "syntax.h"
#include "error.h"
#include "output.h"
#include "filtbank.h"
#include "drc.h"
#ifdef SBR_DEC
#include "sbr_dec.h"
#include "sbr_syntax.h"
#endif
#ifdef SSR_DEC
#include "ssr.h"
#endif

#ifdef ANALYSIS
uint16_t dbg_count;
#endif

#if !defined(PACKAGE_VERSION)
#error "PACKAGE_VERSION must be defined"
#endif

/* static function declarations */
static void* aac_frame_decode(NeAACDecStruct *hDecoder,
                              NeAACDecFrameInfo *hInfo,
                              unsigned char *buffer,
                              unsigned long buffer_size,
                              void **sample_buffer2,
                              unsigned long sample_buffer_size);
static void create_channel_config(NeAACDecStruct *hDecoder,
                                  NeAACDecFrameInfo *hInfo);
static uint8_t adts_header_valid(NeAACDecStruct *hDecoder,
                                 const unsigned char *buffer,
                                 unsigned long buffer_size,
                                 uint8_t strict,
                                 uint32_t *frame_length,
                                 uint8_t *num_blocks,
                                 uint32_t *header_size);


int NeAACDecGetVersion(char **faad_id_string,
                                   char **faad_copyright_string)
{
    static char *libfaadName = PACKAGE_VERSION;
    static char *libCopyright =
        " Copyright 2002-2004: Ahead Software AG\n"
	" http://www.audiocoding.com\n"
	" bug tracking: https://sourceforge.net/p/faac/bugs/\n";

    if (faad_id_string)
        *faad_id_string = libfaadName;

    if (faad_copyright_string)
        *faad_copyright_string = libCopyright;

    return 0;
}

char* NeAACDecGetErrorMessage(unsigned char errcode)
{
    if (errcode >= NUM_ERROR_MESSAGES)
        return NULL;
    return err_msg[errcode];
}

unsigned long NeAACDecGetCapabilities(void)
{
    uint32_t cap = 0;

    /* can't do without it */
    cap += LC_DEC_CAP;

#ifdef MAIN_DEC
    cap += MAIN_DEC_CAP;
#endif
#ifdef LTP_DEC
    cap += LTP_DEC_CAP;
#endif
#ifdef LD_DEC
    cap += LD_DEC_CAP;
#endif
#ifdef ERROR_RESILIENCE
    cap += ERROR_RESILIENCE_CAP;
#endif
#ifdef FIXED_POINT
    cap += FIXED_POINT_CAP;
#endif

    return cap;
}

const unsigned char mes[] = { 0x67,0x20,0x61,0x20,0x20,0x20,0x6f,0x20,0x72,0x20,0x65,0x20,0x6e,0x20,0x20,0x20,0x74,0x20,0x68,0x20,0x67,0x20,0x69,0x20,0x72,0x20,0x79,0x20,0x70,0x20,0x6f,0x20,0x63 };
NeAACDecHandle NeAACDecOpen(void)
{
    uint8_t i;
    NeAACDecStruct *hDecoder = NULL;

    if ((hDecoder = (NeAACDecStruct*)faad_malloc(sizeof(NeAACDecStruct))) == NULL)
        return NULL;

    memset(hDecoder, 0, sizeof(NeAACDecStruct));

    hDecoder->cmes = mes;
    hDecoder->config.outputFormat  = FAAD_FMT_16BIT;
    hDecoder->config.defObjectType = MAIN;
    hDecoder->config.defSampleRate = 44100; /* Default: 44.1kHz */
    hDecoder->config.downMatrix = 0;
    hDecoder->adts_header_present = 0;
    hDecoder->adif_header_present = 0;
    hDecoder->latm_header_present = 0;
#ifdef ERROR_RESILIENCE
    hDecoder->aacSectionDataResilienceFlag = 0;
    hDecoder->aacScalefactorDataResilienceFlag = 0;
    hDecoder->aacSpectralDataResilienceFlag = 0;
#endif
    hDecoder->frameLength = 1024;

    hDecoder->frame = 0;
    hDecoder->sample_buffer = NULL;

    // Same as (1, 1) after 1024 iterations; otherwise first values does not look random at all.
    hDecoder->__r1 = 0x2bb431ea;
    hDecoder->__r2 = 0x206155b7;

    for (i = 0; i < MAX_CHANNELS; i++)
    {
        hDecoder->element_id[i] = INVALID_ELEMENT_ID;
        hDecoder->window_shape_prev[i] = 0;
        hDecoder->time_out[i] = NULL;
        hDecoder->fb_intermed[i] = NULL;
#ifdef SSR_DEC
        hDecoder->ssr_overlap[i] = NULL;
        hDecoder->prev_fmd[i] = NULL;
#endif
#ifdef MAIN_DEC
        hDecoder->pred_stat[i] = NULL;
#endif
#ifdef LTP_DEC
        hDecoder->ltp_lag[i] = 0;
        hDecoder->lt_pred_stat[i] = NULL;
#endif
    }

#ifdef SBR_DEC
    for (i = 0; i < MAX_SYNTAX_ELEMENTS; i++)
    {
        hDecoder->sbr[i] = NULL;
    }
#endif

    hDecoder->drc = drc_init(REAL_CONST(1.0), REAL_CONST(1.0));
#if (defined(PS_DEC) || defined(DRM_PS))
    hDecoder->ps_present_flag = -1;
#endif

    return hDecoder;
}

NeAACDecConfigurationPtr NeAACDecGetCurrentConfiguration(NeAACDecHandle hpDecoder)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    if (hDecoder)
    {
        NeAACDecConfigurationPtr config = &(hDecoder->config);

        return config;
    }

    return NULL;
}

unsigned char NeAACDecSetConfiguration(NeAACDecHandle hpDecoder,
                                                   NeAACDecConfigurationPtr config)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    if (hDecoder && config)
    {
        /* check if we can decode this object type */
        if (can_decode_ot(config->defObjectType) < 0)
            return 0;
        hDecoder->config.defObjectType = config->defObjectType;

        /* samplerate: anything but 0 should be possible */
        if (config->defSampleRate == 0)
            return 0;
        hDecoder->config.defSampleRate = config->defSampleRate;

        /* check output format */
#ifdef FIXED_POINT
        if ((config->outputFormat < 1) || (config->outputFormat > 4))
            return 0;
#else
        if ((config->outputFormat < 1) || (config->outputFormat > 5))
            return 0;
#endif
        hDecoder->config.outputFormat = config->outputFormat;

        if (config->downMatrix > 1)
            return 0;
        hDecoder->config.downMatrix = config->downMatrix;

        /* OK */
        return 1;
    }

    return 0;
}


#if 0
static int latmCheck(latm_header *latm, bitfile *ld)
{
    uint32_t good=0, bad=0, bits, m;

    while (ld->bytes_left)
    {
        bits = faad_latm_frame(latm, ld);
        if(bits==0xFFFFFFFF)
            bad++;
        else
        {
            good++;
            while(bits>0)
            {
                m = min(bits, 8);
                faad_getbits(ld, m);
                bits -= m;
            }
        }
    }

    return (good>0);
}
#endif

long NeAACDecInit(NeAACDecHandle hpDecoder,
                              unsigned char *buffer,
                              unsigned long buffer_size,
                              unsigned long *samplerate,
                              unsigned char *channels)
{
    uint32_t bits = 0;
    bitfile ld;
    adif_header adif;
    adts_header adts;
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;


    if ((hDecoder == NULL) || (samplerate == NULL) || (channels == NULL) || (buffer_size == 0))
        return -1;

    adts.old_format = hDecoder->config.useOldADTSFormat;
    hDecoder->sf_index = get_sr_index(hDecoder->config.defSampleRate);
    hDecoder->object_type = hDecoder->config.defObjectType;
    *samplerate = get_sample_rate(hDecoder->sf_index);
    *channels = 1;

    if (buffer != NULL)
    {
#if 0
        int is_latm;
        latm_header *l = &hDecoder->latm_config;
#endif

        faad_initbits(&ld, buffer, buffer_size);

#if 0
        memset(l, 0, sizeof(latm_header));
        is_latm = latmCheck(l, &ld);
        l->inited = 0;
        l->frameLength = 0;
        faad_rewindbits(&ld);
        if(is_latm && l->ASCbits>0)
        {
            int32_t x;
            hDecoder->latm_header_present = 1;
            x = NeAACDecInit2(hDecoder, l->ASC, (l->ASCbits+7)/8, samplerate, channels);
            if(x!=0)
                hDecoder->latm_header_present = 0;
            return x;
        } else
#endif
        /* Check if an ADIF header is present */
        if ((buffer_size >= 8) && (buffer[0] == 'A') && (buffer[1] == 'D') &&
            (buffer[2] == 'I') && (buffer[3] == 'F'))
        {
            hDecoder->adif_header_present = 1;

            get_adif_header(&adif, &ld);
            faad_byte_align(&ld);

            hDecoder->sf_index = adif.pce[0].sf_index;
            hDecoder->object_type = adif.pce[0].object_type + 1;

            *samplerate = get_sample_rate(hDecoder->sf_index);
            *channels = adif.pce[0].channels;

            memcpy(&(hDecoder->pce), &(adif.pce[0]), sizeof(program_config));
            hDecoder->pce_set = 1;

            bits = bit2byte(faad_get_processed_bits(&ld));

        /* Check if an ADTS header is present */
        } else if (adts_frame(&adts, &ld) == 0) {
            hDecoder->adts_header_present = 1;

            hDecoder->sf_index = adts.sf_index;
            hDecoder->object_type = adts.profile + 1;

            *samplerate = get_sample_rate(hDecoder->sf_index);
            *channels = (adts.channel_configuration > 6) ?
                2 : adts.channel_configuration;

            /* remember the stream configuration so frame validation while
               decoding can reject damaged lookalike headers */
            hDecoder->adts_old_format = hDecoder->config.useOldADTSFormat;
            hDecoder->adts_locked_sf_index = adts.sf_index;
            hDecoder->adts_locked_profile = adts.profile;
            hDecoder->adts_locked_channel = adts.channel_configuration;
            hDecoder->adts_config_locked = 1;
            hDecoder->adts_frame_in_progress = 0;
            hDecoder->adts_provisional = 0;
            hDecoder->adts_resync_pending = 0;
            hDecoder->adts_block_index = 0;
            hDecoder->adts_num_blocks = 0;
            hDecoder->adts_frame_length = 0;
            hDecoder->adts_bytes_remaining = 0;
        }

        /* leading garbage: adts_frame() only searches a bounded window
           and can lock onto a syncword inside garbage.  Scan the whole
           buffer for chain-confirmed headers and pick the configuration
           that occurs most often: genuine frames share one configuration
           across the whole stream, while lookalikes inside garbage are
           rare and disagree with each other.  This also validates the
           result of the plain adts_frame() call above. */
        if (!hDecoder->adif_header_present)
        {
            /* sf index 0..15, profile 0..3, channel config 0..7 */
            uint16_t tally[16 * 4 * 8];
            uint32_t first_off[16 * 4 * 8];
            uint32_t off, vfl, vhs;
            uint8_t vnb;
            int best = -1, best_count = 0, idx;

            hDecoder->adts_old_format = hDecoder->config.useOldADTSFormat;
            /* count every plausible header, not only ones matching a
               configuration that may itself have been picked from junk */
            {
                uint8_t saved_lock = hDecoder->adts_config_locked;
                hDecoder->adts_config_locked = 0;
                memset(tally, 0, sizeof(tally));
                for (idx = 0; idx < 16 * 4 * 8; idx++)
                    first_off[idx] = 0xFFFFFFFFu;

                {
                    const unsigned char *sp = buffer;
                    const unsigned char *send = buffer +
                        (buffer_size > 7 ? buffer_size - 7 : 0);

                    while (sp <= send)
                    {
                        const unsigned char *sq;
                        uint8_t sf_i, prof_i, chan_i;

                        sq = memchr(sp, 0xFF, (size_t)(send - sp) + 1);
                        if (sq == NULL)
                            break;
                        sp = sq;
                        off = (uint32_t)(sp - buffer);

                        if (adts_header_valid(hDecoder, sp,
                                              (unsigned long)(buffer + buffer_size - sp),
                                              1, &vfl, &vnb, &vhs))
                        {
                            sf_i = (sp[2] >> 2) & 0xF;
                            prof_i = (sp[2] >> 6) & 0x3;
                            chan_i = ((sp[2] & 0x1) << 2) | (sp[3] >> 6);
                            idx = (sf_i * 4 + prof_i) * 8 + chan_i;
                            tally[idx]++;
                            if (first_off[idx] == 0xFFFFFFFFu)
                                first_off[idx] = off;
                        }
                        sp++;
                    }
                }
                hDecoder->adts_config_locked = saved_lock;
            }

            for (idx = 0; idx < 16 * 4 * 8; idx++)
            {
                if (tally[idx] > best_count)
                {
                    best_count = tally[idx];
                    best = idx;
                }
            }

            /* the winning configuration has to be clearly dominant to
               override a header that adts_frame() already accepted */
            if (best >= 0 && best_count >= 2 &&
                (!hDecoder->adts_header_present ||
                 best_count > tally[((hDecoder->adts_locked_sf_index * 4
                                      + hDecoder->adts_locked_profile) * 8)
                                    + hDecoder->adts_locked_channel]))
            {
                off = first_off[best];
                /* the tally already proved this header's configuration;
                   do not let the possibly-wrong current lock reject it */
                hDecoder->adts_config_locked = 0;
                if (adts_header_valid(hDecoder, buffer + off,
                                      buffer_size - off, 1,
                                      &vfl, &vnb, &vhs))
                {
                    faad_initbits(&ld, buffer + off, buffer_size - off);
                    if (adts_frame(&adts, &ld) == 0 && !ld.error)
                    {
                        hDecoder->adts_header_present = 1;
                        hDecoder->sf_index = adts.sf_index;
                        hDecoder->object_type = adts.profile + 1;

                        *samplerate = get_sample_rate(hDecoder->sf_index);
                        *channels = (adts.channel_configuration > 6) ?
                            2 : adts.channel_configuration;

                        hDecoder->adts_locked_sf_index = adts.sf_index;
                        hDecoder->adts_locked_profile = adts.profile;
                        hDecoder->adts_locked_channel =
                            adts.channel_configuration;
                        hDecoder->adts_config_locked = 1;
                        hDecoder->adts_frame_in_progress = 0;
                        hDecoder->adts_provisional = 0;
                        hDecoder->adts_resync_pending = 0;
                        hDecoder->adts_block_index = 0;
                        hDecoder->adts_num_blocks = 0;
                        hDecoder->adts_frame_length = 0;
                        hDecoder->adts_bytes_remaining = 0;
                        bits = off;
                    }
                }
            }
        }

        if (ld.error)
        {
            faad_endbits(&ld);
            return -1;
        }
        faad_endbits(&ld);
    }

    if (!*samplerate)
        return -1;

    hDecoder->channelConfiguration = *channels;

#ifdef SBR_DEC
    /* implicit signalling */
    if (*samplerate <= 24000 && (hDecoder->config.dontUpSampleImplicitSBR == 0))
    {
        *samplerate *= 2;
        hDecoder->forceUpSampling = 1;
    } else if (*samplerate > 24000 && (hDecoder->config.dontUpSampleImplicitSBR == 0)) {
        hDecoder->downSampledSBR = 1;
    }
#endif

    if (can_decode_ot(hDecoder->object_type) < 0)
        return -1;

    /* must be done before frameLength is divided by 2 for LD */
#ifdef SSR_DEC
    if (hDecoder->object_type == SSR)
        hDecoder->fb = ssr_filter_bank_init(hDecoder->frameLength/SSR_BANDS);
    else
#endif
        hDecoder->fb = filter_bank_init(hDecoder->frameLength);

#ifdef LD_DEC
    if (hDecoder->object_type == LD)
        hDecoder->frameLength >>= 1;
#endif

    return bits;
}

/* Init the library using a DecoderSpecificInfo */
char NeAACDecInit2(NeAACDecHandle hpDecoder,
                               unsigned char *pBuffer,
                               unsigned long SizeOfDecoderSpecificInfo,
                               unsigned long *samplerate,
                               unsigned char *channels)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    int8_t rc;
    mp4AudioSpecificConfig mp4ASC;

    if((hDecoder == NULL)
        || (pBuffer == NULL)
        || (SizeOfDecoderSpecificInfo < 2)
        || (samplerate == NULL)
        || (channels == NULL))
    {
        return -1;
    }

    hDecoder->adif_header_present = 0;
    hDecoder->adts_header_present = 0;

    /* decode the audio specific config */
    rc = AudioSpecificConfig2(pBuffer, SizeOfDecoderSpecificInfo, &mp4ASC,
        &(hDecoder->pce), hDecoder->latm_header_present);

    /* copy the relevant info to the decoder handle */
    *samplerate = mp4ASC.samplingFrequency;
    if (mp4ASC.channelsConfiguration)
    {
        *channels = mp4ASC.channelsConfiguration;
    } else {
        *channels = hDecoder->pce.channels;
        hDecoder->pce_set = 1;
    }
#if (defined(PS_DEC) || defined(DRM_PS))
    hDecoder->ps_present_flag = mp4ASC.ps_present_flag;
#endif
    hDecoder->sf_index = mp4ASC.samplingFrequencyIndex;
    hDecoder->object_type = mp4ASC.objectTypeIndex;
#ifdef ERROR_RESILIENCE
    hDecoder->aacSectionDataResilienceFlag = mp4ASC.aacSectionDataResilienceFlag;
    hDecoder->aacScalefactorDataResilienceFlag = mp4ASC.aacScalefactorDataResilienceFlag;
    hDecoder->aacSpectralDataResilienceFlag = mp4ASC.aacSpectralDataResilienceFlag;
#endif
#ifdef SBR_DEC
    hDecoder->sbr_present_flag = mp4ASC.sbr_present_flag;
    hDecoder->downSampledSBR = mp4ASC.downSampledSBR;
    if (hDecoder->config.dontUpSampleImplicitSBR == 0)
        hDecoder->forceUpSampling = mp4ASC.forceUpSampling;
    else
        hDecoder->forceUpSampling = 0;

    /* AAC core decoder samplerate is 2 times as low */
    if (((hDecoder->sbr_present_flag == 1)&&(!hDecoder->downSampledSBR)) || hDecoder->forceUpSampling == 1)
    {
        hDecoder->sf_index = get_sr_index(mp4ASC.samplingFrequency / 2);
    }
#endif

    if (rc != 0)
    {
        return rc;
    }
    hDecoder->channelConfiguration = mp4ASC.channelsConfiguration;
    if (mp4ASC.frameLengthFlag)
#ifdef ALLOW_SMALL_FRAMELENGTH
        hDecoder->frameLength = 960;
#else
        return -1;
#endif

    /* must be done before frameLength is divided by 2 for LD */
#ifdef SSR_DEC
    if (hDecoder->object_type == SSR)
        hDecoder->fb = ssr_filter_bank_init(hDecoder->frameLength/SSR_BANDS);
    else
#endif
        hDecoder->fb = filter_bank_init(hDecoder->frameLength);

#ifdef LD_DEC
    if (hDecoder->object_type == LD)
        hDecoder->frameLength >>= 1;
#endif

    return 0;
}

#ifdef DRM
char NeAACDecInitDRM(NeAACDecHandle *hpDecoder,
                                 unsigned long samplerate,
                                 unsigned char channels)
{
    NeAACDecStruct** hDecoder = (NeAACDecStruct**)hpDecoder;
    if (hDecoder == NULL)
        return 1; /* error */

    NeAACDecClose(*hDecoder);

    *hDecoder = NeAACDecOpen();

    /* Special object type defined for DRM */
    (*hDecoder)->config.defObjectType = DRM_ER_LC;

    (*hDecoder)->config.defSampleRate = samplerate;
#ifdef ERROR_RESILIENCE // This shoudl always be defined for DRM
    (*hDecoder)->aacSectionDataResilienceFlag = 1; /* VCB11 */
    (*hDecoder)->aacScalefactorDataResilienceFlag = 0; /* no RVLC */
    (*hDecoder)->aacSpectralDataResilienceFlag = 1; /* HCR */
#endif
    (*hDecoder)->frameLength = 960;
    (*hDecoder)->sf_index = get_sr_index((*hDecoder)->config.defSampleRate);
    (*hDecoder)->object_type = (*hDecoder)->config.defObjectType;

    if ((channels == DRMCH_STEREO) || (channels == DRMCH_SBR_STEREO))
        (*hDecoder)->channelConfiguration = 2;
    else
        (*hDecoder)->channelConfiguration = 1;

#ifdef SBR_DEC
    if ((channels == DRMCH_MONO) || (channels == DRMCH_STEREO))
        (*hDecoder)->sbr_present_flag = 0;
    else
        (*hDecoder)->sbr_present_flag = 1;
#endif

    (*hDecoder)->fb = filter_bank_init((*hDecoder)->frameLength);

    return 0;
}
#endif

void NeAACDecClose(NeAACDecHandle hpDecoder)
{
    uint8_t i;
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;

    if (hDecoder == NULL)
        return;

#ifdef PROFILE
    printf("AAC decoder total:  %I64d cycles\n", hDecoder->cycles);
    printf("requant:            %I64d cycles\n", hDecoder->requant_cycles);
    printf("spectral_data:      %I64d cycles\n", hDecoder->spectral_cycles);
    printf("scalefactors:       %I64d cycles\n", hDecoder->scalefac_cycles);
    printf("output:             %I64d cycles\n", hDecoder->output_cycles);
#endif

    for (i = 0; i < MAX_CHANNELS; i++)
    {
        if (hDecoder->time_out[i]) faad_free(hDecoder->time_out[i]);
        if (hDecoder->fb_intermed[i]) faad_free(hDecoder->fb_intermed[i]);
#ifdef SSR_DEC
        if (hDecoder->ssr_overlap[i]) faad_free(hDecoder->ssr_overlap[i]);
        if (hDecoder->prev_fmd[i]) faad_free(hDecoder->prev_fmd[i]);
#endif
#ifdef MAIN_DEC
        if (hDecoder->pred_stat[i]) faad_free(hDecoder->pred_stat[i]);
#endif
#ifdef LTP_DEC
        if (hDecoder->lt_pred_stat[i]) faad_free(hDecoder->lt_pred_stat[i]);
#endif
    }

#ifdef SSR_DEC
    if (hDecoder->object_type == SSR)
        ssr_filter_bank_end(hDecoder->fb);
    else
#endif
        filter_bank_end(hDecoder->fb);

    drc_end(hDecoder->drc);

    if (hDecoder->sample_buffer) faad_free(hDecoder->sample_buffer);

#ifdef SBR_DEC
    for (i = 0; i < MAX_SYNTAX_ELEMENTS; i++)
    {
        if (hDecoder->sbr[i])
            sbrDecodeEnd(hDecoder->sbr[i]);
    }
#endif

    if (hDecoder) faad_free(hDecoder);
}

void NeAACDecPostSeekReset(NeAACDecHandle hpDecoder, long frame)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    if (hDecoder)
    {
        hDecoder->postSeekResetFlag = 1;

        if (frame != -1)
            hDecoder->frame = frame;

        /* abandon any partially decoded ADTS frame and start looking for
           a fresh frame header after the seek */
        hDecoder->adts_frame_in_progress = 0;
        hDecoder->adts_provisional = 0;
        hDecoder->adts_resync_pending = 0;
        hDecoder->adts_block_decode = 0;
        hDecoder->adts_block_index = 0;
        hDecoder->adts_num_blocks = 0;
        hDecoder->adts_bytes_remaining = 0;
    }
}

static void create_channel_config(NeAACDecStruct *hDecoder, NeAACDecFrameInfo *hInfo)
{
    hInfo->num_front_channels = 0;
    hInfo->num_side_channels = 0;
    hInfo->num_back_channels = 0;
    hInfo->num_lfe_channels = 0;
    memset(hInfo->channel_position, 0, MAX_CHANNELS*sizeof(uint8_t));

    if (hDecoder->downMatrix)
    {
        hInfo->num_front_channels = 2;
        hInfo->channel_position[0] = FRONT_CHANNEL_LEFT;
        hInfo->channel_position[1] = FRONT_CHANNEL_RIGHT;
        return;
    }

    /* check if there is a PCE */
    /* TODO: why CPE flag is ignored? */
    if (hDecoder->pce_set)
    {
        uint8_t i, chpos = 0;
        uint8_t chdir, back_center = 0;

        hInfo->num_front_channels = hDecoder->pce.num_front_channels;
        hInfo->num_side_channels = hDecoder->pce.num_side_channels;
        hInfo->num_back_channels = hDecoder->pce.num_back_channels;
        hInfo->num_lfe_channels = hDecoder->pce.num_lfe_channels;
        chdir = hInfo->num_front_channels;
        if (chdir & 1)
        {
#if (defined(PS_DEC) || defined(DRM_PS))
            if (hInfo->num_front_channels == 1 &&
                hInfo->num_side_channels == 0 &&
                hInfo->num_back_channels == 0 &&
                hInfo->num_lfe_channels == 0 &&
                hDecoder->ps_used_global)
            {
                /* When PS is enabled output is always stereo */
                hInfo->channel_position[chpos++] = FRONT_CHANNEL_LEFT;
                hInfo->channel_position[chpos++] = FRONT_CHANNEL_RIGHT;
            } else
#endif
            hInfo->channel_position[chpos++] = FRONT_CHANNEL_CENTER;
            chdir--;
        }
        for (i = 0; i < chdir; i++)
        {
            hInfo->channel_position[chpos++] =
                (i & 1) ? FRONT_CHANNEL_RIGHT : FRONT_CHANNEL_LEFT;
        }

        for (i = 0; i < hInfo->num_side_channels; i++)
        {
            hInfo->channel_position[chpos++] =
                (i & 1) ? SIDE_CHANNEL_RIGHT : SIDE_CHANNEL_LEFT;
        }

        chdir = hInfo->num_back_channels;
        if (chdir & 1)
        {
            back_center = 1;
            chdir--;
        }
        for (i = 0; i < chdir; i++)
        {
            hInfo->channel_position[chpos++] =
                (i & 1) ? BACK_CHANNEL_RIGHT : BACK_CHANNEL_LEFT;
        }
        if (back_center)
        {
            hInfo->channel_position[chpos++] = BACK_CHANNEL_CENTER;
        }

        for (i = 0; i < hInfo->num_lfe_channels; i++)
        {
            hInfo->channel_position[chpos++] = LFE_CHANNEL;
        }

    } else {
        switch (hDecoder->channelConfiguration)
        {
        case 1:
#if (defined(PS_DEC) || defined(DRM_PS))
            if (hDecoder->ps_used_global)
            {
                /* When PS is enabled output is always stereo */
                hInfo->num_front_channels = 2;
                hInfo->channel_position[0] = FRONT_CHANNEL_LEFT;
                hInfo->channel_position[1] = FRONT_CHANNEL_RIGHT;
            } else {
                hInfo->num_front_channels = 1;
                hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            }
#else
            hInfo->num_front_channels = 1;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
#endif
            break;
        case 2:
            hInfo->num_front_channels = 2;
            hInfo->channel_position[0] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[1] = FRONT_CHANNEL_RIGHT;
            break;
        case 3:
            hInfo->num_front_channels = 3;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            hInfo->channel_position[1] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[2] = FRONT_CHANNEL_RIGHT;
            break;
        case 4:
            hInfo->num_front_channels = 3;
            hInfo->num_back_channels = 1;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            hInfo->channel_position[1] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[2] = FRONT_CHANNEL_RIGHT;
            hInfo->channel_position[3] = BACK_CHANNEL_CENTER;
            break;
        case 5:
            hInfo->num_front_channels = 3;
            hInfo->num_back_channels = 2;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            hInfo->channel_position[1] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[2] = FRONT_CHANNEL_RIGHT;
            hInfo->channel_position[3] = BACK_CHANNEL_LEFT;
            hInfo->channel_position[4] = BACK_CHANNEL_RIGHT;
            break;
        case 6:
            hInfo->num_front_channels = 3;
            hInfo->num_back_channels = 2;
            hInfo->num_lfe_channels = 1;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            hInfo->channel_position[1] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[2] = FRONT_CHANNEL_RIGHT;
            hInfo->channel_position[3] = BACK_CHANNEL_LEFT;
            hInfo->channel_position[4] = BACK_CHANNEL_RIGHT;
            hInfo->channel_position[5] = LFE_CHANNEL;
            break;
        case 7:
            hInfo->num_front_channels = 3;
            hInfo->num_side_channels = 2;
            hInfo->num_back_channels = 2;
            hInfo->num_lfe_channels = 1;
            hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
            hInfo->channel_position[1] = FRONT_CHANNEL_LEFT;
            hInfo->channel_position[2] = FRONT_CHANNEL_RIGHT;
            hInfo->channel_position[3] = SIDE_CHANNEL_LEFT;
            hInfo->channel_position[4] = SIDE_CHANNEL_RIGHT;
            hInfo->channel_position[5] = BACK_CHANNEL_LEFT;
            hInfo->channel_position[6] = BACK_CHANNEL_RIGHT;
            hInfo->channel_position[7] = LFE_CHANNEL;
            break;
        default: /* channelConfiguration == 0 || channelConfiguration > 7 */
            {
                uint8_t i;
                uint8_t ch = hDecoder->fr_channels - hDecoder->has_lfe;
                if (ch & 1) /* there's either a center front or a center back channel */
                {
                    uint8_t ch1 = (ch-1)/2;
                    if (hDecoder->first_syn_ele == ID_SCE)
                    {
                        hInfo->num_front_channels = ch1 + 1;
                        hInfo->num_back_channels = ch1;
                        hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
                        for (i = 1; i <= ch1; i+=2)
                        {
                            hInfo->channel_position[i] = FRONT_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = FRONT_CHANNEL_RIGHT;
                        }
                        for (i = ch1+1; i < ch; i+=2)
                        {
                            hInfo->channel_position[i] = BACK_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = BACK_CHANNEL_RIGHT;
                        }
                    } else {
                        hInfo->num_front_channels = ch1;
                        hInfo->num_back_channels = ch1 + 1;
                        for (i = 0; i < ch1; i+=2)
                        {
                            hInfo->channel_position[i] = FRONT_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = FRONT_CHANNEL_RIGHT;
                        }
                        for (i = ch1; i < ch-1; i+=2)
                        {
                            hInfo->channel_position[i] = BACK_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = BACK_CHANNEL_RIGHT;
                        }
                        hInfo->channel_position[ch-1] = BACK_CHANNEL_CENTER;
                    }
                } else {
                    uint8_t ch1 = (ch)/2;
                    hInfo->num_front_channels = ch1;
                    hInfo->num_back_channels = ch1;
                    if (ch1 & 1)
                    {
                        hInfo->channel_position[0] = FRONT_CHANNEL_CENTER;
                        for (i = 1; i <= ch1; i+=2)
                        {
                            hInfo->channel_position[i] = FRONT_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = FRONT_CHANNEL_RIGHT;
                        }
                        for (i = ch1+1; i < ch-1; i+=2)
                        {
                            hInfo->channel_position[i] = BACK_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = BACK_CHANNEL_RIGHT;
                        }
                        hInfo->channel_position[ch-1] = BACK_CHANNEL_CENTER;
                    } else {
                        for (i = 0; i < ch1; i+=2)
                        {
                            hInfo->channel_position[i] = FRONT_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = FRONT_CHANNEL_RIGHT;
                        }
                        for (i = ch1; i < ch; i+=2)
                        {
                            hInfo->channel_position[i] = BACK_CHANNEL_LEFT;
                            hInfo->channel_position[i+1] = BACK_CHANNEL_RIGHT;
                        }
                    }
                }
                hInfo->num_lfe_channels = hDecoder->has_lfe;
                for (i = ch; i < hDecoder->fr_channels; i++)
                {
                    hInfo->channel_position[i] = LFE_CHANNEL;
                }
            }
            break;
        }
    }
}

void* NeAACDecDecode(NeAACDecHandle hpDecoder,
                                 NeAACDecFrameInfo *hInfo,
                                 unsigned char *buffer,
                                 unsigned long buffer_size)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    return aac_frame_decode(hDecoder, hInfo, buffer, buffer_size, NULL, 0);
}

void* NeAACDecDecode2(NeAACDecHandle hpDecoder,
                                  NeAACDecFrameInfo *hInfo,
                                  unsigned char *buffer,
                                  unsigned long buffer_size,
                                  void **sample_buffer,
                                  unsigned long sample_buffer_size)
{
    NeAACDecStruct* hDecoder = (NeAACDecStruct*)hpDecoder;
    if ((sample_buffer_size == 0) || (sample_buffer == NULL) || (*sample_buffer == NULL))
    {
        hInfo->error = 27;
        return NULL;
    }

    return aac_frame_decode(hDecoder, hInfo, buffer, buffer_size,
        sample_buffer, sample_buffer_size);
}

/* Largest value that fits the 13 bit aac_frame_length field. */
#define ADTS_MAX_FRAME_LENGTH 8192

/* Validate the ADTS header at buffer[0].  When it returns 1, frame_length,
   num_blocks and header_size are filled in.
   The basic checks reject impossible headers and syncword lookalikes that
   disagree with the stream configuration.  When strict is set, the frame
   must additionally be followed by another valid syncword that is fully
   present in the buffer; this is used while scanning damaged data, where
   a random lookalike would otherwise be decoded as a phantom frame. */
static uint8_t adts_header_valid(NeAACDecStruct *hDecoder,
                                 const unsigned char *buffer,
                                 unsigned long buffer_size,
                                 uint8_t strict,
                                 uint32_t *frame_length,
                                 uint8_t *num_blocks,
                                 uint32_t *header_size)
{
    uint32_t fl, hs;
    uint8_t sf_index, profile, channel_config, layer, blocks;

    if (buffer_size < 7)
        return 0;
    if (buffer[0] != 0xFF || (buffer[1] & 0xF6) != 0xF0)
        return 0;

    layer = (uint8_t)((buffer[1] >> 1) & 0x3);
    if (layer != 0)
        return 0;

    profile = (uint8_t)((buffer[2] >> 6) & 0x3);
    sf_index = (uint8_t)((buffer[2] >> 2) & 0xF);
    channel_config = (uint8_t)(((buffer[2] & 0x1) << 2) | (buffer[3] >> 6));

    fl = ((uint32_t)(buffer[3] & 0x3) << 11)
       | ((uint32_t)buffer[4] << 3)
       | ((uint32_t)(buffer[5] >> 5));

    hs = hDecoder->adts_old_format ? 8u : 7u;
    if ((buffer[1] & 0x1) == 0)
        hs += 2; /* protection_absent == 0: 16 bit CRC follows the header */

    /* reserved sampling frequency indexes are not decodable */
    if (sf_index >= 12 || get_sample_rate(sf_index) == 0)
        return 0;
    if (channel_config == 0 || channel_config > 6)
        return 0;
    /* A frame holds at least the header plus the ID_END byte. */
    if (fl < hs + 1 || fl > ADTS_MAX_FRAME_LENGTH)
        return 0;
    /* The whole frame has to be present in the buffer. */
    if ((unsigned long)fl > buffer_size)
        return 0;

    /* Frames belonging to one stream keep the same codec configuration. */
    if (hDecoder->adts_config_locked &&
        (sf_index != hDecoder->adts_locked_sf_index ||
         profile != hDecoder->adts_locked_profile ||
         channel_config != hDecoder->adts_locked_channel))
    {
        return 0;
    }

    if (strict)
    {
        uint32_t n2_fl, n2_hs;
        uint8_t n2_nb;

        /* require a fully visible, basic-valid frame header right after
           this one; anything ending at the buffer boundary is left for
           the next refill, when the check can actually be performed */
        if ((unsigned long)fl + 7 > buffer_size)
            return 0;
        if (!adts_header_valid(hDecoder, buffer + fl, buffer_size - fl, 0,
                               &n2_fl, &n2_nb, &n2_hs))
            return 0;
        /* and that neighbour must itself be followed by another visible
           syncword, so two coincidental lookalikes cannot chain */
        if ((unsigned long)fl + n2_fl + 1 >= buffer_size)
            return 0;
        if (buffer[fl + n2_fl] != 0xFF ||
            (buffer[fl + n2_fl + 1] & 0xF6) != 0xF0)
            return 0;
    }

    /* num_raw_data_blocks_in_frame is the last two bits of the variable
       header: byte 6 of the MPEG-4 header (byte 7 in the old MPEG-2
       layout).  A CRC, when present, follows it and does not move it. */
    blocks = (uint8_t)(buffer[hDecoder->adts_old_format ? 7 : 6] & 0x3);

    *frame_length = fl;
    *num_blocks = (uint8_t)(blocks + 1);
    *header_size = hs;
    return 1;
}

/* Return the byte offset of the first plausible ADTS frame header at or
   after buffer[0], or buffer_size when none was found.  The scan is a
   linear byte walk with cheap header validation only, no decoding; the
   memchr prefilter keeps the per-byte cost negligible over long garbage
   stretches. */
static uint32_t adts_find_sync(NeAACDecStruct *hDecoder,
                               const unsigned char *buffer,
                               unsigned long buffer_size)
{
    const unsigned char *p = buffer;
    const unsigned char *end = buffer + (buffer_size > 7 ? buffer_size - 7 : 0);

    if (buffer_size < 7)
        return (uint32_t)buffer_size;

    while (p <= end)
    {
        uint32_t fl, hs;
        uint8_t nb;
        const unsigned char *q = memchr(p, 0xFF, (size_t)(end - p) + 1);

        if (q == NULL)
            break;
        p = q;
        if (adts_header_valid(hDecoder, p, (unsigned long)(buffer + buffer_size - p),
                              1, &fl, &nb, &hs))
        {
            return (uint32_t)(p - buffer);
        }
        p++;
    }
    return (uint32_t)buffer_size;
}

/* Offset of the next possible syncword prefix (0xFF followed by the
   four fixed header bits) strictly after offset 0, or buffer_size when
   there is none.  Used to advance over garbage without ever discarding
   bytes that could themselves start a (split) frame header. */
static uint32_t adts_next_prefix(const unsigned char *buffer,
                                 unsigned long buffer_size)
{
    uint32_t i;

    for (i = 1; (unsigned long)(i + 1) < buffer_size; i++)
    {
        if (buffer[i] == 0xFF && (buffer[i + 1] & 0xF6) == 0xF0)
            return i;
    }
    return (uint32_t)buffer_size;
}

/* Find the first frame header inside [buffer[from], buffer[from+span])
   whose declared length lands on another syncword prefix.  Such a header
   is almost certainly a real frame rather than a coincidental lookalike,
   so it marks a trustworthy boundary even when a full chain cannot be
   confirmed inside the current buffer.  The landing syncword only has to
   be visible in the buffer, not inside span: a corrupt length field may
   make span shorter than the real inner frame. */
static uint32_t adts_inner_frame_offset(NeAACDecStruct *hDecoder,
                                        const unsigned char *buffer,
                                        unsigned long buffer_size,
                                        unsigned long from,
                                        unsigned long span)
{
    const unsigned char *p = buffer + from;
    const unsigned char *end = buffer + from + (span > 7 ? span - 7 : 0);

    if (span < 7)
        return (uint32_t)span;

    while (p <= end)
    {
        uint32_t fl2, hs2;
        uint8_t nb2;
        const unsigned char *q = memchr(p, 0xFF, (size_t)(end - p) + 1);

        if (q == NULL)
            break;
        p = q;
        if (!adts_header_valid(hDecoder, p,
                               (unsigned long)(buffer + buffer_size - p), 0,
                               &fl2, &nb2, &hs2))
        {
            p++;
            continue;
        }
        if ((unsigned long)(p - buffer) + fl2 + 1 >= buffer_size)
        {
            p++;
            continue;
        }
        if (p[fl2] == 0xFF && (p[fl2 + 1] & 0xF6) == 0xF0)
        {
            return (uint32_t)(p - (buffer + from));
        }
        p++;
    }
    return (uint32_t)span;
}

/* Detect an inflated aac_frame_length: a corrupted length field can make
   one frame span several real frames.  When a structurally valid header
   appears inside the frame window and its own length lands on another
   header, that inner header marks the true frame boundary; return the
   shortened length.  Random lookalikes inside genuine padding almost
   never satisfy the second condition, so valid padding is left alone. */
static uint32_t adts_clamp_frame_length(NeAACDecStruct *hDecoder,
                                        const unsigned char *buffer,
                                        unsigned long buffer_size,
                                        uint32_t frame_length,
                                        uint32_t header_size)
{
    uint32_t n2_fl, n2_hs;
    uint8_t n2_nb;

    /* fast path: the declared end already lands on a valid next frame
       header, so the length field is consistent and needs no interior
       scan (this is the common case for healthy streams) */
    if ((unsigned long)frame_length + 7 <= buffer_size &&
        adts_header_valid(hDecoder, buffer + frame_length,
                          buffer_size - frame_length, 0,
                          &n2_fl, &n2_nb, &n2_hs))
    {
        return frame_length;
    }

    {
        uint32_t off = adts_inner_frame_offset(hDecoder, buffer, buffer_size,
                                               header_size,
                                               frame_length - header_size);
        if (header_size + off < frame_length)
            return header_size + off;
    }
    return frame_length;
}

/* Single-pass resync scan.  Fills strict_off with the first header that is
   confirmed by two following syncwords (or buffer_size when none exists)
   and, separately, the best scoring candidate for provisional acceptance.
   Combining both in one memchr-driven walk keeps long garbage stretches
   cheap. */
static void adts_scan(NeAACDecStruct *hDecoder,
                      const unsigned char *buffer,
                      unsigned long buffer_size,
                      uint32_t *strict_off,
                      uint32_t *prov_off,
                      uint8_t *prov_found)
{
    const unsigned char *p = buffer;
    const unsigned char *end = buffer + (buffer_size > 7 ? buffer_size - 7 : 0);
    int best_score = -1;

    *strict_off = (uint32_t)buffer_size;
    *prov_found = 0;
    if (buffer_size < 7)
        return;

    while (p <= end)
    {
        uint32_t i, fl, hs;
        uint8_t nb;
        int score = 0;
        const unsigned char *q = memchr(p, 0xFF, (size_t)(end - p) + 1);

        if (q == NULL)
            break;
        p = q;
        i = (uint32_t)(p - buffer);

        if (!adts_header_valid(hDecoder, p, buffer_size - i, 0,
                               &fl, &nb, &hs))
        {
            p++;
            continue;
        }

        /* sizes far outside the confirmed band cannot be real single-
           block frames; multi-block frames are legitimately larger */
        if (nb == 1 && hDecoder->adts_len_samples >= 4)
        {
            uint32_t lo = hDecoder->adts_len_min / 2;
            uint32_t hi = hDecoder->adts_len_max * 2;

            if (lo == 0)
                lo = 1;
            if (fl < lo || fl > hi)
            {
                p++;
                continue;
            }
        }

        *prov_found = 1;

        if ((unsigned long)i + fl + 1 < buffer_size &&
            buffer[i + fl] == 0xFF &&
            (buffer[i + fl + 1] & 0xF6) == 0xF0)
        {
            uint32_t n2_fl, n2_hs;
            uint8_t n2_nb;

            score = 1;
            if (adts_header_valid(hDecoder, buffer + i + fl,
                                  buffer_size - i - fl, 0,
                                  &n2_fl, &n2_nb, &n2_hs) &&
                (unsigned long)i + fl + n2_fl + 1 < buffer_size &&
                buffer[i + fl + n2_fl] == 0xFF &&
                (buffer[i + fl + n2_fl + 1] & 0xF6) == 0xF0)
            {
                score = 2;
            }
        }

        if (score == 2)
        {
            *strict_off = i;
            *prov_off = i;
            return;
        }

        if (score > best_score)
        {
            best_score = score;
            *prov_off = i;
        }
        p++;
    }

    /* an unconfirmed (score 0) header is only acceptable when it is the
       sole candidate and reaches the end of the buffer (end of stream) */
    if (*prov_found && best_score <= 0 &&
        *prov_off + 7 < buffer_size - 7)
    {
        *prov_found = 0;
    }
}

static void* aac_frame_decode(NeAACDecStruct *hDecoder,
                              NeAACDecFrameInfo *hInfo,
                              unsigned char *buffer,
                              unsigned long buffer_size,
                              void **sample_buffer2,
                              unsigned long sample_buffer_size)
{
    uint16_t i;
    uint8_t channels = 0;
    uint8_t output_channels = 0;
    bitfile ld;
    uint32_t bitsconsumed;
    uint16_t frame_len;
    void *sample_buffer;
#if 0
    uint32_t startbit=0, endbit=0, payload_bits=0;
#endif
    uint32_t required_buffer_size=0;

#ifdef PROFILE
    int64_t count = faad_get_ts();
#endif

    /* safety checks */
    if ((hDecoder == NULL) || (hInfo == NULL) || (buffer == NULL))
    {
        return NULL;
    }

#if 0
    printf("%d\n", buffer_size*8);
#endif

    frame_len = hDecoder->frameLength;


    memset(hInfo, 0, sizeof(NeAACDecFrameInfo));
    memset(hDecoder->internal_channel, 0, MAX_CHANNELS*sizeof(hDecoder->internal_channel[0]));

#ifdef USE_TIME_LIMIT
    if ((TIME_LIMIT * get_sample_rate(hDecoder->sf_index)) > hDecoder->TL_count)
    {
        hDecoder->TL_count += 1024;
    } else {
        hInfo->error = (NUM_ERROR_MESSAGES-1);
        goto error;
    }
#endif


    /* check for some common metadata tag types in the bitstream
     * No need to return an error
     */
    /* ID3 */
    if (buffer_size >= 128)
    {
        if (memcmp(buffer, "TAG", 3) == 0)
        {
            /* found it */
            hInfo->bytesconsumed = 128; /* 128 bytes fixed size */
            /* no error, but no output either */
            return NULL;
        }
    }

    /* ADTS framing: keep the byte stream aligned to frame boundaries,
       skip damaged data without handing it to the decoder and feed raw
       data blocks one at a time (an ADTS frame may contain several). */
    if (hDecoder->adts_header_present && !hDecoder->adts_block_decode)
    {
        uint32_t frame_length = 0, header_size = 0;
        uint8_t num_blocks = 0;
        uint32_t skip;

        if (hDecoder->adts_frame_in_progress)
        {
            /* continuation of a multi-block frame: the next raw data
               block starts at the current buffer position */
            if (hDecoder->adts_bytes_remaining == 0 ||
                buffer_size < hDecoder->adts_bytes_remaining)
            {
                /* frame payload truncated: abandon it and resync rather
                   than stalling or decoding past the frame boundary */
                hDecoder->adts_frame_in_progress = 0;
                hDecoder->adts_resync_pending = 1;
                hInfo->error = 14;
                hInfo->bytesconsumed = 0;
                return NULL;
            }
        }

        if (!hDecoder->adts_frame_in_progress)
        {
            /* The single-pass scan is only needed while recovering from
               damaged data; on a healthy stream the head is always a
               valid frame, so skipping it keeps clean decoding at the
               original cost. */
            uint32_t strict_off = (uint32_t)buffer_size, cand = 0;
            uint8_t cand_found = 0;

            if (hDecoder->adts_resync_pending)
            {
                adts_scan(hDecoder, buffer, buffer_size, &strict_off, &cand,
                          &cand_found);
            }

            if (hDecoder->adts_resync_pending &&
                strict_off > 0 && strict_off < buffer_size)
            {
                /* jump straight to the confirmed frame; advancing the
                   whole span in one call keeps the number of scans
                   proportional to the input size.  The target header was
                   chain-confirmed, so the next call may trust its head. */
                hDecoder->adts_resync_pending = 0;
                hInfo->error = 5;
                hInfo->bytesconsumed = strict_off;
                return NULL;
            }
            if (hDecoder->adts_resync_pending && strict_off == 0)
                hDecoder->adts_resync_pending = 0;

            if (!hDecoder->adts_resync_pending &&
                adts_header_valid(hDecoder, buffer, buffer_size, 0,
                                  &frame_length, &num_blocks, &header_size))
            {
                uint8_t implausible_size = 0;

                /* a single-block frame far outside the size band of
                   confirmed frames cannot be a real frame; multi-block
                   frames are legitimately larger and exempt.  Fall
                   through to resync instead of decoding a phantom. */
                if (num_blocks == 1 && hDecoder->adts_len_samples >= 4)
                {
                    uint32_t lo = hDecoder->adts_len_min / 2;
                    uint32_t hi = hDecoder->adts_len_max * 2;

                    if (lo == 0)
                        lo = 1;
                    if (frame_length < lo || frame_length > hi)
                        implausible_size = 1;
                }

                if (!implausible_size)
                {
                    /* an inflated length field can swallow following
                       frames; re-frame at the first header inside the
                       window whose own length lands on another header */
                    frame_length = adts_clamp_frame_length(
                        hDecoder, buffer, buffer_size, frame_length,
                        header_size);
                    hDecoder->adts_frame_length = frame_length;
                    hDecoder->adts_header_size = header_size;
                    hDecoder->adts_num_blocks = num_blocks;
                    hDecoder->adts_block_index = 0;
                    hDecoder->adts_bytes_remaining =
                        frame_length - header_size;
                    hDecoder->adts_frame_in_progress = 1;
                    hDecoder->adts_provisional = 0;
                }
            }

            if (!hDecoder->adts_frame_in_progress)
            {
                /* head header unusable: lazily run the full scan (the
                   common healthy path never reaches here) */
                if (!cand_found)
                    adts_scan(hDecoder, buffer, buffer_size, &strict_off,
                              &cand, &cand_found);

                /* no header that the stream head may trust */
                if (!cand_found)
                {
                    /* step to the next syncword prefix, never discarding
                       bytes that could start a (split) header */
                    skip = adts_next_prefix(buffer, buffer_size);
                    if (skip < buffer_size)
                    {
                        hDecoder->adts_resync_pending = 1;
                        hInfo->error = 5;
                        hInfo->bytesconsumed = skip;
                        return NULL;
                    }
                    /* no candidate at all: keep the final byte for the
                       next refill instead of stalling */
                    hDecoder->adts_resync_pending = 1;
                    hInfo->error = 5;
                    hInfo->bytesconsumed = (buffer_size > 1)
                        ? buffer_size - 1 : 0;
                    return NULL;
                }

                if (cand > 0)
                {
                    /* better candidate later in the buffer: skip ahead */
                    hDecoder->adts_resync_pending = 1;
                    hInfo->error = 5;
                    hInfo->bytesconsumed = cand;
                    return NULL;
                }

                if (!adts_header_valid(hDecoder, buffer, buffer_size, 0,
                                       &frame_length, &num_blocks,
                                       &header_size))
                {
                    hDecoder->adts_resync_pending = 1;
                    hInfo->error = 5;
                    hInfo->bytesconsumed = 1;
                    return NULL;
                }

                hDecoder->adts_frame_length = frame_length;
                hDecoder->adts_header_size = header_size;
                hDecoder->adts_num_blocks = num_blocks;
                hDecoder->adts_block_index = 0;
                hDecoder->adts_bytes_remaining = frame_length - header_size;
                hDecoder->adts_frame_in_progress = 1;
                hDecoder->adts_provisional = 1;
            }
        }

        /* decode exactly one raw data block: point the bitstream at the
           block payload and never past the frame boundary */
        {
            void *ret;
            unsigned long block_buffer_size;
            unsigned long block_consumed;

            if (hDecoder->adts_block_index == 0)
                block_buffer_size = hDecoder->adts_header_size
                                  + hDecoder->adts_bytes_remaining;
            else
                block_buffer_size = hDecoder->adts_bytes_remaining;
            if (block_buffer_size > buffer_size)
                block_buffer_size = buffer_size;

            hDecoder->adts_block_decode = 1;
            ret = aac_frame_decode(hDecoder, hInfo, buffer,
                block_buffer_size, sample_buffer2, sample_buffer_size);
            hDecoder->adts_block_decode = 0;

            if (hInfo->error > 0)
            {
                /* the block itself is bad.  A header that passed the
                   structural scan still may be a syncword lookalike, so
                   do not commit to it: drop this candidate and keep
                   scanning from the next byte.  The filterbank reset
                   already happened in the recursive call. */
                hDecoder->adts_frame_in_progress = 0;
                hDecoder->adts_provisional = 0;
                hDecoder->adts_resync_pending = 1;
                skip = adts_find_sync(hDecoder, buffer + 1,
                                      buffer_size > 0 ? buffer_size - 1 : 0);
                if (skip + 1 < buffer_size)
                    hInfo->bytesconsumed = skip + 1;
                else
                    hInfo->bytesconsumed = 1;
                return NULL;
            }

            if (hDecoder->adts_provisional &&
                hDecoder->adts_block_index == 0)
            {
                /* a provisional header that decoded fine is still only
                   accepted when (a) its declared length lands on another
                   frame header and (b) its size is within the band
                   observed for confirmed frames.  Random payloads can
                   decode by chance, but real frames are tightly followed
                   by a syncword and share a narrow size range.  A
                   boundary past the buffer (end of stream) is trusted
                   only when the size is plausible. */
                uint32_t fl = hDecoder->adts_frame_length;
                uint8_t size_ok = 1;

                /* the size band only constrains single-block frames;
                   multi-block frames are legitimately larger */
                if (hDecoder->adts_num_blocks == 1 &&
                    hDecoder->adts_len_samples >= 4)
                {
                    uint32_t lo = hDecoder->adts_len_min / 2;
                    uint32_t hi = hDecoder->adts_len_max * 2;

                    if (lo == 0)
                        lo = 1;
                    if (fl < lo || fl > hi)
                        size_ok = 0;
                }

                if (!size_ok ||
                    ((unsigned long)fl + 1 < buffer_size &&
                     (buffer[fl] != 0xFF ||
                      (buffer[fl + 1] & 0xF6) != 0xF0)))
                {
                    hDecoder->adts_frame_in_progress = 0;
                    hDecoder->adts_provisional = 0;
                    hDecoder->adts_resync_pending = 1;
                    skip = adts_find_sync(hDecoder, buffer + 1,
                                          buffer_size - 1);
                    if (skip + 1 < buffer_size)
                        hInfo->bytesconsumed = skip + 1;
                    else
                        hInfo->bytesconsumed = 1;
                    return NULL;
                }
            }

            /* provisional header survived the decode: it was real */
            hDecoder->adts_provisional = 0;
            hDecoder->adts_resync_pending = 0;

            /* payload bytes the block parser ate; the first block also
               skips the frame header */
            block_consumed = hInfo->bytesconsumed;
            if (hDecoder->adts_block_index == 0)
            {
                if (block_consumed < hDecoder->adts_header_size)
                    block_consumed = hDecoder->adts_header_size;
                block_consumed -= hDecoder->adts_header_size;
            }
            if (block_consumed > hDecoder->adts_bytes_remaining)
                block_consumed = hDecoder->adts_bytes_remaining;
            hDecoder->adts_bytes_remaining -= block_consumed;
            {
                uint8_t was_first_block = (hDecoder->adts_block_index == 0);
                hDecoder->adts_block_index++;

                if (hDecoder->adts_block_index >= hDecoder->adts_num_blocks)
                {
                    unsigned long window_start = block_consumed;
                    unsigned long window_size;
                    uint32_t inside;

                    if (was_first_block)
                        window_start += hDecoder->adts_header_size;
                    window_size = window_start
                                + hDecoder->adts_bytes_remaining;
                    if (window_size > buffer_size)
                        window_size = buffer_size;

                    if (hDecoder->adts_bytes_remaining == 0)
                    {
                        /* no padding and no swallowed bytes: the block
                           ended exactly at the frame boundary */
                        hInfo->bytesconsumed = window_size;
                        hDecoder->adts_resync_pending = 0;
                    } else {
                        /* The bytes advertised by the length field but
                           not used by the block are normally fill/padding;
                           when the length field was corrupted they can
                           contain real frames.  Scan that window for a
                           chain-confirmed header instead of dropping it. */
                        inside = adts_find_sync(hDecoder, buffer + window_start,
                                                window_size - window_start);
                        if (inside >= window_size - window_start)
                        {
                            /* no full chain visible (e.g. the inner frame
                               reaches the buffer end): still accept a
                               header whose own length lands on another
                               syncword */
                            inside = adts_inner_frame_offset(
                                hDecoder, buffer, buffer_size, window_start,
                                window_size - window_start);
                        }
                        if (inside < window_size - window_start)
                        {
                            /* another frame starts inside the declared
                               frame: the length field was wrong */
                            hInfo->bytesconsumed = window_start + inside;
                            hDecoder->adts_resync_pending = 1;
                        } else {
                            /* no trustworthy header: try a plain syncword
                               prefix before giving up on the window */
                            inside = adts_next_prefix(buffer + window_start,
                                                      window_size - window_start);
                            if (inside < window_size - window_start)
                            {
                                hInfo->bytesconsumed = window_start + inside;
                                hDecoder->adts_resync_pending = 1;
                            } else {
                                /* genuine padding: consume the whole frame */
                                hInfo->bytesconsumed = window_size;
                                hDecoder->adts_resync_pending = 0;
                            }
                        }
                    }
                    hDecoder->adts_frame_in_progress = 0;
                    hDecoder->adts_provisional = 0;

                    /* record the confirmed single-block frame size for the
                       provisional acceptance band; multi-block frames are
                       excluded since they are legitimately larger */
                    if (hDecoder->adts_num_blocks == 1)
                    {
                        if (hDecoder->adts_len_samples == 0)
                        {
                            hDecoder->adts_len_min = hDecoder->adts_frame_length;
                            hDecoder->adts_len_max = hDecoder->adts_frame_length;
                        } else {
                            if (hDecoder->adts_frame_length < hDecoder->adts_len_min)
                                hDecoder->adts_len_min = hDecoder->adts_frame_length;
                            if (hDecoder->adts_frame_length > hDecoder->adts_len_max)
                                hDecoder->adts_len_max = hDecoder->adts_frame_length;
                        }
                        hDecoder->adts_len_samples++;
                    }
                } else if (was_first_block) {
                    /* leave the header and the first block behind */
                    hInfo->bytesconsumed = hDecoder->adts_header_size
                                         + block_consumed;
                } else {
                    /* leave the decoded block behind, the next block
                       starts at the current position */
                    hInfo->bytesconsumed = block_consumed;
                }
            }
            return ret;
        }
    }

    /* initialize the bitstream */
    faad_initbits(&ld, buffer, buffer_size);
    if (ld.error != 0)
        return NULL;

#if 0
    {
        int i;
        for (i = 0; i < ((buffer_size+3)>>2); i++)
        {
            uint8_t *buf;
            uint32_t temp = 0;
            buf = faad_getbitbuffer(&ld, 32);
            //temp = getdword((void*)buf);
            temp = *((uint32_t*)buf);
            printf("0x%.8X\n", temp);
            free(buf);
        }
        faad_endbits(&ld);
        faad_initbits(&ld, buffer, buffer_size);
    }
#endif

#if 0
    if(hDecoder->latm_header_present)
    {
        payload_bits = faad_latm_frame(&hDecoder->latm_config, &ld);
        startbit = faad_get_processed_bits(&ld);
        if(payload_bits == -1U)
        {
            hInfo->error = 1;
            goto error;
        }
    }
#endif

#ifdef DRM
    if (hDecoder->object_type == DRM_ER_LC)
    {
        /* We do not support stereo right now */
        if (0) //(hDecoder->channelConfiguration == 2)
        {
            hInfo->error = 28; // Throw CRC error
            goto error;
        }

        faad_getbits(&ld, 8
            DEBUGVAR(1,1,"NeAACDecDecode(): skip CRC"));
    }
#endif

    if (hDecoder->adts_header_present &&
        !(hDecoder->adts_block_decode && hDecoder->adts_block_index > 0))
    {
        adts_header adts;

        adts.old_format = hDecoder->config.useOldADTSFormat;
        if ((hInfo->error = adts_frame(&adts, &ld)) > 0)
            goto error;

        /* MPEG2 does byte_alignment() here,
         * but ADTS header is always multiple of 8 bits in MPEG2
         * so not needed to actually do it.
         */
    }

#ifdef ANALYSIS
    dbg_count = 0;
#endif

    /* decode the complete bitstream */
#ifdef DRM
    if (/*(hDecoder->object_type == 6) ||*/ hDecoder->object_type == DRM_ER_LC)
    {
        DRM_aac_scalable_main_element(hDecoder, hInfo, &ld, &hDecoder->pce, hDecoder->drc);
    } else {
#endif
        raw_data_block(hDecoder, hInfo, &ld, &hDecoder->pce, hDecoder->drc);
#ifdef DRM
    }
#endif

#if 0
    if(hDecoder->latm_header_present)
    {
        endbit = faad_get_processed_bits(&ld);
        if(endbit-startbit > payload_bits)
            fprintf(stderr, "\r\nERROR, too many payload bits read: %u > %d. Please. report with a link to a sample\n",
                endbit-startbit, payload_bits);
        if(hDecoder->latm_config.otherDataLenBits > 0)
            faad_getbits(&ld, hDecoder->latm_config.otherDataLenBits);
        faad_byte_align(&ld);
    }
#endif

    channels = hDecoder->fr_channels;

    if (hInfo->error > 0)
        goto error;

    /* safety check */
    if (channels == 0 || channels > MAX_CHANNELS)
    {
        /* invalid number of channels */
        hInfo->error = 12;
        goto error;
    }

    /* no more bit reading after this */
    bitsconsumed = faad_get_processed_bits(&ld);
    hInfo->bytesconsumed = bit2byte(bitsconsumed);
    if (ld.error)
    {
        hInfo->error = 14;
        goto error;
    }
    faad_endbits(&ld);


    if (!hDecoder->adts_header_present && !hDecoder->adif_header_present
#if 0
        && !hDecoder->latm_header_present
#endif
        )
    {
        if (hDecoder->channelConfiguration == 0)
            hDecoder->channelConfiguration = channels;

        if (channels == 8) /* 7.1 */
            hDecoder->channelConfiguration = 7;
        if (channels == 7) /* not a standard channelConfiguration */
            hDecoder->channelConfiguration = 0;
    }

    if ((channels == 5 || channels == 6) && hDecoder->config.downMatrix)
    {
        hDecoder->downMatrix = 1;
        output_channels = 2;
    } else {
        output_channels = channels;
    }

#if (defined(PS_DEC) || defined(DRM_PS))
    hDecoder->upMatrix = 0;
#endif

    /* Make a channel configuration based on either a PCE or a channelConfiguration */
    if (!hDecoder->downMatrix && hDecoder->pce_set)
    {
        /* In some codepath program_config_element result is ignored. */
        if (hDecoder->pce.channels > MAX_CHANNELS)
        {
            hInfo->error = 22;
            return NULL;
        }
    }
    create_channel_config(hDecoder, hInfo);

    /* number of samples in this frame */
    hInfo->samples = frame_len*output_channels;
    /* number of channels in this frame */
    hInfo->channels = output_channels;
    /* samplerate */
    hInfo->samplerate = get_sample_rate(hDecoder->sf_index);
    /* object type */
    hInfo->object_type = hDecoder->object_type;
    /* sbr */
    hInfo->sbr = NO_SBR;
    /* header type */
    hInfo->header_type = RAW;
    if (hDecoder->adif_header_present)
        hInfo->header_type = ADIF;
    if (hDecoder->adts_header_present)
        hInfo->header_type = ADTS;
#if 0
    if (hDecoder->latm_header_present)
        hInfo->header_type = LATM;
#endif
#if (defined(PS_DEC) || defined(DRM_PS))
    hInfo->ps = hDecoder->ps_used_global;
#endif

    /* check if frame has channel elements */
    if (channels == 0)
    {
        hDecoder->frame++;
        return NULL;
    }

    {
        static const uint8_t str[] = { sizeof(int16_t), sizeof(int32_t), sizeof(int32_t),
            sizeof(float32_t), sizeof(double), sizeof(int16_t), sizeof(int16_t),
            sizeof(int16_t), sizeof(int16_t), 0, 0, 0
        };
        uint8_t stride = str[hDecoder->config.outputFormat-1];
#ifdef SBR_DEC
        if (((hDecoder->sbr_present_flag == 1)&&(!hDecoder->downSampledSBR)) || (hDecoder->forceUpSampling == 1))
        {
            stride = 2 * stride;
        }
#endif
        required_buffer_size = frame_len*output_channels*stride;
    }

    /* check if we want to use internal sample_buffer */
    if (sample_buffer_size == 0)
    {
        /* allocate the buffer for the final samples */
        if (hDecoder->sample_buffer_size != required_buffer_size) 
        {
            if (hDecoder->sample_buffer)
                faad_free(hDecoder->sample_buffer);
            hDecoder->sample_buffer = NULL;
            hDecoder->sample_buffer = faad_malloc(required_buffer_size);
            hDecoder->sample_buffer_size = required_buffer_size;
        }
    } else if (sample_buffer_size < required_buffer_size) {
        /* provided sample buffer is not big enough */
        hInfo->error = 27;
        return NULL;
    }

    if (sample_buffer_size == 0)
    {
        sample_buffer = hDecoder->sample_buffer;
    } else {
        sample_buffer = *sample_buffer2;
    }

#ifdef SBR_DEC
    if ((hDecoder->sbr_present_flag == 1) || (hDecoder->forceUpSampling == 1))
    {
        uint8_t ele;

        /* this data is different when SBR is used or when the data is upsampled */
        if (!hDecoder->downSampledSBR)
        {
            frame_len *= 2;
            hInfo->samples *= 2;
            hInfo->samplerate *= 2;
        }

        /* check if every element was provided with SBR data */
        for (ele = 0; ele < hDecoder->fr_ch_ele; ele++)
        {
            if (hDecoder->sbr[ele] == NULL)
            {
                hInfo->error = 25;
                goto error;
            }
        }

        /* sbr */
        if (hDecoder->sbr_present_flag == 1)
        {
            hInfo->object_type = HE_AAC;
            hInfo->sbr = SBR_UPSAMPLED;
        } else {
            hInfo->sbr = NO_SBR_UPSAMPLED;
        }
        if (hDecoder->downSampledSBR)
        {
            hInfo->sbr = SBR_DOWNSAMPLED;
        }
    }
#endif


    sample_buffer = output_to_PCM(hDecoder, hDecoder->time_out, sample_buffer,
        output_channels, frame_len, hDecoder->config.outputFormat);


#ifdef DRM
    //conceal_output(hDecoder, frame_len, output_channels, sample_buffer);
#endif


    hDecoder->postSeekResetFlag = 0;

    hDecoder->frame++;
#ifdef LD_DEC
    if (hDecoder->object_type != LD)
    {
#endif
        if (hDecoder->frame <= 1)
            hInfo->samples = 0;
#ifdef LD_DEC
    } else {
        /* LD encoders will give lower delay */
        if (hDecoder->frame <= 0)
            hInfo->samples = 0;
    }
#endif

    /* cleanup */
#ifdef ANALYSIS
    fflush(stdout);
#endif

#ifdef PROFILE
    count = faad_get_ts() - count;
    hDecoder->cycles += count;
#endif

    return sample_buffer;

error:

    /* reset filterbank state */
    for (i = 0; i < MAX_CHANNELS; i++)
    {
        if (hDecoder->fb_intermed[i] != NULL)
        {
            memset(hDecoder->fb_intermed[i], 0, hDecoder->frameLength*sizeof(real_t));
        }
    }
#ifdef SBR_DEC
    for (i = 0; i < MAX_SYNTAX_ELEMENTS; i++)
    {
        if (hDecoder->sbr[i] != NULL)
        {
            sbrReset(hDecoder->sbr[i]);
        }
    }
#endif


    faad_endbits(&ld);

    /* cleanup */
#ifdef ANALYSIS
    fflush(stdout);
#endif

    return NULL;
}
