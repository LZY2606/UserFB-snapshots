// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2023 mochi-mqtt, mochi-co
// SPDX-FileContributor: mochi-co

package packets

import "fmt"

// streamRetainLimit is the largest buffer a StreamDecoder keeps between calls.
// Connections are long lived and mostly idle, so a buffer grown for one large
// publish should not stay pinned to the connection afterwards.
const streamRetainLimit = 64 * 1024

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

	buf  []byte // received bytes which have not been consumed yet
	head int    // offset in buf of the packet currently being assembled
	scan int    // offset in buf of the next fixed header byte to examine

	fh      FixedHeader // fixed header of the packet being assembled
	hdrLen  int         // number of fixed header bytes scanned so far
	length  uint32      // remaining length accumulated so far
	shift   uint32      // bit position of the next remaining length byte
	hdrDone bool        // the fixed header is complete
}

// Feed appends p to the stream and returns every packet completed by it. The
// decoder does not retain p. If a malformed packet is found, the packets
// decoded before it are returned along with the error.
func (d *StreamDecoder) Feed(p []byte) ([]Packet, error) {
	d.buf = append(d.buf, p...)

	var out []Packet
	var err error
	version := d.ProtocolVersion
	for {
		if !d.hdrDone {
			var ok bool
			ok, err = d.scanHeader()
			if err != nil || !ok {
				break
			}
		}

		start := d.head + d.hdrLen
		end := start + d.fh.Remaining
		if end > len(d.buf) {
			break
		}

		pk := Packet{FixedHeader: d.fh, ProtocolVersion: version}

		// Decode from a private copy of the packet bytes: decoded packets keep
		// references into the bytes they were decoded from, and buf is reused
		// for the bytes which follow.
		px := append([]byte{}, d.buf[start:end]...)
		err = pk.DecodeBody(px)
		if err != nil {
			break
		}

		if pk.FixedHeader.Type == Connect {
			d.ProtocolVersion = pk.ProtocolVersion
		}

		out = append(out, pk)
		d.head = end
		d.resetHeader()
	}

	d.compact()
	return out, err
}

// Buffered returns the number of bytes held for packets which are not complete.
func (d *StreamDecoder) Buffered() int {
	return len(d.buf) - d.head
}

// scanHeader advances through the fixed header of the next packet. It returns
// true once the header is complete.
func (d *StreamDecoder) scanHeader() (bool, error) {
	if d.hdrLen == 0 {
		if d.head >= len(d.buf) {
			return false, nil
		}

		if err := d.fh.Decode(d.buf[d.head]); err != nil {
			return false, err
		}

		d.hdrLen = 1
		d.scan = d.head + 1
	}

	for d.scan < len(d.buf) {
		eb := d.buf[d.scan]
		d.scan++
		d.hdrLen++

		d.length |= uint32(eb&127) << d.shift
		if d.length > 268435455 || d.hdrLen > 5 {
			return false, ErrMalformedVariableByteInteger
		}

		if eb&128 == 0 {
			d.fh.Remaining = int(d.length)
			if d.MaximumPacketSize > 0 && uint32(d.fh.Remaining+1) > d.MaximumPacketSize {
				return false, ErrPacketTooLarge // [MQTT-3.2.2-15]
			}

			d.hdrDone = true
			return true, nil
		}

		d.shift += 7
	}

	return false, nil
}

func (d *StreamDecoder) resetHeader() {
	d.fh = FixedHeader{}
	d.hdrLen = 0
	d.length = 0
	d.shift = 0
	d.hdrDone = false
}

// compact drops the bytes of packets which have already been returned.
func (d *StreamDecoder) compact() {
	if d.head == 0 {
		return
	}

	if cap(d.buf) > streamRetainLimit {
		// Release the large buffer and keep only the unconsumed tail.
		d.buf = append(make([]byte, 0, streamRetainLimit/4), d.buf[d.head:]...)
		d.head = 0
		return
	}

	n := copy(d.buf, d.buf[d.head:])
	d.buf = d.buf[:n]
	d.scan -= d.head
	d.head = 0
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
