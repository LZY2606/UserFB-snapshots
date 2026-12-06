package flv

import (
	"github.com/notedit/rtmp/av"
	"github.com/notedit/rtmp/codec/aac"
	"github.com/notedit/rtmp/format/flv/flvio"
)

// AACOutputReader is an optional stateful reader layered over the same tag
// entry used by plain FLV files and RTMP connections.
//
// It tracks the latest valid AAC sequence header: every complete, supported
// sequence header replaces the active output snapshot, while a truncated or
// unsupported one returns an error and leaves the previously working
// snapshot in place. Each AAC RAW packet is delivered together with the
// snapshot in effect at that point in the stream.
//
// The stateless ReadPacket entry is unchanged and remains available.
type AACOutputReader struct {
	readTag  func() (flvio.Tag, error)
	snapshot *aac.OutputConfig
}

// NewAACOutputReader wraps any FLV tag source. Both Demuxer.ReadTag (FLV
// files) and rtmp.Conn.ReadTag (RTMP streams) satisfy the function signature,
// so the two transports share this entry.
func NewAACOutputReader(readTag func() (flvio.Tag, error)) *AACOutputReader {
	return &AACOutputReader{readTag: readTag}
}

// ReadPacket returns the next packet. A valid AAC sequence header refreshes
// the output snapshot; an invalid one returns the parse reason as an error
// without invalidating the previous snapshot. AAC RAW packets carry the
// snapshot active when they arrive in pkt.AACOutput.
func (r *AACOutputReader) ReadPacket() (pkt av.Packet, err error) {
	if pkt, err = ReadPacket(r.readTag); err != nil {
		return
	}

	switch pkt.Type {
	case av.AACDecoderConfig:
		var cfg aac.MPEG4AudioConfig
		if cfg, err = aac.ParseAudioSpecificConfig(pkt.Data); err != nil {
			// Keep the last working snapshot: a failed update must not take
			// down a configuration that was previously usable. The packet is
			// still delivered, carrying the snapshot that remains in effect.
			pkt.AACOutput = r.copySnapshot()
			return pkt, err
		}
		output := cfg.OutputConfig()
		r.snapshot = &output
		pkt.AACOutput = r.copySnapshot()

	case av.AAC:
		pkt.AACOutput = r.copySnapshot()
	}
	return
}

// Snapshot returns the output configuration currently in effect and whether
// a valid sequence header has been seen.
func (r *AACOutputReader) Snapshot() (cfg aac.OutputConfig, ok bool) {
	if r.snapshot == nil {
		return aac.OutputConfig{}, false
	}
	return *r.snapshot, true
}

func (r *AACOutputReader) copySnapshot() *aac.OutputConfig {
	if r.snapshot == nil {
		return nil
	}
	cp := *r.snapshot
	return &cp
}

// AACOutputReader binds the stateful AAC reader to this FLV demuxer's tag
// stream.
func (r *Demuxer) AACOutputReader() *AACOutputReader {
	return NewAACOutputReader(r.ReadTag)
}
