// Command checkpage renders the embedded editor page and verifies it is a
// complete, self-contained browser document (no external URLs, script present,
// expected controls present). It complements the HTTP checks, which cannot run
// real DOM code in this environment.
package main

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"regexp"
	"strings"

	"offlineexport/internal/app"
)

func main() {
	dir, err := os.MkdirTemp("", "offline-page-check-")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer os.RemoveAll(dir)
	srv, err := app.NewServer(dir)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	h := srv.Handler()
	get := func(p string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, p, nil))
		return rec
	}
	page := get("/")
	js := get("/app.js")
	problems := []string{}
	if page.Code != 200 {
		problems = append(problems, fmt.Sprintf("GET / = %d", page.Code))
	}
	html := page.Body.String()
	if js.Code != 200 {
		problems = append(problems, fmt.Sprintf("GET /app.js = %d", js.Code))
	}
	script := js.Body.String()
	for _, needle := range []string{
		`<script src="/app.js" defer></script>`,
		`id="taskList"`, `id="docList"`, `id="editor"`,
	} {
		if !strings.Contains(html, needle) {
			problems = append(problems, "page missing "+needle)
		}
	}
	// The editor body is built by app.js, so its controls are asserted there.
	for _, needle := range []string{
		"/api/tasks", "/api/documents", "downloadUrl", "renderTasks",
		"resume", "cancel", "submitBtn", "pause1", "pause2", "pause3",
		"setInterval(tick", "taskName",
	} {
		if !strings.Contains(script, needle) {
			problems = append(problems, "script missing "+needle)
		}
	}
	if regexp.MustCompile(`(?i)(src|href)="(http|//)`).MatchString(html) {
		problems = append(problems, "page references an external resource")
	}
	if strings.Contains(html, "<script>") {
		problems = append(problems, "page still has an inline script")
	}
	if len(problems) > 0 {
		fmt.Fprintln(os.Stderr, strings.Join(problems, "\n"))
		os.Exit(1)
	}
	fmt.Printf("PAGE_ASSEMBLY_OK html=%d js=%d\n", len(html), len(script))
}
