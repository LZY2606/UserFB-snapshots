package aac

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"strings"
	"time"

	"github.com/notedit/rtmp/utils/bits"
)

// OutputConfig describes what reaches the decoder output for an AAC stream:
// the core rate/channels as encoded, the rate/channels after SBR/PS, and the
// wall-clock time each access unit occupies.
type OutputConfig struct {
	CoreSampleRate   int
	CoreChannels     int
	OutputSampleRate int
	OutputChannels   int
	SBRPresent       bool
	PSPresent        bool

	// Duration is the time one access unit occupies at the output. The LC
	// core always carries 1024 samples per access unit and SBR/PS keep that
	// count, so it is computed at the core sample rate: a 24 kHz core with a
	// 48 kHz output still lasts 1024/24000 seconds.
	Duration time.Duration
}

// OutputConfig derives the output-side view of a parsed config.
func (c MPEG4AudioConfig) OutputConfig() OutputConfig {
	return OutputConfig{
		CoreSampleRate:   c.CoreSampleRate,
		CoreChannels:     c.CoreChannels,
		OutputSampleRate: c.OutputSampleRate,
		OutputChannels:   c.OutputChannels,
		SBRPresent:       c.SBRPresent,
		PSPresent:        c.PSPresent,
		Duration:         OutputPacketDuration(c),
	}
}

// syncExtensionType (0x2b7) marks a standard backwards-compatible
// SBR/PS extension appended after the core GASpecificConfig.
const syncExtensionType = 0x2b7

// readFrequency reads the samplingFrequency syntax element: a 4-bit table
// index, or the escape value 0xf followed by a 24-bit explicit frequency.
// It returns the raw index/value, the resolved frequency and whether the
// explicit form was used.
func readFrequency(br *bits.Reader) (index uint, hz int, explicit bool, err error) {
	if index, err = br.ReadBits(4); err != nil {
		return
	}
	if index == 0xf {
		var v uint
		if v, err = br.ReadBits(24); err != nil {
			return
		}
		if v == 0 {
			err = fmt.Errorf("aac: explicit sampling frequency is zero")
			return
		}
		explicit = true
		hz = int(v)
		// Keep the writer convention: values outside the table stay >= 0xf
		// so writeSampleRateIndex emits the escape form again.
		index = v
		return
	}
	if int(index) >= len(sampleRateTable) {
		err = fmt.Errorf("aac: invalid sampling frequency index %d", index)
		return
	}
	hz = sampleRateTable[index]
	return
}

// writeFrequency writes the samplingFrequency syntax element. When
// forceExplicit is set (or the rate is missing from the table) it emits the
// 0xf escape followed by the 24-bit frequency.
func writeFrequency(bw *bits.Writer, hz int, forceExplicit bool) error {
	if !forceExplicit {
		for i, rate := range sampleRateTable {
			if rate == hz {
				return bw.WriteBits(uint(i), 4)
			}
		}
	}
	if hz <= 0 || hz > 0xffffff {
		return fmt.Errorf("aac: explicit sampling frequency %d out of 24-bit range", hz)
	}
	if err := bw.WriteBits(0xf, 4); err != nil {
		return err
	}
	return bw.WriteBits(uint(hz), 24)
}

func channelConfigForCount(channels int) (uint, error) {
	for i, layout := range chanConfigTable {
		if i > 0 && layout.Count() == channels {
			return uint(i), nil
		}
	}
	return 0, fmt.Errorf("aac: unsupported channel count %d", channels)
}

// isBitsEOF reports whether the bit reader ran out of input. A truncated
// sequence header fails while parsing its mandatory core fields; once the
// core is complete, EOF simply means there is no trailing extension.
func isBitsEOF(err error) bool {
	return errors.Is(err, io.EOF) || (err != nil && strings.Contains(err.Error(), "bits: EOF"))
}

// parseSyncExtension parses one standard 0x2b7 sync extension and, for SBR,
// an optional nested PS extension. It returns nil without changing anything
// when the config simply ends before any extension begins.
func parseSyncExtension(br *bits.Reader, sbr, ps *bool, outRate *int) error {
	syncType, err := br.ReadBits(11)
	if isBitsEOF(err) {
		return nil
	}
	if err != nil {
		return err
	}
	if syncType != syncExtensionType {
		return fmt.Errorf("aac: unknown sync extension type 0x%x", syncType)
	}
	extOT, err := readObjectType(br)
	if err != nil {
		return err
	}
	switch extOT {
	case AOT_SBR:
		var sbrPresent uint
		if sbrPresent, err = br.ReadBits(1); err != nil {
			return err
		}
		if sbrPresent == 0 {
			// SBR explicitly switched off. PS is only interpreted together
			// with an active SBR extension, so nothing more follows.
			return nil
		}
		var hz int
		if _, hz, _, err = readFrequency(br); err != nil {
			return err
		}
		*sbr = true
		*outRate = hz

		// Optional nested PS extension.
		nested, err2 := br.ReadBits(11)
		if isBitsEOF(err2) {
			return nil
		}
		if err2 != nil {
			return err2
		}
		if nested != syncExtensionType {
			return fmt.Errorf("aac: unknown nested sync extension type 0x%x", nested)
		}
		nestedOT, err2 := readObjectType(br)
		if err2 != nil {
			return err2
		}
		if nestedOT != AOT_PS {
			return fmt.Errorf("aac: unsupported nested extension object type %d", nestedOT)
		}
		var psPresent uint
		if psPresent, err2 = br.ReadBits(1); err2 != nil {
			return err2
		}
		if psPresent == 1 {
			*ps = true
		}
		return nil

	case AOT_PS:
		// A PS extension object implies SBR and PS are both active.
		var hz int
		if _, hz, _, err = readFrequency(br); err != nil {
			return err
		}
		*sbr = true
		*ps = true
		*outRate = hz
		return nil

	default:
		return fmt.Errorf("aac: unsupported extension audio object type %d", extOT)
	}
}

