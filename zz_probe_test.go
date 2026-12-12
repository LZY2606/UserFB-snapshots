package mp3

import (
	"bytes"
	"io/ioutil"
	"testing"
)

func TestZZProbe(t *testing.T) {
	orig, _ := ioutil.ReadFile("testdata/tone.mp3")
	d, _ := NewDecoder(bytes.NewReader(orig))
	st := int(d.frameStarts[58])
	t.Logf("start58=%d header=%x", st, orig[st:st+4])
	data := append([]byte(nil), orig...)
	data[st+4] ^= 0x80
	t.Logf("corrupted header=%x", data[st:st+4])
	d2, err := NewDecoder(bytes.NewReader(data))
	if err == nil {
		out, e := ioutil.ReadAll(d2)
		t.Logf("read err=%v len=%d", e, len(out))
	} else {
		t.Logf("NewDecoder err=%v", err)
	}
}
