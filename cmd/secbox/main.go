// Command secbox is the command-line driver for the authenticated encrypted
// document container. It only uses the standard library and the local
// internal/container package; there are no third-party dependencies.
package main

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"

	"secbox/internal/container"
	"secbox/internal/spool"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	var err error
	switch os.Args[1] {
	case "keygen":
		err = cmdKeygen(os.Args[2:])
	case "encrypt":
		err = cmdEncrypt(os.Args[2:])
	case "decrypt":
		err = cmdDecrypt(os.Args[2:])
	case "inspect":
		err = cmdInspect(os.Args[2:])
	case "help", "-h", "--help":
		usage()
	default:
		usage()
		err = fmt.Errorf("unknown command %q", os.Args[1])
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "secbox:", err)
		if errors.Is(err, container.ErrAuth) {
			os.Exit(3)
		}
		os.Exit(1)
	}
}

func usage() {
	fmt.Fprint(os.Stderr, `secbox - authenticated encrypted document container (AES-256-GCM)

usage:
  secbox keygen
  secbox encrypt  -key <64 hex chars> -in <plaintext file> -out <container file>
  secbox decrypt  -key <64 hex chars> -in <container file>  -out <plaintext file>
  secbox inspect  -key <64 hex chars> -in <container file>

Keys are always 32 random bytes, never derived from passwords. On any
authentication failure decrypt exits with code 3 and creates no output.
`)
}

func parseKey(s string) ([]byte, error) {
	key, err := hex.DecodeString(s)
	if err != nil {
		return nil, fmt.Errorf("key must be 64 hex characters: %w", err)
	}
	if len(key) != container.KeySize {
		return nil, fmt.Errorf("key must be %d bytes, got %d", container.KeySize, len(key))
	}
	return key, nil
}

func cmdKeygen(args []string) error {
	fs := flag.NewFlagSet("keygen", flag.ContinueOnError)
	if err := fs.Parse(args); err != nil {
		return err
	}
	key, err := container.GenerateKey()
	if err != nil {
		return err
	}
	fmt.Println(hex.EncodeToString(key))
	return nil
}

func cmdEncrypt(args []string) error {
	fs := flag.NewFlagSet("encrypt", flag.ContinueOnError)
	keyHex := fs.String("key", "", "32-byte AES-256 key as 64 hex characters")
	inPath := fs.String("in", "", "plaintext input file (use - for stdin)")
	outPath := fs.String("out", "", "container output file (use - for stdout)")
	if err := fs.Parse(args); err != nil {
		return err
	}
	if *keyHex == "" || *inPath == "" || *outPath == "" {
		return errors.New("encrypt requires -key, -in and -out")
	}
	key, err := parseKey(*keyHex)
	if err != nil {
		return err
	}
	in, size, err := openInput(*inPath)
	if err != nil {
		return err
	}
	defer in.Close()
	out, closer, err := openOutput(*outPath)
	if err != nil {
		return err
	}
	defer closer.Close()
	n, err := container.Encode(out, in, key)
	if err != nil {
		return err
	}
	if size >= 0 {
		fmt.Fprintf(os.Stderr, "encrypted: chunks=%d plaintextBytes=%d\n", n, size)
	} else {
		fmt.Fprintf(os.Stderr, "encrypted: chunks=%d\n", n)
	}
	return nil
}

