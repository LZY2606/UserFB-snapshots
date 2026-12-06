package flv

import (
	"bytes"
	"testing"
	"time"

	"github.com/notedit/rtmp/av"
	"github.com/notedit/rtmp/codec/aac"
	"github.com/notedit/rtmp/format/flv/flvio"
	"github.com/notedit/rtmp/task_support/taskcheck"
)

// aacTag builds a real FLV audio tag carrying an AAC sequence header or raw
// access unit.
func aacTag(packetType uint8, data []byte, ts uint32) flvio.Tag {
	return flvio.Tag{
		Type:          flvio.TAG_AUDIO,
		SoundFormat:   flvio.SOUND_AAC,
		SoundRate:     flvio.SOUND_44Khz,
		SoundSize:     flvio.SOUND_16BIT,
		SoundType:     flvio.SOUND_STEREO,
		AACPacketType: packetType,
		Time:          ts,
		Data:          data,
	}
}

// writeFLV serializes tags through the real muxer so the test exercises an
// actual FLV byte stream round trip.
func writeFLV(t *testing.T, tags ...flvio.Tag) *bytes.Buffer {
	t.Helper()
	var wire bytes.Buffer
	mux := NewMuxer(&wire)
	mux.HasAudio = true
	for _, tag := range tags {
		if err := mux.WriteTag(tag); err != nil {
			t.Fatalf("write tag: %v", err)
		}
	}
	return &wire
}

