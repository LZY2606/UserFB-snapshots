// Command calc-server is a small WebSocket calculation service built on
// melody. It accepts integer squares over text and binary frames and shows
// how to wire the HTTP upgrade entry, both calculation callbacks and a
// graceful Shutdown that finishes already accepted calculations before exit.
//
// Usage:
//
//	go run ./cmd/calc-server -addr :8080
//
// Then connect a WebSocket client to ws://127.0.0.1:8080/ws and send the
// text message "7"; the server replies with "49". A binary frame holding one
// byte n is answered with a two-byte big-endian n*n value.
//
// Shutdown triggers:
//   - Ctrl-C / SIGTERM (the signal handler calls melody.Shutdown),
//   - POST http://127.0.0.1:8080/shutdown.
//
// The -selftest flag starts the real service on a loopback port, sends a
// text and a binary request, triggers the same Shutdown entry and prints
// CALC_SHUTDOWN_OK on success. It is used by task_support/run.sh target.
package main

import (
	"context"
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/gorilla/websocket"
	melody "github.com/olahol/melody"
)

const shutdownTimeout = 15 * time.Second

// newCalcMelody builds the melody instance with the square calculation
// callbacks. No chat/broadcast behavior is wired: each connection only gets
// replies to its own requests.
func newCalcMelody() *melody.Melody {
	m := melody.New()
	m.Config.MaxMessageSize = 64

	// Text protocol: a decimal integer -> decimal n*n.
	m.HandleMessage(func(s *melody.Session, b []byte) {
		n, err := strconv.Atoi(strings.TrimSpace(string(b)))
		if err != nil {
			_ = s.Write([]byte("error: expected a decimal integer"))
			return
		}
		_ = s.Write([]byte(strconv.Itoa(n * n)))
	})

	// Binary protocol: one byte n -> two big-endian bytes n*n.
	m.HandleMessageBinary(func(s *melody.Session, b []byte) {
		if len(b) == 0 {
			return
		}
		n := int(b[0])
		reply := make([]byte, 2)
		binary.BigEndian.PutUint16(reply, uint16(n*n))
		_ = s.WriteBinary(reply)
	})

	return m
}

// newMux wires the HTTP upgrade entry, a plain health route and the shutdown
// trigger onto one shared http.ServeMux. Ordinary routes keep working while
// melody is draining. When shutdownReq is non-nil, POST /shutdown signals it
// so the process runs the same drain-and-exit path as SIGINT/SIGTERM.
func newMux(m *melody.Melody, shutdownReq chan<- struct{}) *http.ServeMux {
	mux := http.NewServeMux()

	mux.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		_, _ = fmt.Fprint(w, "ok")
	})

	mux.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		// HandleRequest upgrades the connection and runs the read loop until
		// the connection ends. During Shutdown it returns only after the
		// accepted calculation and its reply have been drained.
		if err := m.HandleRequest(w, r); err != nil {
			// The 503 response for post-shutdown upgrades is already written
			// by HandleRequest; log anything else.
			if err != melody.ErrShuttingDown {
				log.Printf("websocket request failed: %v", err)
			}
		}
	})

	mux.HandleFunc("/shutdown", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost {
			w.Header().Set("Allow", http.MethodPost)
			http.Error(w, "use POST to trigger shutdown", http.StatusMethodNotAllowed)
			return
		}
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		_, _ = fmt.Fprint(w, "shutdown triggered\n")
		if shutdownReq != nil {
			select {
			case shutdownReq <- struct{}{}:
			default:
			}
		}
	})

	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		_, _ = fmt.Fprintln(w, "calc-server: send a decimal integer to ws://<addr>/ws")
		_, _ = fmt.Fprintln(w, "and receive its square. Binary: one byte n -> big-endian n*n (2 bytes).")
		_, _ = fmt.Fprintln(w, "Shutdown: Ctrl-C/SIGTERM or POST /shutdown. Health: GET /health.")
	})

	return mux
}

// shutdownMelody runs the graceful Shutdown with a bounded first-context
// deadline. The first effective Shutdown call owns the force-close timer.
func shutdownMelody(m *melody.Melody, timeout time.Duration) error {
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	return m.Shutdown(ctx)
}

