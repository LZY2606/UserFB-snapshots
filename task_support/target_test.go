package tasksupport

import (
	"bytes"
	"encoding/base64"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/justinas/nosurf"
	"github.com/justinas/nosurf/task_support/taskcheck"
)

// Fixed test data: a sample session identifier and a sample signing key.
var (
	testSessionID  = "task-support-session"
	testBindingKey = []byte("0123456789abcdef0123456789abcdef") // exactly 32 bytes
)

// boundApp is a tiny in-memory application guarded by a CSRFHandler
// with a session binding. It bumps its generation on /rotate,
// imitating a login/logout/workspace switch.
type boundApp struct {
	guard      *nosurf.CSRFHandler
	generation uint64
	handled    int
	lookups    int
	lastReason error
}

func newBoundApp(t *testing.T, key []byte) *boundApp {
	t.Helper()

	a := &boundApp{generation: 1}
	a.guard = nosurf.New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		a.handled++
		token := nosurf.Token(r)
		if r.URL.Path == "/rotate" {
			a.generation++
			token = a.guard.RegenerateToken(w, r)
		}
		_, _ = io.WriteString(w, token)
	}))
	a.guard.SetFailureHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		a.lastReason = nosurf.Reason(r)
		http.Error(w, http.StatusText(nosurf.FailureCode), nosurf.FailureCode)
	}))

	if key != nil {
		err := a.guard.SetSessionBinding(key, func(*http.Request) (string, uint64) {
			a.lookups++
			return testSessionID, a.generation
		})
		if err != nil {
			t.Fatalf("SetSessionBinding with a valid configuration: %v", err)
		}
	}

	return a
}

// request drives the guard in memory; no port is ever opened.
func (a *boundApp) request(method, path, token string, cookie *http.Cookie) *httptest.ResponseRecorder {
	req := httptest.NewRequest(method, "https://docs.example"+path, nil)
	req.Header.Set("Origin", "https://docs.example")
	if token != "" {
		req.Header.Set(nosurf.HeaderName, token)
	}
	if cookie != nil {
		req.AddCookie(cookie)
	}
	rr := httptest.NewRecorder()
	a.guard.ServeHTTP(rr, req)
	return rr
}

// TestPolicyNormal walks the full lifecycle: reading a form,
// submitting it, rotating to the next session generation
// mid-request and re-reading afterwards.
func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		app := newBoundApp(t, testBindingKey)

		// Reading the form initializes a cookie/token pair.
		form := app.request("GET", "/form", "", nil)
		cookies := form.Result().Cookies()
		c.Check(form.Code == http.StatusOK, "form read status = %d", form.Code)
		c.Check(len(cookies) == 1, "form read issues exactly one cookie, got %d", len(cookies))
		oldToken := form.Body.String()
		c.Check(oldToken != "", "form read exposes a masked token via Token(r)")
		c.Check(app.handled == 1, "form read reached the handler")

		// The cookie carries no readable session identifier.
		raw, err := base64.StdEncoding.DecodeString(cookies[0].Value)
		c.Check(err == nil && len(raw) == 64, "bound cookie decodes to token+tag (64 bytes), got %d", len(raw))
		c.Check(!strings.Contains(cookies[0].Value, testSessionID) && !bytes.Contains(raw, []byte(testSessionID)),
			"cookie must not contain the readable session identifier")

		// A normal submit with the pair passes.
		submit := app.request("POST", "/update", oldToken, cookies[0])
		c.Check(submit.Code == http.StatusOK, "submit status = %d", submit.Code)
		c.Check(app.handled == 2, "submit reached the handler")

		// The application switches to the next generation within
		// the request; the regenerated token and cookie must move
		// to the new generation right away.
		rotate := app.request("POST", "/rotate", oldToken, cookies[0])
		newCookies := rotate.Result().Cookies()
		newToken := rotate.Body.String()
		c.Check(rotate.Code == http.StatusOK, "rotate status = %d", rotate.Code)
		c.Check(app.generation == 2, "generation advanced to %d", app.generation)
		c.Check(len(newCookies) == 1, "rotate sets one replacement cookie, got %d", len(newCookies))
		c.Check(newCookies[0].Value != cookies[0].Value, "replacement cookie differs from the old one")
		c.Check(newToken != "" && newToken != oldToken, "Token(r) returns the new value within the same request")

		// Re-reading with the new pair keeps it untouched.
		reread := app.request("GET", "/form", "", newCookies[0])
		c.Check(reread.Code == http.StatusOK, "re-read status = %d", reread.Code)
		c.Check(len(reread.Result().Cookies()) == 0, "a valid cookie is not rewritten on reads")
		c.Check(reread.Body.String() != "", "re-read still exposes a token")

		// And the new pair submits fine.
		again := app.request("POST", "/update", newToken, newCookies[0])
		c.Check(again.Code == http.StatusOK, "new pair submit status = %d", again.Code)
		c.Check(app.handled == 5, "handler ran for every accepted request, ran %d", app.handled)
	})
}

