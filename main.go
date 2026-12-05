// Command firmware-hex-trainer serves the local, Go-backed binary editing
// training page. It only ever touches the working copies created from files
// the user explicitly selects; it has no device access and no outbound calls.
package main

import (
	"embed"
	"errors"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"time"

	"firmware-hex-trainer/internal/hexedit"
)

//go:embed web
var webAssets embed.FS

func main() {
	addr := envOr("HEXEDIT_ADDR", "127.0.0.1:18080")
	dataDir := envOr("HEXEDIT_DATA_DIR", filepath.Join(".", ".hexedit-data"))

	store, err := hexedit.NewStore(dataDir)
	if err != nil {
		log.Fatalf("open store: %v", err)
	}

	app := &App{store: store, web: webAssets}
	srv := &http.Server{
		Addr:              addr,
		Handler:           app.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}

	log.Printf("固件二进制编辑训练台已启动: http://%s", addr)
	log.Printf("Go 工作副本目录: %s", store.DataDir())
	log.Printf("安全边界: 仅处理浏览器选入并上传的副本，不访问任何设备")

	if err := srv.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatalf("server: %v", err)
	}
}

func envOr(key, fallback string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return fallback
}
