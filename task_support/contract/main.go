package main

import (
	"fmt"
	"github.com/rs/cors"
	"net/http"
	"net/http/httptest"
	"strings"
)

func must(ok bool, label string) {
	if !ok {
		panic("tenant view: " + label)
	}
}
func token(h http.Header, k, want string) bool {
	for _, line := range h.Values(k) {
		for _, field := range strings.Split(line, ",") {
			if strings.EqualFold(strings.TrimSpace(field), want) {
				return true
			}
		}
	}
	return false
}
func main() {
	const allow = "https://docs.example"
	policies := map[string]cors.Options{
		"blue":  {AllowedOrigins: []string{allow}, AllowedMethods: []string{"GET"}},
		"green": {AllowedOrigins: []string{"https://other.example"}, AllowedMethods: []string{"GET"}},
	}
	lookups := 0
	pick := func(r *http.Request) string { lookups++; return r.Header.Get("X-Tenant") }
	c, e := cors.NewSnapshotCors(policies, pick, []string{"X-Tenant"}, true)
	must(e == nil && c != nil, "valid policies")
	handler := c.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(http.StatusNoContent) }))
	request := func(method, tenant string) *http.Response {
		req := httptest.NewRequest(method, "https://service.example/page", nil)
		req.Header.Set("Origin", allow)
		req.Header.Set("X-Tenant", tenant)
		if method == "OPTIONS" {
			req.Header.Set("Access-Control-Request-Method", "GET")
		}
		rr := httptest.NewRecorder()
		rr.Header().Set("Vary", "X-Existing")
		count := lookups
		handler.ServeHTTP(rr, req)
		must(lookups == count+1, "select exactly once")
		return rr.Result()
	}
	for _, method := range []string{"GET", "OPTIONS"} {
		ok := request(method, "blue")
		no := request(method, "green")
		unknown := request(method, "missing")
		must(ok.Header.Get("Access-Control-Allow-Origin") == allow, "blue allows origin")
		must(no.Header.Get("Access-Control-Allow-Origin") == "" && unknown.Header.Get("Access-Control-Allow-Origin") == "", "green and missing cannot inherit blue view")
		for _, response := range []*http.Response{ok, no, unknown} {
			must(token(response.Header, "Vary", "X-Existing") && token(response.Header, "Vary", "X-Tenant") && token(response.Header, "Vary", "Origin"), "complete shared dimensions")
			if method == "OPTIONS" {
				must(token(response.Header, "Vary", "Access-Control-Request-Method"), "preflight dimensions")
			}
		}
	}
	fmt.Println("CORS_TENANT actual and preflight allowed/denied views bound")
}
