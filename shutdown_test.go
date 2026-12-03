package melody

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/olahol/melody/task_support/taskcheck"
)

// The four regression groups required by the shutdown task. Every group uses
// real httptest HTTP services and Gorilla clients; ordering is arranged with
// channels and controllable connections rather than sleep guessing.

const stWaitTimeout = 5 * time.Second

func stWaitSignal(t *testing.T, ch <-chan struct{}, what string) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(stWaitTimeout):
		t.Fatalf("timed out waiting for %s", what)
	}
}

func stWaitUntil(t *testing.T, cond func() bool, what string) {
	t.Helper()
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for condition: %s", what)
}

func stTakeError(t *testing.T, ch <-chan error, what string) error {
	t.Helper()
	select {
	case err := <-ch:
		return err
	case <-time.After(stWaitTimeout):
		t.Fatalf("timed out waiting for %s", what)
		return nil
	}
}

func stMustWrite(t *testing.T, c *websocket.Conn, msgType int, payload []byte) {
	t.Helper()
	if err := c.WriteMessage(msgType, payload); err != nil {
		t.Fatalf("write %d-byte message: %v", len(payload), err)
	}
}

func stExpectGoingAway(t *testing.T, c *websocket.Conn) {
	t.Helper()
	_ = c.SetReadDeadline(time.Now().Add(stWaitTimeout))
	_, _, err := c.ReadMessage()
	if !websocket.IsCloseError(err, websocket.CloseGoingAway) {
		t.Fatalf("expected websocket close 1001, got %v", err)
	}
}

func stHTTPStatus(t *testing.T, url string) int {
	t.Helper()
	client := &http.Client{Timeout: 2 * time.Second}
	resp, err := client.Get(url)
	if err != nil {
		t.Fatalf("HTTP GET %s: %v", url, err)
	}
	defer resp.Body.Close()
	_, _ = io.Copy(io.Discard, resp.Body)
	return resp.StatusCode
}

func stWaitSealed(t *testing.T, s *Session) {
	t.Helper()
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		s.sealMu.Lock()
		sealed := s.sendSealed
		s.sealMu.Unlock()
		if sealed {
			return
		}
		runtime.Gosched()
	}
	t.Fatal("session send admission was never sealed")
}

// stHarness bundles a melody instance, a real httptest server with a /ws
// upgrade entry and a /health plain route, plus lifecycle signals.
type stHarness struct {
	t        *testing.T
	m        *Melody
	srv      *httptest.Server
	wsURL    string
	connect  chan *Session
	disconn  chan struct{}
	disconnN atomic.Int32
}

func newSTHarness(t *testing.T, concurrent bool) *stHarness {
	t.Helper()
	h := &stHarness{
		t:       t,
		connect: make(chan *Session, 8),
		disconn: make(chan struct{}, 32),
	}
	h.m = New()
	h.m.Config.ConcurrentMessageHandling = concurrent
	h.m.Config.WriteWait = 30 * time.Second
	h.m.Config.PongWait = 30 * time.Second
	h.m.Config.PingPeriod = time.Hour

	h.m.HandleConnect(func(s *Session) {
		h.connect <- s
	})
	h.m.HandleDisconnect(func(*Session) {
		h.disconnN.Add(1)
		select {
		case h.disconn <- struct{}{}:
		default:
		}
	})

	mux := http.NewServeMux()
	mux.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain")
		_, _ = io.WriteString(w, "ok")
	})
	mux.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		_ = h.m.HandleRequest(w, r)
	})

	h.srv = httptest.NewServer(mux)
	t.Cleanup(h.srv.Close)
	h.wsURL = "ws" + strings.TrimPrefix(h.srv.URL, "http") + "/ws"
	return h
}

func (h *stHarness) dial() *websocket.Conn {
	h.t.Helper()
	c, _, err := websocket.DefaultDialer.Dial(h.wsURL, nil)
	if err != nil {
		h.t.Fatalf("gorilla dial %s: %v", h.wsURL, err)
	}
	h.t.Cleanup(func() { _ = c.Close() })
	return c
}

func (h *stHarness) shutdownAsync(ctx context.Context) <-chan error {
	ch := make(chan error, 1)
	go func() { ch <- h.m.Shutdown(ctx) }()
	return ch
}

func (h *stHarness) takeConnect() *Session {
	h.t.Helper()
	select {
	case s := <-h.connect:
		return s
	case <-time.After(stWaitTimeout):
		h.t.Fatal("HandleConnect was not called")
		return nil
	}
}

