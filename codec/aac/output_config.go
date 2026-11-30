package aac

import (
	"bytes"
	"fmt"
	"time"

	"github.com/notedit/rtmp/utils/bits"
)

// OutputConfig describes what a decoder renders after an AAC
// AudioSpecificConfig is applied. The AAC-LC core (which owns every access
// unit) is kept separate from the output produced by SBR/PS extensions.
type OutputConfig struct {
	// ObjectType is the audio object type declared by the config itself
	// (2 = AAC-LC, 5 = explicit SBR, 29 = explicit PS).
	ObjectType uint
	// CoreObjectType is the object type of the underlying AAC-LC layer.
	CoreObjectType uint

	// CoreSampleRate is the sample rate of the AAC-LC core. Packet
	// durations are always computed against this rate.
	CoreSampleRate int
	// CoreChannelLayout / CoreChannelConfig describe the core layer.
	CoreChannelLayout ChannelLayout
	CoreChannelConfig uint

	// SBREnabled reports whether a Spectral Band Replication extension is
	// active. When true, OutputSampleRate is the post-SBR rate.
	SBREnabled bool
	// OutputSampleRate is the rendered sample rate. It equals the core
	// rate unless SBR is enabled.
	OutputSampleRate int

	// PSEnabled reports whether a Parametric Stereo extension is active.
	// PS is only honored when a valid SBR extension is enabled.
	PSEnabled bool
	// OutputChannelLayout / OutputChannels describe the rendered output;
	// PS turns a mono core into stereo, otherwise they match the core.
	OutputChannelLayout ChannelLayout
	OutputChannels      int

	// ExtensionPresent marks a standard sync extension (id 0x2b7)
	// appended to an AAC-LC tail.
	ExtensionPresent bool
}

// CoreChannels is the number of channels in the AAC-LC core layer.
func (c OutputConfig) CoreChannels() int {
	return c.CoreChannelLayout.Count()
}

// SamplesPerAccessUnit is 1024 for the AAC-LC cores handled here.
const SamplesPerAccessUnit = 1024

// PacketDuration is the time occupied by one raw AAC access unit. The core
// encodes 1024 samples per access unit, so the duration comes from the core
// sample rate even when SBR raises the output sample rate: a 24 kHz core
// rendered at 48 kHz still lasts 1024/24000 seconds.
func (c OutputConfig) PacketDuration() time.Duration {
	if c.CoreSampleRate <= 0 {
		return 0
	}
	return time.Duration(SamplesPerAccessUnit) * time.Second / time.Duration(c.CoreSampleRate)
}

// syncExtensionType is the standard AudioSpecificConfig sync extension id
// (ISO/IEC 14496-3, id_syn_ele = 0x2b7).
const syncExtensionType = 0x2b7

// AOTParametricStereo is the MPEG-4 Parametric Stereo audio object type
// (ISO/IEC 14496-3). The legacy AOT_PS constant in this package predates the
// contiguous numbering and holds 44, so the standard value is named here;
// AOT_SBR (5) already matches the standard.
const AOTParametricStereo uint = 29

func rateFromIndex(index uint) (int, error) {
	if int(index) < len(sampleRateTable) {
		return sampleRateTable[index], nil
	}
	return 0, fmt.Errorf("aac: invalid sample rate index %d", index)
}

func layoutFromConfig(channelConfig uint) (ChannelLayout, error) {
	if int(channelConfig) < len(chanConfigTable) {
		return chanConfigTable[channelConfig], nil
	}
	return 0, fmt.Errorf("aac: invalid channel config %d", channelConfig)
}

// readRate decodes a sampling-frequency field: a table index, or the 0xf
// escape followed by a 24-bit explicit sample rate. It also reports the
// number of bits consumed.
func readRate(r *bits.Reader) (rate int, n int, err error) {
	var index uint
	if index, err = r.ReadBits(4); err != nil {
		return
	}
	n = 4
	if index == 0xf {
		var explicit uint
		if explicit, err = r.ReadBits(24); err != nil {
			return
		}
		if explicit == 0 {
			return 0, n, fmt.Errorf("aac: explicit sample rate is zero")
		}
		return int(explicit), n + 24, nil
	}
	rate, err = rateFromIndex(index)
	return
}