// TestPolicyBoundary covers configuration validation, rejection of
// stale or tampered pairs, single evaluation of the session lookup
// and the preserved legacy behavior when no binding is configured.
func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		lookup := func(*http.Request) (string, uint64) { return testSessionID, 1 }

		// Configuration validation.
		h := nosurf.New(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {}))
		c.Check(h.SetSessionBinding(testBindingKey, nil) == nosurf.ErrBindingLookupNil,
			"nil lookup must be rejected")
		c.Check(h.SetSessionBinding(testBindingKey[:31], lookup) == nosurf.ErrBindingKeyTooShort,
			"a 31-byte key must be rejected")
		c.Check(h.SetSessionBinding(testBindingKey, lookup) == nil,
			"a 32-byte key must be accepted")
		c.Check(h.SetSessionBinding(make([]byte, 64), lookup) == nil,
			"a longer key must be accepted")

		// The middleware holds its own copy of the key: mutating the
		// caller's slice afterwards must not affect issued cookies.
		mutable := append([]byte(nil), testBindingKey...)
		app := newBoundApp(t, mutable)
		form := app.request("GET", "/form", "", nil)
		cookie := form.Result().Cookies()[0]
		token := form.Body.String()
		for i := range mutable {
			mutable[i] ^= 0xff
		}
		submit := app.request("POST", "/update", token, cookie)
		c.Check(submit.Code == http.StatusOK,
			"mutating the caller's key slice must not break the binding, status = %d", submit.Code)

		// The session state is looked up exactly once per unchanged request.
		c.Check(app.lookups == 2, "two unchanged requests must cause two lookups, got %d", app.lookups)

		// Rotation and stale-pair rejection.
		app2 := newBoundApp(t, testBindingKey)
		first := app2.request("GET", "/form", "", nil)
		oldCookie := first.Result().Cookies()[0]
		oldToken := first.Body.String()

		rotate := app2.request("POST", "/rotate", oldToken, oldCookie)
		c.Check(rotate.Code == http.StatusOK, "rotate status = %d", rotate.Code)
		c.Check(app2.lookups == 3,
			"rotate re-reads the changed session state (1+2 lookups), got %d", app2.lookups)

		handledBefore := app2.handled
		stale := app2.request("POST", "/update", oldToken, oldCookie)
		c.Check(stale.Code == nosurf.FailureCode, "stale pair rejected with the failure code, got %d", stale.Code)
		c.Check(app2.handled == handledBefore, "business handler must not run for a stale pair")
		c.Check(app2.lastReason == nosurf.ErrBadToken,
			"stale pair fails with ErrBadToken, got %v", app2.lastReason)

		// A read with a stale cookie initializes a fresh pair for
		// the forms to come.
		refresh := app2.request("GET", "/form", "", oldCookie)
		refreshed := refresh.Result().Cookies()
		c.Check(refresh.Code == http.StatusOK && len(refreshed) == 1,
			"stale read issues a replacement cookie, status = %d cookies = %d", refresh.Code, len(refreshed))
		c.Check(refreshed[0].Value != oldCookie.Value, "replacement cookie differs from the stale one")
		freshSubmit := app2.request("POST", "/update", refresh.Body.String(), refreshed[0])
		c.Check(freshSubmit.Code == http.StatusOK, "the fresh pair is accepted, status = %d", freshSubmit.Code)

		// A tampered cookie is rejected before the handler runs.
		tampered := *refreshed[0]
		raw, err := base64.StdEncoding.DecodeString(tampered.Value)
		if err != nil || len(raw) == 0 {
			t.Fatalf("decoding the issued cookie: %v", err)
		}
		raw[0] ^= 0x01
		tampered.Value = base64.StdEncoding.EncodeToString(raw)
		handledBefore = app2.handled
		bad := app2.request("POST", "/update", refresh.Body.String(), &tampered)
		c.Check(bad.Code == nosurf.FailureCode && app2.handled == handledBefore,
			"tampered cookie rejected before the handler, status = %d", bad.Code)

		// Without SetSessionBinding the historical behavior stays:
		// a bare 32-byte token in the cookie and the usual checks.
		plain := newBoundApp(t, nil)
		plainForm := plain.request("GET", "/form", "", nil)
		plainCookies := plainForm.Result().Cookies()
		c.Check(plainForm.Code == http.StatusOK && len(plainCookies) == 1,
			"plain handler still issues one cookie, status = %d", plainForm.Code)
		plainRaw, err := base64.StdEncoding.DecodeString(plainCookies[0].Value)
		c.Check(err == nil && len(plainRaw) == 32,
			"plain cookie holds a bare 32-byte token, got %d bytes", len(plainRaw))
		plainSubmit := plain.request("POST", "/update", plainForm.Body.String(), plainCookies[0])
		c.Check(plainSubmit.Code == http.StatusOK, "plain submit still passes, status = %d", plainSubmit.Code)
		c.Check(plain.lookups == 0, "no binding configured, no session lookups, got %d", plain.lookups)
	})
}
