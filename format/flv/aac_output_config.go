package flv

import (
	"fmt"
	"time"

	"github.com/notedit/rtmp/codec/aac"
	"github.com/notedit/rtmp/format/flv/flvio"
)

// AudioFrame carries everything a consumer needs for one AAC RAW tag: the
// untouched payload, the output-side sample rate / channel layout from the
// currently valid sequence header, and the time occupied by the packet.
type AudioFrame struct {
	// Data is the RAW AAC access unit exactly as it appeared in the tag.
	Data []byte
	// Time is the FLV/RTMP tag timestamp in milliseconds.
	Time uint32
	// Duration is the time the access unit occupies, computed from the
	// core sample rate (1024 core samples per access unit).
	Duration time.Duration
	// Config is the output config in effect when the tag arrived.
	Config aac.OutputConfig
}

// AACOutputTracker is the optional stateful entry point for AAC audio tags.
// It updates its snapshot only when a complete, supported AAC sequence header
// arrives; a short or unsupported header is reported as an error and leaves
// the previously valid snapshot untouched. Every RAW tag is then resolved
// against the snapshot that was valid at the time.
//
// FLV files and RTMP streams share the same flvio.Tag representation, so the
// same tracker accepts tags from flv.Demuxer.ReadTag and rtmp.Conn.ReadTag.
type AACOutputTracker struct {
	snapshot *aac.OutputConfig
}

// NewAACOutputTracker creates a tracker with no valid config yet.
func NewAACOutputTracker() *AACOutputTracker {
	return &AACOutputTracker{}
}

// Snapshot returns the config currently in effect, or nil before the first
// valid sequence header. The returned copy may be retained by the caller.
func (t *AACOutputTracker) Snapshot() *aac.OutputConfig {
	if t.snapshot == nil {
		return nil
	}
	cfg := *t.snapshot
	return &cfg
}

// HandleTag feeds one parsed FLV/RTMP tag into the tracker. Non-AAC tags and
// AAC RAW tags are ignored (RAW tags are resolved by Frame). An AAC sequence
// header whose AudioSpecificConfig is short or unsupported returns the reason
// without invalidating the previous snapshot.
func (t *AACOutputTracker) HandleTag(tag flvio.Tag) error {
	if tag.Type != flvio.TAG_AUDIO || tag.SoundFormat != flvio.SOUND_AAC {
		return nil
	}
	switch tag.AACPacketType {
	case flvio.AAC_RAW:
		return nil
	case flvio.AAC_SEQHDR:
	default:
		return fmt.Errorf("flv: unknown AAC packet type %d", tag.AACPacketType)
	}

	cfg, err := aac.ParseOutputConfig(tag.Data)
	if err != nil {
		// Keep the last good snapshot: failed updates must not retire a
		// configuration that was working.
		return err
	}
	t.snapshot = &cfg
	return nil
}

// Frame resolves an AAC RAW tag against the snapshot in effect. It returns an
// error when no valid sequence header has been seen, or when the tag is not
// an AAC RAW tag. The payload is never modified.
func (t *AACOutputTracker) Frame(tag flvio.Tag) (frame AudioFrame, err error) {
	if tag.Type != flvio.TAG_AUDIO || tag.SoundFormat != flvio.SOUND_AAC {
		return frame, fmt.Errorf("flv: tag is not AAC audio (type=%d format=%d)", tag.Type, tag.SoundFormat)
	}
	if tag.AACPacketType != flvio.AAC_RAW {
		return frame, fmt.Errorf("flv: tag is not an AAC raw packet (packetType=%d)", tag.AACPacketType)
	}
	if t.snapshot == nil {
		return frame, fmt.Errorf("flv: no valid AAC sequence header seen yet")
	}
	return AudioFrame{
		Data:     tag.Data,
		Time:     tag.Time,
		Duration: t.snapshot.PacketDuration(),
		Config:   *t.snapshot,
	}, nil
}

// AACFrameFromTag is the stateless entry point: it resolves a RAW AAC tag
// against an explicitly supplied output config. Existing callers that parse
// sequence headers themselves can keep working without tracker state.
func AACFrameFromTag(tag flvio.Tag, cfg aac.OutputConfig) (frame AudioFrame, err error) {
	if tag.Type != flvio.TAG_AUDIO || tag.SoundFormat != flvio.SOUND_AAC {
		return frame, fmt.Errorf("flv: tag is not AAC audio (type=%d format=%d)", tag.Type, tag.SoundFormat)
	}
	if tag.AACPacketType != flvio.AAC_RAW {
		return frame, fmt.Errorf("flv: tag is not an AAC raw packet (packetType=%d)", tag.AACPacketType)
	}
	return AudioFrame{
		Data:     tag.Data,
		Time:     tag.Time,
		Duration: cfg.PacketDuration(),
		Config:   cfg,
	}, nil
}
