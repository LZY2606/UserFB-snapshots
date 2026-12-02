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

### fMP4 手动划片与音视频 DTS 交错（WithFragmentInterleave）

默认的 fMP4 分片仍按关键帧自动切分。需要自己控制分片边界、并让 mdat 正文按
解码时间（DTS）在多条音视频轨之间交错存放时，使用
`mp4.WithFragmentInterleave()` 选项。该选项只能与
`mp4.WithMp4Flag(mp4.MP4_FLAG_FRAGMENT)` 一起使用；与普通 MP4（不带
`MP4_FLAG_FRAGMENT`）或 `MP4_FLAG_DASH` 组合时，`CreateMp4Muxer` 会直接返回错误。

启用后不再按关键帧自动切片：每一片的边界完全由显式调用
`FlushFragment()` 划定，`WriteTrailer()` 负责收尾并写出 mfra/tfra。典型用法：

```go
f, _ := os.Create("out.mp4")
muxer, err := mp4.CreateMp4Muxer(f,
    mp4.WithMp4Flag(mp4.MP4_FLAG_FRAGMENT),
    mp4.WithFragmentInterleave(),
)
if err != nil {
    panic(err)
}
video := muxer.AddVideoTrack(mp4.MP4_CODEC_H264, mp4.WithVideoWidth(1920), mp4.WithVideoHeight(1080))
audio := muxer.AddAudioTrack(mp4.MP4_CODEC_G711A,
    mp4.WithAudioSampleRate(8000), mp4.WithAudioChannelCount(1), mp4.WithAudioSampleBits(8))

// 写入第一片的样本（各轨可以乱序提交，同轨 DTS 必须严格递增）。
muxer.Write(video, idrFrame, pts, dts)
muxer.Write(audio, audioFrame, pts, dts)
if err := muxer.FlushFragment(); err != nil { // 明确划出第一片
    panic(err)
}

// 继续写入第二片……
muxer.Write(video, pFrame, pts, dts)
muxer.FlushFragment()

// 收尾：写出最后一片（若还有未 Flush 的样本）以及 mfra/tfra 索引。
if err := muxer.WriteTrailer(); err != nil {
    panic(err)
}
```

布局约定：

- 每片先完成各轨编码缓存中尚未落样的样本（例如最后一个视频访问单元），再把
  所有活动轨的样本按 DTS 升序归并；DTS 相同时按 track ID 升序，同轨保持原
  样本顺序（不按 PTS 排序）。
- mdat 正文按归并顺序写出；每个有样本的轨只有一个 traf，traf 按 track ID
  升序排列，空轨不占用 traf。
- 同一轨在 mdat 中每段最大的连续样本对应一个 trun，`data_offset` 准确指向
  最终 moof 之后的正文；关键帧即使落在 trun 中间，也会写入真实的
  sync/non-sync 样本标志。
- 片内非末样本的 duration 取同轨下一个 DTS 之差；片内末样本取同轨前一个
  间隔；单样本片沿用上一片该轨末样本已确定的 duration，没有历史时取 1。
- 整片没有样本时 `FlushFragment` 不输出任何字节，也不消耗 mfhd 序号；
  `WriteTrailer` 不会重复写出已经 Flush 过的片，重复调用 `WriteTrailer`
  是幂等的。
- 收尾的 mfra/tfra 为每条视频轨的每个实际关键样本建立索引：`time` 取该样本
  PTS，`moof_offset` 取真实 moof 文件位置，traf/trun/sample 编号均从 1
  开始并指向具体关键帧；编号宽度按各列最大值在 1~4 字节间选择。没有关键帧
  的视频轨不会生成 tfra。

生成的文件仍可由原有的 `MovDemuxer`（`CreateMp4Demuxer` + `ReadHead` +
`ReadPacket`）回读：同一 traf 内多条 trun 的 DTS 连续累加，进入下一片时由
tfdt 重新建立起点；物理交错不改变各轨负载与时间戳。底层写入的短写或错误会
原样返回；一旦输出失败，该 muxer 进入失败态，后续 `Write`、
`FlushFragment`、`WriteTrailer` 都不会再触碰 writer。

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
 





  
