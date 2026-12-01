Mini MP4
==========

[![Build Status](https://travis-ci.org/lieff/minimp4.svg)](https://travis-ci.org/lieff/minimp4)

Easy embeddable MP4 mux/demux library.

## Usage
#### Muxing

Muxing can be done using 3 modes.
Default mode uses one big mdat chunk:

![default](images/mux_mode_default.png?raw=true)

This is most efficient mode, but disadvantage is that we need go back and patch mdat chunk size.
This can be a problem in some cases, for example if stream transfered over network.
To workaround this sequential mode is used:

![default](images/mux_mode_sequential.png?raw=true)

This mode do not make any backwards seek.
And last mode is fragmented aka fMP4.

![default](images/mux_mode_fragmented.png?raw=true)

This mode stores track information first and spreads indexes across all stream, so decoding can start before whole stream available.
This mode is sequential too and usually used by browsers and HLS streaming.

## Bindings

 * https://github.com/darkskygit/minimp4.rs - rust bindings

## Interesting links

 * https://github.com/aspt/mp4
 * https://github.com/l30nnguyen/minimum_mp4_muxer
 * https://github.com/DolbyLaboratories/dlb_mp4demux
 * https://github.com/DolbyLaboratories/dlb_mp4base
 * https://github.com/ireader/media-server/tree/master/libmov
 * https://github.com/wlanjie/mp4
 * https://github.com/MPEGGroup/isobmff
 * http://www.itscj.ipsj.or.jp/sc29/open/29view/29n7644t.doc
 * http://atomicparsley.sourceforge.net/mpeg-4files.html
 * http://cpansearch.perl.org/src/JHAR/MP4-Info-1.12/Info.pm
 * https://developer.apple.com/library/archive/documentation/QuickTime/QTFF/QTFFPreface/qtffPreface.html
 * http://xhelmboyx.tripod.com/formats/mp4-layout.txt

## Opus audio tracks

Opus packets can be stored as-is (no decoder needed) with three calls on the
regular muxer. A multi-stream Opus packet (several Opus streams packed for a
multichannel mapping) is stored as one MP4 sample; the first `streams-1`
streams use the RFC 6716 Appendix B self-delimiting framing and the last one
the regular framing. Each packet is validated (frame counts, lengths, padding,
matching durations) before anything is written, so a bad packet never disturbs
the pending sample in sequential mode.

```c
MP4E_mux_t *mux = MP4E_open(0 /* sequential */, 0 /* no fragmentation */, token, write_cb);

/* head is a complete "OpusHead" identification header (RFC 7845 section 5.1).
   It is copied/validated, so the caller's buffer may be reused at once.
   Returns a zero-based track number, or a negative MP4E_STATUS_* code. */
int track = MP4E_add_opus_track(mux, opus_head, opus_head_bytes);

/* One complete multi-stream Opus packet per call; its real 48 kHz duration
   is derived from the TOC. Packet bytes are copied verbatim. */
int err = MP4E_put_opus_packet(mux, track, packet, packet_bytes);

/* End of recording: end_trim is the number of 48 kHz frames to drop at the
   end (per output channel). The track is sealed afterwards; MP4E_close()
   fails if a track was never finished. */
err = MP4E_finish_opus(mux, track, end_trim_frames);

MP4E_close(mux);   /* writes the moov index */
```

The track is written as a real `Opus` AudioSampleEntry with a single `dOps`
box (no `mp4a`/`esds`), a 48 kHz media/movie timescale, an edit list holding
pre-skip/end-trim, and `roll` sample groups carrying the per-packet pre-roll
distance. The sample entry's `channelcount` is the number of encoded channels
(`streams + coupled`), while `dOps` reports the output channel count and
channel mapping from the header.

Reading is through the existing demuxer:

```c
MP4D_demux_t mp4;
if (MP4D_open(&mp4, read_cb, token, file_size))
{
    MP4D_track_t *tr = &mp4.track[track];
    if (tr->sample_entry == MP4D_SAMPLE_ENTRY_OPUS)
    {
        /* tr->dsi is a reconstructed version 1 OpusHead copy (tr->dsi_bytes),
           freed by MP4D_close(). */
        unsigned sample, frame_bytes, timestamp, duration;
        for (sample = 0; sample < tr->sample_count; sample++)
        {
            MP4D_file_offset_t ofs = MP4D_frame_offset(&mp4, track, sample,
                &frame_bytes, &timestamp, &duration);
            /* ofs/frame_bytes address the full original packet; timestamp and
               duration are the untrimmed values. */
        }
        /* tr->opus_trim_start / tr->opus_trim_end are the start/end frames
           to discard (48 kHz). */
    }
    MP4D_close(&mp4);
}
```