// ParseAudioSpecificConfig parses an FLV AAC sequence header payload.
//
// It supports plain AAC-LC, explicit outer SBR (object type 5) / PS
// (object type 29) signaling, and AAC-LC followed by a standard 0x2b7 sync
// extension. Frequencies may use either the table index or the 0xf escape
// plus a 24-bit explicit value. Compressed frames are never scanned for
// extensions: only the declared config is interpreted.
//
// Besides the core fields, the result distinguishes the core sample rate and
// channel count from the output sample rate and output channels after SBR/PS.
func ParseAudioSpecificConfig(data []byte) (cfg MPEG4AudioConfig, err error) {
	br := &bits.Reader{R: bytes.NewReader(data)}

	if cfg.ObjectType, err = readObjectType(br); err != nil {
		return
	}

	sbrPresent := false
	psPresent := false
	explicitSignaling := false
	outputRate := 0

	switch cfg.ObjectType {
	case AOT_AAC_LC:
	case AOT_SBR, AOT_PS:
		explicitSignaling = true
		sbrPresent = true
		if cfg.ObjectType == AOT_PS {
			psPresent = true
		}
		// Extension (output) sampling frequency, then the core object.
		if _, outputRate, _, err = readFrequency(br); err != nil {
			return
		}
		// Initial channelConfiguration; the authoritative core value is read
		// again after the core object type.
		if _, err = br.ReadBits(4); err != nil {
			return
		}
		var coreOT uint
		if coreOT, err = readObjectType(br); err != nil {
			return
		}
		if coreOT != AOT_AAC_LC {
			err = fmt.Errorf("aac: unsupported core object type %d under SBR/PS", coreOT)
			return
		}
		cfg.ObjectType = coreOT
	default:
		err = fmt.Errorf("aac: unsupported audio object type %d", cfg.ObjectType)
		return
	}

	// Core sampling frequency and channel configuration.
	var explicitRate bool
	if cfg.SampleRateIndex, cfg.SampleRate, explicitRate, err = readFrequency(br); err != nil {
		return
	}
	cfg.ExplicitSampleRate = explicitRate

	if cfg.ChannelConfig, err = br.ReadBits(4); err != nil {
		return
	}
	if cfg.ChannelConfig == 0 || int(cfg.ChannelConfig) >= len(chanConfigTable) {
		err = fmt.Errorf("aac: invalid channel configuration %d", cfg.ChannelConfig)
		return
	}
	cfg.ChannelLayout = chanConfigTable[cfg.ChannelConfig]

	// GASpecificConfig. This batch of streams always uses 1024-sample LC
	// access units, so frameLengthFlag must be zero.
	var frameLengthFlag uint
	if frameLengthFlag, err = br.ReadBits(1); err != nil {
		return
	}
	if frameLengthFlag != 0 {
		err = fmt.Errorf("aac: non-1024 sample frame length is not supported")
		return
	}
	var dependsOnCoreCoder uint
	if dependsOnCoreCoder, err = br.ReadBits(1); err != nil {
		return
	}
	if dependsOnCoreCoder == 1 {
		if _, err = br.ReadBits(14); err != nil {
			return
		}
	}
	if _, err = br.ReadBits(1); err != nil { // extensionFlag
		return
	}

	if !explicitSignaling {
		if err = parseSyncExtension(br, &sbrPresent, &psPresent, &outputRate); err != nil {
			return
		}
	}

	cfg.CoreSampleRate = cfg.SampleRate
	cfg.CoreChannels = cfg.ChannelLayout.Count()
	cfg.SBRPresent = sbrPresent
	cfg.PSPresent = psPresent

	if sbrPresent {
		if outputRate == 0 {
			err = fmt.Errorf("aac: SBR signaled without extension sampling frequency")
			return
		}
		cfg.OutputSampleRate = outputRate
	} else {
		cfg.OutputSampleRate = cfg.CoreSampleRate
	}
	cfg.OutputChannels = cfg.CoreChannels
	// PS turns a mono core into stereo output, and only counts while the
	// accompanying SBR extension is actually active.
	if sbrPresent && psPresent && cfg.CoreChannels == 1 {
		cfg.OutputChannels = 2
	}
	return
}

