// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2023 mochi-mqtt, mochi-co
// SPDX-FileContributor: mochi-co

package packets

import "fmt"

// maxFixedHeaderLen is the longest possible fixed header: one byte for the
// packet type and flags, and up to four bytes for the remaining length.
const maxFixedHeaderLen = 5

// StreamDecoder decodes MQTT control packets from a byte stream which arrives
// in pieces of any size, such as the reads from a client connection. The
// packets returned by successive calls to Feed are the same as those which
// would be decoded if the whole stream had been passed to Feed at once.
type StreamDecoder struct {
	// ProtocolVersion is the protocol version used to decode packets. It is
	// updated whenever a CONNECT packet is decoded.
	ProtocolVersion byte

	// MaximumPacketSize, if non-zero, is the largest packet accepted,
	// including the fixed header.
	MaximumPacketSize uint32

	hdr     [maxFixedHeaderLen]byte // fixed header bytes received so far
	hdrLen  int                     // number of fixed header bytes received
	fh      FixedHeader             // fixed header of the packet being assembled
	length  uint32                  // remaining length accumulated so far
	shift   uint32                  // bit position of the next remaining length byte
	hdrDone bool                    // the fixed header is complete

	pkt []byte // the packet being assembled, allocated to its exact final size
}

// Feed appends p to the stream and returns every packet completed by it. The
// decoder does not retain p. If a malformed packet is found, the packets
// decoded before it are returned along with the error.
func (d *StreamDecoder) Feed(p []byte) ([]Packet, error) {
	var out []Packet
	for len(p) > 0 {
		if !d.hdrDone {
			n, err := d.scanHeader(p)
			p = p[n:]
			if err != nil {
				return out, err
			}

			if !d.hdrDone {
				break // the rest of the header is yet to arrive
			}

			// The size of the whole packet is known once its fixed header is
			// complete, so the packet buffer is allocated once, exactly, and
			// filled as the remaining data arrives - no interim copies and no
			// growth reallocations, however the stream is chunked.
			total := d.hdrLen + d.fh.Remaining
			d.pkt = make([]byte, d.hdrLen, total)
			copy(d.pkt, d.hdr[:d.hdrLen])
		}

		n := min(cap(d.pkt)-len(d.pkt), len(p))
		d.pkt = append(d.pkt, p[:n]...)
		p = p[n:]
		if len(d.pkt) < cap(d.pkt) {
			break // the rest of the packet is yet to arrive
		}

		// The decoded packet keeps references into the bytes it was decoded
		// from, so it takes over ownership of the buffer; the buffer is
		// exactly this packet's bytes and is never reused for anything else.
		pk := Packet{FixedHeader: d.fh, ProtocolVersion: d.ProtocolVersion}
		if err := pk.DecodeBody(d.pkt[d.hdrLen:]); err != nil {
			return out, err
		}

		if pk.FixedHeader.Type == Connect {
			d.ProtocolVersion = pk.ProtocolVersion
		}

		out = append(out, pk)
		d.resetHeader()
	}

	return out, nil
}

// Buffered returns the number of bytes held for packets which are not complete.
func (d *StreamDecoder) Buffered() int {
	if d.hdrDone {
		return len(d.pkt)
	}
	return d.hdrLen
}

// scanHeader consumes bytes from p towards the fixed header of the next
// packet and returns the number of bytes consumed. The header may already be
// partially scanned by an earlier call; d.hdrDone reports completion.
func (d *StreamDecoder) scanHeader(p []byte) (int, error) {
	var n int
	if d.hdrLen == 0 {
		if err := d.fh.Decode(p[0]); err != nil {
			return 0, err
		}

		d.hdr[0] = p[0]
		d.hdrLen = 1
		n = 1
	}

	for n < len(p) && d.hdrLen < maxFixedHeaderLen {
		eb := p[n]
		n++
		d.hdr[d.hdrLen] = eb
		d.hdrLen++

		d.length |= uint32(eb&127) << d.shift
		if d.length > 268435455 {
			return n, ErrMalformedVariableByteInteger
		}

		if eb&128 == 0 {
			d.fh.Remaining = int(d.length)
			if d.MaximumPacketSize > 0 && uint32(d.fh.Remaining+1) > d.MaximumPacketSize {
				return n, ErrPacketTooLarge // [MQTT-3.2.2-15]
			}

			d.hdrDone = true
			return n, nil
		}

		d.shift += 7
	}

	if d.hdrLen == maxFixedHeaderLen && !d.hdrDone {
		// The remaining length is four bytes at most [MQTT-1.5.5-3].
		return n, ErrMalformedVariableByteInteger
	}

	return n, nil
}

func (d *StreamDecoder) resetHeader() {
	d.fh = FixedHeader{}
	d.hdrLen = 0
	d.length = 0
	d.shift = 0
	d.hdrDone = false
	d.pkt = nil
}

// DecodeBody decodes the variable header and payload of the packet from buf,
// according to the packet type of its fixed header.
func (pk *Packet) DecodeBody(buf []byte) error {
	switch pk.FixedHeader.Type {
	case Connect:
		return pk.ConnectDecode(buf)
	case Disconnect:
		return pk.DisconnectDecode(buf)
	case Connack:
		return pk.ConnackDecode(buf)
	case Publish:
		return pk.PublishDecode(buf)
	case Puback:
		return pk.PubackDecode(buf)
	case Pubrec:
		return pk.PubrecDecode(buf)
	case Pubrel:
		return pk.PubrelDecode(buf)
	case Pubcomp:
		return pk.PubcompDecode(buf)
	case Subscribe:
		return pk.SubscribeDecode(buf)
	case Suback:
		return pk.SubackDecode(buf)
	case Unsubscribe:
		return pk.UnsubscribeDecode(buf)
	case Unsuback:
		return pk.UnsubackDecode(buf)
	case Pingreq, Pingresp:
		return nil
	case Auth:
		return pk.AuthDecode(buf)
	default:
		return fmt.Errorf("invalid packet type; %v", pk.FixedHeader.Type)
	}
}
