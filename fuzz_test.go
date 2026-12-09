package cpio

import (
	"bytes"
	"io"
	"io/ioutil"
	"os"
	"path/filepath"
	"testing"
)

func FuzzReader(f *testing.F) {
	files, _ := filepath.Glob("testdata/*.cpio")
	for _, name := range files {
		b, err := os.ReadFile(name)
		if err != nil {
			f.Fatal(err)
		}
		f.Add(b)
	}
	f.Fuzz(func(t *testing.T, b []byte) {
		r := NewReader(bytes.NewReader(b))
		for i := 0; i < 1000; i++ {
			_, err := r.Next()
			if err != nil {
				return
			}
			if _, err := io.Copy(ioutil.Discard, r); err != nil {
				return
			}
		}
	})
}
