package main

import (
	"bytes"
	"crypto/sha512"
	"encoding/base64"
	"errors"
	"fmt"
	"github.com/google/safehtml"
	"github.com/google/safehtml/template"
)

func must(ok bool, label string) {
	if !ok {
		panic("script binding: " + label)
	}
}
func digest(text string) string {
	result := sha512.Sum384([]byte(text))
	return base64.StdEncoding.EncodeToString(result[:])
}

type rejectWriter struct{ err error }

func (w rejectWriter) Write(p []byte) (int, error) { return 0, w.err }
func main() {
	entry := safehtml.ResourceEntry{Name: "app", Version: "release1", URL: safehtml.TrustedResourceURLFromConstant("/app.js"), SHA384Base64: digest("ordinary test artifact")}
	m, e := safehtml.NewResourceManifest([]safehtml.ResourceEntry{entry})
	must(e == nil, "valid immutable manifest")
	binding, e := m.Script("app")
	must(e == nil, "get linked binding")
	var out bytes.Buffer
	e = template.ExecuteScriptBinding(&out, binding)
	must(e == nil && out.String() == `<script src="/app.js" integrity="sha384-`+entry.SHA384Base64+`" crossorigin="anonymous"></script>`, "render simultaneous source and integrity")
	marker := errors.New("test writer")
	must(errors.Is(template.ExecuteScriptBinding(rejectWriter{marker}, binding), marker), "write failure propagates")
	conflict := entry
	conflict.Name = "alias"
	conflict.SHA384Base64 = digest("different ordinary artifact")
	_, e = safehtml.NewResourceManifest([]safehtml.ResourceEntry{entry, conflict})
	must(e != nil, "conflicting aliases")
	fmt.Println("RESOURCE_BINDING render, writer and alias bound")
}
