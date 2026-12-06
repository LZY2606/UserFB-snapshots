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
	"context"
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

	// Codec seals and opens session tokens. A nil value means SecretboxCodec.
	// Configure it before the session starts serving requests; at runtime only
	// RotateKeys may change session state.
	Codec TokenCodec

	keysMu sync.Mutex
	keys   *keyGeneration

	groupsMu sync.Mutex
	groups   map[groupKey]*authGroup
}

// New initializes a new Session object to hold the configuration settings for
// your sessions.
//
// The key parameter is the secret you want to use to authenticate and encrypt
// session cookies. It should be exactly 32 bytes long.
//
// Optionally, the variadic oldKeys parameter can be used to provide an arbitrary
// number of old Keys. This can be used to ensure that valid cookies continue
// to work correctly after key rotation. Keys supplied here are part of the
// initial published generation; afterwards RotateKeys publishes new
// generations without interrupting in-flight requests.
func New(key []byte, oldKeys ...[]byte) *Session {
	keys := make([][32]byte, 1+len(oldKeys))
	copy(keys[0][:], key)
	for i, old := range oldKeys {
		copy(keys[i+1][:], old)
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
		keys:         &keyGeneration{keys: keys},
		groups:       make(map[groupKey]*authGroup),
	}
}

// Enable is middleware which loads and saves session data to and from the
// session cookie. You should use this middleware to wrap ALL handlers which
// need to access to the session data. A common way to do this is to wrap your
// servemux.
//
// Note that session cookies are only sent to the client when the session data
// has been modified, or when the cookie was authenticated with an old key and
// the session is therefore being reissued under the current primary key.
//
// Requests carrying identical cookies share a single authentication while they
// overlap in the same middleware instance and key generation; each request
// still decodes its own independent session data.
func (s *Session) Enable(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ctx := r.Context()

		if st, ok := ctx.Value(contextKeyState).(*requestState); ok && st.owner == s {
			// Nested Enable for this same session: reuse the request cache.
			// Only the outermost invocation owns the shared group and performs
			// the single commit.
			bw := &bufferedResponseWriter{ResponseWriter: w}
			next.ServeHTTP(bw, r)
			if bw.code != 0 {
				w.WriteHeader(bw.code)
			}
			w.Write(bw.buf.Bytes())
			return
		}

		var err error
		var modified, destroyed bool
		var read *readContext
		var g *authGroup
		var gkey groupKey

		c, hasCache := ctx.Value(contextKeyCache).(*cache)
		if hasCache && ctx.Value(contextKeyState) == nil {
			// A cache seeded outside Enable (for example MockRequest): reuse it
			// without loading, but still commit as the outermost session.
			r = r.WithContext(context.WithValue(r.Context(), contextKeyState, &requestState{owner: s}))
		} else {
			snap := s.publish()
			var gc *groupContext
			c, gc, err = s.load(r, snap)
			if err != nil {
				s.ErrorHandler(w, r, err)
				return
			}
			read, g, gkey = gc.read, gc.group, gc.key
			r = addCacheToRequestContext(r, c)
			r = r.WithContext(context.WithValue(r.Context(), contextKeyState, &requestState{owner: s}))
		}

		bw := &bufferedResponseWriter{ResponseWriter: w}
		next.ServeHTTP(bw, r)

		c.mu.Lock()
		modified, destroyed = c.modified, c.destroyed
		c.mu.Unlock()

		handled := false
		defer func() {
			if !handled && g != nil {
				s.leaveGroup(gkey, g)
			}
		}()

		switch {
		case destroyed:
			s.deleteCookie(w)
		case modified:
			err = s.saveModified(w, c)
		case read != nil && read.cookie != "" && read.hit >= 0:
			// Reissue the cookie under the current primary key when it was
			// read with an old key, or when the primary key changed before
			// this response committed. The original data and absolute expiry
			// are preserved; the session is not renewed.
			plain, merr := func() ([]byte, error) {
				c.mu.Lock()
				defer c.mu.Unlock()
				return c.marshal()
			}()
			if merr != nil {
				err = merr
				break
			}
			for {
				ws := s.publish()
				if read.hit == 0 && ws.gen == read.gen {
					break
				}
				tok, serr := s.sharedSeal(g, gkey, ws, plain)
				if serr != nil {
					err = serr
					break
				}
				registered, rerr := s.registerCookie(w, ws.gen, c.Expiry, tok)
				if rerr != nil {
					err = rerr
					break
				}
				if registered {
					break
				}
			}
		}

		if g != nil {
			handled = true
			s.leaveGroup(gkey, g)
		}
		if err != nil {
			s.ErrorHandler(w, r, err)
			return
		}

		if bw.code != 0 {
			w.WriteHeader(bw.code)
		}
		w.Write(bw.buf.Bytes())
	})
}

// load returns an independent cache for the request together with the group
// information needed to share authentication and read-only sealing.
func (s *Session) load(r *http.Request, snap *publishSnapshot) (*cache, *groupContext, error) {
	cookie, err := r.Cookie(cookieName)
	if err == http.ErrNoCookie {
		gc := &groupContext{read: &readContext{gen: snap.gen, hit: -1}}
		return newCache(s.Lifetime), gc, nil
	} else if err != nil {
		return nil, nil, err
	}

	return s.loadGrouped(cookie.Value, snap)
}

// saveModified seals and registers a cookie for a request whose session data
// was modified. Each modified request seals its own value; the result is
// discarded and recomputed if a newer generation has been published by the
// time the cookie is registered.
func (s *Session) saveModified(w http.ResponseWriter, c *cache) error {
	c.mu.Lock()
	plain, err := c.marshal()
	c.mu.Unlock()
	if err != nil {
		return err
	}

	for {
		snap := s.publish()
		token, err := snap.codec.Seal(clonePlain(plain), snap.gen.keys[0])
		if err != nil {
			return err
		}

		registered, err := s.registerCookie(w, snap.gen, c.Expiry, token)
		if err != nil {
			return err
		}
		if registered {
			return nil
		}
	}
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