// readGASpecificConfig consumes the GASpecificConfig of an AAC-LC layer
// (frameLengthFlag, dependsOnCoreCoder, extensionFlag). Only the 1024-sample
// form (frameLengthFlag == 0) is supported.
func readGASpecificConfig(r *bits.Reader) (n int, err error) {
	n = 3
	frameLengthFlag, err := r.ReadBits(1)
	if err != nil {
		return 0, err
	}
	if frameLengthFlag != 0 {
		return 0, fmt.Errorf("aac: frameLengthFlag %d unsupported (only 1024-sample cores)", frameLengthFlag)
	}
	dependsOnCoreCoder, err := r.ReadBits(1)
	if err != nil {
		return 0, err
	}
	if dependsOnCoreCoder == 1 {
		if _, err = r.ReadBits(14); err != nil { // coreCoderDelay
			return 0, err
		}
		n += 14
	}
	if _, err := r.ReadBits(1); err != nil { // extensionFlag
		return 0, err
	}
	return n, nil
}

// readRemainingAligned skips padding to the next byte boundary and drains
// every unconsumed byte. A sync extension starts byte-aligned.
func readRemainingAligned(r *bits.Reader, consumedBits int) []byte {
	if pad := consumedBits % 8; pad != 0 {
		if _, err := r.ReadBits(8 - pad); err != nil {
			return nil
		}
	}
	var out []byte
	for {
		b, err := r.ReadBits(8)
		if err != nil {
			return out
		}
		out = append(out, byte(b))
	}
}

// finalize fills the output fields that equal the core when no extension
// changes them.
func finalize(cfg *OutputConfig) {
	if cfg.OutputSampleRate == 0 {
		cfg.OutputSampleRate = cfg.CoreSampleRate
	}
	if cfg.OutputChannelLayout == 0 {
		cfg.OutputChannelLayout = cfg.CoreChannelLayout
		cfg.OutputChannels = cfg.CoreChannels()
	}
}

// ParseOutputConfig parses an FLV/RTMP AAC sequence header payload (the
// AudioSpecificConfig, without FLV audio header bytes) into an OutputConfig.
// It supports:
//   - plain AAC-LC,
//   - explicit SBR (object type 5) and PS (object type 29) objects,
//   - an AAC-LC config followed by the standard sync extension (0x2b7).
//
// Sample rates may be table indices or the 0xf escape plus a 24-bit explicit
// value. Compressed frames are never scanned for hidden extensions: only the
// declared config and its standard sync extension are interpreted.
func ParseOutputConfig(data []byte) (cfg OutputConfig, err error) {
	if len(data) == 0 {
		return cfg, fmt.Errorf("aac: empty audio specific config")
	}
	r := &bits.Reader{R: bytes.NewReader(data)}

	if cfg.ObjectType, err = readObjectType(r); err != nil {
		return
	}
	consumed := objectTypeBits(cfg.ObjectType)

	headRate, rateBits, err := readRate(r)
	if err != nil {
		return cfg, err
	}
	consumed += rateBits

	if cfg.CoreChannelConfig, err = r.ReadBits(4); err != nil {
		return
	}
	consumed += 4
	if cfg.CoreChannelLayout, err = layoutFromConfig(cfg.CoreChannelConfig); err != nil {
		return
	}

	switch cfg.ObjectType {
	case AOT_AAC_LC:
		cfg.CoreObjectType = AOT_AAC_LC
		cfg.CoreSampleRate = headRate
		var gaBits int
		if gaBits, err = readGASpecificConfig(r); err != nil {
			return
		}
		consumed += gaBits
		if err = parseSyncExtension(readRemainingAligned(r, consumed), &cfg); err != nil {
			return
		}

	case AOT_SBR, AOTParametricStereo:
		// For the hierarchical form the leading rate/channel fields are
		// placeholders; the real core values arrive after the extension
		// signaling.
		if err = parseExplicitExtension(r, &cfg); err != nil {
			return
		}

	default:
		return cfg, fmt.Errorf("aac: unsupported audio object type %d", cfg.ObjectType)
	}

	finalize(&cfg)
	return cfg, nil
}

