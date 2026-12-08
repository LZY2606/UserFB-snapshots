// pipe-download runs this package's server as a child process speaking SFTP
// over stdin/stdout, the same way `ssh -s sftp` hands a client a byte stream,
// and downloads a set of files through it with the client.
//
// The server's output is relayed to the client in arbitrarily sized pieces,
// as an SSH channel or a TCP proxy would deliver it. Every download is
// compared with the file on disk, and the client's heap allocations for one
// large download are reported.
//
// Usage:
//
//	go run ./examples/pipe-download [-big 16] [-small 24] [-seed 1]
package main

import (
	"bytes"
	"crypto/sha256"
	"flag"
	"fmt"
	"io"
	"log"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sync"
	"time"

	"github.com/pkg/sftp"
)

type stdio struct {
	io.Reader
	io.WriteCloser
}

func serve() {
	srv, err := sftp.NewServer(stdio{os.Stdin, os.Stdout})
	if err != nil {
		log.Fatal(err)
	}
	if err := srv.Serve(); err != nil && err != io.EOF {
		log.Fatal(err)
	}
}

// relay copies src to dst in randomly sized writes.
func relay(dst io.WriteCloser, src io.Reader, rng *rand.Rand) {
	defer dst.Close()
	buf := make([]byte, 64<<10)
	for {
		n, err := src.Read(buf)
		b := buf[:n]
		for len(b) > 0 {
			k := 1 + rng.Intn(9000)
			if rng.Intn(8) == 0 {
				k = 1 + rng.Intn(6)
			}
			if k > len(b) {
				k = len(b)
			}
			if _, werr := dst.Write(b[:k]); werr != nil {
				return
			}
			b = b[k:]
		}
		if err != nil {
			return
		}
	}
}

func main() {
	serveMode := flag.Bool("serve", false, "run as the server side (internal)")
	bigMiB := flag.Int("big", 16, "size of the large file in MiB")
	nSmall := flag.Int("small", 24, "number of small files")
	seed := flag.Int64("seed", 1, "random seed for file contents and chunking")
	flag.Parse()
	if *serveMode {
		serve()
		return
	}

	rng := rand.New(rand.NewSource(*seed))
	dir, err := os.MkdirTemp("", "pipe-download")
	if err != nil {
		log.Fatal(err)
	}
	defer os.RemoveAll(dir)

	type local struct {
		path string
		data []byte
	}
	var smalls []local
	for i := 0; i < *nSmall; i++ {
		d := make([]byte, rng.Intn(70000))
		rng.Read(d)
		p := filepath.Join(dir, fmt.Sprintf("s%03d", i))
		if err := os.WriteFile(p, d, 0o644); err != nil {
			log.Fatal(err)
		}
		smalls = append(smalls, local{p, d})
	}
	big := make([]byte, *bigMiB<<20)
	rng.Read(big)
	bigPath := filepath.Join(dir, "big")
	if err := os.WriteFile(bigPath, big, 0o644); err != nil {
		log.Fatal(err)
	}
	bigSum := sha256.Sum256(big)

	self, err := os.Executable()
	if err != nil {
		log.Fatal(err)
	}
	cmd := exec.Command(self, "-serve")
	cmd.Stderr = os.Stderr
	wr, err := cmd.StdinPipe()
	if err != nil {
		log.Fatal(err)
	}
	rd, err := cmd.StdoutPipe()
	if err != nil {
		log.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		log.Fatal(err)
	}
	pr, pw := io.Pipe()
	go relay(pw, rd, rand.New(rand.NewSource(*seed+100)))

	client, err := sftp.NewClientPipe(pr, wr)
	if err != nil {
		log.Fatal(err)
	}

	// Large file: one warm-up pass, then a measured pass.
	downloadLarge(client, bigPath, bigSum[:])

	// Small files: whole-file and ranged downloads, all at once.
	var mu sync.Mutex
	checks, bad := 0, 0
	var firstErr string
	note := func(ok bool, msg string) {
		mu.Lock()
		defer mu.Unlock()
		checks++
		if !ok {
			bad++
			if firstErr == "" {
				firstErr = msg
			}
		}
	}
	done := make(chan struct{})
	go func() {
		defer close(done)
		var wg sync.WaitGroup
		for i, s := range smalls {
			wg.Add(1)
			go func(i int, s local) {
				defer wg.Done()
				f, err := client.Open(s.path)
				if err != nil {
					note(false, fmt.Sprintf("open %s: %v", filepath.Base(s.path), err))
					return
				}
				defer f.Close()
				var buf bytes.Buffer
				_, err = f.WriteTo(&buf)
				note(err == nil && bytes.Equal(buf.Bytes(), s.data), fmt.Sprintf("download %s: err=%v got %d of %d bytes", filepath.Base(s.path), err, buf.Len(), len(s.data)))
				if len(s.data) > 0 {
					off := i * 997 % len(s.data)
					b := make([]byte, len(s.data)-off)
					n, err := f.ReadAt(b, int64(off))
					note((err == nil || err == io.EOF) && bytes.Equal(b[:n], s.data[off:]), fmt.Sprintf("readat %s@%d: err=%v", filepath.Base(s.path), off, err))
				}
			}(i, s)
		}
		wg.Wait()
	}()
	select {
	case <-done:
	case <-time.After(15 * time.Second):
		fmt.Println("small files: no progress for 15s, gave up")
		os.Exit(1)
	}
	fmt.Printf("small files: %d of %d checks differ from disk", bad, checks)
	if firstErr != "" {
		fmt.Printf(" (first: %s)", firstErr)
	}
	fmt.Println()

	client.Close()
	wr.Close()
	cmd.Wait()
}

func downloadLarge(client *sftp.Client, bigPath string, sum []byte) {
	f, err := client.Open(bigPath)
	if err != nil {
		fmt.Println("large file: open failed:", err)
		return
	}
	h := sha256.New()
	if _, err := f.WriteTo(h); err != nil {
		fmt.Println("large file: warm-up download failed:", err)
		return
	}
	f.Seek(0, io.SeekStart)
	h.Reset()
	runtime.GC()
	var a, b runtime.MemStats
	runtime.ReadMemStats(&a)
	start := time.Now()
	n, err := f.WriteTo(h)
	el := time.Since(start)
	runtime.ReadMemStats(&b)
	f.Close()
	if err != nil {
		fmt.Println("large file: download failed:", err)
	} else {
		fmt.Printf("large file: %d MiB in %v, content match=%v\n", n>>20, el.Round(time.Millisecond), bytes.Equal(h.Sum(nil), sum))
		fmt.Printf("client heap allocations: %.4f per KiB downloaded, %.3f bytes allocated per byte downloaded\n",
			float64(b.Mallocs-a.Mallocs)/(float64(n)/1024), float64(b.TotalAlloc-a.TotalAlloc)/float64(n))
	}

}
