package rtp
import (
 "bytes"
 "testing"
 "github.com/pion/rtp/codecs"
)
func TestPinnedOpusPacketRoundtrip(t *testing.T) {
 p := NewPacketizerWithOptions(1200,&codecs.OpusPayloader{},NewFixedSequencer(10),48000,WithPayloadType(111),WithSSRC(3),WithTimestamp(50))
 frames := p.Packetize([]byte{0xf8,0xff,0xfe},960)
 if len(frames)!=1 { t.Fatal("expected one packet") }
 b, err := frames[0].Marshal()
 if err!=nil { t.Fatal(err) }
 var q Packet
 if err=q.Unmarshal(b); err!=nil || !bytes.Equal(q.Payload,[]byte{0xf8,0xff,0xfe}) || q.Timestamp!=50 {t.Fatalf("%+v: %v",q,err)}
}