// parseExplicitExtension handles the hierarchical form where the config
// starts with object type 5 (SBR) or 29 (PS): extension sampling rate, an
// extension channel configuration for PS, and then the nested AAC-LC core
// config.
func parseExplicitExtension(r *bits.Reader, cfg *OutputConfig) error {
	extRate, _, err := readRate(r)
	if err != nil {
		return err
	}

	if cfg.ObjectType == AOTParametricStereo {
		extChannelConfig, err := r.ReadBits(4)
		if err != nil {
			return err
		}
		// PS upgrades a mono core to a stereo output.
		if cfg.CoreChannelConfig != 1 || extChannelConfig != 2 {
			return fmt.Errorf("aac: PS requires mono core and stereo extension channel config, got core=%d ext=%d",
				cfg.CoreChannelConfig, extChannelConfig)
		}
	}

	coreObjectType, err := readObjectType(r)
	if err != nil {
		return err
	}
	if coreObjectType != AOT_AAC_LC {
		return fmt.Errorf("aac: unsupported core object type %d under SBR/PS", coreObjectType)
	}
	cfg.CoreObjectType = coreObjectType

	coreRate, _, err := readRate(r)
	if err != nil {
		return err
	}
	cfg.CoreSampleRate = coreRate
	coreChannelConfig, err := r.ReadBits(4)
	if err != nil {
		return err
	}
	cfg.CoreChannelConfig = coreChannelConfig
	if cfg.CoreChannelLayout, err = layoutFromConfig(coreChannelConfig); err != nil {
		return err
	}
	if _, err = readGASpecificConfig(r); err != nil {
		return err
	}

	cfg.SBREnabled = true
	cfg.OutputSampleRate = extRate
	if cfg.ObjectType == AOTParametricStereo {
		cfg.PSEnabled = true
		cfg.OutputChannelLayout = CH_STEREO
		cfg.OutputChannels = 2
	}
	return nil
}

// parseSyncExtension handles a standard sync extension appended to an LC
// config. No trailing bytes means a plain LC config; a truncated or unknown
// extension is reported instead of being guessed at.
func parseSyncExtension(tail []byte, cfg *OutputConfig) error {
	if len(tail) == 0 {
		return nil
	}
	r := &bits.Reader{R: bytes.NewReader(tail)}

	syncType, err := r.ReadBits(11)
	if err != nil {
		return fmt.Errorf("aac: truncated sync extension: %v", err)
	}
	if syncType != syncExtensionType {
		return fmt.Errorf("aac: unknown sync extension type 0x%x", syncType)
	}
	extObjectType, err := readObjectType(r)
	if err != nil {
		return fmt.Errorf("aac: truncated sync extension object type: %v", err)
	}
	if extObjectType != AOT_SBR {
		return fmt.Errorf("aac: unsupported sync extension object type %d", extObjectType)
	}

	cfg.ExtensionPresent = true

	sbrPresentFlag, err := r.ReadBits(1)
	if err != nil {
		return fmt.Errorf("aac: truncated sbrPresentFlag: %v", err)
	}
	if sbrPresentFlag == 0 {
		// Extension explicitly turned off: the LC core stays the output.
		return nil
	}

	extRate, _, err := readRate(r)
	if err != nil {
		return err
	}
	extChannelConfig, err := r.ReadBits(4)
	if err != nil {
		return err
	}
	if _, err = layoutFromConfig(extChannelConfig); err != nil {
		return err
	}

	cfg.SBREnabled = true
	cfg.OutputSampleRate = extRate

	switch {
	case cfg.CoreChannelConfig == 1 && extChannelConfig == 2:
		// HE-AAC v2 backward-compatible signaling: SBR is active and PS
		// renders the mono core as stereo.
		cfg.PSEnabled = true
		cfg.OutputChannelLayout = CH_STEREO
		cfg.OutputChannels = 2
	case extChannelConfig == cfg.CoreChannelConfig:
		// SBR only: the channel count is unchanged.
	default:
		return fmt.Errorf("aac: sync extension channel config %d incompatible with core %d",
			extChannelConfig, cfg.CoreChannelConfig)
	}
	return nil
}

// objectTypeBits reports the wire size of an encoded object type.
func objectTypeBits(objectType uint) int {
	if objectType >= 32 {
		return 11
	}
	return 5
}

