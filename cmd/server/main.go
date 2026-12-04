// Command server serves the browser lab on loopback only. All protocol work
// happens in the browser (see web/app.js); the server only serves static assets
// and resolves the same public sample fixture the labtool uses. It is a
// teaching aid, not a messaging service.
package main

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"time"
)

type channelFixture struct {
	ChannelIDHex string `json:"channelIDHex"`
	RootKeyHex   string `json:"rootKeyHex"`
	Purpose      string `json:"purpose"`
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8765", "loopback address to listen on")
	fixture := flag.String("channel", "materials/channel.json", "channel fixture")
	static := flag.String("static", "cmd/server/web", "static asset directory")
	flag.Parse()

	channelID, rootKey, err := readFixture(*fixture)
	if err != nil {
		log.Fatalf("fixture: %v", err)
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/api/channel", func(w http.ResponseWriter, r *http.Request) {
		// The sample input is public; this endpoint adds no secrets.
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		json.NewEncoder(w).Encode(map[string]string{
			"channelIDHex": channelID,
			"rootKeyHex":   rootKey,
			"purpose":      "public synthetic protocol input",
		})
	})
	mux.Handle("/", serveIndex(http.FileServer(http.Dir(*static)), *static))

	srv := &http.Server{
		Addr:              *addr,
		Handler:           mux,
		ReadHeaderTimeout: 5 * time.Second,
	}
	fmt.Printf("keychain lab listening on http://%s/ (static %s)\n", *addr, *static)
	if err := srv.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}

func readFixture(path string) (channelID string, rootKey string, err error) {
	raw, err := os.ReadFile(filepath.Clean(path))
	if err != nil {
		return "", "", err
	}
	var fix channelFixture
	if err := json.Unmarshal(raw, &fix); err != nil {
		return "", "", err
	}
	idBytes, err := hex.DecodeString(fix.ChannelIDHex)
	if err != nil || len(idBytes) != 8 {
		return "", "", fmt.Errorf("channelIDHex must be 8 bytes")
	}
	keyBytes, err := hex.DecodeString(fix.RootKeyHex)
	if err != nil || len(keyBytes) != 32 {
		return "", "", fmt.Errorf("rootKeyHex must be 32 bytes")
	}
	return fix.ChannelIDHex, fix.RootKeyHex, nil
}

// serveIndex routes "/" to index.html and otherwise delegates to the file
// server. It never exposes a directory listing.
func serveIndex(next http.Handler, staticDir string) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/" {
			http.ServeFile(w, r, filepath.Join(staticDir, "index.html"))
			return
		}
		next.ServeHTTP(w, r)
	})
}