// stGateConn is a net.Conn wrapper that can hold server writes at a chosen
// point (a frame stuck in the network write) or fail them on demand, without
// sleeping or relying on kernel buffer sizing.
type stGateConn struct {
	net.Conn
	entered chan struct{}
	release chan struct{}
	blockMu sync.Mutex
	block   bool
	fail    atomic.Bool
	once    sync.Once
}

func newSTGateConn(c net.Conn) *stGateConn {
	return &stGateConn{Conn: c, entered: make(chan struct{}), release: make(chan struct{})}
}

func (g *stGateConn) ArmBlock() {
	g.blockMu.Lock()
	g.block = true
	g.blockMu.Unlock()
}

func (g *stGateConn) ArmFail() { g.fail.Store(true) }

func (g *stGateConn) Release() {
	select {
	case <-g.release:
	default:
		close(g.release)
	}
}

func (g *stGateConn) Write(p []byte) (int, error) {
	if g.fail.Load() {
		return 0, errors.New("stGate: simulated network write failure")
	}
	g.blockMu.Lock()
	block := g.block
	g.blockMu.Unlock()
	if block {
		g.once.Do(func() { close(g.entered) })
		<-g.release
	}
	return g.Conn.Write(p)
}

type stGateListener struct {
	net.Listener
	mu   sync.Mutex
	last *stGateConn
}

func newSTGateListener(base net.Listener) *stGateListener {
	return &stGateListener{Listener: base}
}

func (l *stGateListener) Accept() (net.Conn, error) {
	c, err := l.Listener.Accept()
	if err != nil {
		return nil, err
	}
	g := newSTGateConn(c)
	l.mu.Lock()
	l.last = g
	l.mu.Unlock()
	return g, nil
}

func (l *stGateListener) Last() *stGateConn {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.last
}

// newGateHarness starts an httptest service whose listener wraps every
// connection in a controllable gate.
func newGateHarness(t *testing.T) (*Melody, *httptest.Server, *stGateListener, chan struct{}, *atomic.Int32) {
	t.Helper()
	m := New()
	m.Config.WriteWait = 30 * time.Second
	m.Config.PongWait = 30 * time.Second
	m.Config.PingPeriod = time.Hour

	disconn := make(chan struct{}, 8)
	var disconnN atomic.Int32
	m.HandleDisconnect(func(*Session) {
		disconnN.Add(1)
		select {
		case disconn <- struct{}{}:
		default:
		}
	})

	mux := http.NewServeMux()
	mux.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) {
		_, _ = io.WriteString(w, "ok")
	})
	mux.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		_ = m.HandleRequest(w, r)
	})

	ts := httptest.NewUnstartedServer(mux)
	gate := newSTGateListener(ts.Listener)
	ts.Listener = gate
	ts.Start()
	t.Cleanup(ts.Close)
	return m, ts, gate, disconn, &disconnN
}

type stDialResult struct {
	c   *websocket.Conn
	err error
}

func stTakeDial(t *testing.T, ch <-chan stDialResult) stDialResult {
	t.Helper()
	select {
	case r := <-ch:
		return r
	case <-time.After(stWaitTimeout):
		t.Fatal("dial did not finish")
		return stDialResult{}
	}
}

func stDialAsync(t *testing.T, url string) <-chan stDialResult {
	t.Helper()
	ch := make(chan stDialResult, 1)
	go func() {
		c, _, err := websocket.DefaultDialer.Dial(url, nil)
		ch <- stDialResult{c: c, err: err}
	}()
	return ch
}

