package main

import (
	"bytes"
	"fmt"
	"github.com/google/safehtml"
	"github.com/google/safehtml/template"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	u := safehtml.TrustedResourceURLWithParams(safehtml.TrustedResourceURLFromConstant("/app.js#bundle"), map[string]string{"v": "2"})
	must(u.String() == "/app.js?v=2#bundle")
	t, e := template.New("asset").Parse(`<script src="{{ . }}"></script>`)
	must(e == nil)
	var b bytes.Buffer
	must(t.Execute(&b, u) == nil && b.String() == `<script src="/app.js?v=2#bundle"></script>`)
	fmt.Println("SAFEHTML script source=/app.js?v=2#bundle")
}