func TestAACOutputConfig(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A handful of distinct raw access-unit payloads. The reader must
		// hand back exactly these bytes without modification.
		raw1 := []byte{0x21, 0x10, 0x05, 0x1a}
		raw2 := []byte{0x21, 0x22, 0x77, 0x33, 0x99}
		raw3 := []byte{0x21, 0x44, 0x88}

		// 1. Plain AAC-LC, table-indexed frequency (44.1 kHz stereo).
		lc, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate: 44100,
			CoreChannels:   2,
		}.Build()
		c.Check(err == nil, "build plain LC: %v", err)
		c.Check(bytes.Equal(lc, []byte{0x12, 0x10}),
			"plain LC must encode as the standard 12 10 form, got %x", lc)

		// 2. AAC-LC with an explicit 24-bit frequency (24 kHz mono).
		explicit, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate:    24000,
			CoreChannels:      1,
			ExplicitFrequency: true,
		}.Build()
		c.Check(err == nil, "build explicit-frequency LC: %v", err)
		explicitCfg, perr := aac.ParseAudioSpecificConfig(explicit)
		c.Check(perr == nil && explicitCfg.ExplicitSampleRate && explicitCfg.SampleRate == 24000,
			"explicit 24-bit frequency not recognized: %+v err=%v", explicitCfg, perr)

		// 3. Explicit outer SBR object: 24 kHz mono core, 48 kHz output.
		sbr, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate:    24000,
			CoreChannels:      1,
			SBRPresent:        true,
			OutputSampleRate:  48000,
			ExplicitSignaling: true,
		}.Build()
		c.Check(err == nil, "build explicit SBR: %v", err)

		// 4. Explicit outer PS object: mono core becomes stereo output.
		ps, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate:    24000,
			CoreChannels:      1,
			SBRPresent:        true,
			PSPresent:         true,
			OutputSampleRate:  48000,
			ExplicitSignaling: true,
		}.Build()
		c.Check(err == nil, "build explicit PS: %v", err)

		// 5. LC header plus a standard 0x2b7 sync extension carrying SBR.
		syncSBR, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate:   24000,
			CoreChannels:     1,
			SBRPresent:       true,
			OutputSampleRate: 48000,
		}.Build()
		c.Check(err == nil, "build sync-extension SBR: %v", err)

		// 6. A sync extension that explicitly switches SBR off.
		sbrOff, err := aac.AudioSpecificConfigBuilder{
			CoreSampleRate: 24000,
			CoreChannels:   1,
			SBRDisabled:    true,
		}.Build()
		c.Check(err == nil, "build SBR-disabled: %v", err)

		// Truncated and unsupported configs used to prove a failed update
		// does not invalidate the previous snapshot.
		truncated := []byte{0x12}
		unsupported := []byte{0x18, 0x00} // object type 3 (AAC-SSR)

		// Stream layout:
		//  LC seqhdr -> raw1 -> explicit-freq seqhdr -> raw2
		//  -> bad seqhdr (truncated) -> bad seqhdr (unsupported) -> raw2
		//  -> SBR seqhdr -> raw3 -> PS seqhdr -> raw1
		//  -> sync SBR seqhdr -> raw3 -> SBR-off seqhdr -> raw2
		tags := []flvio.Tag{
			aacTag(flvio.AAC_SEQHDR, lc, 0),
			aacTag(flvio.AAC_RAW, raw1, 10),
			aacTag(flvio.AAC_SEQHDR, explicit, 20),
			aacTag(flvio.AAC_RAW, raw2, 30),
			aacTag(flvio.AAC_SEQHDR, truncated, 40),
			aacTag(flvio.AAC_SEQHDR, unsupported, 50),
			aacTag(flvio.AAC_RAW, raw2, 60),
			aacTag(flvio.AAC_SEQHDR, sbr, 70),
			aacTag(flvio.AAC_RAW, raw3, 80),
			aacTag(flvio.AAC_SEQHDR, ps, 90),
			aacTag(flvio.AAC_RAW, raw1, 100),
			aacTag(flvio.AAC_SEQHDR, syncSBR, 110),
			aacTag(flvio.AAC_RAW, raw3, 120),
			aacTag(flvio.AAC_SEQHDR, sbrOff, 130),
			aacTag(flvio.AAC_RAW, raw2, 140),
		}
		wire := writeFLV(t, tags...)

		demux := NewDemuxer(bytes.NewReader(wire.Bytes()))
		reader := demux.AACOutputReader()

		// Before any sequence header there is no snapshot.
		_, ok := reader.Snapshot()
		c.Check(!ok, "snapshot must be absent before first sequence header")

		type expect struct {
			pktType  int
			data     []byte
			coreRate int
			coreCh   int
			outRate  int
			outCh    int
			sbr      bool
			ps       bool
			wantErr  bool
		}
		durLC := time.Duration(1024) * time.Second / 44100
		dur24 := time.Duration(1024) * time.Second / 24000

		want := []expect{
			// LC 44.1k stereo becomes the first active snapshot.
			{pktType: av.AACDecoderConfig, data: lc, coreRate: 44100, coreCh: 2, outRate: 44100, outCh: 2},
			{pktType: av.AAC, data: raw1, coreRate: 44100, coreCh: 2, outRate: 44100, outCh: 2},
			// Explicit-frequency 24k mono.
			{pktType: av.AACDecoderConfig, data: explicit, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			{pktType: av.AAC, data: raw2, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			// Two failed updates: packet delivered, error returned, snapshot
			// stays at the explicit 24k mono config.
			{pktType: av.AACDecoderConfig, data: truncated, wantErr: true, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			{pktType: av.AACDecoderConfig, data: unsupported, wantErr: true, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			// Raw packet still uses the last good snapshot.
			{pktType: av.AAC, data: raw2, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			// Explicit SBR: output doubles to 48k, duration stays core-based.
			{pktType: av.AACDecoderConfig, data: sbr, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 1, sbr: true},
			{pktType: av.AAC, data: raw3, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 1, sbr: true},
			// PS: mono core plays as stereo output.
			{pktType: av.AACDecoderConfig, data: ps, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 2, sbr: true, ps: true},
			{pktType: av.AAC, data: raw1, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 2, sbr: true, ps: true},
			// Standard sync extension carrying SBR.
			{pktType: av.AACDecoderConfig, data: syncSBR, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 1, sbr: true},
			{pktType: av.AAC, data: raw3, coreRate: 24000, coreCh: 1, outRate: 48000, outCh: 1, sbr: true},
			// SBR switched off: output falls back to core values.
			{pktType: av.AACDecoderConfig, data: sbrOff, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
			{pktType: av.AAC, data: raw2, coreRate: 24000, coreCh: 1, outRate: 24000, outCh: 1},
		}

		var gotErrs int
		for i, w := range want {
			pkt, err := reader.ReadPacket()
			c.Check(pkt.Type == w.pktType, "pkt %d: type=%d want %d", i, pkt.Type, w.pktType)
			c.Check(bytes.Equal(pkt.Data, w.data), "pkt %d: data=%x want %x", i, pkt.Data, w.data)
			if w.wantErr {
				c.Check(err != nil, "pkt %d: expected a config parse error", i)
				if err != nil {
					gotErrs++
				}
			} else {
				c.Check(err == nil, "pkt %d: unexpected error %v", i, err)
			}

			out := pkt.AACOutput
			c.Check(out != nil, "pkt %d: missing AAC output snapshot", i)
			if out == nil {
				continue
			}
			c.Check(out.CoreSampleRate == w.coreRate, "pkt %d: core rate=%d want %d", i, out.CoreSampleRate, w.coreRate)
			c.Check(out.CoreChannels == w.coreCh, "pkt %d: core channels=%d want %d", i, out.CoreChannels, w.coreCh)
			c.Check(out.OutputSampleRate == w.outRate, "pkt %d: output rate=%d want %d", i, out.OutputSampleRate, w.outRate)
			c.Check(out.OutputChannels == w.outCh, "pkt %d: output channels=%d want %d", i, out.OutputChannels, w.outCh)
			c.Check(out.SBRPresent == w.sbr, "pkt %d: sbr=%v want %v", i, out.SBRPresent, w.sbr)
			c.Check(out.PSPresent == w.ps, "pkt %d: ps=%v want %v", i, out.PSPresent, w.ps)

			// Duration is always derived from the core rate: 24k core / 48k
			// output still occupies 1024/24000 seconds.
			wantDur := durLC
			if w.coreRate == 24000 {
				wantDur = dur24
			}
			c.Check(out.Duration == wantDur, "pkt %d: duration=%v want %v", i, out.Duration, wantDur)
		}
		c.Check(gotErrs == 2, "expected 2 failed config updates, got %d", gotErrs)

		// The snapshot exposed between packets matches the last valid config.
		snap, ok := reader.Snapshot()
		c.Check(ok, "final snapshot must be present")
		c.Check(snap.CoreSampleRate == 24000 && snap.OutputSampleRate == 24000,
			"final snapshot rates core=%d out=%d", snap.CoreSampleRate, snap.OutputSampleRate)
		c.Check(snap.CoreChannels == 1 && snap.OutputChannels == 1,
			"final snapshot channels core=%d out=%d", snap.CoreChannels, snap.OutputChannels)
		c.Check(snap.Duration == dur24, "final snapshot duration=%v want %v", snap.Duration, dur24)

		// A raw packet delivered before any sequence header has no snapshot
		// but still passes through with its payload intact.
		var early bytes.Buffer
		earlyMux := NewMuxer(&early)
		earlyMux.HasAudio = true
		c.Check(earlyMux.WriteTag(aacTag(flvio.AAC_RAW, raw3, 0)) == nil, "write early raw tag")
		earlyReader := NewDemuxer(bytes.NewReader(early.Bytes())).AACOutputReader()
		earlyPkt, earlyErr := earlyReader.ReadPacket()
		c.Check(earlyErr == nil, "early raw packet error: %v", earlyErr)
		c.Check(earlyPkt.Type == av.AAC && bytes.Equal(earlyPkt.Data, raw3), "early raw payload mismatch")
		c.Check(earlyPkt.AACOutput == nil, "early raw packet must carry no snapshot")
	})
}
