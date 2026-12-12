package netlink

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"

	"github.com/google/go-cmp/cmp"
)

// TestAttributeDecoderMalformed ensures that malformed and truncated attribute
// buffers never panic and always surface an error rather than silently
// accepting a bad attribute as good.
func TestAttributeDecoderMalformed(t *testing.T) {
	tests := []struct {
		name string
		b    []byte
	}{
		{
			name: "short header",
			b:    []byte{0x04, 0x00, 0x01},
		},
		{
			name: "zero length with type",
			b: []byte{
				0x00, 0x00,
				0x01, 0x00,
			},
		},
		{
			name: "length below header",
			b: []byte{
				0x03, 0x00,
				0x01, 0x00,
			},
		},
		{
			name: "length one",
			b:    []byte("\x01\x0000"),
		},
		{
			name: "length beyond buffer",
			b: []byte{
				0xff, 0xff,
				0x01, 0x00,
			},
		},
		{
			name: "truncated payload",
			b: []byte{
				0x10, 0x00,
				0x01, 0x00,
				0xaa, 0xbb,
			},
		},
		{
			name: "truncated nested payload",
			b: []byte{
				// Outer nested attribute claims 16 bytes but only 8 are present.
				0x10, 0x00,
				0x01, 0x80,
				0x08, 0x00,
				0x02, 0x00,
			},
		},
		{
			name: "trailing partial header",
			b: []byte{
				0x04, 0x00,
				0x01, 0x00,
				0x00, 0x00,
			},
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			ad, err := NewAttributeDecoder(tt.b)
			if err == nil {
				// Walk the attributes, treating nested attributes as nested.
				// Any panic here fails the test with a stack trace.
				walkAttributes(ad)
				err = ad.Err()
			}

			if err == nil {
				t.Fatal("expected an error, but none occurred")
			}
		})
	}
}

// walkAttributes decodes all attributes recursively, which exercises the same
// code paths a typical consumer would use.
func walkAttributes(ad *AttributeDecoder) {
	for ad.Next() {
		if ad.TypeFlags()&Nested != 0 {
			ad.Nested(func(nad *AttributeDecoder) error {
				walkAttributes(nad)
				return nil
			})
			continue
		}

		ad.Do(func([]byte) error { return nil })
	}
}

// TestAttributeDecoderTruncatedNestedPanicRegression reproduces the production
// capture that panicked: an unaligned nested attribute at the end of a message
// whose aligned length exceeded the message buffer.
func TestAttributeDecoderTruncatedNestedPanicRegression(t *testing.T) {
	// A nested attribute whose length is 39 bytes: the payload occupies 35
	// bytes and the attribute is padded to 40, but only 39 bytes are present.
	// The previous Nested implementation sliced based on the aligned length,
	// reading one byte past the end of the message.
	b := []byte{
		0x27, 0x00, 0x12, 0x80,
		0x09, 0x00, 0x01, 0x00,
		0x62, 0x6f, 0x6e, 0x64, 0x00, 0x00, 0x00, 0x00,
		0x17, 0x00, 0x02, 0x80,
		0x08, 0x00, 0x01, 0x00,
		0x36, 0x00, 0x00, 0x00,
		0x0b, 0x00, 0x02, 0x00,
		0x6c, 0x62, 0x6c, 0x2d, 0x35, 0x34, 0x00,
	}

	ad, err := NewAttributeDecoder(b)
	if err != nil {
		t.Fatalf("failed to create decoder: %v", err)
	}

	var found bool
	for ad.Next() {
		found = true
		if ad.TypeFlags()&Nested == 0 {
			continue
		}

		ad.Nested(func(nad *AttributeDecoder) error {
			walkAttributes(nad)
			return nil
		})
	}

	if !found {
		t.Fatal("expected at least one attribute")
	}
}

