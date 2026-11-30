package flv

import (
	"bytes"
	"testing"
	"time"

	"github.com/notedit/rtmp/codec/aac"
	"github.com/notedit/rtmp/format/flv/flvio"
	"github.com/notedit/rtmp/task_support/taskcheck"
)

// wantDuration independently recomputes the packet duration from the core
// sample rate: 1024 core samples per AAC-LC access unit.
func wantDuration(coreHz int) time.Duration {
	return time.Duration(1024) * time.Second / time.Duration(coreHz)
}

// flvRoundTrip writes the tags through a real FLV muxer and reads them back
// through the FLV demuxer, exactly as an FLV file (and, via the same tag type,
// RTMP) would carry them.
func flvRoundTrip(t *testing.T, tags []flvio.Tag) []flvio.Tag {
	var wire bytes.Buffer
	mux := NewMuxer(&wire)
	mux.HasAudio = true
	for _, tag := range tags {
		if err := mux.WriteTag(tag); err != nil {
			t.Fatalf("write tag: %v", err)
		}
	}

	demux := NewDemuxer(&wire)
	var got []flvio.Tag
	for {
		tag, err := demux.ReadTag()
		if err != nil {
			break
		}
		got = append(got, tag)
	}
	if len(got) != len(tags) {
		t.Fatalf("round trip lost tags: wrote %d read %d", len(tags), len(got))
	}
	return got
}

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