func runServer(addr string) error {
	m := newCalcMelody()
	// shutdownReq is signaled by SIGINT/SIGTERM and by POST /shutdown.
	shutdownReq := make(chan struct{}, 1)
	mux := newMux(m, shutdownReq)

	ln, err := net.Listen("tcp", addr)
	if err != nil {
		return fmt.Errorf("listen %s: %w", addr, err)
	}

	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
	}

	serverErr := make(chan error, 1)
	go func() {
		log.Printf("calc-server listening on %s (websocket endpoint /ws)", ln.Addr())
		if err := srv.Serve(ln); err != nil && err != http.ErrServerClosed {
			serverErr <- err
		}
		close(serverErr)
	}()

	sigCtx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	go func() {
		<-sigCtx.Done()
		select {
		case shutdownReq <- struct{}{}:
		default:
		}
	}()

	select {
	case <-shutdownReq:
		log.Printf("shutdown requested; stopping new admissions and draining accepted calculations")
	case err := <-serverErr:
		return err
	}

	if err := shutdownMelody(m, shutdownTimeout); err != nil {
		log.Printf("melody shutdown result: %v", err)
	}

	shutdownCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	if err := srv.Shutdown(shutdownCtx); err != nil {
		log.Printf("http server shutdown: %v", err)
		_ = srv.Close()
	}

	log.Printf("calc-server stopped")
	return nil
}

// runSelfTest really starts the service on a loopback port, exercises both
// calculation callbacks through a Gorilla client and triggers the same
// Shutdown entry used by the signal handler.
func runSelfTest() int {
	m := newCalcMelody()
	mux := newMux(m, nil)

	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		fmt.Fprintf(os.Stderr, "selftest: listen: %v\n", err)
		return 1
	}
	srv := &http.Server{Handler: mux}
	go func() { _ = srv.Serve(ln) }()
	defer func() { _ = srv.Close() }()

	wsURL := "ws://" + ln.Addr().String() + "/ws"
	client, _, err := websocket.DefaultDialer.Dial(wsURL, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "selftest: dial: %v\n", err)
		return 1
	}
	defer client.Close()
	_ = client.SetReadDeadline(time.Now().Add(5 * time.Second))

	// Text calculation: 7 -> 49.
	if err := client.WriteMessage(websocket.TextMessage, []byte("7")); err != nil {
		fmt.Fprintf(os.Stderr, "selftest: write text: %v\n", err)
		return 1
	}
	typ, msg, err := client.ReadMessage()
	if err != nil || typ != websocket.TextMessage || string(msg) != "49" {
		fmt.Fprintf(os.Stderr, "selftest: text reply = %d %q %v, want text \"49\"\n", typ, msg, err)
		return 1
	}

	// Binary calculation: byte 9 -> 0x00 0x51 (81).
	if err := client.WriteMessage(websocket.BinaryMessage, []byte{9}); err != nil {
		fmt.Fprintf(os.Stderr, "selftest: write binary: %v\n", err)
		return 1
	}
	typ, bin, err := client.ReadMessage()
	wantBin := []byte{0x00, 0x51}
	if err != nil || typ != websocket.BinaryMessage || len(bin) != 2 || bin[0] != wantBin[0] || bin[1] != wantBin[1] {
		fmt.Fprintf(os.Stderr, "selftest: binary reply = %d %v %v, want %v\n", typ, bin, err, wantBin)
		return 1
	}

	// Trigger shutdown through the shared entry point and wait for the
	// server's 1001 going-away frame after the replies.
	shutdownErr := make(chan error, 1)
	go func() { shutdownErr <- shutdownMelody(m, 5*time.Second) }()

	_, closeMsg, err := client.ReadMessage()
	if !websocket.IsCloseError(err, websocket.CloseGoingAway) {
		fmt.Fprintf(os.Stderr, "selftest: expected 1001 close after replies, got %v (msg=%q)\n", err, closeMsg)
		return 1
	}

	if err := <-shutdownErr; err != nil {
		fmt.Fprintf(os.Stderr, "selftest: Shutdown returned %v\n", err)
		return 1
	}

	// Shared ordinary route remains served after the websocket drain.
	healthURL := "http://" + ln.Addr().String() + "/health"
	resp, err := http.Get(healthURL)
	if err != nil {
		fmt.Fprintf(os.Stderr, "selftest: health request: %v\n", err)
		return 1
	}
	body, err := io.ReadAll(resp.Body)
	_ = resp.Body.Close()
	if err != nil || resp.StatusCode != http.StatusOK || string(body) != "ok" {
		fmt.Fprintf(os.Stderr, "selftest: health = %d %q err=%v, want 200 ok\n", resp.StatusCode, body, err)
		return 1
	}

	fmt.Println("CALC_SHUTDOWN_OK text=7->49 binary=9->81 close=1001 shutdown=nil health=200")
	return 0
}

func main() {
	selfTest := flag.Bool("selftest", false, "start the service, run a calculation and trigger shutdown (used by CI)")
	addr := flag.String("addr", ":8080", "TCP listen address for the calc server")
	flag.Parse()

	if *selfTest {
		os.Exit(runSelfTest())
	}

	if err := runServer(*addr); err != nil {
		log.Fatal(err)
	}
}
