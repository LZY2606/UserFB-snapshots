package rtcp
import "testing"
func TestPinnedSenderClockOnWire(t *testing.T) {
 const ssrc = 12345
 const rtpTime = 0xfffffe10
 wire, err := Marshal([]Packet{&SenderReport{SSRC:ssrc, NTPTime:1<<40, RTPTime:rtpTime}, NewCNAMESourceDescription(ssrc,"camera")})
 if err != nil { t.Fatal(err) }
 list, err := Unmarshal(wire)
 if err != nil || len(list)!=2 { t.Fatalf("pkts=%d, %v",len(list),err) }
 s, ok := list[0].(*SenderReport)
 if !ok || s.RTPTime!=rtpTime || s.NTPTime!=1<<40 || list[1].(*SourceDescription).Chunks[0].Items[0].Text!="camera" {
    t.Fatal("media time lost in RTCP roundtrip")
 }
}
