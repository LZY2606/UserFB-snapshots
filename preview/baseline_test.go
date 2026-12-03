package preview

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"net/http/httptest"
	"net/mail"
	"strings"
	"testing"

	gomail "gopkg.in/gomail.v2"
)

type baselineCatalog struct{}

func (baselineCatalog) Template(tenant, name string) (Template, error) {
	if tenant != "oak" || name != "notice" {
		return Template{}, fmt.Errorf("missing template")
	}
	return Template{HTML: `<p>Hello {{.Name}}</p><img src="asset:{{.Image}}">`, Text: `Hello {{.Name}}`, Attachments: []string{"manual.txt"}}, nil
}

func (baselineCatalog) Asset(tenant, path string) (Asset, error) {
	if tenant != "oak" {
		return Asset{}, fmt.Errorf("unknown tenant")
	}
	switch path {
	case "logo.png":
		return Asset{Name: "logo.png", MediaType: "image/png", Data: []byte{1, 2, 3}}, nil
	case "manual.txt":
		return Asset{Name: "manual.txt", MediaType: "text/plain", Data: []byte("manual")}, nil
	}
	return Asset{}, fmt.Errorf("missing asset %q", path)
}

func TestBaselinePreview(t *testing.T) {
	h := Handler{Service: Service{Catalog: baselineCatalog{}}, Tenant: "oak"}
	r := httptest.NewRequest("POST", "/preview", strings.NewReader(`{"Name":"notice","Vars":{"Name":"<Ada>","Image":"logo.png"}}`))
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	var got Result
	if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &got) != nil {
		t.Fatalf("response: %d %s", w.Code, w.Body)
	}
	wantHTML := `<p>Hello &lt;Ada&gt;</p><img src="data:image/png;base64,AQID">`
	if got.HTML != wantHTML || got.Text != "Hello <Ada>" {
		t.Fatalf("render: %#v", got)
	}
	if len(got.EML) == 0 {
		t.Fatal("no EML")
	}
	t.Log("BASELINE_RENDER tenant=oak escaped=1 resolved_asset=1")
}

func TestBaselineMIME(t *testing.T) {
	m := gomail.NewMessage()
	m.SetBody("text/plain", "Hello")
	m.AddAlternative("text/html", `<img src="cid:logo.png">`)
	m.Embed("logo.png", gomail.SetCopyFunc(func(w io.Writer) error { _, e := w.Write([]byte{1, 2, 3}); return e }))
	m.Attach("manual.txt", gomail.SetCopyFunc(func(w io.Writer) error { _, e := io.WriteString(w, "manual"); return e }))
	var out bytes.Buffer
	if _, e := m.WriteTo(&out); e != nil {
		t.Fatal(e)
	}
	msg, e := mail.ReadMessage(&out)
	if e != nil {
		t.Fatal(e)
	}
	typ, params, e := mime.ParseMediaType(msg.Header.Get("Content-Type"))
	if e != nil || typ != "multipart/mixed" {
		t.Fatal(typ, e)
	}
	mixed := multipart.NewReader(msg.Body, params["boundary"])
	rel, e := mixed.NextPart()
	if e != nil {
		t.Fatal(e)
	}
	typ, params, e = mime.ParseMediaType(rel.Header.Get("Content-Type"))
	if e != nil || typ != "multipart/related" {
		t.Fatal(typ, e)
	}
	related := multipart.NewReader(rel, params["boundary"])
	alt, e := related.NextPart()
	if e != nil {
		t.Fatal(e)
	}
	typ, _, e = mime.ParseMediaType(alt.Header.Get("Content-Type"))
	if e != nil || typ != "multipart/alternative" {
		t.Fatal(typ, e)
	}
	io.Copy(io.Discard, alt)
	inline, e := related.NextPart()
	if e != nil || inline.Header.Get("Content-ID") != "<logo.png>" {
		t.Fatal(inline, e)
	}
	io.Copy(io.Discard, inline)
	att, e := mixed.NextPart()
	if e != nil || !strings.HasPrefix(att.Header.Get("Content-Disposition"), "attachment;") {
		t.Fatal(att, e)
	}
	t.Log("BASELINE_MIME mixed/related/alternative inline=1 attachment=1")
}
