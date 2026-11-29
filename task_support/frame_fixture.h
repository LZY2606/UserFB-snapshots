#ifndef FRAME_FIXTURE_H
#define FRAME_FIXTURE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* Synthetic MPEG-1 Layer III, long blocks, Huffman table 1 pair (1,0).
 *
 * This is input construction only: no downloaded audio and no frozen decoder
 * output. Every granule/channel carries one nonzero spectral pair, so all
 * decoded frames are genuinely non-silent. Sign bits are steered by `phase`.
 *
 * Layout: header (4) [CRC (2)] side info (17 mono / 32 stereo) main data.
 * Table-1 pair (1,0) takes 3 bits ('01' + sign); two granules per channel,
 * so part2_3_length is 3 and 6 bits of main data are used per channel.
 *
 * Header parameters (bitrate, padding, CRC, stereo/joint-stereo) may change
 * from frame to frame. main_data_begin can be set for reservoir back-refs
 * inside a contiguous same-format segment.
 */
static void fixture_bits(unsigned char *out, unsigned *pos, unsigned value, unsigned count) {
    while(count) { --count; if((value>>count)&1u) out[*pos/8]|=(unsigned char)(1u<<(7-*pos%8)); ++*pos; }
}
static unsigned fixture_crc_bit(unsigned crc, unsigned bit) {
    unsigned msb=(crc>>15)^bit;
    return ((crc<<1)^((msb&1)?0x8005u:0u))&65535u;
}

/* Full-control frame builder.
 * rate_index:  0=44100, 1=48000, 2=32000
 * channels:    1 or 2 (layout/channel count)
 * bitrate_idx: 1..14 (MPEG-1 Layer III table index)
 * padding:     0/1
 * crc_on:      0/1
 * mode:        0=stereo, 1=joint stereo, 3=mono (must agree with channels)
 * phase:       sign/spectral phase selector
 * mdb:         main_data_begin value written into the side info */
static size_t fixture_frame_ex(unsigned char *out, unsigned rate_index, unsigned channels,
                               unsigned bitrate_idx, unsigned padding, unsigned crc_on,
                               unsigned mode, unsigned phase, unsigned mdb) {
    static const unsigned rates[]={44100,48000,32000};
    static const unsigned bitrates[]={0,32000,40000,48000,56000,64000,80000,96000,
                                      112000,128000,160000,192000,224000,256000,320000};
    if(rate_index>2 || (channels!=1 && channels!=2))return 0;
    if(bitrate_idx<1 || bitrate_idx>14)return 0;
    if((channels==1) != (mode==3))return 0;
    if(mode>3 || (mode==2))return 0;
    size_t size=144u*bitrates[bitrate_idx]/rates[rate_index]+padding;
    memset(out,0,size);
    uint32_t head=0xfffb0000u|(bitrate_idx<<12)|(rate_index<<10)|(padding<<9)|(mode<<6);
    if(crc_on)head&=~(1u<<16);
    for(int i=0;i<4;i++)out[i]=(unsigned char)(head>>(24-8*i));
    unsigned side=4+(crc_on?2:0),pos=side*8,side_len=(channels==1?17u:32u);
    fixture_bits(out,&pos,mdb,9); /* main_data_begin */
    fixture_bits(out,&pos,0,channels==1?5:3);
    for(unsigned ch=0;ch<channels;ch++)fixture_bits(out,&pos,0,4); /* scfsi */
    for(unsigned gr=0;gr<2;gr++)for(unsigned ch=0;ch<channels;ch++) {
        fixture_bits(out,&pos,3,12); /* part2_3_length: one pair plus sign */
        fixture_bits(out,&pos,1,9); fixture_bits(out,&pos,230,8);
        fixture_bits(out,&pos,0,4); fixture_bits(out,&pos,0,1);
        fixture_bits(out,&pos,1,5); fixture_bits(out,&pos,0,5); fixture_bits(out,&pos,0,5);
        fixture_bits(out,&pos,0,4); fixture_bits(out,&pos,0,3);
        fixture_bits(out,&pos,0,1); fixture_bits(out,&pos,0,1); fixture_bits(out,&pos,0,1);
    }
    unsigned end=side+side_len;
    if(pos!=end*8)return 0;
    for(unsigned gr=0;gr<2;gr++)for(unsigned ch=0;ch<channels;ch++) {
        fixture_bits(out,&pos,1,2); /* Huffman table 1: 01 => (1,0) */
        fixture_bits(out,&pos,(phase+gr+ch)&1u,1);
    }
    if(crc_on) {
        unsigned crc=65535;
        for(unsigned i=16;i<32;i++)crc=fixture_crc_bit(crc,(head>>(31-i))&1u);
        for(unsigned i=side*8;i<end*8;i++)crc=fixture_crc_bit(crc,(out[i/8]>>(7-i%8))&1u);
        out[4]=(unsigned char)(crc>>8);out[5]=(unsigned char)crc;
    }
    return size;
}

/* Convenience wrapper used by most cases: 128 kbps, no back-reference. */
static size_t fixture_frame(unsigned char *out, unsigned rate_index, unsigned channels,
                            unsigned padding, unsigned crc_on, unsigned phase) {
    return fixture_frame_ex(out, rate_index, channels, 9, padding, crc_on,
                            channels==1?3u:0u, phase, 0);
}

/* Same as fixture_frame but with an explicit main_data_begin, for exercising
 * the bit reservoir across same-format frames. Use fixture_backref_fill() to
 * make the back-reference real (see below), otherwise the reference points at
 * filler and the synthetic content is not a legal stream. */
static size_t fixture_frame_backref(unsigned char *out, unsigned rate_index, unsigned channels,
                                    unsigned padding, unsigned crc_on, unsigned phase,
                                    unsigned main_data_begin) {
    return fixture_frame_ex(out, rate_index, channels, 9, padding, crc_on,
                            channels==1?3u:0u, phase, main_data_begin);
}

/* Layout helper: byte offset of the payload and payload length. */
static void fixture_main_geometry(const unsigned char *frame, size_t size,
                                  size_t *offset, size_t *length) {
    unsigned protection = (frame[1] >> 0) & 1u;   /* 1 = no CRC */
    unsigned mode = (frame[3] >> 6) & 3u;
    unsigned channels = (mode == 3) ? 1u : 2u;
    size_t side = 4u + (protection ? 0u : 2u);
    size_t side_len = channels == 1 ? 17u : 32u;
    *offset = side + side_len;
    *length = size - *offset;
}

/* Make the main_data_begin reference in `cur` legal: copy the first `mdb`
 * bytes of `cur`'s payload into the tail of `prev`'s payload, so the assembled
 * reservoir contents equal `cur`'s payload exactly. `prev` and `cur` must use
 * the same channel layout. Returns 0 on success. */
static int fixture_backref_fill(unsigned char *prev, size_t prev_size,
                                const unsigned char *cur, size_t cur_size,
                                unsigned mdb) {
    size_t prev_off, prev_len, cur_off, cur_len;
    fixture_main_geometry(prev, prev_size, &prev_off, &prev_len);
    fixture_main_geometry(cur, cur_size, &cur_off, &cur_len);
    if (mdb == 0 || mdb > prev_len || mdb > cur_len) return 0;
    memcpy(prev + prev_off + prev_len - mdb, cur + cur_off, mdb);
    return 0;
}
#endif
