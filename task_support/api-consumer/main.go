package main
import (
    "bytes"
    "fmt"
    "os"
    mp4 "github.com/yapingcat/gomedia/go-mp4"
    fixture "github.com/yapingcat/gomedia/task_support"
)
// Fixed consumer binds the new public option to real media output.
func main(){
    data,err:=fixture.Render(mp4.WithMp4Flag(mp4.MP4_FLAG_FRAGMENT),mp4.WithFragmentInterleave());if err!=nil{fmt.Fprintln(os.Stderr,err);os.Exit(1)}
    media,err:=fixture.Media(data);if err!=nil{fmt.Fprintln(os.Stderr,err);os.Exit(2)}
    expected:=[]byte{0xa0,0xa0,0xa0,0xb0,0xb0,0xb0,0xa1,0xa1,0xa1,0xb1,0xb1,0xb1}
    if !bytes.Equal(media,expected){fmt.Fprintf(os.Stderr,"INTERLEAVE_API_RESULT media=%x\n",media);os.Exit(3)}
    fmt.Println("INTERLEAVE_API_NORMAL samples=4 mdat=a0,b0,a1,b1")
}