// TestShutdownAdmission covers context validation, the post-switch HTTP 503
// gate with ErrShuttingDown, a blocked Upgrade that crosses the switch, and
// an upgrade failure releasing its shutdown work.
func TestShutdownAdmission(t *testing.T) {
	// --- nil / already-canceled contexts must be rejected without mutation.
	m0 := New()
	m0.HandleMessage(func(s *Session, b []byte) { _ = s.Write(b) })

	err := m0.Shutdown(nil)
	taskcheck.Check(t, errors.Is(err, ErrInvalidContext), "nil context must return ErrInvalidContext, got "+fmt.Sprint(err))
	taskcheck.Check(t, !m0.IsClosed(), "nil-context Shutdown must not change the instance")

	canceledCtx, cancel := context.WithCancel(context.Background())
	cancel()
	err = m0.Shutdown(canceledCtx)
	taskcheck.Check(t, errors.Is(err, context.Canceled), "already-canceled context must return ctx.Err(), got "+fmt.Sprint(err))
	taskcheck.Check(t, !m0.IsClosed(), "canceled-context Shutdown must not change the instance")

	srv0 := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = m0.HandleRequest(w, r)
	}))
	defer srv0.Close()
	c0, _, dialErr := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(srv0.URL, "http")+"/ws", nil)
	taskcheck.Check(t, dialErr == nil, "instance still upgrades after rejected Shutdown calls: "+fmt.Sprint(dialErr))
	if dialErr == nil {
		_ = c0.SetReadDeadline(time.Now().Add(3 * time.Second))
		stMustWrite(t, c0, websocket.TextMessage, []byte("echo"))
		_, got, readErr := c0.ReadMessage()
		taskcheck.Check(t, readErr == nil && string(got) == "echo", "rejected Shutdown calls leave calculation/echo serving, got "+fmt.Sprintf("%q %v", got, readErr))
		_ = c0.Close()
	}

	// --- after a clean empty Shutdown, new upgrades get 503 + ErrShuttingDown.
	m1 := New()
	wsErrs := make(chan error, 8)
	mux1 := http.NewServeMux()
	mux1.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) { _, _ = io.WriteString(w, "ok") })
	mux1.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) { wsErrs <- m1.HandleRequest(w, r) })
	srv1 := httptest.NewServer(mux1)
	defer srv1.Close()

	taskcheck.Check(t, m1.Shutdown(context.Background()) == nil, "Shutdown of an empty instance returns nil")

	status := stHTTPStatus(t, srv1.URL+"/ws")
	taskcheck.Check(t, status == http.StatusServiceUnavailable, "post-shutdown upgrade must answer HTTP 503, got "+fmt.Sprint(status))

	wsErr := stTakeError(t, wsErrs, "recorded /ws HandleRequest error")
	taskcheck.Check(t, errors.Is(wsErr, ErrShuttingDown), "HandleRequest must return ErrShuttingDown after switch, got "+fmt.Sprint(wsErr))

	healthStatus := stHTTPStatus(t, srv1.URL+"/health")
	taskcheck.Check(t, healthStatus == http.StatusOK, "shared HTTP /health route stays 200, got "+fmt.Sprint(healthStatus))
	taskcheck.Check(t, m1.Shutdown(context.Background()) == nil, "repeat Shutdown joins the same nil result")

	// --- upgrade already admitted but stuck in CheckOrigin when Shutdown starts:
	// it may finish 101, must hand off to the draining instance and be drained.
	m2 := New()
	checkEntered := make(chan struct{})
	releaseCheck := make(chan struct{})
	m2.Upgrader.CheckOrigin = func(*http.Request) bool {
		close(checkEntered)
		<-releaseCheck
		return true
	}
	connect2 := make(chan struct{}, 1)
	disconn2 := make(chan struct{}, 4)
	var disconn2N atomic.Int32
	var msgCalls2 atomic.Int32
	m2.HandleConnect(func(*Session) { connect2 <- struct{}{} })
	m2.HandleDisconnect(func(*Session) {
		disconn2N.Add(1)
		disconn2 <- struct{}{}
	})
	m2.HandleMessage(func(*Session, []byte) { msgCalls2.Add(1) })

	hrErr2 := make(chan error, 1)
	mux2 := http.NewServeMux()
	mux2.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) { hrErr2 <- m2.HandleRequest(w, r) })
	srv2 := httptest.NewServer(mux2)
	defer srv2.Close()
	url2 := "ws" + strings.TrimPrefix(srv2.URL, "http") + "/ws"

	dialCh2 := stDialAsync(t, url2)
	stWaitSignal(t, checkEntered, "blocking CheckOrigin entered")

	sd2 := make(chan error, 1)
	ctx2, cancel2 := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel2()
	go func() { sd2 <- m2.Shutdown(ctx2) }()
	stWaitUntil(t, m2.shut.isStarted, "shutdown switch while upgrade is stuck")
	select {
	case err := <-sd2:
		t.Fatalf("Shutdown must wait for the stuck upgrade handoff, returned %v", err)
	default:
	}

	close(releaseCheck)
	dr2 := stTakeDial(t, dialCh2)
	taskcheck.Check(t, dr2.err == nil && dr2.c != nil, "stuck upgrade still completes 101 after the switch: "+fmt.Sprint(dr2.err))
	if dr2.c != nil {
		defer dr2.c.Close()
		stWaitSignal(t, connect2, "HandleConnect fires for the handed-off upgrade")
		stExpectGoingAway(t, dr2.c)
	}
	taskcheck.Check(t, stTakeError(t, sd2, "late-upgrade Shutdown") == nil, "Shutdown drains the handed-off upgrade and returns nil")
	stWaitSignal(t, disconn2, "disconnect for late upgrade")
	taskcheck.Check(t, disconn2N.Load() == 1, "late upgrade disconnect fires exactly once")
	taskcheck.Check(t, msgCalls2.Load() == 0, "handed-off late upgrade starts no new business callback")
	hrErr := stTakeError(t, hrErr2, "late-upgrade HandleRequest return")
	taskcheck.Check(t, hrErr == nil, "the blocked HandleRequest call returns nil after drain, got "+fmt.Sprint(hrErr))

	// --- an upgrade that fails (origin rejected) releases its ticket; Shutdown proceeds.
	m3 := New()
	m3.Upgrader.CheckOrigin = func(*http.Request) bool { return false }
	srv3 := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = m3.HandleRequest(w, r)
	}))
	defer srv3.Close()
	_, _, dialErr3 := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(srv3.URL, "http")+"/ws", nil)
	taskcheck.Check(t, errors.Is(dialErr3, websocket.ErrBadHandshake), "rejected upgrade surfaces bad handshake, got "+fmt.Sprint(dialErr3))
	taskcheck.Check(t, m3.Shutdown(context.Background()) == nil, "failed upgrade releases shutdown work and Shutdown returns nil")
}

