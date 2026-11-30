package main

import (
	"fmt"
	"github.com/unrolled/secure"
	"net/http"
	"net/http/httptest"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	s := secure.New(secure.Options{CrossOriginOpenerPolicy: "same-origin"})
	w := httptest.NewRecorder()
	s.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(200) })).ServeHTTP(w, httptest.NewRequest("GET", "https://app.example", nil))
	must(w.Code == 200 && w.Result().Header.Get("Cross-Origin-Opener-Policy") == "same-origin")
	fmt.Println("SECURE status=200 COOP=same-origin")
}
