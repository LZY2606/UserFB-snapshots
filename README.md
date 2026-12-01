# gomedia
 mpeg-ts,mpeg-ps,flv,mp4,rtmp muxer/demuxer
 
## Installation
```
go get github.com/yapingcat/gomedia
```


## H264/H265/AAC/VP8/OPUS/MP3
 [USAGE](https://github.com/yapingcat/gomedia/blob/main/go-codec/README.md)
  - decode sps/pps/vps/slice header
  - decode HEVCDecoderConfigurationRecord/AVCDecoderConfigurationRecord/AAC-ADTS/AudioSpecificConfiguration
  - encode HEVCDecoderConfigurationRecord/AVCDecoderConfigurationRecord/AAC-ADTS/AudioSpecificConfiguration
  - decode OPUS Extradata(ID Head "OpusHead") /OPUS Packet(TOC...)
  - encode OPUS Extradata
  - decode VP8 Frame Tag/Key Frame Head
  - decode MP3 Frame head

## mpeg-ts
  - mux
    - H264
    - H265
    - AAC
    - MP3
  - demux
    - H264
    - H265
    - AAC
    - MP3

## mpeg-ps
  - mux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
  - demux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
   
## flv
  - mux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
    - MP3
  - demux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
    - MP3
  
## mp4
  - demux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
    - MP3
  - mux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
    - MP3
    - OPUS


## fmp4
  - demux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U
  - mux 
    - H264
    - H265
    - AAC
    - G711A
    - G711U

### Manual fragment interleaving

`WithFragmentInterleave()` turns the fragment muxer into a manual fragment
writer: samples of all tracks are merged in decode order (ascending DTS, ties
by ascending track id) inside one `mdat`, and fragments are only cut by
`FlushFragment` / `WriteTrailer` instead of automatically on key frames. The
option is only valid together with `MP4_FLAG_FRAGMENT` and cannot be combined
with `MP4_FLAG_DASH`; `CreateMp4Muxer` returns an error otherwise.

```go
muxer, err := mp4.CreateMp4Muxer(w,
	mp4.WithMp4Flag(mp4.MP4_FLAG_FRAGMENT),
	mp4.WithFragmentInterleave())
if err != nil {
	return err
}
// Write samples of all tracks in the order the encoder produces them.
// Same track: strictly increasing DTS, PTS >= DTS.
muxer.Write(videoTrack, vframe, pts, dts)
muxer.Write(audioTrack, aframe, apts, adts)
// Explicit cut: one fragment for all samples written since the last cut.
if err := muxer.FlushFragment(); err != nil {
	return err
}
// ... more writes ...
// Trailer flushes the remaining samples and writes the mfra/tfra random
// access index; fragments already flushed are not written again.
if err := muxer.WriteTrailer(); err != nil {
	return err
}
```

Each fragment contains one `traf` per non-empty track (ordered by track id)
and one `trun` per maximal contiguous run of a track in the `mdat`. The
`mfra`/`tfra` index has one entry per actual key sample of every video track,
with `time` set to that sample's PTS and `moof_offset` pointing at the real
`moof`. An empty `FlushFragment` writes nothing and does not consume a movie
fragment sequence number. After a write error the muxer enters a failed state
and further `Write` / `FlushFragment` / `WriteTrailer` calls return the error
without touching the writer.

## ogg
  - demux 
    - OPUS
    - VP8
  
## rtmp
  
  [USAGE](https://github.com/yapingcat/gomedia/blob/main/go-rtmp/README.md)
  
  - support client/server
  - support play/publish
  - support h264/h265/aac/g711a/g711u/mp3
  
  
## rtsp

  - support client/server(rfc2326)
  - support basic/digest
  - support rtp(rfc3550)
  - support g711/aac/h264/h265
 





  