// TestShutdownHandlers replays accepted text/binary callbacks in both
// Config.ConcurrentMessageHandling modes, the post-switch message boundary
// and the post-seal send rejection.
func TestShutdownHandlers(t *testing.T) {
	runHandlerMode(t, false)
	runHandlerMode(t, true)
	runBinaryHandlerDrain(t)
}

func runHandlerMode(t *testing.T, concurrent bool) {
	t.Helper()
	h := newSTHarness(t, concurrent)

	entered := make(chan struct{})
	release := make(chan struct{})
	var calls atomic.Int32
	lateCallback := make(chan struct{}, 1)

	h.m.HandleMessage(func(s *Session, b []byte) {
		calls.Add(1)
		if string(b) == "7" {
			close(entered)
			<-release
			if err := s.Write([]byte("49")); err != nil {
				t.Errorf("final reply Write: %v", err)
			}
			return
		}
		// Any message dispatched after the switch must be recorded as failure.
		select {
		case lateCallback <- struct{}{}:
		default:
		}
	})

	sent49 := make(chan struct{}, 1)
	var sentN atomic.Int32
	h.m.HandleSentMessage(func(s *Session, b []byte) {
		sentN.Add(1)
		if string(b) == "49" {
			select {
			case sent49 <- struct{}{}:
			default:
			}
		}
	})

	c := h.dial()
	sess := h.takeConnect()
	_ = c.SetReadDeadline(time.Now().Add(15 * time.Second))
	stMustWrite(t, c, websocket.TextMessage, []byte("7"))
	stWaitSignal(t, entered, fmt.Sprintf("mode concurrent=%v first callback admitted", concurrent))

	sd := h.shutdownAsync(context.Background())
	stWaitUntil(t, h.m.shut.isStarted, "shutdown switch")

	// This message is read after the admission boundary switched: it must not
	// start a callback in either handling mode.
	stMustWrite(t, c, websocket.TextMessage, []byte("8"))

	close(release)

	// Once the accepted callback returned, the connection send gate seals.
	stWaitSealed(t, sess)
	lateSendErr := sess.Write([]byte("late-after-seal"))
	taskcheck.Check(t, errors.Is(lateSendErr, ErrShuttingDown),
		fmt.Sprintf("concurrent=%v: send after seal returns ErrShuttingDown, got %v", concurrent, lateSendErr))

	_ = c.SetReadDeadline(time.Now().Add(15 * time.Second))
	_, msg, readErr := c.ReadMessage()
	taskcheck.Check(t, readErr == nil && string(msg) == "49",
		fmt.Sprintf("concurrent=%v: accepted text callback delivered 49, got %q %v", concurrent, msg, readErr))

	stWaitSignal(t, sent49, "sent callback for the final reply")
	taskcheck.Check(t, sentN.Load() >= 1, fmt.Sprintf("concurrent=%v: sent callback ran for the final reply", concurrent))

	stExpectGoingAway(t, c)
	sdErr := stTakeError(t, sd, "mode Shutdown")
	taskcheck.Check(t, sdErr == nil, fmt.Sprintf("concurrent=%v: Shutdown returns nil after drain, got %v", concurrent, sdErr))

	stWaitSignal(t, h.disconn, "disconnect")
	taskcheck.Check(t, h.disconnN.Load() == 1, fmt.Sprintf("concurrent=%v: disconnect callback exactly once", concurrent))
	taskcheck.Check(t, calls.Load() == 1, fmt.Sprintf("concurrent=%v: only the pre-switch message ran a callback (calls=%d)", concurrent, calls.Load()))

	select {
	case <-lateCallback:
		taskcheck.Check(t, false, fmt.Sprintf("concurrent=%v: post-switch message started a callback", concurrent))
	default:
		taskcheck.Check(t, true, fmt.Sprintf("concurrent=%v: post-switch message never starts a callback", concurrent))
	}
}

