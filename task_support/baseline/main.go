package main

import (
	"fmt"
	"github.com/rs/cors"
	"net/http"
	"net/http/httptest"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	c := cors.New(cors.Options{AllowedOrigins: []string{"https://docs.example"}})
	h := c.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(204) }))
	r := httptest.NewRequest("GET", "https://service.example/docs", nil)
	r.Header.Set("Origin", "https://docs.example")
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	must(w.Code == 204 && w.Header().Get("Access-Control-Allow-Origin") == "https://docs.example")
	fmt.Println("CORS status=204 allow=https://docs.example")
}
