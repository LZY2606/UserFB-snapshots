// Package sessions provides a minimalist and lightweight HTTP session cookie
// implementation for Go. Session cookies are encrypted and authenticated using
// nacl/secretbox.
//
// Example usage:
//
//	package main
//
//	import (
//		"net/http"
//		"time"
//
//		"github.com/golangcollege/sessions"
//	)
//
//	var session *sessions.Session
//	var secret = []byte("u46IpCV9y5Vlur8YvODJEhgOY8m9JVE4")
//
//	func main() {
//		session = sessions.New(secret)
//		session.Lifetime = 3 * time.Hour
//
//		mux := http.NewServeMux()
//		mux.HandleFunc("/put", putHandler)
//		mux.HandleFunc("/get", getHandler)
//		http.ListenAndServe(":4000", session.Enable(mux))
//	}
//
//	func putHandler(w http.ResponseWriter, r *http.Request) {
//		session.Put(r, "msg", "Hello world")
//		w.WriteHeader(200)
//	}
//
//	func getHandler(w http.ResponseWriter, r *http.Request) {
//		msg := session.GetString(r, "msg")
//		w.Write([]byte(msg))
//	}
package sessions

import (
	"bufio"
	"bytes"
	"errors"
	"log"
	"net"
	"net/http"
	"sync"
	"time"
)

const cookieName = "session"

var ErrCookieTooLong = errors.New("session: cookie length greater than 4096 bytes")

// Session holds the configuration settings that you want to use for your sessions.
type Session struct {
	// Domain sets the 'Domain' attribute on the session cookie. By default
	// it will be set to the domain name that the cookie was issued from.
	Domain string

	// HttpOnly sets the 'HttpOnly' attribute on the session cookie. The
	// default value is true.
	HttpOnly bool

	// Lifetime sets the maximum length of time that a session is valid for
	// before it expires. The lifetime is an 'absolute expiry' which is set when
	// the session is first created and does not change. The default value is 24
	// hours.
	Lifetime time.Duration

	// Path sets the 'Path' attribute on the session cookie. The default value
	// is "/". Passing the empty string "" will result in it being set to the
	// path that the cookie was issued from.
	Path string

	// Persist sets whether the session cookie should be persistent or not
	// (i.e. whether it should be retained after a user closes their browser).
	// The default value is true, which means that the session cookie will not
	// be destroyed when the user closes their browser and the appropriate
	// 'Expires' and 'MaxAge' values will be added to the session cookie.
	Persist bool

	// Secure sets the 'Secure' attribute on the session cookie. The default
	// value is false. It's recommended that you set this to true and serve all
	// requests over HTTPS in production environments.
	Secure bool

	// SameSite controls the value of the 'SameSite' attribute on the session
	// cookie. By default this is set to 'SameSite=Lax'. If you want no SameSite
	// attribute or value in the session cookie then you should set this to 0.
	SameSite http.SameSite

	// ErrorHandler allows you to control behaviour when an error is encountered
	// loading or writing the session cookie. By default the client is sent a
	// generic "500 Internal Server Error" response and the actual error message
	// is logged using the standard logger. If a custom ErrorHandler function is
	// provided then control will be passed to this instead.
	ErrorHandler func(http.ResponseWriter, *http.Request, error)

	// Codec is the token encryption/authentication implementation used for
	// session cookies. If nil the default SecretboxCodec (the original
	// nacl/secretbox format) is used. Configure Codec before serving
	// requests; at runtime only RotateKeys changes key state.
	Codec TokenCodec

	// genMu protects currentGen and genID. The published *keyGeneration is
	// immutable and may be used without the lock once snapshotted.
	genMu      sync.RWMutex
	genID      uint64
	currentGen *keyGeneration
	groupMu    sync.Mutex
	groups     map[groupKey]*readGroup
}