func runBinaryHandlerDrain(t *testing.T) {
	t.Helper()
	h := newSTHarness(t, true)

	entered := make(chan struct{})
	release := make(chan struct{})
	var binCalls atomic.Int32
	h.m.HandleMessageBinary(func(s *Session, b []byte) {
		binCalls.Add(1)
		close(entered)
		<-release
		if len(b) == 1 {
			_ = s.WriteBinary([]byte{b[0] * b[0]})
		}
	})

	c := h.dial()
	_ = c.SetReadDeadline(time.Now().Add(15 * time.Second))
	stMustWrite(t, c, websocket.BinaryMessage, []byte{9})
	stWaitSignal(t, entered, "binary callback admitted")

	sd := h.shutdownAsync(context.Background())
	stWaitUntil(t, h.m.shut.isStarted, "shutdown switch for binary")
	close(release)

	typ, bin, err := c.ReadMessage()
	taskcheck.Check(t, err == nil && typ == websocket.BinaryMessage && len(bin) == 1 && bin[0] == 81,
		fmt.Sprintf("accepted binary callback delivers square 81, got type=%d %v err=%v", typ, bin, err))

	stExpectGoingAway(t, c)
	taskcheck.Check(t, stTakeError(t, sd, "binary Shutdown") == nil, "binary drain Shutdown returns nil")
	stWaitSignal(t, h.disconn, "binary disconnect")
	taskcheck.Check(t, binCalls.Load() == 1 && h.disconnN.Load() == 1, "binary callback and disconnect each happen exactly once")
}

