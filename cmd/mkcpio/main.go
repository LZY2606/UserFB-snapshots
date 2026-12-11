// Command mkcpio writes a synthetic "crc" (070702) cpio archive to stdout,
// useful for exercising readers with large entries.
//
//	mkcpio [-n entries] [-size bytes] > out.cpio
package main

import (
	"bufio"
	"flag"
	"fmt"
	"log"
	"os"

	"github.com/cavaliergopher/cpio"
)

func main() {
	n := flag.Int("n", 2, "number of regular files")
	size := flag.Int64("size", 64<<20, "size of each file in bytes")
	flag.Parse()

	out := bufio.NewWriter(os.Stdout)
	w := cpio.NewWriter(out)
	chunk := make([]byte, 64<<10)
	for i := 0; i < *n; i++ {
		for j := range chunk {
			chunk[j] = byte(j*31 + i)
		}
		h := cpio.NewHash()
		for left := *size; left > 0; left -= int64(len(chunk)) {
			k := int64(len(chunk))
			if left < k {
				k = left
			}
			h.Write(chunk[:k])
		}
		sum := h.Sum32()
		hdr := &cpio.Header{
			Name:     fmt.Sprintf("data/file%03d.bin", i),
			Mode:     cpio.ModeRegular | 0644,
			Size:     *size,
			Checksum: sum,
		}
		if err := w.WriteHeader(hdr); err != nil {
			log.Fatal(err)
		}
		for left := *size; left > 0; left -= int64(len(chunk)) {
			k := int64(len(chunk))
			if left < k {
				k = left
			}
			if _, err := w.Write(chunk[:k]); err != nil {
				log.Fatal(err)
			}
		}
	}
	if err := w.Close(); err != nil {
		log.Fatal(err)
	}
	if err := out.Flush(); err != nil {
		log.Fatal(err)
	}
}