// TestAttributeDecoderZeroLengthSkipped ensures that zero-length padding
// attributes are skipped and do not affect decoding of surrounding attributes.
func TestAttributeDecoderZeroLengthSkipped(t *testing.T) {
	// Valid attribute, zero-length padding, valid attribute.
	b := []byte{
		0x08, 0x00, 0x01, 0x00, 0xaa, 0xbb, 0xcc, 0xdd,
		0x00, 0x00, 0x00, 0x00,
		0x08, 0x00, 0x02, 0x00, 0x11, 0x22, 0x33, 0x44,
	}

	ad, err := NewAttributeDecoder(b)
	if err != nil {
		t.Fatalf("failed to create decoder: %v", err)
	}

	var got []Attribute
	for ad.Next() {
		got = append(got, Attribute{
			Length: ad.a.Length,
			Type:   ad.a.Type,
			Data:   ad.Bytes(),
		})
	}
	if err := ad.Err(); err != nil {
		t.Fatalf("failed to decode: %v", err)
	}

	want := []Attribute{
		{Length: 8, Type: 1, Data: []byte{0xaa, 0xbb, 0xcc, 0xdd}},
		{Length: 8, Type: 2, Data: []byte{0x11, 0x22, 0x33, 0x44}},
	}
	if diff := cmp.Diff(want, got); diff != "" {
		t.Fatalf("unexpected attributes (-want +got):\n%s", diff)
	}
}

// TestUnmarshalAttributesCopiesData ensures that attributes returned by
// UnmarshalAttributes own their payloads and are unaffected by reuse of the
// input buffer, matching the documented behavior of the API.
func TestUnmarshalAttributesCopiesData(t *testing.T) {
	b := []byte{
		0x08, 0x00, 0x01, 0x00, 0xaa, 0xbb, 0xcc, 0xdd,
		0x08, 0x00, 0x02, 0x00, 0x11, 0x22, 0x33, 0x44,
	}
	original := append([]byte(nil), b...)

	attrs, err := UnmarshalAttributes(b)
	if err != nil {
		t.Fatalf("failed to unmarshal attributes: %v", err)
	}

	// Clobber the input buffer.
	for i := range b {
		b[i] = 0xff
	}

	for i, a := range attrs {
		if got, want := a.Data, original[4+(i*8):4+(i*8)+4]; !bytes.Equal(got, want) {
			t.Fatalf("attribute %d data changed with input buffer:\n- want: %x\n-  got: %x", i, want, got)
		}
	}
}

// TestAttributeDecoderNoAliasingBetweenDecoders ensures that decoder state is
// not shared between independent NewAttributeDecoder calls, so concurrent use
// of separate decoders cannot interfere with one another.
func TestAttributeDecoderNoAliasingBetweenDecoders(t *testing.T) {
	mk := func(v byte) []byte {
		b := make([]byte, 8)
		binary.NativeEndian.PutUint16(b[0:], 8)
		binary.NativeEndian.PutUint16(b[2:], 1)
		b[4], b[5], b[6], b[7] = v, v, v, v
		return b
	}

	const goroutines = 8
	const iterations = 100

	done := make(chan struct{}, goroutines)
	for g := range goroutines {
		go func() {
			defer func() { done <- struct{}{} }()

			for range iterations {
				b := mk(byte(g))

				ad, err := NewAttributeDecoder(b)
				if err != nil {
					t.Errorf("failed to create decoder: %v", err)
					return
				}

				var n int
				for ad.Next() {
					n++
					if ad.TypeFlags()&Nested != 0 {
						ad.Nested(func(nad *AttributeDecoder) error {
							walkAttributes(nad)
							return nil
						})
						continue
					}

					got := ad.Bytes()
					want := []byte{byte(g), byte(g), byte(g), byte(g)}
					if !bytes.Equal(got, want) {
						t.Errorf("goroutine %d: unexpected data: %x", g, got)
						return
					}
				}

				if err := ad.Err(); err != nil {
					t.Errorf("goroutine %d: %v", g, err)
					return
				}
				if n != 1 {
					t.Errorf("goroutine %d: unexpected attribute count: %d", g, n)
					return
				}
			}
		}()
	}

	for range goroutines {
		<-done
	}
}

