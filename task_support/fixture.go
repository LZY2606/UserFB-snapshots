package fixture

import (
    "encoding/binary"
    "fmt"
    "io"
    "os"
    mp4 "github.com/yapingcat/gomedia/go-mp4"
)

// Render drives public muxer calls. The temporary output is always newly created.
func Render(options ...mp4.MuxerOption) ([]byte,error) {
    f,err:=os.CreateTemp("", "interleave-*.mp4");if err!=nil{return nil,err}
    defer os.Remove(f.Name());defer f.Close()
    m,err:=mp4.CreateMp4Muxer(f,options...);if err!=nil{return nil,err}
    a:=m.AddAudioTrack(mp4.MP4_CODEC_G711A,mp4.WithAudioSampleRate(8000),mp4.WithAudioChannelCount(1),mp4.WithAudioSampleBits(8))
    b:=m.AddAudioTrack(mp4.MP4_CODEC_G711A,mp4.WithAudioSampleRate(8000),mp4.WithAudioChannelCount(1),mp4.WithAudioSampleBits(8))
    for _,s:=range []struct{track uint32;time uint64;mark byte}{{a,0,0xa0},{a,40,0xa1},{b,20,0xb0},{b,60,0xb1}}{
        if err=m.Write(s.track,[]byte{s.mark,s.mark,s.mark},s.time,s.time);err!=nil{return nil,err}
    }
    if err=m.WriteTrailer();err!=nil{return nil,err}
    if _,err=f.Seek(0,io.SeekStart);err!=nil{return nil,err};return io.ReadAll(f)
}

// Media checks top-level box bounds independently of the library box reader.
func Media(data []byte)([]byte,error){
    var result []byte
    for off:=0;off<len(data);{
        if len(data)-off<8{return nil,fmt.Errorf("short box")}
        n:=int(binary.BigEndian.Uint32(data[off:]));if n<8||n>len(data)-off{return nil,fmt.Errorf("bad box size")}
        if string(data[off+4:off+8])=="mdat"{result=append(result,data[off+8:off+n]...)}
        off+=n
    }
    if len(result)==0{return nil,fmt.Errorf("no media")};return result,nil
}
