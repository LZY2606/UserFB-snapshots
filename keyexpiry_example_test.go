package scs_test

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"time"

	"github.com/alexedwards/scs/v2"
	"github.com/alexedwards/scs/v2/memstore"
)

// ExampleSessionManager_PutWithExpiry demonstrates storing long-lived page
// filter state and a short-lived one-time confirmation code in the same
// session: filters follow the session lifetime via Put, while the
// confirmation code gets an independent two-minute expiry via
// PutWithExpiry. The example drives the LoadAndSave middleware with
// httptest.NewRecorder, so no network listener is required.
func ExampleSessionManager_PutWithExpiry() {
	sm := scs.New()
	// A store without its background cleanup goroutine keeps the example
	// self-contained; per-key expiry is evaluated lazily by SCS itself.
	sm.Store = memstore.NewWithCleanupInterval(0)
	sm.Lifetime = 24 * time.Hour

	mux := http.NewServeMux()

	// The confirmation page issues a code (in a real app it would be sent
	// to the user out-of-band, e.g. by email or SMS). The fixed code keeps
	// the example output deterministic.
	mux.HandleFunc("/confirm/issue", func(w http.ResponseWriter, r *http.Request) {
		const code = "483920"
		sm.PutWithExpiry(r.Context(), "confirm_code", code, 2*time.Minute)

		ttl, ok := sm.RemainingTTL(r.Context(), "confirm_code")
		fmt.Fprintf(w, "issued code=%s ttl=%d ok=%v", code, int(ttl.Seconds()), ok)
	})

	// The confirmation form submits the code. PopString consumes it once.
	mux.HandleFunc("/confirm/verify", func(w http.ResponseWriter, r *http.Request) {
		code := r.URL.Query().Get("code")
		stored := sm.PopString(r.Context(), "confirm_code")
		if stored == "" || stored != code {
			http.Error(w, "invalid or expired confirmation code", http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, "confirmation succeeded")
	})

	handler := sm.LoadAndSave(mux)

	// 1. Load the confirmation page and issue a code in a new session.
	recIssue := httptest.NewRecorder()
	reqIssue := httptest.NewRequest(http.MethodGet, "/confirm/issue", nil)
	handler.ServeHTTP(recIssue, reqIssue)

	fmt.Printf("issue status: %d\n", recIssue.Code)
	fmt.Printf("issue body: %s\n", recIssue.Body.String())

	// Carry the session cookie forward, exactly like a cookie jar would.
	var sessionCookie *http.Cookie
	for _, c := range recIssue.Result().Cookies() {
		if c.Name == "session" {
			sessionCookie = c
		}
	}

	// 2. Submit the correct code.
	recVerify := httptest.NewRecorder()
	reqVerify := httptest.NewRequest(http.MethodGet, "/confirm/verify?code=483920", nil)
	reqVerify.AddCookie(sessionCookie)
	handler.ServeHTTP(recVerify, reqVerify)

	fmt.Printf("verify status: %d\n", recVerify.Code)
	fmt.Printf("verify body: %s\n", recVerify.Body.String())

	// 3. The code is one-time: submitting it again fails.
	recReplay := httptest.NewRecorder()
	reqReplay := httptest.NewRequest(http.MethodGet, "/confirm/verify?code=483920", nil)
	reqReplay.AddCookie(sessionCookie)
	handler.ServeHTTP(recReplay, reqReplay)

	fmt.Printf("replay status: %d\n", recReplay.Code)
	fmt.Printf("replay body: %s\n", strings.TrimSpace(recReplay.Body.String()))

	// Output:
	// issue status: 200
	// issue body: issued code=483920 ttl=120 ok=true
	// verify status: 200
	// verify body: confirmation succeeded
	// replay status: 400
	// replay body: invalid or expired confirmation code
}
