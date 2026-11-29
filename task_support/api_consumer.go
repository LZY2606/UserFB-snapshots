package main
import("bytes";"errors";"fmt";"sync";"github.com/at-wat/ebml-go/mkvcore";"github.com/at-wat/ebml-go/task_support/fixture")
func main(){s,e:=mkvcore.NewSeekableBlockReader(bytes.NewReader(fixture.Bytes()),4096);if e!=nil||s==nil{panic("constructor")};rs:=s.Tracks();if len(rs)!=2{panic("tracks")};if e=s.Seek(205);e!=nil{panic(e)};var wg sync.WaitGroup
 for _,r:=range rs {wg.Add(1);go func(r mkvcore.BlockReadCloserWithTrackEntry){defer wg.Done();b,k,t,e:=r.Read();if e!=nil||!k{panic("frame")};id:=r.TrackEntry().TrackNumber;if id==1 {if string(b)!="V1"||t!=200{panic("video anchor")}} else if id==2 {if string(b)!="A0"||t!=90{panic("audio anchor")}} else {panic("track identity")}}(r)};wg.Wait()
 if e=s.Close();e!=nil{panic(e)};if e=s.Close();e!=nil{panic(e)};if !errors.Is(s.Seek(0),mkvcore.ErrSeekClosed){panic("closed seek")};if mkvcore.ErrSeekInterrupted==nil{panic("interrupt sentinel")};fmt.Println("API_CONSUMER anchors video=V1@200 audio=A0@90 close=OK")
}