// TestAttributeDecoderNestedDepth ensures that deeply nested attributes decode
// correctly, including past the size of any internal decoder pool.
func TestAttributeDecoderNestedDepth(t *testing.T) {
	const depth = 32

	// Build the innermost attribute first, wrapping it in nested attributes as
	// we walk back out.
	inner := []byte{0x08, 0x00, 0x01, 0x00, 0xaa, 0xbb, 0xcc, 0xdd}
	for range depth {
		n := len(inner) + nlaHeaderLen
		b := make([]byte, nlaAlign(n))
		binary.NativeEndian.PutUint16(b[0:], uint16(n))
		binary.NativeEndian.PutUint16(b[2:], Nested|1)
		copy(b[nlaHeaderLen:], inner)
		inner = b
	}

	ad, err := NewAttributeDecoder(inner)
	if err != nil {
		t.Fatalf("failed to create decoder: %v", err)
	}

	var walk func(ad *AttributeDecoder, remaining int) error
	walk = func(ad *AttributeDecoder, remaining int) error {
		for ad.Next() {
			if remaining == 0 {
				if got, want := ad.Bytes(), []byte{0xaa, 0xbb, 0xcc, 0xdd}; !bytes.Equal(got, want) {
					return errors.New("unexpected innermost data")
				}
				continue
			}

			if ad.TypeFlags()&Nested == 0 {
				return errors.New("expected a nested attribute")
			}

			var innerErr error
			ad.Nested(func(nad *AttributeDecoder) error {
				innerErr = walk(nad, remaining-1)
				return nil
			})
			if innerErr != nil {
				return innerErr
			}
		}

		return ad.Err()
	}

	if err := walk(ad, depth); err != nil {
		t.Fatalf("failed to decode nested attributes: %v", err)
	}
}

// TestAttributeDecoderAllocations ensures that decoding a typical link message
// does not allocate per attribute. This guards the allocation budget: a link
// message with many nested attributes should average far fewer than one
// allocation per attribute.
func TestAttributeDecoderAllocations(t *testing.T) {
	b := linkMessageAttributes(t)

	// Warm up any lazily initialized state.
	decodeLinkAttributes(b)

	got := testing.AllocsPerRun(100, func() {
		decodeLinkAttributes(b)
	})

	// One allocation is permitted for the top-level decoder, which is necessary
	// for the public API to return a pointer. Nested decoding reuses it.
	if got > 2 {
		t.Fatalf("too many allocations decoding a link message: %v", got)
	}
}

func decodeLinkAttributes(b []byte) {
	ad, err := NewAttributeDecoder(b)
	if err != nil {
		panic(err)
	}

	walkAttributes(ad)
	if err := ad.Err(); err != nil {
		panic(err)
	}
}

// linkMessageAttributes returns the attribute payload of a typical RTM_NEWLINK
// message, including nested attributes.
func linkMessageAttributes(tb testing.TB) []byte {
	tb.Helper()

	ae := NewAttributeEncoder()

	ae.Uint32(1, 1)                 // IFLA_ADDRESS family
	ae.String(3, "eth0")            // IFLA_IFNAME
	ae.Uint32(4, 1500)              // IFLA_MTU
	ae.Uint8(16, 6)                 // IFLA_OPERSTATE
	ae.Uint8(17, 1)                 // IFLA_LINKMODE
	ae.Uint32(27, 0)                // IFLA_TXQLEN
	ae.Bytes(6, make([]byte, 96))   // IFLA_QDISC-like payload
	ae.Bytes(23, make([]byte, 200)) // IFLA_AF_SPEC-like payload
	ae.Nested(18, func(nae *AttributeEncoder) error {
		nae.String(1, "vlan")
		nae.Nested(2, func(nnae *AttributeEncoder) error {
			nnae.Uint8(1, 2)
			nnae.Uint32(2, 0xffffffff)
			nnae.Uint16(5, 0x8100)
			return nil
		})
		return nil
	})
	ae.Nested(26, func(nae *AttributeEncoder) error {
		nae.Nested(2, func(nnae *AttributeEncoder) error {
			nnae.Bytes(1, make([]byte, 132))
			return nil
		})
		nae.Nested(10, func(nnae *AttributeEncoder) error {
			nnae.Uint32(1, 1)
			nnae.Bytes(2, make([]byte, 236))
			nnae.Bytes(3, make([]byte, 304))
			return nil
		})
		return nil
	})
	ae.String(54, "fq_codel")
	ae.String(56, "00:00:0e:00.6")
	ae.Uint32(57, 4)
	ae.Nested(52, func(nae *AttributeEncoder) error {
		nae.String(53, "alt-eth0-0")
		nae.String(53, "alt-eth0-1")
		return nil
	})

	b, err := ae.Encode()
	if err != nil {
		tb.Fatalf("failed to encode link attributes: %v", err)
	}

	return b
}
