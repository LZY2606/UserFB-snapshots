package main

import (
	"fmt"
	"github.com/justinas/nosurf"
	"net/http"
	"net/http/httptest"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	h := nosurf.New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { must(nosurf.Token(r) != ""); w.WriteHeader(204) }))
	w := httptest.NewRecorder()
	h.ServeHTTP(w, httptest.NewRequest("GET", "https://docs.example/form", nil))
	must(w.Code == 204 && len(w.Result().Cookies()) == 1)
	fmt.Println("NOSURF form=204 cookie-issued token-present")
}
