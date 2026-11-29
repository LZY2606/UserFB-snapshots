package fixture
import("bytes";"github.com/at-wat/ebml-go";"github.com/at-wat/ebml-go/mkvcore")
// Bytes constructs compressed-payload identity markers, without needing codecs.
func Bytes() []byte {
 type tracks struct { TrackEntry []mkvcore.TrackEntry }
 type cluster struct { Timecode uint64; SimpleBlock []ebml.Block }
 type segment struct { Tracks tracks; Cluster []cluster }
 x:=struct { Segment segment }{segment{tracks{[]mkvcore.TrackEntry{{TrackNumber:1,TrackType:1,CodecID:"V_VP8"},{TrackNumber:2,TrackType:2,CodecID:"A_OPUS"}}},[]cluster{
 {100,[]ebml.Block{{TrackNumber:1,Keyframe:true,Data:[][]byte{[]byte("V0")}},{TrackNumber:2,Timecode:-10,Keyframe:true,Data:[][]byte{[]byte("A0")}}}},
 {200,[]ebml.Block{{TrackNumber:1,Keyframe:true,Data:[][]byte{[]byte("V1")}},{TrackNumber:2,Timecode:10,Keyframe:true,Data:[][]byte{[]byte("A1")}}}},
 }}}
 var b bytes.Buffer; if err:=ebml.Marshal(&x,&b);err!=nil {panic(err)};return b.Bytes()
}
