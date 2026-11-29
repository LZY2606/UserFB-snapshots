package main
import("bytes";"fmt";"io";"sync";"github.com/at-wat/ebml-go/mkvcore";"github.com/at-wat/ebml-go/task_support/fixture")
func main(){rs,e:=mkvcore.NewSimpleBlockReader(bytes.NewReader(fixture.Bytes()));if e!=nil{panic(e)};if len(rs)!=2{panic("tracks")};var wg sync.WaitGroup;lines:=make([]string,2)
 for i,r:=range rs { wg.Add(1);go func(i int,r mkvcore.BlockReadCloserWithTrackEntry){defer wg.Done();n:=0;sum:="";for{b,_,t,e:=r.Read();if e==io.EOF{break};if e!=nil{panic(e)};sum+=fmt.Sprintf(" %s@%d",b,t);n++};if n!=2{panic("frame count")};lines[i]=fmt.Sprintf("track=%d count=%d%s",r.TrackEntry().TrackNumber,n,sum)}(i,r)}
 wg.Wait();for _,l:=range lines{fmt.Println(l)};fmt.Println("BASELINE existing per-track parser/lace path OK; seek session absent")
}