// WriteOutputConfig serializes an OutputConfig back into an
// AudioSpecificConfig byte sequence. The wire shape follows the flags:
//   - plain LC when no extension is present,
//   - LC plus a 0x2b7 sync extension when ExtensionPresent is set,
//   - hierarchical explicit SBR/PS object type otherwise.
func WriteOutputConfig(cfg OutputConfig) (data []byte, err error) {
	var buf bytes.Buffer
	w := &bits.Writer{W: &buf}

	if cfg.CoreObjectType == 0 {
		cfg.CoreObjectType = AOT_AAC_LC
	}
	if cfg.CoreObjectType != AOT_AAC_LC {
		return nil, fmt.Errorf("aac: cannot serialize core object type %d", cfg.CoreObjectType)
	}
	if cfg.PSEnabled && !cfg.SBREnabled {
		return nil, fmt.Errorf("aac: PS requires SBR to be enabled")
	}

	if cfg.ExtensionPresent {
		if err = writeLCHead(w, cfg); err != nil {
			return
		}
		if err = w.FlushBits(); err != nil { // sync extension is byte aligned
			return
		}
		if err = w.WriteBits(syncExtensionType, 11); err != nil {
			return
		}
		if err = writeObjectType(w, AOT_SBR); err != nil {
			return
		}
		if err = w.WriteBits(boolBit(cfg.SBREnabled), 1); err != nil { // sbrPresentFlag
			return
		}
		if cfg.SBREnabled {
			if err = writeRate(w, cfg.OutputSampleRate); err != nil {
				return
			}
			extChannelConfig := cfg.CoreChannelConfig
			if cfg.PSEnabled {
				extChannelConfig = 2
			}
			if err = w.WriteBits(extChannelConfig, 4); err != nil {
				return
			}
		}
		if err = w.FlushBits(); err != nil {
			return
		}
		return buf.Bytes(), nil
	}

	if !cfg.SBREnabled {
		if err = writeLCHead(w, cfg); err != nil {
			return
		}
		if err = w.FlushBits(); err != nil {
			return
		}
		return buf.Bytes(), nil
	}

	// Hierarchical explicit signaling.
	objectType := uint(AOT_SBR)
	if cfg.PSEnabled {
		objectType = AOTParametricStereo
	}
	if err = writeObjectType(w, objectType); err != nil {
		return
	}
	// Leading rate/channel placeholders carry the core values, matching
	// common encoders; parsers derive the real values from the fields below.
	if err = writeRate(w, cfg.CoreSampleRate); err != nil { // placeholder rate
		return
	}
	if err = w.WriteBits(cfg.CoreChannelConfig, 4); err != nil { // placeholder channels
		return
	}
	if err = writeRate(w, cfg.OutputSampleRate); err != nil { // extension rate
		return
	}
	if objectType == AOTParametricStereo {
		if err = w.WriteBits(2, 4); err != nil { // extensionChannelConfiguration: stereo
			return
		}
	}
	if err = writeObjectType(w, AOT_AAC_LC); err != nil {
		return
	}
	if err = writeRate(w, cfg.CoreSampleRate); err != nil {
		return
	}
	if err = w.WriteBits(cfg.CoreChannelConfig, 4); err != nil {
		return
	}
	if err = writeGASpecificConfig(w); err != nil {
		return
	}
	if err = w.FlushBits(); err != nil {
		return
	}
	return buf.Bytes(), nil
}

// writeLCHead writes the leading AAC-LC AudioSpecificConfig fields.
func writeLCHead(w *bits.Writer, cfg OutputConfig) error {
	if err := writeObjectType(w, AOT_AAC_LC); err != nil {
		return err
	}
	if err := writeRate(w, cfg.CoreSampleRate); err != nil {
		return err
	}
	if err := w.WriteBits(cfg.CoreChannelConfig, 4); err != nil {
		return err
	}
	return writeGASpecificConfig(w)
}

func boolBit(v bool) uint {
	if v {
		return 1
	}
	return 0
}

// writeRate writes a sample rate as a table index when listed, otherwise as
// the 0xf escape plus a 24-bit explicit value.
func writeRate(w *bits.Writer, rate int) error {
	for i, t := range sampleRateTable {
		if t == rate {
			return w.WriteBits(uint(i), 4)
		}
	}
	if rate <= 0 || rate > 0xffffff {
		return fmt.Errorf("aac: explicit sample rate %d out of range", rate)
	}
	if err := w.WriteBits(0xf, 4); err != nil {
		return err
	}
	return w.WriteBits(uint(rate), 24)
}

func writeGASpecificConfig(w *bits.Writer) error {
	if err := w.WriteBits(0, 1); err != nil { // frameLengthFlag: 1024 samples
		return err
	}
	if err := w.WriteBits(0, 1); err != nil { // dependsOnCoreCoder
		return err
	}
	return w.WriteBits(0, 1) // extensionFlag
}

// OutputConfigFromBytes parses an AudioSpecificConfig payload.
func OutputConfigFromBytes(b []byte) (cfg OutputConfig, err error) {
	return ParseOutputConfig(b)
}
