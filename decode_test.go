// Copyright 2017 The go-mp3 Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package mp3

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"io"
	"io/ioutil"
	"runtime"
	"testing"
)

func decodeAll(t *testing.T, data []byte) (out []byte, err error) {
	t.Helper()
	defer func() {
		if p := recover(); p != nil {
			t.Fatalf("decoder panicked: %v", p)
		}
	}()
	d, err := NewDecoder(bytes.NewReader(data))
	if err != nil {
		return nil, err
	}
	return ioutil.ReadAll(d)
}

func readTestFile(t *testing.T, name string) []byte {
	t.Helper()
	data, err := ioutil.ReadFile(name)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func sha(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

// TestValidFilesUnchanged pins the PCM output of intact files. Reference
// hashes were captured from the decoder before corruption recovery and
// allocation work was added; valid files must decode byte-for-byte identically.
func TestValidFilesUnchanged(t *testing.T) {
	cases := []struct {
		name   string
		length int64
		pcm    int
		sha    string
	}{
		{"testdata/tone.mp3", 539136, 539136, "36c792a6a5df44dd54fd082107c6a8ce7d3072d7a52615937127daf75d5bdded"},
		{"testdata/tone_with_gaps.mp3", 539136, 539136, "36c792a6a5df44dd54fd082107c6a8ce7d3072d7a52615937127daf75d5bdded"},
		{"testdata/voice_lsf.mp3", 359424, 359424, "af34f37f72d7c134c4ad94728a72e82746d83ac49af451c98ceeba1f44cb5a09"},
		{"example/mpeg2.mp3", 6617088, 6617088, "93cd8bde412c30a1530f2f3174d315315c6c5f9ae9f52d7fddd27a50452b7e9a"},
	}
	for _, c := range cases {
		data := readTestFile(t, c.name)
		d, err := NewDecoder(bytes.NewReader(data))
		if err != nil {
			t.Fatalf("%s: %v", c.name, err)
		}
		if got := d.Length(); got != c.length {
			t.Errorf("%s: Length() = %d, want %d", c.name, got, c.length)
		}
		out, err := ioutil.ReadAll(d)
		if err != nil {
			t.Fatalf("%s: %v", c.name, err)
		}
		if len(out) != c.pcm {
			t.Errorf("%s: decoded %d bytes, want %d", c.name, len(out), c.pcm)
		}
		if got := sha(out); got != c.sha {
			t.Errorf("%s: PCM hash %s, want %s", c.name, got, c.sha)
		}
	}
}

// TestCorruptFrameRecovery checks that a single corrupt frame does not stop
// decoding: the output length matches the intact file, and everything from 8
// frames after the damaged frame matches the intact file byte-for-byte.
func TestCorruptFrameRecovery(t *testing.T) {
	cases := []struct {
		good, bad string
		badFrame  int
	}{
		{"testdata/tone.mp3", "testdata/tone_one_bad_frame.mp3", 58},
		{"testdata/voice_lsf.mp3", "testdata/voice_lsf_bad_frame.mp3", 52},
	}
	for _, c := range cases {
		good, err := decodeAll(t, readTestFile(t, c.good))
		if err != nil {
			t.Fatalf("%s: %v", c.good, err)
		}
		badDecoder, err := NewDecoder(bytes.NewReader(readTestFile(t, c.bad)))
		if err != nil {
			t.Fatalf("%s: %v", c.bad, err)
		}
		frameBytes := int(badDecoder.bytesPerFrame)
		bad, err := ioutil.ReadAll(badDecoder)
		if err != nil {
			t.Fatalf("%s: %v", c.bad, err)
		}
		if len(bad) != len(good) {
			t.Fatalf("%s: decoded %d bytes, want %d", c.bad, len(bad), len(good))
		}
		from := (c.badFrame + 8) * frameBytes
		if from > len(good) {
			from = len(good)
		}
		if !bytes.Equal(good[from:], bad[from:]) {
			i := from
			for i < len(good) && good[i] == bad[i] {
				i++
			}
			t.Errorf("%s: differs at byte %d (frame %d), recovery start %d", c.bad, i, i/frameBytes, from)
		}
	}
}

// TestCorruptFrameRecoveryExhaustive damages every body byte of a middle
// frame and checks the same recovery contract each time.
func TestCorruptFrameRecoveryExhaustive(t *testing.T) {
	cases := []struct {
		name     string
		frameIdx int
	}{
		{"testdata/tone.mp3", 58},
		{"testdata/voice_lsf.mp3", 52},
	}
	for _, c := range cases {
		orig := readTestFile(t, c.name)
		good, err := decodeAll(t, orig)
		if err != nil {
			t.Fatal(err)
		}
		d, err := NewDecoder(bytes.NewReader(orig))
		if err != nil {
			t.Fatal(err)
		}
		frameBytes := int(d.bytesPerFrame)
		start := int(d.frameStarts[c.frameIdx])
		// Damage every byte of this frame's body (header and side
		// information excepted).
		next := int(d.frameStarts[c.frameIdx+1])
		_ = next
		from := (c.frameIdx + 8) * frameBytes
		if from > len(good) {
			from = len(good)
		}
		for off := start + 4; off < next && off < len(orig); off++ {
			for _, mask := range []byte{0x01, 0x80, 0xff} {
				data := append([]byte(nil), orig...)
				data[off] ^= mask
				out, err := decodeAll(t, data)
				if err != nil {
					t.Fatalf("%s: byte %d mask %#x: %v", c.name, off-start, mask, err)
				}
				if len(out) != len(good) {
					t.Fatalf("%s: byte %d mask %#x: %d bytes, want %d", c.name, off-start, mask, len(out), len(good))
				}
				if !bytes.Equal(out[from:], good[from:]) {
					i := from
					for i < len(good) && out[i] == good[i] {
						i++
					}
					t.Fatalf("%s: byte %d mask %#x: differs at frame %d", c.name, off-start, mask, i/frameBytes)
				}
			}
		}
	}
}

// TestMalformedNeverPanics feeds mangled inputs to the decoder and checks that
// it either errors or decodes, but never panics and never blocks.
func TestMalformedNeverPanics(t *testing.T) {
	inputs := [][]byte{
		nil,
		{},
		{0xff},
		{0xff, 0xfb},
		bytes.Repeat([]byte{0xff}, 10000),
		bytes.Repeat([]byte{0x00}, 10000),
		// A valid sync word followed by a tiny, malformed frame.
		append([]byte{0xff, 0xfb, 0x90, 0x64}, bytes.Repeat([]byte{0x00}, 4)...),
	}
	// Derived from real files: truncations and byte flips.
	for _, name := range []string{"testdata/tone.mp3", "testdata/voice_lsf.mp3", "example/mpeg2.mp3"} {
		orig := readTestFile(t, name)
		for _, n := range []int{0, 1, 3, 4, 5, 17, 100, 1000, len(orig) / 2} {
			if n <= len(orig) {
				inputs = append(inputs, orig[:n])
			}
		}
		for _, off := range []int{0, 4, 100, len(orig) / 2, len(orig) - 1} {
			if off < 0 || off >= len(orig) {
				continue
			}
			cp := append([]byte(nil), orig...)
			cp[off] ^= 0xff
			inputs = append(inputs, cp)
		}
	}
	for i, in := range inputs {
		_, _ = decodeAll(t, in)
		_ = i
	}
}

// TestNonSeekableSource decodes a damaged file from a non-seekable reader too.
func TestNonSeekableSource(t *testing.T) {
	data := readTestFile(t, "testdata/tone_one_bad_frame.mp3")
	d, err := NewDecoder(struct{ io.Reader }{bytes.NewReader(data)})
	if err != nil {
		t.Fatal(err)
	}
	if got := d.Length(); got != -1 {
		t.Errorf("Length() = %d, want -1 for a non-seekable source", got)
	}
	out, err := ioutil.ReadAll(d)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 539136 {
		t.Errorf("decoded %d bytes, want 539136", len(out))
	}
	if _, err := d.Seek(0, io.SeekStart); err == nil {
		t.Error("Seek on a non-seekable source should fail")
	}
}

// TestDecodeAllocations checks that decoding no longer allocates once per
// output byte, including for files with stray bytes between frames.
func TestDecodeAllocations(t *testing.T) {
	const maxAllocsPerByte = 0.0002
	for _, name := range []string{"testdata/tone.mp3", "testdata/tone_with_gaps.mp3", "testdata/voice_lsf.mp3"} {
		data := readTestFile(t, name)
		var before, after runtime.MemStats
		runtime.GC()
		runtime.ReadMemStats(&before)
		out, err := decodeAll(t, data)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		runtime.ReadMemStats(&after)
		allocs := after.Mallocs - before.Mallocs
		perByte := float64(allocs) / float64(len(out))
		if perByte >= maxAllocsPerByte {
			t.Errorf("%s: %d mallocs for %d bytes = %.6f alloc/B, want < %g", name, allocs, len(out), perByte, maxAllocsPerByte)
		}
	}
}
