// Command secbox-web serves the browser front-end and the AES-256-GCM
// container API. All crypto stays in the Go standard library via the local
// internal/container package; the browser only selects files, calls the API
// and builds the attack-sample variants.
package main

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"

	"secbox/internal/container"
	"secbox/internal/spool"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "listen address")
	webDir := flag.String("web", "web", "directory containing the front-end files")
	flag.Parse()

	mux := http.NewServeMux()
	mux.HandleFunc("/api/keygen", handleKeygen)
	mux.HandleFunc("/api/encrypt", handleEncrypt)
	mux.HandleFunc("/api/decrypt", handleDecrypt)
	mux.Handle("/", http.FileServer(http.Dir(*webDir)))

	log.Printf("secbox-web listening on http://%s (front-end: %s)", *addr, *webDir)
	if err := http.ListenAndServe(*addr, mux); err != nil {
		log.Fatal(err)
	}
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func failAuth(w http.ResponseWriter, msg string) {
	writeJSON(w, http.StatusUnprocessableEntity, map[string]string{"error": msg})
}

func handleKeygen(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST only"})
		return
	}
	key, err := container.GenerateKey()
	if err != nil {
		writeJSON(w, http.StatusInternalServerError, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, http.StatusOK, map[string]string{"key": hex.EncodeToString(key)})
}

func parseKeyField(w http.ResponseWriter, r *http.Request) ([]byte, bool) {
	keyHex := strings.TrimSpace(r.FormValue("key"))
	key, err := hex.DecodeString(keyHex)
	if err != nil || len(key) != container.KeySize {
		failAuth(w, fmt.Sprintf("key must be %d bytes as 64 hex characters", container.KeySize))
		return nil, false
	}
	return key, true
}

// spoolUpload streams an uploaded multipart field into a fresh temp file so
// the two-pass decoder gets a seekable source without holding ciphertext in
// memory. The caller must always remove the returned file.
func spoolUpload(r *http.Request, field string) (string, int64, error) {
	f, _, err := r.FormFile(field)
	if err != nil {
		return "", 0, fmt.Errorf("missing upload field %q: %w", field, err)
	}
	defer f.Close()
	tmp, err := os.CreateTemp("", "secbox-spool-*.bin")
	if err != nil {
		return "", 0, err
	}
	path := tmp.Name()
	if _, err := io.Copy(tmp, f); err != nil {
		tmp.Close()
		os.Remove(path)
		return "", 0, err
	}
	if err := tmp.Close(); err != nil {
		os.Remove(path)
		return "", 0, err
	}
	st, err := os.Stat(path)
	if err != nil {
		os.Remove(path)
		return "", 0, err
	}
	return path, st.Size(), nil
}

func handleEncrypt(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST only"})
		return
	}
	key, ok := parseKeyField(w, r)
	if !ok {
		return
	}
	path, size, err := spoolUpload(r, "file")
	if err != nil {
		failAuth(w, err.Error())
		return
	}
	defer os.Remove(path)

	in, err := os.Open(path)
	if err != nil {
		writeJSON(w, http.StatusInternalServerError, map[string]string{"error": err.Error()})
		return
	}
	defer in.Close()

	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Disposition",
		fmt.Sprintf(`attachment; filename="%s.secbox"`, safeName(r.FormValue("name"))))
	n, err := container.Encode(w, in, key)
	if err != nil {
		log.Printf("encrypt failed: %v", err)
		return
	}
	log.Printf("encrypt ok: spool=%d bytes chunks=%d", size, n)
}

func handleDecrypt(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST only"})
		return
	}
	key, ok := parseKeyField(w, r)
	if !ok {
		return
	}
	f, _, err := r.FormFile("container")
	if err != nil {
		failAuth(w, err.Error())
		return
	}
	defer f.Close()

	// Response headers (and therefore any plaintext byte) are sent only on
	// the first write, which happens strictly after pass 1 inside the spool
	// package. A failure beforehand still lets us return a clean JSON error.
	lw := &lazyHeaderWriter{rw: w, name: safeName(r.FormValue("name"))}
	chunks, total, err := spool.VerifyAndDecrypt(key, f, lw)
	if err != nil {
		if !lw.headerSent {
			if errors.Is(err, container.ErrAuth) {
				failAuth(w, "container rejected: authentication failed, truncation, reorder, duplicate, splice or missing manifest")
			} else {
				failAuth(w, err.Error())
			}
		}
		log.Printf("decrypt rejected (spool removed, no plaintext published): %v", err)
		return
	}
	log.Printf("decrypt ok: chunks=%d total=%d", chunks, total)
}

// lazyHeaderWriter buffers nothing: it merely delays HTTP headers until the
// first plaintext write, i.e. until the whole container has been authenticated.
type lazyHeaderWriter struct {
	rw         http.ResponseWriter
	name       string
	headerSent bool
}

func (l *lazyHeaderWriter) Write(p []byte) (int, error) {
	if !l.headerSent {
		l.rw.Header().Set("Content-Type", "application/octet-stream")
		l.rw.Header().Set("Content-Disposition",
			fmt.Sprintf(`attachment; filename="%s"`, l.name))
		l.rw.WriteHeader(http.StatusOK)
		l.headerSent = true
	}
	return l.rw.Write(p)
}

func safeName(s string) string {
	s = filepath.Base(strings.TrimSpace(s))
	if s == "" || s == "." || s == "/" {
		return "download"
	}
	return s
}
