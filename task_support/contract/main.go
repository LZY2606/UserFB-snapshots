package main

import (
	"bytes"
	"fmt"
	"github.com/justinas/nosurf"
	"io"
	"net/http"
	"net/http/httptest"
)

func must(ok bool, label string) {
	if !ok {
		panic("session binding: " + label)
	}
}
func main() {
	var guard *nosurf.CSRFHandler
	generation := uint64(1)
	handled := 0
	guard = nosurf.New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		handled++
		token := nosurf.Token(r)
		if r.URL.Path == "/rotate" {
			generation++
			token = guard.RegenerateToken(w, r)
			must(token != "" && token == nosurf.Token(r), "regeneration updates current request")
		}
		_, _ = io.WriteString(w, token)
	}))
	e := guard.SetSessionBinding(bytes.Repeat([]byte{73}, 32), func(*http.Request) (string, uint64) { return "local-session", generation })
	must(e == nil, "accept local binding configuration")
	request := func(method, path, token string, cookie *http.Cookie) *httptest.ResponseRecorder {
		req := httptest.NewRequest(method, "https://docs.example"+path, nil)
		req.Header.Set("Origin", "https://docs.example")
		if token != "" {
			req.Header.Set(nosurf.HeaderName, token)
		}
		if cookie != nil {
			req.AddCookie(cookie)
		}
		rr := httptest.NewRecorder()
		guard.ServeHTTP(rr, req)
		return rr
	}
	form := request("GET", "/form", "", nil)
	first := form.Result().Cookies()
	must(form.Code == http.StatusOK && len(first) == 1 && form.Body.Len() > 0, "normal cookie and masked form")
	oldToken := form.Body.String()
	changed := request("POST", "/rotate", oldToken, first[0])
	newCookies := changed.Result().Cookies()
	must(changed.Code == http.StatusOK && len(newCookies) == 1 && handled == 2 && generation == 2, "authorized state changes within request")
	rejected := request("POST", "/update", oldToken, first[0])
	must(rejected.Code == nosurf.FailureCode && handled == 2, "reject old generation before handler")
	accepted := request("POST", "/update", changed.Body.String(), newCookies[0])
	must(accepted.Code == http.StatusOK && handled == 3, "replacement pair belongs to the new generation")
	fmt.Println("NOSURF_BIND live rotation, stale rejection and new pair bound")
}