func TestAACOutputConfig(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- Reference configs built with the library writer/parser ----

		// 1. Bare AAC-LC, 44.1 kHz stereo: canonical bytes 0x12 0x10.
		lcStereo, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreSampleRate:      44100,
			CoreChannelConfig:   2,
			CoreChannelLayout:   aac.CH_STEREO,
			OutputChannelLayout: aac.CH_STEREO,
			OutputChannels:      2,
		})
		c.Check(err == nil, "write bare LC config: %v", err)
		c.Check(bytes.Equal(lcStereo, []byte{0x12, 0x10}), "bare LC 44.1k stereo must be 0x1210, got %x", lcStereo)

		lcCfg, err := aac.ParseOutputConfig(lcStereo)
		c.Check(err == nil, "parse bare LC config: %v", err)
		c.Check(lcCfg.ObjectType == aac.AOT_AAC_LC && lcCfg.CoreObjectType == aac.AOT_AAC_LC,
			"bare LC object types: %+v", lcCfg)
		c.Check(lcCfg.CoreSampleRate == 44100 && lcCfg.OutputSampleRate == 44100,
			"bare LC sample rates: %+v", lcCfg)
		c.Check(lcCfg.CoreChannels() == 2 && lcCfg.OutputChannels == 2,
			"bare LC channels: %+v", lcCfg)
		c.Check(!lcCfg.SBREnabled && !lcCfg.PSEnabled && !lcCfg.ExtensionPresent,
			"bare LC must have no extension flags: %+v", lcCfg)
		c.Check(lcCfg.PacketDuration() == wantDuration(44100),
			"bare LC duration %v want %v", lcCfg.PacketDuration(), wantDuration(44100))

		// The legacy parser must still accept the same bytes.
		legacy, err := aac.ParseMPEG4AudioConfigBytes(lcStereo)
		c.Check(err == nil && legacy.SampleRate == 44100 && legacy.ChannelLayout.Count() == 2,
			"legacy MPEG4AudioConfig parse regressed: %+v err=%v", legacy, err)

		// 2. AAC-LC with an explicit (non-table) 24-bit sample rate, mono.
		lcExplicit, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreSampleRate:      15800,
			CoreChannelConfig:   1,
			CoreChannelLayout:   aac.CH_MONO,
			OutputChannelLayout: aac.CH_MONO,
			OutputChannels:      1,
		})
		c.Check(err == nil, "write explicit-rate LC: %v", err)
		c.Check(len(lcExplicit) >= 4 && lcExplicit[0] == 0x17,
			"explicit rate must use 0xf escape, got %x", lcExplicit)
		explicitCfg, err := aac.ParseOutputConfig(lcExplicit)
		c.Check(err == nil, "parse explicit-rate LC: %v", err)
		c.Check(explicitCfg.CoreSampleRate == 15800 && explicitCfg.OutputSampleRate == 15800,
			"explicit rate round trip: %+v", explicitCfg)
		c.Check(explicitCfg.CoreChannels() == 1 && explicitCfg.OutputChannels == 1,
			"explicit-rate LC channels: %+v", explicitCfg)
		c.Check(explicitCfg.PacketDuration() == wantDuration(15800),
			"explicit-rate duration %v want %v", explicitCfg.PacketDuration(), wantDuration(15800))

		// 3. Explicit hierarchical SBR: 24 kHz mono core rendered at 48 kHz mono.
		sbrBytes, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreObjectType:      aac.AOT_AAC_LC,
			CoreSampleRate:      24000,
			CoreChannelConfig:   1,
			CoreChannelLayout:   aac.CH_MONO,
			SBREnabled:          true,
			OutputSampleRate:    48000,
			OutputChannelLayout: aac.CH_MONO,
			OutputChannels:      1,
		})
		c.Check(err == nil, "write explicit SBR config: %v", err)
		sbrCfg, err := aac.ParseOutputConfig(sbrBytes)
		c.Check(err == nil, "parse explicit SBR config: %v", err)
		c.Check(sbrCfg.ObjectType == aac.AOT_SBR && sbrCfg.CoreObjectType == aac.AOT_AAC_LC,
			"SBR object types: %+v", sbrCfg)
		c.Check(sbrCfg.CoreSampleRate == 24000, "SBR core rate: %+v", sbrCfg)
		c.Check(sbrCfg.SBREnabled && sbrCfg.OutputSampleRate == 48000,
			"SBR output rate: %+v", sbrCfg)
		c.Check(!sbrCfg.PSEnabled && sbrCfg.CoreChannels() == 1 && sbrCfg.OutputChannels == 1,
			"SBR without PS stays mono: %+v", sbrCfg)
		// Duration follows the core rate, not the 48 kHz output rate.
		c.Check(sbrCfg.PacketDuration() == wantDuration(24000),
			"SBR duration must use core 24k: %v want %v", sbrCfg.PacketDuration(), wantDuration(24000))

		// 4. Explicit hierarchical PS: 24 kHz mono core, PS renders stereo at 48 kHz.
		psBytes, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreObjectType:      aac.AOT_AAC_LC,
			CoreSampleRate:      24000,
			CoreChannelConfig:   1,
			CoreChannelLayout:   aac.CH_MONO,
			SBREnabled:          true,
			PSEnabled:           true,
			OutputSampleRate:    48000,
			OutputChannelLayout: aac.CH_STEREO,
			OutputChannels:      2,
		})
		c.Check(err == nil, "write explicit PS config: %v", err)
		psCfg, err := aac.ParseOutputConfig(psBytes)
		c.Check(err == nil, "parse explicit PS config: %v", err)
		c.Check(psCfg.ObjectType == aac.AOTParametricStereo && psCfg.SBREnabled && psCfg.PSEnabled,
			"PS object/extension flags: %+v", psCfg)
		c.Check(psCfg.CoreSampleRate == 24000 && psCfg.OutputSampleRate == 48000,
			"PS rates: %+v", psCfg)
		c.Check(psCfg.CoreChannels() == 1 && psCfg.OutputChannels == 2 &&
			psCfg.OutputChannelLayout == aac.CH_STEREO,
			"PS must upmix mono core to stereo output: %+v", psCfg)
		c.Check(psCfg.PacketDuration() == wantDuration(24000),
			"PS duration must use core 24k: %v want %v", psCfg.PacketDuration(), wantDuration(24000))

		// 5. LC tail with the standard 0x2b7 sync extension carrying SBR+PS.
		syncPSBytes, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreObjectType:      aac.AOT_AAC_LC,
			CoreSampleRate:      24000,
			CoreChannelConfig:   1,
			CoreChannelLayout:   aac.CH_MONO,
			ExtensionPresent:    true,
			SBREnabled:          true,
			PSEnabled:           true,
			OutputSampleRate:    48000,
			OutputChannelLayout: aac.CH_STEREO,
			OutputChannels:      2,
		})
		c.Check(err == nil, "write sync-extension PS config: %v", err)
		syncPSCfg, err := aac.ParseOutputConfig(syncPSBytes)
		c.Check(err == nil, "parse sync-extension PS config: %v", err)
		c.Check(syncPSCfg.ObjectType == aac.AOT_AAC_LC && syncPSCfg.ExtensionPresent,
			"sync extension must stay an LC object with extension marker: %+v", syncPSCfg)
		c.Check(syncPSCfg.SBREnabled && syncPSCfg.PSEnabled,
			"sync extension SBR/PS flags: %+v", syncPSCfg)
		c.Check(syncPSCfg.CoreSampleRate == 24000 && syncPSCfg.OutputSampleRate == 48000,
			"sync extension rates: %+v", syncPSCfg)
		c.Check(syncPSCfg.CoreChannels() == 1 && syncPSCfg.OutputChannels == 2,
			"sync extension PS upmix: %+v", syncPSCfg)

		// 6. Same sync-extension shape but with SBR explicitly turned off.
		syncOffBytes, err := aac.WriteOutputConfig(aac.OutputConfig{
			CoreObjectType:      aac.AOT_AAC_LC,
			CoreSampleRate:      24000,
			CoreChannelConfig:   1,
			CoreChannelLayout:   aac.CH_MONO,
			ExtensionPresent:    true,
			SBREnabled:          false,
			OutputChannelLayout: aac.CH_MONO,
			OutputChannels:      1,
		})
		c.Check(err == nil, "write disabled sync extension: %v", err)
		syncOffCfg, err := aac.ParseOutputConfig(syncOffBytes)
		c.Check(err == nil, "parse disabled sync extension: %v", err)
		c.Check(syncOffCfg.ExtensionPresent && !syncOffCfg.SBREnabled && !syncOffCfg.PSEnabled,
			"disabled extension flags: %+v", syncOffCfg)
		c.Check(syncOffCfg.OutputSampleRate == 24000 && syncOffCfg.OutputChannels == 1,
			"disabled extension falls back to core output: %+v", syncOffCfg)
		c.Check(syncOffCfg.PacketDuration() == wantDuration(24000),
			"disabled extension duration: %v", syncOffCfg.PacketDuration())

		// 7. Short / unsupported configs must report a reason.
		_, err = aac.ParseOutputConfig([]byte{0x12})
		c.Check(err != nil, "truncated ASC must fail")
		_, err = aac.ParseOutputConfig(nil)
		c.Check(err != nil, "empty ASC must fail")
		unsupported := []byte{0x1b, 0x10} // object type 3 (AAC-SSR), 44.1k stereo
		_, err = aac.ParseOutputConfig(unsupported)
		c.Check(err != nil, "unsupported object type must fail")

		// ---- Stateful tracker over real FLV audio tags ----

		rawA := []byte{0xde, 0xad, 0x00, 0x01}
		rawB := []byte{0xbe, 0xef, 0x00, 0x02}
		rawC := []byte{0xca, 0xfe, 0x00, 0x03}

		tags := []flvio.Tag{
			aacTag(flvio.AAC_SEQHDR, lcStereo, 0),
			aacTag(flvio.AAC_RAW, rawA, 0),
			// A failed update sandwiched between two valid configs.
			aacTag(flvio.AAC_SEQHDR, []byte{0x12}, 10),
			aacTag(flvio.AAC_RAW, rawB, 20),
			aacTag(flvio.AAC_SEQHDR, psBytes, 30),
			aacTag(flvio.AAC_RAW, rawC, 40),
		}
		got := flvRoundTrip(t, tags)

		tracker := NewAACOutputTracker()
		c.Check(tracker.Snapshot() == nil, "tracker starts without a snapshot")

		// RAW before any valid header is an error, not a silent empty config.
		_, err = tracker.Frame(aacTag(flvio.AAC_RAW, rawA, 0))
		c.Check(err != nil, "RAW tag before sequence header must fail")

		var frames []AudioFrame
		for i, tag := range got {
			if err = tracker.HandleTag(tag); err != nil {
				// Only the truncated header (index 2) may fail.
				c.Check(i == 2, "unexpected HandleTag error at tag %d: %v", i, err)
			}
			if tag.AACPacketType == flvio.AAC_RAW {
				frame, ferr := tracker.Frame(tag)
				c.Check(ferr == nil, "resolve raw tag %d: %v", i, ferr)
				frames = append(frames, frame)
			}
		}
		c.Check(len(frames) == 3, "expected 3 resolved raw frames, got %d", len(frames))

		// First two RAW tags resolve against the still-valid 44.1k stereo
		// snapshot; the failed update must not have retired it.
		for i, frame := range frames[:2] {
			c.Check(bytes.Equal(frame.Data, [][]byte{rawA, rawB}[i]),
				"frame %d payload changed: %x", i, frame.Data)
			c.Check(frame.Config.OutputSampleRate == 44100,
				"frame %d must keep old output rate after failed update", i)
			c.Check(frame.Config.OutputChannels == 2,
				"frame %d must keep old channels after failed update", i)
			c.Check(frame.Duration == wantDuration(44100),
				"frame %d duration %v want %v", i, frame.Duration, wantDuration(44100))
		}
		c.Check(frames[1].Time == 20, "frame timestamp must be preserved: %d", frames[1].Time)

		// After the valid PS header, the third RAW tag runs at 48 kHz stereo,
		// while its duration still follows the 24 kHz core.
		last := frames[2]
		c.Check(bytes.Equal(last.Data, rawC), "last frame payload changed: %x", last.Data)
		c.Check(last.Config.CoreSampleRate == 24000, "last frame core rate: %+v", last.Config)
		c.Check(last.Config.OutputSampleRate == 48000, "last frame output rate: %+v", last.Config)
		c.Check(last.Config.CoreChannels() == 1 && last.Config.OutputChannels == 2,
			"last frame PS upmix: %+v", last.Config)
		c.Check(last.Duration == wantDuration(24000),
			"last frame duration %v want %v", last.Duration, wantDuration(24000))
		c.Check(last.Time == 40, "last frame timestamp: %d", last.Time)

		snap := tracker.Snapshot()
		c.Check(snap != nil && snap.PSEnabled && snap.OutputSampleRate == 48000,
			"final snapshot: %+v", snap)

		// ---- Stateless entry point keeps working with an explicit config ----
		stateless, err := AACFrameFromTag(got[1], sbrCfg)
		c.Check(err == nil, "stateless frame resolve: %v", err)
		c.Check(bytes.Equal(stateless.Data, rawA), "stateless payload changed: %x", stateless.Data)
		c.Check(stateless.Config.OutputSampleRate == 48000 && stateless.Config.CoreSampleRate == 24000,
			"stateless frame config: %+v", stateless.Config)
		c.Check(stateless.Duration == wantDuration(24000),
			"stateless frame duration: %v", stateless.Duration)

		// Non-AAC and non-RAW tags are rejected by the frame resolver.
		_, err = AACFrameFromTag(aacTag(flvio.AAC_SEQHDR, lcStereo, 0), lcCfg)
		c.Check(err != nil, "sequence header must not resolve as a raw frame")
	})
}
