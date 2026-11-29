// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package codecs

import (
	"encoding/binary"
	"errors"
	"fmt"

	"github.com/pion/rtp"
)

const (
	maxAccessUnitBytes      = 1 << 20
	annexbNALUStartCodeSize = 4
)

var (
	errH264EmptyAccessUnit    = errors.New("h264: empty access unit")
	errH264MissingAUD         = errors.New("h264: access unit does not start with an AUD")
	errH264MultipleAUD        = errors.New("h264: access unit contains more than one AUD")
	errH264AUDInSTAPA         = errors.New("h264: AUD inside STAP-A is not allowed")
	errH264MarkerMissing      = errors.New("h264: access unit is missing its trailing marker")
	errH264MarkerNotLast      = errors.New("h264: marker is not on the last packet")
	errH264SequenceGap        = errors.New("h264: access unit packet sequence is not contiguous")
	errH264DuplicateSequence  = errors.New("h264: duplicate sequence number in access unit")
	errH264MixedAccessUnit    = errors.New("h264: packets do not share SSRC, payload type and timestamp")
	errH264FragmentedAUD      = errors.New("h264: fragmented AUD is not allowed")
	errH264FUStartExpected    = errors.New("h264: FU-A does not start with a start fragment")
	errH264FUTypeMismatch     = errors.New("h264: FU-A fragments disagree on the NAL unit type")
	errH264FUInterrupted      = errors.New("h264: FU-A was interrupted by another NAL unit")
	errH264FUIncomplete       = errors.New("h264: FU-A is missing its end fragment")
	errH264EmptySTAPAItem     = errors.New("h264: STAP-A contains an empty NAL unit")
	errH264STAPABadNALType    = errors.New("h264: STAP-A contains an unsupported NAL unit type")
	errH264UnsupportedNALType = errors.New("h264: unsupported NAL unit type")
	errH264AccessUnitTooLarge = errors.New("h264: reconstructed access unit exceeds 1 MiB")
)

// isSingleAUDNALU reports whether payload is exactly one AUD NAL unit.
func isSingleAUDNALU(payload []byte) bool {
	return len(payload) > 0 && payload[0]&naluTypeBitmask == audNALUType
}

// checkSTAPA validates the aggregate structure of a STAP-A payload and returns
// the Annex-B size of the NAL units it carries. Every aggregated item must be
// complete, non-empty, a valid non-AUD NAL unit and not another aggregate.
func checkSTAPA(payload []byte) (int, error) {
	if len(payload) <= stapaHeaderSize {
		return 0, errH264EmptySTAPAItem
	}

	total := 0
	offset := stapaHeaderSize
	items := 0

	for offset < len(payload) {
		if len(payload)-offset < stapaNALULengthSize {
			return 0, fmt.Errorf("%w: STAP-A is truncated", errShortPacket)
		}

		size := int(binary.BigEndian.Uint16(payload[offset:]))
		offset += stapaNALULengthSize

		if size == 0 {
			return 0, errH264EmptySTAPAItem
		}
		if size > len(payload)-offset {
			return 0, fmt.Errorf("%w: STAP-A NAL unit is truncated", errShortPacket)
		}

		switch naluType := payload[offset] & naluTypeBitmask; {
		case naluType == audNALUType:
			return 0, errH264AUDInSTAPA
		case naluType == 0 || naluType >= stapaNALUType:
			return 0, fmt.Errorf("%w: STAP-A NAL type %d", errH264STAPABadNALType, naluType)
		}

		total += annexbNALUStartCodeSize + size
		offset += size
		items++
	}

	if items == 0 {
		return 0, errH264EmptySTAPAItem
	}

	return total, nil
}

// analyzeH264Payload validates the local structure of a single RTP payload and
// returns the number of Annex-B bytes the payload contributes to its access
// unit. It deliberately ignores neighbouring packets, so FU-A start/end
// continuity and access-unit level ordering are checked during assembly.
func analyzeH264Payload(payload []byte) (int, error) {
	if len(payload) == 0 {
		return 0, fmt.Errorf("%w: empty payload", errShortPacket)
	}

	switch naluType := payload[0] & naluTypeBitmask; {
	case naluType > 0 && naluType < stapaNALUType:
		return annexbNALUStartCodeSize + len(payload), nil

	case naluType == stapaNALUType:
		return checkSTAPA(payload)

	case naluType == fuaNALUType:
		if len(payload) < fuaHeaderSize {
			return 0, fmt.Errorf("%w: FU-A header", errShortPacket)
		}

		fragmentType := payload[1] & naluTypeBitmask
		switch {
		case fragmentType == 0:
			return 0, fmt.Errorf("%w: FU-A NAL type 0", errH264UnsupportedNALType)
		case fragmentType == audNALUType:
			return 0, errH264FragmentedAUD
		case fragmentType >= stapaNALUType:
			return 0, fmt.Errorf("%w: FU-A NAL type %d", errH264UnsupportedNALType, fragmentType)
		}

		fragment := len(payload) - fuaHeaderSize
		if payload[1]&fuStartBitmask != 0 {
			// A reconstructed NAL unit is one header byte plus one start code.
			return 1 + annexbNALUStartCodeSize + fragment, nil
		}

		return fragment, nil

	default:
		return 0, fmt.Errorf("%w: %d", errH264UnsupportedNALType, naluType)
	}
}

