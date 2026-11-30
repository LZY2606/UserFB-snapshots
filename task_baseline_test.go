package mp3

import (
	"bytes"
	"io"
	"os"
	"testing"
)

func TestTaskBaselinePCM(t *testing.T) {
	tone, err := os.ReadFile("task_support/tone.mp3")
	if err != nil {
		t.Fatal(err)
	}
	decoder, err := NewDecoder(bytes.NewReader(tone))
	if err != nil {
		t.Fatal(err)
	}
	pcm, err := io.ReadAll(decoder)
	if err != nil {
		t.Fatal(err)
	}
	if decoder.SampleRate() != 44100 || len(pcm) == 0 || int64(len(pcm)) != decoder.Length() {
		t.Fatalf("unexpected PCM: rate %d, read %d, length %d", decoder.SampleRate(), len(pcm), decoder.Length())
	}
	t.Logf("MP3_BASELINE %d samples=%d", decoder.SampleRate(), len(pcm)/4)
}