func cmdDecrypt(args []string) error {
	fs := flag.NewFlagSet("decrypt", flag.ContinueOnError)
	keyHex := fs.String("key", "", "32-byte AES-256 key as 64 hex characters")
	inPath := fs.String("in", "", "container input file")
	outPath := fs.String("out", "", "plaintext output file (use - for stdout)")
	spoolDir := fs.String("spool-dir", "", "directory for the spooled ciphertext (defaults to the OS temp dir)")
	if err := fs.Parse(args); err != nil {
		return err
	}
	if *keyHex == "" || *inPath == "" || *outPath == "" {
		return errors.New("decrypt requires -key, -in and -out")
	}
	key, err := parseKey(*keyHex)
	if err != nil {
		return err
	}
	in, err := os.Open(*inPath)
	if err != nil {
		return err
	}
	defer in.Close()

	if *spoolDir != "" {
		spool.Dir = *spoolDir
	}

	if *outPath == "-" {
		chunks, total, err := spool.VerifyAndDecrypt(key, in, os.Stdout)
		if err != nil {
			return err
		}
		fmt.Fprintf(os.Stderr, "decrypted: chunks=%d plaintextBytes=%d\n", chunks, total)
		return nil
	}

	// The plaintext file is created lazily on the first write, which happens
	// only after pass 1 has authenticated the entire container.
	lazy := &lazyFile{path: *outPath}
	chunks, total, err := spool.VerifyAndDecrypt(key, in, lazy)
	if err != nil {
		lazy.Abort() // remove a partial file if pass 2 failed mid-stream
		return err
	}
	lazy.EnsureCreated() // an empty plaintext still yields an output file
	if err := lazy.Close(); err != nil {
		return err
	}
	fmt.Fprintf(os.Stderr, "decrypted: chunks=%d plaintextBytes=%d\n", chunks, total)
	return nil
}

// lazyFile creates its destination file only on the first Write, so no
// plaintext file exists while pass 1 is still verifying.
type lazyFile struct {
	path string
	f    *os.File
}

func (l *lazyFile) Write(p []byte) (int, error) {
	if l.f == nil {
		f, err := os.Create(l.path)
		if err != nil {
			return 0, err
		}
		l.f = f
	}
	return l.f.Write(p)
}

func (l *lazyFile) Close() error {
	if l.f == nil {
		return nil
	}
	return l.f.Close()
}

// EnsureCreated materialises the output file even when the plaintext is empty.
func (l *lazyFile) EnsureCreated() error {
	if l.f == nil {
		f, err := os.Create(l.path)
		if err != nil {
			return err
		}
		l.f = f
	}
	return nil
}

func (l *lazyFile) Abort() {
	if l.f != nil {
		l.f.Close()
		os.Remove(l.path)
		l.f = nil
	}
}

func cmdInspect(args []string) error {
	fs := flag.NewFlagSet("inspect", flag.ContinueOnError)
	keyHex := fs.String("key", "", "32-byte AES-256 key as 64 hex characters")
	inPath := fs.String("in", "", "container input file")
	if err := fs.Parse(args); err != nil {
		return err
	}
	if *keyHex == "" || *inPath == "" {
		return errors.New("inspect requires -key and -in")
	}
	key, err := parseKey(*keyHex)
	if err != nil {
		return err
	}
	in, err := os.Open(*inPath)
	if err != nil {
		return err
	}
	defer in.Close()
	d, err := container.NewDecoder(in, key)
	if err != nil {
		return err
	}
	return json.NewEncoder(os.Stdout).Encode(map[string]uint64{
		"chunks": d.ChunkCount(),
		"total":  d.TotalSize(),
	})
}

func openInput(path string) (io.ReadCloser, int64, error) {
	if path == "-" {
		return io.NopCloser(os.Stdin), -1, nil
	}
	f, err := os.Open(path)
	if err != nil {
		return nil, 0, err
	}
	st, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, 0, err
	}
	return f, st.Size(), nil
}

func openOutput(path string) (io.WriteCloser, io.Closer, error) {
	if path == "-" {
		return nopWriteCloser{os.Stdout}, nopCloser{}, nil
	}
	f, err := os.Create(path)
	if err != nil {
		return nil, nil, err
	}
	return f, f, nil
}

type nopWriteCloser struct{ io.Writer }

func (nopWriteCloser) Close() error { return nil }

type nopCloser struct{}

func (nopCloser) Close() error { return nil }
