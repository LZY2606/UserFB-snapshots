package main

import (
	stdtar "archive/tar"
	"bytes"
	"fmt"
	safetar "github.com/google/safearchive/tar"
	"io"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	var b bytes.Buffer
	w := stdtar.NewWriter(&b)
	must(w.WriteHeader(&stdtar.Header{Name: "manual.txt", Mode: 0644, Size: 3}) == nil)
	_, e := w.Write([]byte("abc"))
	must(e == nil && w.Close() == nil)
	r := safetar.NewReader(&b)
	h, e := r.Next()
	must(e == nil && h.Name == "manual.txt")
	data, e := io.ReadAll(r)
	must(e == nil && string(data) == "abc")
	_, e = r.Next()
	must(e == io.EOF)
	fmt.Println("TAR secure reader manual.txt bytes=3 end=EOF")
}