// validateAccessUnitPacket performs the local structure checks applied to a
// single datagram before it may join an access unit.
func validateAccessUnitPacket(packet *rtp.Packet) error {
	if packet == nil {
		return errNilPacket
	}

	_, err := analyzeH264Payload(packet.Payload)

	return err
}

// UnmarshalAccessUnit validates and depacketizes one complete H.264 access unit.
//
// The packets must be ordered by sequence number, start with exactly one AUD
// NAL unit, end with the single marker packet and carry contiguous sequence
// numbers. Single NAL units, STAP-A and FU-A are supported; interleaved mode
// and FU-B are not. The returned access unit is Annex-B encoded, or length
// prefixed when IsAVC is set.
//
// Unlike Unmarshal, this method keeps no state between calls and never touches
// the streaming FU-A buffer.
func (p *H264Packet) UnmarshalAccessUnit(packets []*rtp.Packet) ([]byte, error) { //nolint:cyclop,gocognit
	if len(packets) == 0 {
		return nil, errH264EmptyAccessUnit
	}

	first := packets[0]
	if err := validateAccessUnitPacket(first); err != nil {
		return nil, err
	}

	if !isSingleAUDNALU(first.Payload) {
		return nil, errH264MissingAUD
	}

	seenSequences := make(map[uint16]struct{}, len(packets))

	for i, packet := range packets {
		if err := validateAccessUnitPacket(packet); err != nil {
			return nil, err
		}

		if packet.SSRC != first.SSRC ||
			packet.PayloadType != first.PayloadType ||
			packet.Timestamp != first.Timestamp {
			return nil, errH264MixedAccessUnit
		}

		if _, ok := seenSequences[packet.SequenceNumber]; ok {
			return nil, errH264DuplicateSequence
		}
		seenSequences[packet.SequenceNumber] = struct{}{}

		if i > 0 && packet.SequenceNumber != packets[i-1].SequenceNumber+1 {
			return nil, errH264SequenceGap
		}

		if i < len(packets)-1 && packet.Marker {
			return nil, errH264MarkerNotLast
		}
	}

	if !packets[len(packets)-1].Marker {
		return nil, errH264MarkerMissing
	}

	result := make([]byte, 0, 4*len(packets))
	appendNALU := func(nalu []byte) error {
		result = p.doPackaging(result, nalu)
		if len(result) > maxAccessUnitBytes {
			return errH264AccessUnitTooLarge
		}

		return nil
	}

	totalSize := 0
	account := func(size int) error {
		totalSize += size
		if totalSize > maxAccessUnitBytes {
			return errH264AccessUnitTooLarge
		}

		return nil
	}

	fuActive := false
	var fuType, fuRefIDC byte

	var fuBuffer []byte

	for index, packet := range packets {
		payload := packet.Payload
		naluType := payload[0] & naluTypeBitmask

		if fuActive && naluType != fuaNALUType {
			return nil, errH264FUInterrupted
		}

		if naluType == fuaNALUType {
			start := payload[1]&fuStartBitmask != 0
			end := payload[1]&fuEndBitmask != 0
			fragmentType := payload[1] & naluTypeBitmask

			if !fuActive {
				if !start {
					return nil, errH264FUStartExpected
				}

				fuActive = true
				fuType = fragmentType
				fuRefIDC = payload[0] & naluRefIdcBitmask
				fuBuffer = append(fuBuffer[:0], payload[fuaHeaderSize:]...)
			} else {
				if start {
					return nil, errH264FUStartExpected
				}
				if fragmentType != fuType {
					return nil, errH264FUTypeMismatch
				}

				fuBuffer = append(fuBuffer, payload[fuaHeaderSize:]...)
			}

			if len(fuBuffer)+1 > maxAccessUnitBytes {
				return nil, errH264AccessUnitTooLarge
			}

			if end {
				nalu := make([]byte, 0, len(fuBuffer)+1)
				nalu = append(nalu, fuRefIDC|fuType)
				nalu = append(nalu, fuBuffer...)

				if err := account(len(nalu) + annexbNALUStartCodeSize); err != nil {
					return nil, err
				}
				if err := appendNALU(nalu); err != nil {
					return nil, err
				}

				fuActive = false
				fuBuffer = fuBuffer[:0]
			}

			continue
		}

		if naluType == stapaNALUType {
			size, err := checkSTAPA(payload)
			if err != nil {
				return nil, err
			}
			if err := account(size); err != nil {
				return nil, err
			}

			offset := stapaHeaderSize
			for offset < len(payload) {
				size = int(binary.BigEndian.Uint16(payload[offset:]))
				offset += stapaNALULengthSize

				if err := appendNALU(payload[offset : offset+size]); err != nil {
					return nil, err
				}

				offset += size
			}

			continue
		}

		switch {
		case naluType == 0 || naluType >= stapaNALUType:
			return nil, fmt.Errorf("%w: %d", errH264UnsupportedNALType, naluType)
		case naluType == audNALUType && index != 0:
			return nil, errH264MultipleAUD
		}

		if err := account(annexbNALUStartCodeSize + len(payload)); err != nil {
			return nil, err
		}
		if err := appendNALU(payload); err != nil {
			return nil, err
		}
	}

	if fuActive {
		return nil, errH264FUIncomplete
	}

	return result, nil
}
