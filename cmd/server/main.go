// Command server is the application entry point: it serves the native-browser
// UI and the simulated device API against a run-local copy of a JSON image.
//
// The source image (materials/ or scenarios/) is never modified. On first
// start, or when -reset is given, the source is copied to var/device-image.json
// and any previous training session is cleared. On a normal restart the run
// image is preserved, which is what makes restart-recovery observable.
package main

import (
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"

	"otpwriter/internal/hw"
	"otpwriter/internal/model"
	"otpwriter/internal/server"
)

func main() {
	var (
		imagePath = flag.String("image", "", "source device image JSON copied on first start or reset (default: materials/device-image.json)")
		stateDir  = flag.String("state", "", "session state directory (default: var/state)")
		port      = flag.Int("port", 8099, "HTTP port on 127.0.0.1")
		webRoot   = flag.String("web", "", "static web root (default: ./web)")
		reset     = flag.Bool("reset", false, "re-copy the source image and clear the training session")
	)
	flag.Parse()

	src := *imagePath
	if src == "" {
		src = filepath.Join("materials", "device-image.json")
	}
	srcRaw, err := os.ReadFile(src)
	if err != nil {
		log.Fatalf("read source image %q: %v", src, err)
	}
	srcImg, err := model.Parse(srcRaw)
	if err != nil {
		log.Fatalf("invalid source image %q: %v", src, err)
	}

	dir := filepath.Join("var")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		log.Fatal(err)
	}
	state := *stateDir
	if state == "" {
		state = filepath.Join(dir, "state")
	}
	runImage := filepath.Join(dir, "device-image.json")

	mustCopy := *reset
	if !mustCopy {
		if _, err := os.Stat(runImage); os.IsNotExist(err) {
			mustCopy = true
		}
	}
	if mustCopy {
		if err := os.WriteFile(runImage, srcRaw, 0o644); err != nil {
			log.Fatalf("seed run image: %v", err)
		}
		// Clear prior session so a reset starts clean.
		_ = os.Remove(filepath.Join(state, "session.json"))
		_ = os.Remove(filepath.Join(state, "last-session.json"))
		fmt.Printf("reset: copied %s -> %s (session cleared)\n", src, runImage)
	} else {
		runImg, err := model.Load(runImage)
		if err != nil {
			log.Fatalf("load run image %q: %v", runImage, err)
		}
		if runImg.Digest() != srcImg.Digest() {
			fmt.Printf("note: run image %s differs from source %s; preserving training state (use -reset to restore)\n", runImage, src)
		} else {
			fmt.Printf("using existing run image %s (use -reset to restore from source)\n", runImage)
		}
	}

	root := *webRoot
	if root == "" {
		root, _ = server.ResolveWebRoot()
	}
	if root == "" {
		root = "web"
	}

	ctl, err := hw.NewController(runImage, state)
	if err != nil {
		log.Fatalf("init controller: %v", err)
	}

	handler := server.New(ctl, root)
	addr := server.Addr(*port)
	fmt.Printf("OTP training console: http://%s\n", addr)
	fmt.Printf("run image: %s\nsession state: %s\nsource (never modified): %s\n", runImage, state, src)
	if err := http.ListenAndServe(addr, handler); err != nil {
		log.Fatalf("serve: %v", err)
	}
}