// AudioSpecificConfigBuilder assembles sequence header payloads for the
// supported signaling forms.
type AudioSpecificConfigBuilder struct {
	CoreSampleRate   int
	CoreChannels     int
	SBRPresent       bool
	PSPresent        bool
	OutputSampleRate int

	// ExplicitSignaling emits outer object type SBR(5)/PS(29); otherwise any
	// extension is appended as a 0x2b7 sync extension behind an LC header.
	ExplicitSignaling bool
	// ExplicitFrequency encodes frequencies as 0xf plus a 24-bit value.
	ExplicitFrequency bool
	// SBRDisabled emits a sync extension carrying sbrPresentFlag=0, showing
	// that a previously active extension has been switched off.
	SBRDisabled bool
}

// Build renders the AudioSpecificConfig bytes.
func (b AudioSpecificConfigBuilder) Build() ([]byte, error) {
	if b.CoreSampleRate <= 0 {
		return nil, fmt.Errorf("aac: builder needs a positive core sample rate")
	}
	chanCfg, err := channelConfigForCount(b.CoreChannels)
	if err != nil {
		return nil, err
	}
	if b.PSPresent && !b.SBRPresent {
		return nil, fmt.Errorf("aac: PS requires an active SBR extension")
	}
	if b.SBRDisabled && (b.SBRPresent || b.PSPresent || b.ExplicitSignaling) {
		return nil, fmt.Errorf("aac: disabled SBR tail cannot be combined with active extensions")
	}
	if b.SBRPresent && b.OutputSampleRate <= 0 {
		return nil, fmt.Errorf("aac: SBR needs an output sample rate")
	}

	var buf bytes.Buffer
	bw := &bits.Writer{W: &buf}

	if b.ExplicitSignaling && b.SBRPresent {
		if b.PSPresent {
			if err = writeObjectType(bw, AOT_PS); err != nil {
				return nil, err
			}
		} else {
			if err = writeObjectType(bw, AOT_SBR); err != nil {
				return nil, err
			}
		}
		if err = writeFrequency(bw, b.OutputSampleRate, b.ExplicitFrequency); err != nil {
			return nil, err
		}
		// Initial channelConfiguration; PS output is stereo.
		initialChan := chanCfg
		if b.PSPresent {
			initialChan = 2
		}
		if err = bw.WriteBits(initialChan, 4); err != nil {
			return nil, err
		}
		if err = writeObjectType(bw, AOT_AAC_LC); err != nil {
			return nil, err
		}
		if err = writeFrequency(bw, b.CoreSampleRate, b.ExplicitFrequency); err != nil {
			return nil, err
		}
		if err = bw.WriteBits(chanCfg, 4); err != nil {
			return nil, err
		}
	} else {
		if err = writeObjectType(bw, AOT_AAC_LC); err != nil {
			return nil, err
		}
		if err = writeFrequency(bw, b.CoreSampleRate, b.ExplicitFrequency); err != nil {
			return nil, err
		}
		if err = bw.WriteBits(chanCfg, 4); err != nil {
			return nil, err
		}
	}

	// GASpecificConfig: frameLengthFlag=0, dependsOnCoreCoder=0,
	// extensionFlag=0 (1024-sample LC core).
	if err = bw.WriteBits(0, 1); err != nil {
		return nil, err
	}
	if err = bw.WriteBits(0, 1); err != nil {
		return nil, err
	}
	if err = bw.WriteBits(0, 1); err != nil {
		return nil, err
	}

	if !b.ExplicitSignaling && (b.SBRPresent || b.SBRDisabled) {
		if err = bw.WriteBits(syncExtensionType, 11); err != nil {
			return nil, err
		}
		if err = writeObjectType(bw, AOT_SBR); err != nil {
			return nil, err
		}
		if b.SBRDisabled {
			if err = bw.WriteBits(0, 1); err != nil { // sbrPresentFlag = 0
				return nil, err
			}
		} else {
			if err = bw.WriteBits(1, 1); err != nil { // sbrPresentFlag = 1
				return nil, err
			}
			if err = writeFrequency(bw, b.OutputSampleRate, b.ExplicitFrequency); err != nil {
				return nil, err
			}
			if b.PSPresent {
				if err = bw.WriteBits(syncExtensionType, 11); err != nil {
					return nil, err
				}
				if err = writeObjectType(bw, AOT_PS); err != nil {
					return nil, err
				}
				if err = bw.WriteBits(1, 1); err != nil { // psPresentFlag = 1
					return nil, err
				}
			}
		}
	}

	if err = bw.FlushBits(); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}