// TestShutdownReplies focuses on reply completion ordering: a final frame
// stuck in a network write, several queued frames in order, and a network
// write failure cleanup.
func TestShutdownReplies(t *testing.T) {
	// --- A. callback returned but its final frame is stuck inside Write.
	m, ts, gate, disconn, disconnN := newGateHarness(t)

	entered := make(chan struct{})
	releaseHandler := make(chan struct{})
	handlerReturned := make(chan struct{})
	sent49 := make(chan struct{}, 1)
	var sentN atomic.Int32

	m.HandleMessage(func(s *Session, b []byte) {
		close(entered)
		<-releaseHandler
		_ = s.Write([]byte("49"))
		close(handlerReturned)
	})
	m.HandleSentMessage(func(s *Session, b []byte) {
		sentN.Add(1)
		if string(b) == "49" {
			select {
			case sent49 <- struct{}{}:
			default:
			}
		}
	})

	url := "ws" + strings.TrimPrefix(ts.URL, "http") + "/ws"
	dr := stTakeDial(t, stDialAsync(t, url))
	taskcheck.Check(t, dr.err == nil && dr.c != nil, "gate harness dial: "+fmt.Sprint(dr.err))
	c := dr.c
	defer c.Close()
	gc := gate.Last()
	taskcheck.Check(t, gc != nil, "gate connection wrapper installed")

	_ = c.SetReadDeadline(time.Now().Add(20 * time.Second))
	stMustWrite(t, c, websocket.TextMessage, []byte("7"))
	stWaitSignal(t, entered, "reply callback entered")

	sd := make(chan error, 1)
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	go func() { sd <- m.Shutdown(ctx) }()
	stWaitUntil(t, m.shut.isStarted, "shutdown started around stuck write")

	gc.ArmBlock()
	close(releaseHandler)
	stWaitSignal(t, handlerReturned, "callback returned after enqueueing reply")
	stWaitSignal(t, gc.entered, "final reply entered blocked network write")

	select {
	case <-sent49:
		taskcheck.Check(t, false, "sent callback must not run before the stuck write completes")
	default:
		taskcheck.Check(t, true, "drain waits for the in-flight write and its sent callback")
	}
	select {
	case err := <-sd:
		taskcheck.Check(t, false, "Shutdown must not return while the final frame is stuck: "+fmt.Sprint(err))
	default:
		taskcheck.Check(t, true, "Shutdown remains blocked on the stuck reply write")
	}

	gc.Release()

	_, msg, err := c.ReadMessage()
	taskcheck.Check(t, err == nil && string(msg) == "49", "stuck final reply is delivered after write release: "+fmt.Sprintf("%q %v", msg, err))
	stWaitSignal(t, sent49, "sent callback after frame reached the connection")
	taskcheck.Check(t, sentN.Load() >= 1, "sent callback accounting observed")

	stExpectGoingAway(t, c)
	taskcheck.Check(t, stTakeError(t, sd, "stuck-write Shutdown") == nil, "Shutdown completes after reply flush and 1001")
	stWaitSignal(t, disconn, "disconnect after stuck-write drain")
	taskcheck.Check(t, disconnN.Load() == 1, "disconnect exactly once after reply drain")
	taskcheck.Check(t, stHTTPStatus(t, ts.URL+"/health") == http.StatusOK, "shared health route available during/after reply drain")

	// --- B. several frames already queued are delivered in order before 1001.
	h2 := newSTHarness(t, false)
	var handlerCalls2 atomic.Int32
	var sentN2 atomic.Int32
	sentSig2 := make(chan struct{}, 8)
	h2.m.HandleMessage(func(s *Session, b []byte) {
		handlerCalls2.Add(1)
		for _, x := range []string{"11", "22", "33"} {
			_ = s.Write([]byte(x))
		}
	})
	h2.m.HandleSentMessage(func(*Session, []byte) {
		sentN2.Add(1)
		select {
		case sentSig2 <- struct{}{}:
		default:
		}
	})
	c2 := h2.dial()
	_ = c2.SetReadDeadline(time.Now().Add(15 * time.Second))
	stMustWrite(t, c2, websocket.TextMessage, []byte("7"))
	for i := 0; i < 3; i++ {
		stWaitSignal(t, sentSig2, fmt.Sprintf("queued frame %d sent", i+1))
	}
	sd2 := h2.shutdownAsync(context.Background())
	stWaitUntil(t, h2.m.shut.isStarted, "shutdown after queued frames")
	for _, want := range []string{"11", "22", "33"} {
		_, got, readErr := c2.ReadMessage()
		taskcheck.Check(t, readErr == nil && string(got) == want, "queued frame delivered in order "+want+": "+fmt.Sprintf("%q %v", got, readErr))
	}
	stExpectGoingAway(t, c2)
	taskcheck.Check(t, stTakeError(t, sd2, "queued-frames Shutdown") == nil, "Shutdown nil after queued frames")
	stWaitSignal(t, h2.disconn, "queued-frames disconnect")
	taskcheck.Check(t, sentN2.Load() == 3 && handlerCalls2.Load() == 1 && h2.disconnN.Load() == 1,
		"three sent callbacks, one handler, one disconnect")

	// --- C. a network write failure is reported to HandleError and cleans up.
	m3, ts3, gate3, disconn3, disconnN3 := newGateHarness(t)
	writeErrCh := make(chan error, 1)
	m3.HandleError(func(_ *Session, err error) {
		select {
		case writeErrCh <- err:
		default:
		}
	})
	entered3 := make(chan struct{})
	release3 := make(chan struct{})
	m3.HandleMessage(func(s *Session, b []byte) {
		close(entered3)
		<-release3
		_ = s.Write([]byte("49"))
	})

	dr3 := stTakeDial(t, stDialAsync(t, "ws"+strings.TrimPrefix(ts3.URL, "http")+"/ws"))
	taskcheck.Check(t, dr3.err == nil, "failure-scenario dial: "+fmt.Sprint(dr3.err))
	c3 := dr3.c
	defer c3.Close()
	gc3 := gate3.Last()
	taskcheck.Check(t, gc3 != nil, "failure-scenario gate connection installed")
	gc3.ArmFail()

	_ = c3.SetReadDeadline(time.Now().Add(15 * time.Second))
	stMustWrite(t, c3, websocket.TextMessage, []byte("7"))
	stWaitSignal(t, entered3, "failure scenario callback entered")

	sd3 := make(chan error, 1)
	go func() { sd3 <- m3.Shutdown(context.Background()) }()
	stWaitUntil(t, m3.shut.isStarted, "shutdown for write-failure scenario")
	close(release3)

	writeErr := stTakeError(t, writeErrCh, "HandleError write-failure report")
	taskcheck.Check(t, writeErr != nil, "network write failure is reported through HandleError: "+fmt.Sprint(writeErr))

	_, _, clientErr := c3.ReadMessage()
	taskcheck.Check(t, clientErr != nil, "client connection is cleaned up after write failure: "+fmt.Sprint(clientErr))
	taskcheck.Check(t, stTakeError(t, sd3, "write-failure Shutdown") == nil, "Shutdown does not wait on an impossible write count")
	stWaitSignal(t, disconn3, "disconnect after write-failure cleanup")
	taskcheck.Check(t, disconnN3.Load() == 1, "write-failure connection disconnects exactly once")
}