// New initializes a new Session object to hold the configuration settings for
// your sessions.
//
// The key parameter is the secret you want to use to authenticate and encrypt
// session cookies. It should be exactly 32 bytes long.
//
// Optionally, the variadic oldKeys parameter can be used to provide an arbitrary
// number of old Keys. This can be used to ensure that valid cookies continue
// to work correctly after key rotation. For live, non-restarting key rotation
// use (*Session).RotateKeys after the Session is serving traffic.
func New(key []byte, oldKeys ...[]byte) *Session {
	keys := make([][32]byte, 1)
	copy(keys[0][:], key)

	for _, key := range oldKeys {
		var newKey [32]byte
		copy(newKey[:], key)
		keys = append(keys, newKey)
	}

	return &Session{
		Domain:       "",
		HttpOnly:     true,
		Lifetime:     24 * time.Hour,
		Path:         "/",
		Persist:      true,
		Secure:       false,
		SameSite:     http.SameSiteLaxMode,
		ErrorHandler: defaultErrorHandler,
		genID:        1,
		currentGen:   &keyGeneration{id: 1, keys: keys},
		groups:       make(map[groupKey]*readGroup),
	}
}

// Enable is middleware which loads and saves session data to and from the
// session cookie. You should use this middleware to wrap ALL handlers which
// need to access to the session data. A common way to do this is to wrap your
// servemux.
//
// Note that session cookies are only sent to the client when the session data
// has been modified, or when a read-only cookie is reissued because it was
// authenticated with a non-primary key after an online key rotation.
//
// Nested Enable calls on the same Session reuse the request's cache and share
// the outermost call's group and single commit; nested calls on other Session
// instances behave as independent middleware layers.
func (s *Session) Enable(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// Same-instance nested Enable: the outermost layer owns loading,
		// the shared group, buffering and the single commit.
		if sc, ok := scopeFromContext(r); ok && sc.session == s {
			next.ServeHTTP(w, r)
			return
		}

		// Take the complete key-generation snapshot at the outermost entry.
		gen := s.snapshotGeneration()
		codec := s.codecOrDefault()

		c, g, rekeyEligible, err := s.loadShared(r, gen, codec)
		if g != nil {
			// Every membership (including a request whose authentication or
			// decoding failed) is released when Enable returns; the registry
			// record is removed once the last member leaves so a later
			// request re-authenticates instead of reusing a failed result.
			defer s.releaseGroup(g)
		}
		if err != nil {
			s.ErrorHandler(w, r, err)
			return
		}

		sc := &requestScope{
			session:       s,
			cache:         c,
			group:         g,
			readGen:       gen,
			rekeyEligible: rekeyEligible,
		}
		r = addCacheToRequestContext(r, c)
		r = addScopeToContext(r, sc)

		bw := &bufferedResponseWriter{ResponseWriter: w}
		next.ServeHTTP(bw, r)

		err = s.commit(w, c, sc, codec)
		if err != nil {
			// The business body was written only into bw's buffer and is
			// never flushed on the error path; the ErrorHandler owns the
			// response from here.
			s.ErrorHandler(w, r, err)
			return
		}

		if bw.code != 0 {
			w.WriteHeader(bw.code)
		}
		w.Write(bw.buf.Bytes())
	})
}

type bufferedResponseWriter struct {
	http.ResponseWriter
	buf  bytes.Buffer
	code int
}

func (bw *bufferedResponseWriter) Write(b []byte) (int, error) {
	return bw.buf.Write(b)
}

func (bw *bufferedResponseWriter) WriteHeader(code int) {
	bw.code = code
}

func (bw *bufferedResponseWriter) Push(target string, opts *http.PushOptions) error {
	if pusher, ok := bw.ResponseWriter.(http.Pusher); ok {
		return pusher.Push(target, opts)
	}
	return http.ErrNotSupported
}

func (bw *bufferedResponseWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	hj := bw.ResponseWriter.(http.Hijacker)
	return hj.Hijack()
}

func (bw *bufferedResponseWriter) Flush() {
	f, ok := bw.ResponseWriter.(http.Flusher)
	if ok == true {
		bw.ResponseWriter.Write(bw.buf.Bytes())
		f.Flush()
		bw.buf.Reset()
	}
}

func defaultErrorHandler(w http.ResponseWriter, r *http.Request, err error) {
	log.Output(2, err.Error())
	http.Error(w, http.StatusText(http.StatusInternalServerError), http.StatusInternalServerError)
}
