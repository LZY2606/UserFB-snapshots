package mp3

import (
	"bytes"
	"io"
	"os"
	"testing"
)

func TestSeedMP3Frames(t *testing.T) {
	file, err := os.ReadFile("example/mpeg2.mp3")
	if err != nil {
		t.Fatal(err)
	}
	dec, err := NewDecoder(bytes.NewReader(file))
	if err != nil {
		t.Fatal(err)
	}
	if dec.SampleRate() != 22050 {
		t.Fatalf("unexpected sample rate: %d", dec.SampleRate())
	}
	const n = 64 * 1024
	pcm := make([]byte, n)
	if _, err := io.ReadFull(dec, pcm); err != nil {
		t.Fatal(err)
	}
	if bytes.Count(pcm, []byte{0}) == len(pcm) {
		t.Fatal("unexpected all-zero PCM")
	}
	if dec.Length() < int64(len(pcm)) || dec.Length()%4 != 0 {
		t.Fatalf("invalid length: %d", dec.Length())
	}
	t.Log("MPEG2_PCM rate=22050 read_bytes=65536 nonzero=1")
}
