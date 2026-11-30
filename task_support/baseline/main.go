package main
import (
 "bytes"
 "crypto/sha256"
 "encoding/binary"
 "fmt"
 "io"
 "os"
 "github.com/Eyevinn/mp4ff/hevc"
 "github.com/Eyevinn/mp4ff/mp4"
)
func must(ok bool, msg string) {if !ok {panic(msg)}}
func load(path string) (*mp4.File, []byte) {
 fd,err:=os.Open(path);must(err==nil,"open "+path);defer fd.Close()
 f,err:=mp4.DecodeFile(fd);must(err==nil,"decode "+path)
 must(f.Moov!=nil&&f.Moov.Trak!=nil,"track")
 t:=f.Moov.Trak
 must(t.GetNrSamples()==10,"sample count")
 ranges,err:=t.GetRangesForSampleInterval(1,10);must(err==nil,"sample ranges")
 var data []byte
 for _,r:=range ranges {
  buf:=make([]byte,int(r.Size));n,err:=fd.ReadAt(buf,int64(r.Offset));must(err==nil||err==io.EOF,"read sample data");must(n==len(buf),"short media read");data=append(data,buf...)
 }
 return f,data
}
func main() {
 before,in:=load("cmd/mp4ff-mvhevc/testdata/stereo_spatial.mp4")
 after,out:=load(".task-build/remux.mp4")
 must(bytes.Equal(in,out),"remux payload equality")
 stbl:=after.Moov.Trak.Mdia.Minf.Stbl
 vse:=stbl.Stsd.Children[0].(*mp4.VisualSampleEntryBox)
 must(vse.Width==160&&vse.Height==120&&vse.HvcC!=nil&&vse.LhvC!=nil,"sample description")
 vps,err:=hevc.ParseVPSNALUnit(vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)[0]);must(err==nil,"vps")
 must(vps.GetNumLayers()==2&&vps.GetNumViews()==2,"layer count")
 oi,err:=mp4.BuildOinfFromVPS(vps);must(err==nil&&len(oi.OperatingPoints)==2,"operating points")
 must(len(oi.OperatingPoints[0].Layers)==1&&len(oi.OperatingPoints[1].Layers)==2,"operating point layers")
 must(before.Moov.Trak.Mdia.Mdhd.Timescale==after.Moov.Trak.Mdia.Mdhd.Timescale,"timebase")
 must(len(stbl.Stts.SampleCount)==1 && stbl.Stts.SampleCount[0]==10 && stbl.Stts.SampleTimeDelta[0]==20,"decode timing")
 for i:=uint32(1);i<=10;i++ {
  var x,y int32
  old:=before.Moov.Trak.Mdia.Minf.Stbl
  if old.Ctts!=nil {x=old.Ctts.GetCompositionTimeOffset(i)}
  if stbl.Ctts!=nil {y=stbl.Ctts.GetCompositionTimeOffset(i)}
  must(x==y,"composition offsets")
 }
 counts:=map[byte]int{}
 for pos:=0;pos<len(out); {
  must(pos+4<=len(out),"NAL length");n:=int(binary.BigEndian.Uint32(out[pos:pos+4]));pos+=4
  must(n>=2&&pos+n<=len(out),"NAL extent")
  h:=hevc.ParseNaluHeader(out[pos:pos+n]);counts[h.LayerID]++;pos+=n
 }
 must(counts[0]>=10&&counts[1]>=10&&len(counts)==2,"physical layer payload")
 sum:=sha256.Sum256(out)
 fmt.Printf("MVHEVC_BASELINE samples=10 layers=2 views=2 operating_points=2 width=160 height=120 payload_bytes=%d layer0_nalus=%d layer1_nalus=%d sha256=%x\n",len(out),counts[0],counts[1],sum)
}
