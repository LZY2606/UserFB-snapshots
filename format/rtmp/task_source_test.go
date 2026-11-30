package rtmp

import (
	"bytes"
	"testing"

	"github.com/notedit/rtmp/av"
	"github.com/notedit/rtmp/codec/aac"
	"github.com/notedit/rtmp/format/flv"
	"github.com/notedit/rtmp/format/flv/flvio"
)

func TestSourceAggregateInput(t *testing.T) {
	data := make([]byte, 2*(flvio.TagHeaderLength+2+4))
	for i, ts := range []uint32{15, 37} {
		pos := i * (flvio.TagHeaderLength + 2 + 4)
		flvio.FillTagHeader(data[pos:], flvio.Tag{Type: flvio.TAG_AUDIO, Time: ts, StreamId: 4}, 2)
		data[pos+flvio.TagHeaderLength] = 0xaf
		data[pos+flvio.TagHeaderLength+1] = byte(i)
		flvio.FillTagTrailer(data[pos+flvio.TagHeaderLength+2:], 2)
	}
	conn := &Conn{}
	msg := &message{msgdata: data, timenow: 1000}
	for i, expect := range []uint32{1000, 1022} {
		ok, child, err := conn.nextAggPart(msg)
		if !ok || err != nil || child == nil || child.timenow != expect || child.msgsid != 4 ||
			!bytes.Equal(child.msgdata, []byte{0xaf, byte(i)}) {
			t.Fatalf("part %d: %v %v %v", i, ok, child, err)
		}
	}
	if ok, _, err := conn.nextAggPart(msg); ok || err != nil {
		t.Fatalf("bad aggregate end: %v %v", ok, err)
	}
	t.Log("RTMP_READ_AGGREGATE children=2 rebased_delta_ms=22")
}

type baselineBuffer struct {
	bytes.Buffer
}

func (*baselineBuffer) Flush() error { return nil }

func TestSourcePeerBandwidthControl(t *testing.T) {
	wire := &baselineBuffer{}
	tx := NewConn(wire)
	if err := tx.writeSetPeerBandwidth(4096, 0); err != nil {
		t.Fatal(err)
	}
	rx := NewConn(wire)
	m, err := rx.readMsg()
	if err != nil || m == nil {
		t.Fatalf("receive control: %v", err)
	}
	if m.msgtypeid != msgtypeidSetPeerBandwidth || !bytes.Equal(m.msgdata, []byte{0, 0, 16, 0, 0}) {
		t.Fatalf("received type=%d payload=%x", m.msgtypeid, m.msgdata)
	}
	t.Log("RTMP_PEER_BANDWIDTH control_type=6 bytes=5 value=4096")
}

func TestSourceAACSequenceHeader(t *testing.T) {
	asc := []byte{0x12, 0x10}
	cfg, err := aac.FromMPEG4AudioConfigBytes(asc)
	if err != nil {
		t.Fatal(err)
	}
	if cfg.Config.SampleRate != 44100 || cfg.Config.ChannelLayout.Count() != 2 {
		t.Fatalf("wrong ASC: %+v", cfg.Config)
	}
	var wire bytes.Buffer
	mux := flv.NewMuxer(&wire)
	if err := mux.WritePacket(av.Packet{Type: av.AACDecoderConfig, AAC: cfg, Data: asc}); err != nil {
		t.Fatal(err)
	}
	out, err := flv.NewDemuxer(&wire).ReadPacket()
	if err != nil || out.Type != av.AACDecoderConfig || !bytes.Equal(out.Data, asc) {
		t.Fatalf("decode FLV ASC: type=%v data=%x error=%v", out.Type, out.Data, err)
	}
	t.Log("FLV_AAC_BASELINE core_hz=44100 channels=2 event=sequence_header")
}