// TestShutdownDeadline covers the first context's force deadline: its error
// is returned, transports are closed, slow callbacks are not killed and get
// one disconnect afterwards, and later Shutdown calls join the same result.
func TestShutdownDeadline(t *testing.T) {
	h := newSTHarness(t, true)

	entered := make(chan struct{})
	release := make(chan struct{})
	var callbackDone atomic.Int32
	h.m.HandleMessage(func(s *Session, b []byte) {
		close(entered)
		<-release
		callbackDone.Add(1)
	})

	c := h.dial()
	_ = c.SetReadDeadline(time.Now().Add(10 * time.Second))
	stMustWrite(t, c, websocket.TextMessage, []byte("7"))
	stWaitSignal(t, entered, "slow callback admitted before deadline")

	deadlineCtx, cancel := context.WithTimeout(context.Background(), 150*time.Millisecond)
	defer cancel()
	sd := h.shutdownAsync(deadlineCtx)
	sdErr := stTakeError(t, sd, "deadline Shutdown return")
	taskcheck.Check(t, errors.Is(sdErr, context.DeadlineExceeded), "first Shutdown returns its context deadline error, got "+fmt.Sprint(sdErr))

	// The forced teardown closes the transport; the client read fails.
	_, _, readErr := c.ReadMessage()
	taskcheck.Check(t, readErr != nil, "deadline force-closes the transport so the client read fails: "+fmt.Sprint(readErr))

	// The blocked callback is still running, so no disconnect may fire yet.
	taskcheck.Check(t, h.disconnN.Load() == 0, "disconnect waits for the still-running accepted callback")

	// Ordinary shared HTTP routing is unaffected by the force deadline.
	taskcheck.Check(t, stHTTPStatus(t, h.srv.URL+"/health") == http.StatusOK, "shared /health route still 200 during deadline teardown")

	// Let the callback finish: it is never killed, and exactly one disconnect
	// notification completes afterwards.
	close(release)
	stWaitSignal(t, h.disconn, "disconnect after slow callback returns")
	taskcheck.Check(t, callbackDone.Load() == 1 && h.disconnN.Load() == 1,
		"slow callback ran once and exactly one disconnect fired after it")

	// A later Shutdown with its own context joins the shared deadline result
	// and waits for the background drain to finish.
	joinCtx, joinCancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer joinCancel()
	joinErr := h.m.Shutdown(joinCtx)
	taskcheck.Check(t, errors.Is(joinErr, context.DeadlineExceeded), "repeat Shutdown joins the shared deadline result, got "+fmt.Sprint(joinErr))

	// New upgrades after the whole sequence are still refused with 503.
	taskcheck.Check(t, stHTTPStatus(t, h.srv.URL+"/ws") == http.StatusServiceUnavailable, "post-deadline upgrade still gets 503")
	taskcheck.Check(t, stHTTPStatus(t, h.srv.URL+"/health") == http.StatusOK, "shared /health route still 200 after deadline shutdown")
}
